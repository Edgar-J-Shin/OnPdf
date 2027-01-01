#include "onpdf/core/engine/pdfium_document.h"

#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/text_page.h"
#include "onpdf/core/font_style.h"
#include "onpdf/core/image/dark_paper.h"
#include "onpdf/core/platform/path.h"

#include <fpdf_annot.h>
#include <fpdf_doc.h>
#include <fpdf_edit.h>
#include <fpdf_ppo.h>
#include <fpdf_save.h>
#include <fpdf_signature.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include "dest.h"
#include "form_env.h"
#include "outline_overlay.h"
#include "read_page.h"
#include "text_lines.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <variant>

namespace onpdf::engine {

namespace {

Error last_pdfium_error(const std::string& context) {
  const unsigned long code = FPDF_GetLastError();
  ErrorCode mapped = ErrorCode::kUnknown;
  switch (code) {
    case FPDF_ERR_FILE:
      mapped = ErrorCode::kFileNotFound;
      break;
    case FPDF_ERR_FORMAT:
      mapped = ErrorCode::kInvalidFormat;
      break;
    case FPDF_ERR_PASSWORD:
      mapped = ErrorCode::kPasswordRequired;
      break;
    case FPDF_ERR_SECURITY:
      mapped = ErrorCode::kSecurityError;
      break;
    case FPDF_ERR_PAGE:
      mapped = ErrorCode::kPageNotFound;
      break;
    default:
      break;
  }
  return Error{mapped, context + " (FPDF_GetLastError=" + std::to_string(code) + ")"};
}

Result<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return make_error(ErrorCode::kFileNotFound, "file not found: " + path_to_utf8(path));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return make_error(ErrorCode::kIoError, "cannot open: " + path_to_utf8(path));
  }
  // 블록 단위로 읽는다 (#377). 크기는 버퍼를 미리 잡는 데만 쓰고 끝은 실제로 읽은 만큼으로 정한다 —
  // 읽는 동안 파일이 늘거나 줄어도 된다
  constexpr std::size_t kBlock = std::size_t{1} << 20;
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  std::vector<std::uint8_t> data;
  if (!ec) data.reserve(static_cast<std::size_t>(size) + 1);
  std::size_t used = 0;
  while (in) {
    const std::size_t room = data.capacity() - used;
    const std::size_t want = room > 0 ? std::min(room, kBlock) : kBlock;
    data.resize(used + want);
    in.read(reinterpret_cast<char*>(data.data() + used), static_cast<std::streamsize>(want));
    used += static_cast<std::size_t>(in.gcount());
  }
  data.resize(used);
  if (in.bad()) {
    return make_error(ErrorCode::kIoError, "read failed: " + path_to_utf8(path));
  }
  return data;
}

// 메모리의 PDF 바이트를 연다. data 는 돌려준 문서보다 오래 살아야 한다
Result<ScopedDocument> load_document(const std::vector<std::uint8_t>& data,
                                     std::string_view password) {
  if (data.empty()) return make_error(ErrorCode::kInvalidFormat, "empty document");
  const std::string pw(password);
  ScopedDocument doc(
      FPDF_LoadMemDocument64(data.data(), data.size(), pw.empty() ? nullptr : pw.c_str()));
  if (!doc) return std::unexpected(last_pdfium_error("FPDF_LoadMemDocument64 failed"));
  return doc;
}

// 쪽 번호 목록이 오름차순·중복 없음·범위 안인지
Result<void> check_page_list(const std::vector<int>& pages, int count, const char* what) {
  if (pages.empty())
    return make_error(ErrorCode::kInvalidArgument, std::string(what) + ": no pages");
  for (std::size_t i = 0; i < pages.size(); ++i) {
    if (pages[i] < 0 || pages[i] >= count) {
      return make_error(
          ErrorCode::kInvalidArgument,
          std::string(what) + ": page index out of range: " + std::to_string(pages[i]));
    }
    if (i > 0 && pages[i] <= pages[i - 1]) {
      return make_error(ErrorCode::kInvalidArgument,
                        std::string(what) + ": pages must be ascending and unique");
    }
  }
  return {};
}

}  // namespace

PdfiumDocument::PdfiumDocument(std::vector<std::uint8_t> data, ScopedDocument doc)
    : data_(std::move(data)), doc_(std::move(doc)) {
  switch (FPDF_GetFormType(doc_.get())) {
    case FORMTYPE_ACRO_FORM:
      form_type_ = FormType::kAcroForm;
      break;
    case FORMTYPE_XFA_FULL:
      form_type_ = FormType::kXfaFull;
      break;
    case FORMTYPE_XFA_FOREGROUND:
      form_type_ = FormType::kXfaForeground;
      break;
    default:
      form_type_ = FormType::kNone;
      break;
  }
  form_ = detail::FormEnvironment::create(doc_.get());
}

PdfiumDocument::PdfiumDocument(PdfiumDocument&&) noexcept = default;

PdfiumDocument& PdfiumDocument::operator=(PdfiumDocument&& other) noexcept {
  if (this == &other) return *this;
  render_pages_.clear();
  drop_read_page();
  // 정리 순서: 폼 환경 → 문서에 딸린 객체 → 문서 → 바이트 (문서가 data_ 를 참조한다)
  form_.reset();
  detached_.clear();
  fonts_.clear();
  snapshots_.clear();
  states_.clear();
  doc_.reset();
  data_ = std::move(other.data_);
  doc_ = std::move(other.doc_);
  password_ = std::move(other.password_);
  snapshots_ = std::move(other.snapshots_);
  next_snapshot_ = other.next_snapshot_;
  fonts_ = std::move(other.fonts_);
  cff_keys_ = std::move(other.cff_keys_);
  form_fields_touched_ = std::move(other.form_fields_touched_);
  detached_ = std::move(other.detached_);
  next_detached_ = other.next_detached_;
  form_type_ = other.form_type_;
  form_ = std::move(other.form_);
  field_pages_ = std::move(other.field_pages_);
  field_pages_ready_ = other.field_pages_ready_;
  states_ = std::move(other.states_);
  state_store_ = std::move(other.state_store_);
  state_order_ = std::move(other.state_order_);
  pinned_state_ = std::exchange(other.pinned_state_, 0);
  state_byte_limit_ = other.state_byte_limit_;
  next_state_ = other.next_state_;
  dropped_marks_ = std::move(other.dropped_marks_);
  bytes_scanned_ = other.bytes_scanned_;
  qpdf_scans_ = other.qpdf_scans_;
  hazards_ = std::move(other.hazards_);
  signature_count_ = other.signature_count_;
  signature_scan_ = other.signature_scan_;
  scanned_missing_ap_ = std::move(other.scanned_missing_ap_);
  owner_matched_ = other.owner_matched_;
  owner_checked_ = other.owner_checked_;
  qpdf_health_ = other.qpdf_health_;
  qpdf_warnings_ = std::move(other.qpdf_warnings_);
  ap_pending_ = std::move(other.ap_pending_);
  ap_unknown_ = other.ap_unknown_;
  touched_pages_ = std::move(other.touched_pages_);
  all_touched_ = other.all_touched_;
  outline_ = std::move(other.outline_);
  outline_block_ = std::move(other.outline_block_);
  scanned_outline_titles_ = std::move(other.scanned_outline_titles_);
  outline_scanned_ = other.outline_scanned_;
  reply_links_ = std::move(other.reply_links_);
  freetext_styles_ = std::move(other.freetext_styles_);  // (#390)
  scanned_freetexts_ = std::move(other.scanned_freetexts_);
  line_geometry_ = std::move(other.line_geometry_);  // (#391)
  scanned_lines_ = std::move(other.scanned_lines_);
  stamp_table_ = std::move(other.stamp_table_);  // (#392)
  appearance_rewrites_ = other.appearance_rewrites_;
  page_ids_ = std::move(other.page_ids_);
  next_page_id_ = other.next_page_id_;
  render_pages_ = std::move(other.render_pages_);
  render_page_capacity_ = other.render_page_capacity_;
  render_only_ = other.render_only_;
  read_page_ = std::move(other.read_page_);  // (#471)
  read_page_index_ = other.read_page_index_;
  read_render_ = std::move(other.read_render_);
  read_page_blocked_ = other.read_page_blocked_;
  return *this;
}

// ---------------------------------------------------------------- qpdf 한 파싱 (#415)

namespace {

// 열 때 qpdf 가 읽은 선 사전 값 → 스타일 (#391). 모르는 /LE 이름은 None
LineStyle line_style_of_scan(const LineScan& scan) {
  LineStyle style;
  style.start = line_ending_from_name(scan.le_start).value_or(LineEnding::kNone);
  style.end = line_ending_from_name(scan.le_end).value_or(LineEnding::kNone);
  style.dash = scan.dash;
  style.interior = scan.interior;
  return style;
}

}  // namespace

void PdfiumDocument::scan_bytes() const {
  if (bytes_scanned_) return;
  bytes_scanned_ = true;
  ++qpdf_scans_;
  std::unordered_map<int, RenderHazard> map;
  // qpdf 가 못 열면(손상·암호 설정 차이) 위험 없음으로 두고 PDFium 에 맡긴다 — 기존 동작. 서명은
  // 호출자가 보수적으로(PDFium 원시 개수), AP 확인은 모든 쪽
  if (auto found = QpdfTools::scan_document(data_, password_)) {
    if (found->hazards)
      for (auto& h : *found->hazards) map.emplace(h.page, std::move(h));
    signature_scan_ = found->signatures;
    if (!owner_checked_) owner_matched_ = found->owner_password_matched;                // (#185)
    if (!outline_scanned_) scanned_outline_titles_ = std::move(found->outline_titles);  // (#256)
    if (!qpdf_health_) {  // (#281) 열 때 스냅샷 — 바이트 교체 뒤의 재파싱이 덮지 않는다
      qpdf_health_ = found->qpdf_health;
      qpdf_warnings_ = std::move(found->qpdf_warnings);
    }
    // 바이트의 주석을 아직 안 봤을 때만 뜻이 있다 (kAll 이면 쪽 번호가 바이트와 다르다)
    if (ap_unknown_ == ApUnknown::kBytes)
      scanned_missing_ap_ = std::move(found->missing_appearances);
    // 텍스트 상자 (#390): NM 이 있는 것은 스타일 표에(이번 세션에 쓴 값은 덮지 않는다), 전부는
    // (쪽, index) 조회용으로 둔다
    if (found->freetexts) {
      for (const FreeTextScan& scan : *found->freetexts) {
        if (scan.nm.empty() || freetext_styles_.contains(scan.nm)) continue;
        FreeTextStyle style;
        style.fill = scan.fill;
        if (scan.fill) style.opacity = scan.fill->a;
        if (scan.bs_width >= 0.0) style.border_width = scan.bs_width;
        style.typewriter = scan.typewriter;
        freetext_styles_.emplace(scan.nm, FreeTextEntry{std::move(style), false});
      }
      scanned_freetexts_ = std::move(found->freetexts);
    }
    // 선 (#391): NM 이 있는 것은 표에(ours=false — 점은 PDFium 으로 읽는다; 이번 세션에 쓴 값은
    // 덮지 않는다), 전부는 (쪽, index) 조회용으로 둔다
    if (found->lines) {
      for (const LineScan& scan : *found->lines) {
        if (scan.nm.empty() || line_geometry_.contains(scan.nm)) continue;
        LineEntry entry;
        entry.polyline = scan.polyline;
        entry.style = line_style_of_scan(scan);
        entry.color = scan.color;
        entry.width = scan.bs_width;  // < 0 = /Border 로
        entry.has_leader = scan.has_leader;
        entry.has_bs = scan.has_bs;
        line_geometry_.emplace(scan.nm, std::move(entry));
      }
      scanned_lines_ = std::move(found->lines);
    }
  } else if (!qpdf_health_) {
    qpdf_health_ = QpdfHealth::kUnreadable;  // (#281) qpdf 가 복구로도 못 열었다
  }
  outline_scanned_ = true;  // qpdf 가 못 열었으면 값 없음 = unwritable
  owner_checked_ = true;    // qpdf 가 못 열었어도 다시 시도하지 않는다
  if (!hazards_) hazards_ = std::move(map);
}

// ---------------------------------------------------------------- 렌더 위험 (#121)

void PdfiumDocument::ensure_hazards() const {
  if (hazards_) return;
  scan_bytes();  // 같은 파싱으로 서명·AP 쪽도 채운다 (#415)
  if (!hazards_) hazards_.emplace();
}

const RenderHazard* PdfiumDocument::hazard_for(int page_index) const {
  ensure_hazards();
  const auto it = hazards_->find(page_index);
  return it == hazards_->end() ? nullptr : &it->second;
}

std::vector<RenderHazard> PdfiumDocument::render_hazards() const {
  PdfiumLibrary::assert_current_thread();
  ensure_hazards();
  std::vector<RenderHazard> out;
  out.reserve(hazards_->size());
  for (const auto& [page, hazard] : *hazards_) out.push_back(hazard);
  std::sort(out.begin(), out.end(),
            [](const RenderHazard& a, const RenderHazard& b) { return a.page < b.page; });
  return out;
}

PdfiumDocument::~PdfiumDocument() = default;

FPDF_FORMHANDLE PdfiumDocument::form_handle() const noexcept {
  return form_ ? form_->handle.get() : nullptr;
}

void PdfiumDocument::reset_form() {
  field_pages_.clear();
  field_pages_ready_ = false;
  if (!form_) return;
  form_.reset();  // 필드 목록·페이지 뷰가 이전 쪽 구조를 가리키지 않게 새로 만든다
  form_ = detail::FormEnvironment::create(doc_.get());
}

void PdfiumDocument::draw_form(FPDF_BITMAP bitmap, FPDF_PAGE page, int start_x, int start_y,
                               int size_x, int size_y, int rotate, int flags) const {
  FPDF_FORMHANDLE form = form_handle();
  if (form == nullptr || !detail::page_has_widgets(page)) return;
  detail::FormPageView view(page, form);
  FPDF_FFLDraw(form, bitmap, page, start_x, start_y, size_x, size_y, rotate, flags);
}

Result<PdfiumDocument> PdfiumDocument::open(const std::filesystem::path& path,
                                            std::string_view password) {
  auto data = read_file(path);
  if (!data) {
    return std::unexpected(data.error());
  }
  return open_from_memory(std::move(*data), password);
}

Result<PdfiumDocument> PdfiumDocument::open_from_memory(std::vector<std::uint8_t> data,
                                                        std::string_view password) {
  PdfiumLibrary::assert_current_thread();
  auto doc = load_document(data, password);
  if (!doc) return std::unexpected(doc.error());
  PdfiumDocument result(std::move(data), std::move(*doc));
  result.password_ = std::string(password);
  return result;
}

int PdfiumDocument::page_count() const noexcept {
  PdfiumLibrary::assert_current_thread();
  return FPDF_GetPageCount(doc_.get());
}

Result<int> PdfiumDocument::page_rotation(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  const int rotation = FPDFPage_GetRotation(page->get());
  if (rotation < 0 || rotation > 3)
    return make_error(ErrorCode::kInvalidFormat, "invalid page rotation");
  return rotation;
}

Result<void> PdfiumDocument::set_page_rotation(int page_index, int quarter_turns) {
  PdfiumLibrary::assert_current_thread();
  if (quarter_turns < 0 || quarter_turns > 3) {
    return make_error(ErrorCode::kInvalidArgument, "rotation must be 0..3 quarter turns");
  }
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  const int old_turns = FPDFPage_GetRotation(page->get());
  FPDFPage_SetRotation(page->get(),
                       quarter_turns);  // 쪽 사전의 /Rotate 에 기록되어 쪽을 닫아도 유지된다
  if (FPDFPage_GetRotation(page->get()) != quarter_turns) {
    return make_error(ErrorCode::kInvalidState, "FPDFPage_SetRotation did not apply");
  }
  // 리댁션 영역은 쪽 포인트(회전 반영)라 같이 돌린다 (#207): 시계 방향 1/4 회전마다
  // (x, y, w, h) → (H − (y + h), x, h, w), H 는 회전 전 쪽 높이
  if (auto it = redacted_regions_.find(page_index);
      it != redacted_regions_.end() && old_turns >= 0 && old_turns <= 3) {
    double width = FPDF_GetPageWidthF(page->get()), height = FPDF_GetPageHeightF(page->get());
    // FPDF_GetPageWidthF 는 새 /Rotate 를 반영한다 → 회전 전 크기로 되돌린다
    if (((quarter_turns - old_turns) % 2 + 2) % 2 == 1) std::swap(width, height);
    for (int turn = 0; turn < ((quarter_turns - old_turns) % 4 + 4) % 4; ++turn) {
      for (Rect& r : it->second) r = Rect{height - (r.y + r.h), r.x, r.h, r.w};
      std::swap(width, height);
    }
  }
  return {};
}

// ---------------------------------------------------------------- 구조 편집

Result<void> PdfiumDocument::delete_pages(const std::vector<int>& pages) {
  PdfiumLibrary::assert_current_thread();
  const int count = page_count();
  if (auto ok = check_page_list(pages, count, "delete"); !ok) return ok;
  const int n = static_cast<int>(pages.size());
  if (count - n < 1) return make_error(ErrorCode::kInvalidArgument, "cannot delete all pages");
  ensure_hazards();   // 쪽 번호가 바뀌기 전에 현재 바이트로 검사해 둔다 (#121)
  ensure_page_ids();  // (#256)
  // 내림차순으로 지워야 앞쪽 번호가 밀리지 않는다. FPDFPage_Delete 는 반환값이 없어 쪽 수로
  // 확인한다
  block_read_page();
  for (auto it = pages.rbegin(); it != pages.rend(); ++it) FPDFPage_Delete(doc_.get(), *it);
  if (page_count() != count - n)
    return make_error(ErrorCode::kInvalidState, "page count mismatch after delete");
  reset_form();
  std::vector<int> new_index(static_cast<std::size_t>(count), -1);
  for (int old = 0, next = 0; old < count; ++old) {
    if (!std::binary_search(pages.begin(), pages.end(), old))
      new_index[static_cast<std::size_t>(old)] = next++;
  }
  remap_detached_pages(new_index);
  for (auto it = pages.rbegin(); it != pages.rend(); ++it)  // (#256) 지운 쪽의 id 를 뺀다
    page_ids_.erase(page_ids_.begin() + *it);
  return {};
}

Result<void> PdfiumDocument::move_pages(const std::vector<int>& pages, int dest) {
  PdfiumLibrary::assert_current_thread();
  const int count = page_count();
  if (pages.empty()) return make_error(ErrorCode::kInvalidArgument, "move: no pages");
  std::vector<int> sorted(pages);
  std::sort(sorted.begin(), sorted.end());
  if (auto ok = check_page_list(sorted, count, "move"); !ok)
    return ok;  // 범위·중복 (순서는 블록 안 순서라 자유)
  const int n = static_cast<int>(pages.size());
  if (dest < 0 || dest > count - n) {
    return make_error(ErrorCode::kInvalidArgument,
                      "move: destination out of range: " + std::to_string(dest));
  }
  ensure_hazards();   // (#121)
  ensure_page_ids();  // (#256)
  // 여기까지 검증했으므로 실패하면 PDFium 내부 문제다 (실패 시 문서가 불확정일 수 있다고 문서화되어
  // 있다)
  block_read_page();
  if (!FPDF_MovePages(doc_.get(), pages.data(), static_cast<unsigned long>(pages.size()), dest)) {
    return make_error(ErrorCode::kInvalidState, "FPDF_MovePages failed");
  }
  reset_form();
  // 새 순서 = 나머지 쪽(오름차순)에 블록(주어진 순서)을 dest 에 끼운 것
  std::vector<int> order;
  for (int old = 0; old < count; ++old) {
    if (!std::binary_search(sorted.begin(), sorted.end(), old)) order.push_back(old);
  }
  order.insert(order.begin() + dest, pages.begin(), pages.end());
  std::vector<int> new_index(static_cast<std::size_t>(count), -1);
  for (int pos = 0; pos < count; ++pos)
    new_index[static_cast<std::size_t>(order[static_cast<std::size_t>(pos)])] = pos;
  remap_detached_pages(new_index);
  std::vector<std::uint64_t> ids(page_ids_.size());  // (#256) 쪽 id 도 같은 순서로
  for (int pos = 0; pos < count; ++pos)
    ids[static_cast<std::size_t>(pos)] =
        page_ids_[static_cast<std::size_t>(order[static_cast<std::size_t>(pos)])];
  page_ids_ = std::move(ids);
  return {};
}

Result<SnapshotId> PdfiumDocument::copy_pages_to_snapshot(const std::vector<int>& pages) {
  PdfiumLibrary::assert_current_thread();
  if (auto ok = check_page_list(pages, page_count(), "snapshot"); !ok)
    return std::unexpected(ok.error());
  ScopedDocument snapshot(FPDF_CreateNewDocument());
  if (!snapshot) return make_error(ErrorCode::kIoError, "FPDF_CreateNewDocument failed");
  if (!FPDF_ImportPagesByIndex(snapshot.get(), doc_.get(), pages.data(),
                               static_cast<unsigned long>(pages.size()), 0)) {
    return make_error(ErrorCode::kInvalidState, "cannot copy pages to snapshot");
  }
  if (FPDF_GetPageCount(snapshot.get()) != static_cast<int>(pages.size())) {
    return make_error(ErrorCode::kInvalidState, "snapshot page count mismatch");
  }
  // 사본 쪽의 렌더 위험을 함께 담는다 (#121): 바이트가 없어 삽입 때 재검사할 수 없다
  ensure_hazards();
  std::vector<std::optional<RenderHazard>> hazards;
  hazards.reserve(pages.size());
  for (int p : pages) {
    const RenderHazard* h = hazard_for(p);
    hazards.emplace_back(h ? std::optional<RenderHazard>(*h) : std::nullopt);
  }
  ensure_page_ids();  // (#256) 원래 쪽의 정체성을 담는다 — 삭제 취소가 되찾는다
  std::vector<std::uint64_t> ids;
  ids.reserve(pages.size());
  for (int p : pages) ids.push_back(page_ids_[static_cast<std::size_t>(p)]);
  auto id = store_snapshot({}, std::move(snapshot));
  if (id) {
    snapshots_[*id].hazards = std::move(hazards);
    snapshots_[*id].page_ids = std::move(ids);
  }
  return id;
}

Result<SnapshotId> PdfiumDocument::open_snapshot(const std::filesystem::path& file,
                                                 std::string_view password) {
  PdfiumLibrary::assert_current_thread();
  auto data = read_file(file);
  if (!data) return std::unexpected(data.error());
  auto doc = load_document(*data, password);
  if (!doc) return std::unexpected(doc.error());
  // 소스 파일의 렌더 위험 (#121). 못 열면 위험 없음
  std::vector<std::optional<RenderHazard>> hazards(
      static_cast<std::size_t>(std::max(0, FPDF_GetPageCount(doc->get()))));
  if (auto found = QpdfTools::scan_render_hazards(*data, password)) {
    for (auto& h : *found) {
      if (h.page >= 0 && h.page < static_cast<int>(hazards.size()))
        hazards[static_cast<std::size_t>(h.page)] = std::move(h);
    }
  }
  std::vector<std::uint64_t> ids(hazards.size());  // (#256) 새 쪽 정체성 — 삽입 다시 실행도 같다
  for (auto& page_id : ids) page_id = next_page_id_++;
  auto id = store_snapshot(std::move(*data), std::move(*doc));
  if (id) {
    snapshots_[*id].hazards = std::move(hazards);
    snapshots_[*id].page_ids = std::move(ids);
  }
  return id;
}

Result<SnapshotId> PdfiumDocument::store_snapshot(std::vector<std::uint8_t> data,
                                                  ScopedDocument doc) {
  const SnapshotId id = next_snapshot_++;
  snapshots_.emplace(id, Snapshot{std::move(data), std::move(doc), {}, {}});
  return id;
}

Result<SnapshotInfo> PdfiumDocument::snapshot_info(SnapshotId id) const {
  PdfiumLibrary::assert_current_thread();
  const auto it = snapshots_.find(id);
  if (it == snapshots_.end()) return make_error(ErrorCode::kInvalidArgument, "unknown snapshot");
  SnapshotInfo info;
  info.page_count = std::max(0, FPDF_GetPageCount(it->second.doc.get()));
  info.permissions = permissions_of(it->second.doc.get());
  return info;
}

Result<void> PdfiumDocument::insert_from_snapshot(SnapshotId id, const std::vector<int>& src_pages,
                                                  int at) {
  PdfiumLibrary::assert_current_thread();
  const auto it = snapshots_.find(id);
  if (it == snapshots_.end()) return make_error(ErrorCode::kInvalidArgument, "unknown snapshot");
  FPDF_DOCUMENT source = it->second.doc.get();
  const int source_count = std::max(0, FPDF_GetPageCount(source));
  const int count = page_count();
  if (at < 0 || at > count)
    return make_error(ErrorCode::kInvalidArgument,
                      "insert: position out of range: " + std::to_string(at));
  int n = source_count;
  if (!src_pages.empty()) {
    std::vector<int> sorted(src_pages);
    std::sort(sorted.begin(), sorted.end());
    if (auto ok = check_page_list(sorted, source_count, "insert"); !ok) return ok;
    n = static_cast<int>(src_pages.size());
  }
  if (n == 0) return make_error(ErrorCode::kInvalidArgument, "insert: source has no pages");
  ensure_hazards();   // (#121)
  ensure_page_ids();  // (#256)
  block_read_page();
  const FPDF_BOOL ok =
      src_pages.empty() ? FPDF_ImportPagesByIndex(doc_.get(), source, nullptr, 0, at)
                        : FPDF_ImportPagesByIndex(doc_.get(), source, src_pages.data(),
                                                  static_cast<unsigned long>(src_pages.size()), at);
  if (!ok) return make_error(ErrorCode::kInvalidState, "FPDF_ImportPagesByIndex failed");
  if (page_count() != count + n)
    return make_error(ErrorCode::kInvalidState, "page count mismatch after insert");
  reset_form();
  std::vector<int> new_index(static_cast<std::size_t>(count));
  for (int old = 0; old < count; ++old)
    new_index[static_cast<std::size_t>(old)] = old < at ? old : old + n;
  remap_detached_pages(new_index);
  // 쪽 id (#256): 스냅샷이 기억한 id 가 문서에 없으면 그대로 (삭제 취소·삽입 다시 실행), 있으면
  // 새로
  {
    const auto& src_ids = it->second.page_ids;
    std::vector<std::uint64_t> inserted;
    inserted.reserve(static_cast<std::size_t>(n));
    for (int k = 0; k < n; ++k) {
      const int src = src_pages.empty() ? k : src_pages[static_cast<std::size_t>(k)];
      std::uint64_t page_id = 0;
      if (src >= 0 && src < static_cast<int>(src_ids.size())) {
        const std::uint64_t remembered = src_ids[static_cast<std::size_t>(src)];
        const bool present =
            std::find(page_ids_.begin(), page_ids_.end(), remembered) != page_ids_.end() ||
            std::find(inserted.begin(), inserted.end(), remembered) != inserted.end();
        if (!present) page_id = remembered;
      }
      inserted.push_back(page_id != 0 ? page_id : next_page_id_++);
    }
    page_ids_.insert(page_ids_.begin() + at, inserted.begin(), inserted.end());
    touched_pages_.insert(inserted.begin(), inserted.end());  // (#376)
  }
  // 끼운 쪽의 렌더 위험을 스냅샷에서 이식한다 (#121)
  const auto& src_hazards = it->second.hazards;
  for (int k = 0; k < n; ++k) {
    const int src = src_pages.empty() ? k : src_pages[static_cast<std::size_t>(k)];
    if (src < 0 || src >= static_cast<int>(src_hazards.size())) continue;
    if (const auto& h = src_hazards[static_cast<std::size_t>(src)]) {
      RenderHazard moved = *h;
      moved.page = at + k;
      (*hazards_)[at + k] = std::move(moved);
    }
  }
  return {};
}

Result<void> PdfiumDocument::insert_blank_pages(int at, PageSize size, int count) {
  PdfiumLibrary::assert_current_thread();
  constexpr int kMaxBlankPages = 100;
  constexpr double kMaxPageSide = 14400.0;  // 규격 부록 C: 사용자 단위 1 일 때 200인치
  const int before = page_count();
  if (at < 0 || at > before)
    return make_error(ErrorCode::kInvalidArgument,
                      "blank: position out of range: " + std::to_string(at));
  if (count < 1 || count > kMaxBlankPages)
    return make_error(ErrorCode::kInvalidArgument, "blank: count out of range");
  if (!(size.width >= 1.0 && size.width <= kMaxPageSide && size.height >= 1.0 &&
        size.height <= kMaxPageSide))
    return make_error(ErrorCode::kInvalidArgument, "blank: page size out of range");
  ensure_hazards();   // (#121) 쪽 번호가 바뀌기 전에
  ensure_page_ids();  // (#256)
  for (int i = 0; i < count; ++i) {
    block_read_page();
    ScopedPage page(FPDFPage_New(doc_.get(), at + i, size.width, size.height));
    if (!page) {  // 넣은 쪽을 되돌려 문서를 그대로 둔다
      for (int k = 0; k < i; ++k) FPDFPage_Delete(doc_.get(), at);
      return make_error(ErrorCode::kInvalidState, "FPDFPage_New failed");
    }
  }
  if (page_count() != before + count)
    return make_error(ErrorCode::kInvalidState, "page count mismatch after blank insert");
  reset_form();
  std::vector<int> new_index(static_cast<std::size_t>(before));
  for (int old = 0; old < before; ++old)
    new_index[static_cast<std::size_t>(old)] = old < at ? old : old + count;
  remap_detached_pages(new_index);  // 렌더 위험·떼어 둔 객체도 옮긴다. 빈 쪽은 위험 없음
  std::vector<std::uint64_t> ids(static_cast<std::size_t>(count));
  for (auto& page_id : ids) page_id = next_page_id_++;
  page_ids_.insert(page_ids_.begin() + at, ids.begin(), ids.end());
  touched_pages_.insert(ids.begin(), ids.end());  // (#376)
  return {};
}

void PdfiumDocument::drop_snapshot(SnapshotId id) noexcept {
  PdfiumLibrary::assert_current_thread();
  snapshots_.erase(id);
}

// ---------------------------------------------------------------- 주석

namespace {

FPDF_ANNOTATION_SUBTYPE subtype_of(AnnotationKind kind) {
  switch (kind) {
    case AnnotationKind::kHighlight:
      return FPDF_ANNOT_HIGHLIGHT;
    case AnnotationKind::kUnderline:
      return FPDF_ANNOT_UNDERLINE;
    case AnnotationKind::kStrikeOut:
      return FPDF_ANNOT_STRIKEOUT;
    case AnnotationKind::kSquiggly:
      return FPDF_ANNOT_SQUIGGLY;
    case AnnotationKind::kText:
      return FPDF_ANNOT_TEXT;
    case AnnotationKind::kInk:
      return FPDF_ANNOT_INK;
    case AnnotationKind::kSquare:
      return FPDF_ANNOT_SQUARE;
    case AnnotationKind::kCircle:
      return FPDF_ANNOT_CIRCLE;
    case AnnotationKind::kFreeText:
      return FPDF_ANNOT_FREETEXT;
    case AnnotationKind::kLine:
    case AnnotationKind::kPolyLine:
      // (#391) PDFium 은 /Line·/PolyLine 을 만들지 못한다 — 메모리 운반체는 /Square (add_line·restore_one)
      return FPDF_ANNOT_SQUARE;
    case AnnotationKind::kStamp:  // (#392) PDFium 이 만들고 AP 는 우리가 쓴다
      return FPDF_ANNOT_STAMP;
    case AnnotationKind::kLink:
      return FPDF_ANNOT_LINK;
    case AnnotationKind::kOther:
      break;
  }
  return FPDF_ANNOT_UNKNOWN;
}

AnnotationKind kind_of(FPDF_ANNOTATION_SUBTYPE subtype) {
  switch (subtype) {
    case FPDF_ANNOT_HIGHLIGHT:
      return AnnotationKind::kHighlight;
    case FPDF_ANNOT_UNDERLINE:
      return AnnotationKind::kUnderline;
    case FPDF_ANNOT_STRIKEOUT:
      return AnnotationKind::kStrikeOut;
    case FPDF_ANNOT_SQUIGGLY:
      return AnnotationKind::kSquiggly;
    case FPDF_ANNOT_TEXT:
      return AnnotationKind::kText;
    case FPDF_ANNOT_INK:
      return AnnotationKind::kInk;
    case FPDF_ANNOT_SQUARE:
      return AnnotationKind::kSquare;
    case FPDF_ANNOT_CIRCLE:
      return AnnotationKind::kCircle;
    case FPDF_ANNOT_FREETEXT:
      return AnnotationKind::kFreeText;
    case FPDF_ANNOT_LINE:  // (#391) 다른 프로그램 선. 우리 선은 운반체라 SQUARE 로 보고된다 — 표가 먼저
      return AnnotationKind::kLine;
    case FPDF_ANNOT_POLYLINE:
      return AnnotationKind::kPolyLine;
    case FPDF_ANNOT_STAMP:  // (#392)
      return AnnotationKind::kStamp;
    case FPDF_ANNOT_LINK:
      return AnnotationKind::kLink;
    default:
      return AnnotationKind::kOther;
  }
}

bool is_markup(AnnotationKind kind) {
  return kind == AnnotationKind::kHighlight || kind == AnnotationKind::kUnderline ||
         kind == AnnotationKind::kStrikeOut || kind == AnnotationKind::kSquiggly;
}

bool is_editable_kind(AnnotationKind kind) {
  return is_markup(kind) || kind == AnnotationKind::kText || kind == AnnotationKind::kInk ||
         kind == AnnotationKind::kSquare || kind == AnnotationKind::kCircle ||
         kind == AnnotationKind::kFreeText || is_line_kind(kind) ||
         kind == AnnotationKind::kStamp;
}

// 문자열 키 읽기 (UTF-16LE → UTF-8). 없으면 빈 문자열
std::string annot_string(FPDF_ANNOTATION annot, const char* key) {
  const unsigned long bytes = FPDFAnnot_GetStringValue(annot, key, nullptr, 0);
  if (bytes <= 2) return {};
  std::vector<unsigned char> buf(bytes);
  FPDFAnnot_GetStringValue(annot, key, reinterpret_cast<FPDF_WCHAR*>(buf.data()), bytes);
  return detail::utf16le_to_utf8(buf.data(), buf.size());
}

bool set_annot_string(FPDF_ANNOTATION annot, const char* key, const std::string& utf8) {
  const std::vector<unsigned short> wide = detail::to_wide(utf8);
  return FPDFAnnot_SetStringValue(annot, key, wide.data()) != 0;
}

// PDF 날짜 문자열 (UTC, "D:YYYYMMDDHHmmSSZ"). std::gmtime 은 재진입 불가지만 워커 스레드에서만
// 부른다
std::string pdf_date_now() {
  const std::time_t now = std::time(nullptr);
  const std::tm* utc = std::gmtime(&now);
  if (utc == nullptr) return {};
  char buf[32];
  std::strftime(buf, sizeof buf, "D:%Y%m%d%H%M%SZ", utc);
  return buf;
}

std::string new_text_id() {
  return make_text_object_id();
}
std::string new_box_id() {
  return make_text_box_id();
}

// 쪽 객체의 OnPdf 마크 (없으면 nullptr)
FPDF_PAGEOBJECTMARK onpdf_mark_of(FPDF_PAGEOBJECT obj) {
  const int marks = FPDFPageObj_CountMarks(obj);
  for (int m = 0; m < marks; ++m) {
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_GetMark(obj, static_cast<unsigned long>(m));
    if (mark == nullptr) continue;
    unsigned char name[32] = {};  // UTF-16LE
    unsigned long name_len = 0;
    if (!FPDFPageObjMark_GetName(mark, reinterpret_cast<FPDF_WCHAR*>(name), sizeof name,
                                 &name_len) ||
        name_len > sizeof name)
      continue;
    if (detail::utf16le_to_utf8(name, name_len) == "OnPdf") return mark;
  }
  return nullptr;
}

// 마크의 문자열 파라미터 (ASCII 전용: id·box). 값은 UTF-16LE 로 돌아온다
std::string mark_string(FPDF_PAGEOBJECTMARK mark, const char* key) {
  unsigned long bytes = 0;
  if (mark == nullptr || !FPDFPageObjMark_GetParamStringValue(mark, key, nullptr, 0, &bytes) ||
      bytes == 0)
    return {};
  std::vector<unsigned char> buffer(bytes);
  if (!FPDFPageObjMark_GetParamStringValue(mark, key, reinterpret_cast<FPDF_WCHAR*>(buffer.data()),
                                           bytes, &bytes))
    return {};
  return detail::utf16le_to_utf8(buffer.data(), bytes);
}

// 마크의 블롭 파라미터 (원문 UTF-8 — 문자열 파라미터는 비ASCII 를 PDFDocEncoding 으로 오해하고
// UTF-16 은 NUL 에서 잘린다)
std::string mark_blob(FPDF_PAGEOBJECTMARK mark, const char* key) {
  unsigned long bytes = 0;
  if (mark == nullptr || !FPDFPageObjMark_GetParamBlobValue(mark, key, nullptr, 0, &bytes) ||
      bytes == 0)
    return {};
  std::string out(bytes, '\0');
  if (!FPDFPageObjMark_GetParamBlobValue(mark, key, reinterpret_cast<unsigned char*>(out.data()),
                                         bytes, &bytes))
    return {};
  out.resize(bytes);
  return out;
}

// 쪽 객체의 OnPdf 마크 id (없으면 빈 문자열)
std::string text_object_id_of(FPDF_PAGEOBJECT obj) {
  return mark_string(onpdf_mark_of(obj), "id");
}

const char* align_mark(ParagraphAlign align) {
  switch (align) {
    case ParagraphAlign::kJustified:
      return "j";
    case ParagraphAlign::kCenter:
      return "c";
    case ParagraphAlign::kRight:
      return "r";
    case ParagraphAlign::kLeft:
      break;
  }
  return "l";
}

ParagraphAlign align_of(std::string_view mark) {
  return mark == "j"   ? ParagraphAlign::kJustified
         : mark == "c" ? ParagraphAlign::kCenter
         : mark == "r" ? ParagraphAlign::kRight
                       : ParagraphAlign::kLeft;
}

constexpr std::string_view kObjIndexPrefix = "#obj";

// [x0,x1)×[y0,y1) 밖의 픽셀(RGB)이 모두 같은가 (정의는 줄 수정 절)
bool same_outside(const Bitmap& A, const Bitmap& B, int x0, int y0, int x1, int y1);
// 도장 AP 첫 객체의 JPEG 원본 (정의는 도장 절, #392)
std::shared_ptr<const ImageSource> stamp_jpeg_source(FPDF_ANNOTATION annot);

// 마크 id 또는 "#obj<쪽 객체 index>" 로 객체를 찾는다 (#49). 못 찾으면 {nullptr, -1}
// 보이는 쪽 기저 m 앞에 글(객체) 공간 반시계 회전 R(θ) 을 곱한다 (행 벡터: [x y 1]·R·m) — 꾸밈 글
// (#260)·이미지(#268) 공용
std::array<double, 6> rotated_basis(const std::array<double, 6>& m, double angle_deg) {
  if (std::abs(angle_deg) <= 1e-9) return m;
  constexpr double kPi = 3.14159265358979323846;
  const double c = std::cos(angle_deg * kPi / 180.0);
  const double s = std::sin(angle_deg * kPi / 180.0);
  return {c * m[0] + s * m[2],
          c * m[1] + s * m[3],
          -s * m[0] + c * m[2],
          -s * m[1] + c * m[3],
          m[4],
          m[5]};
}

std::pair<FPDF_PAGEOBJECT, int> find_page_object(FPDF_PAGE page, std::string_view id) {
  const int count = FPDFPage_CountObjects(page);
  if (id.starts_with(kObjIndexPrefix)) {
    int index = -1;
    const auto digits = id.substr(kObjIndexPrefix.size());
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), index);
    if (ec != std::errc{} || ptr != digits.data() + digits.size() || index < 0 || index >= count)
      return {nullptr, -1};
    return {FPDFPage_GetObject(page, index), index};
  }
  for (int i = count - 1; i >= 0; --i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
    if (obj != nullptr && text_object_id_of(obj) == id) return {obj, i};
  }
  return {nullptr, -1};
}

// 마크가 있는(OnPdf 가 넣은) 이미지. 없으면 nullptr — 원래 문서의 이미지("#obj…")는 찾지 않는다
// (#57)
FPDF_PAGEOBJECT find_marked_image(FPDF_PAGE page, std::string_view id) {
  if (id.empty() || id.starts_with(kObjIndexPrefix)) return nullptr;
  FPDF_PAGEOBJECT obj = find_page_object(page, id).first;
  return obj != nullptr && FPDFPageObj_GetType(obj) == FPDF_PAGEOBJ_IMAGE ? obj : nullptr;
}

// 쪽 포인트 사각형 → 이미지 행렬 (이미지 = 사용자 좌표 단위 정사각형). 기준점은 사각형의 왼쪽
// 아래(쪽 포인트)
FS_MATRIX image_matrix_for(const detail::PageSpace& space, const Rect& r) {
  const auto m = space.user_matrix_at({r.x, r.bottom()});
  return {static_cast<float>(m[0] * r.w), static_cast<float>(m[1] * r.w),
          static_cast<float>(m[2] * r.h), static_cast<float>(m[3] * r.h),
          static_cast<float>(m[4]),       static_cast<float>(m[5])};
}

// 메모리 바이트를 FPDF_FILEACCESS 로 (JPEG 삽입). LoadJpegFileInline 이 내용을 복사하므로 호출
// 동안만 살면 된다
struct MemoryFileAccess {
  FPDF_FILEACCESS access{};
  const std::vector<std::uint8_t>* data = nullptr;
  explicit MemoryFileAccess(const std::vector<std::uint8_t>& bytes) : data(&bytes) {
    access.m_FileLen = static_cast<unsigned long>(bytes.size());
    access.m_Param = this;
    access.m_GetBlock = [](void* param, unsigned long pos, unsigned char* buf,
                           unsigned long size) -> int {
      const auto* self = static_cast<MemoryFileAccess*>(param);
      if (pos > self->data->size() || size > self->data->size() - pos) return 0;
      std::memcpy(buf, self->data->data() + pos, size);
      return 1;
    };
  }
};

// 이미지 객체에 픽셀(BGRA, SetBitmap) 또는 JPEG 원본(LoadJpegFileInline)을 넣는다 (#49, #268 공용)
Result<void> fill_image_object(FPDF_PAGE page, FPDF_PAGEOBJECT obj,
                               const std::variant<ImagePixels, JpegBytes>& source) {
  FPDF_PAGE raw_page = page;
  if (const auto* pixels = std::get_if<ImagePixels>(&source)) {
    if (pixels->width <= 0 || pixels->height <= 0)
      return make_error(ErrorCode::kInvalidArgument, "empty image");
    if (static_cast<std::int64_t>(pixels->width) * pixels->height > kMaxImagePixels) {
      return make_error(ErrorCode::kInvalidArgument, "image is too large");
    }
    if (pixels->bgra.size() !=
        static_cast<std::size_t>(pixels->width) * static_cast<std::size_t>(pixels->height) * 4) {
      return make_error(ErrorCode::kInvalidArgument, "pixel buffer size mismatch");
    }
    // 외부 버퍼를 감싸기만 한다 — SetBitmap 이 복사하므로 PDFium 이 이 버퍼에 쓰지 않는다 (프로브
    // A)
    ScopedFPDFBitmap bitmap(FPDFBitmap_CreateEx(pixels->width, pixels->height, FPDFBitmap_BGRA,
                                                const_cast<std::uint8_t*>(pixels->bgra.data()),
                                                pixels->width * 4));
    if (!bitmap) return make_error(ErrorCode::kInvalidState, "FPDFBitmap_CreateEx failed");
    if (!FPDFImageObj_SetBitmap(&raw_page, 1, obj, bitmap.get()))
      return make_error(ErrorCode::kInvalidState, "FPDFImageObj_SetBitmap failed");
    return {};
  }
  const auto& jpeg = std::get<JpegBytes>(source);
  // SOI(FFD8) 로 시작해야 한다: LoadJpegFileInline 은 헤더가 깨져도 성공을 돌려줄 수 있다
  if (jpeg.bytes.size() < 4 || jpeg.bytes[0] != 0xFF || jpeg.bytes[1] != 0xD8) {
    return make_error(ErrorCode::kInvalidFormat, "not a JPEG");
  }
  MemoryFileAccess access(jpeg.bytes);
  if (!FPDFImageObj_LoadJpegFileInline(&raw_page, 1, obj, &access.access)) {
    return make_error(ErrorCode::kInvalidFormat, "FPDFImageObj_LoadJpegFileInline failed");
  }
  unsigned int pw = 0, ph = 0;
  if (!FPDFImageObj_GetImagePixelSize(obj, &pw, &ph) || pw == 0 || ph == 0) {
    return make_error(ErrorCode::kInvalidFormat, "unreadable JPEG header");
  }
  if (static_cast<std::int64_t>(pw) * ph > kMaxImagePixels)
    return make_error(ErrorCode::kInvalidArgument, "image is too large");
  return {};
}

// 마크의 포인트 값 (폭): 로캘과 무관하게 "123.456" 으로 쓰고 읽는다 — printf/strtod 는 LC_NUMERIC
// 을 따른다 (리뷰 W1)
std::string format_points(double value) {  // 부호 허용 (자간 "ls" 는 음수일 수 있다, #77)
  const long long milli = std::llround(std::abs(value) * 1000.0);
  char buf[32];
  std::snprintf(buf, sizeof buf, "%s%lld.%03lld", value < 0 ? "-" : "", milli / 1000, milli % 1000);
  return buf;
}

double parse_points(std::string_view text) {
  const bool negative = !text.empty() && text.front() == '-';
  if (negative) text.remove_prefix(1);
  const std::size_t dot = text.find('.');
  long long whole = 0;
  const std::string_view int_part = text.substr(0, dot);
  if (auto [ptr, ec] = std::from_chars(int_part.data(), int_part.data() + int_part.size(), whole);
      ec != std::errc{} || ptr != int_part.data() + int_part.size() || whole < 0) {
    return 0.0;
  }
  double value = static_cast<double>(whole);
  if (dot != std::string_view::npos) {
    double scale = 0.1;
    for (char c : text.substr(dot + 1)) {
      if (c < '0' || c > '9') return 0.0;
      value += (c - '0') * scale;
      scale /= 10.0;
    }
  }
  return negative ? -value : value;
}

std::string image_filter_of(FPDF_PAGEOBJECT obj) {
  if (FPDFImageObj_GetImageFilterCount(obj) <= 0) return {};
  const unsigned long len = FPDFImageObj_GetImageFilter(obj, 0, nullptr, 0);
  if (len <= 1) return {};
  std::string name(len, '\0');
  FPDFImageObj_GetImageFilter(obj, 0, name.data(), len);
  name.resize(len - 1);  // 끝 NUL
  return name;
}

std::string new_nm() {
  std::random_device rd;
  const std::uint64_t v = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
  char buf[32];
  std::snprintf(buf, sizeof buf, "onpdf-%016llx", static_cast<unsigned long long>(v));
  return buf;
}

struct FoundAnnot {
  ScopedAnnotation annot;
  int index = -1;
};

// id 로 주석 찾기: "#<index>" 또는 /NM
Result<FoundAnnot> find_annot(FPDF_PAGE page, std::string_view id) {
  const int count = FPDFPage_GetAnnotCount(page);
  if (!id.empty() && id.front() == '#') {
    int index = -1;
    const auto digits = id.substr(1);
    if (std::from_chars(digits.data(), digits.data() + digits.size(), index).ec == std::errc{} &&
        index >= 0 && index < count) {
      ScopedAnnotation annot(FPDFPage_GetAnnot(page, index));
      if (annot) return FoundAnnot{std::move(annot), index};
    }
    return make_error(ErrorCode::kInvalidArgument, "annotation not found: " + std::string(id));
  }
  for (int i = 0; i < count; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (annot && annot_string(annot.get(), "NM") == id) return FoundAnnot{std::move(annot), i};
  }
  return make_error(ErrorCode::kInvalidArgument, "annotation not found: " + std::string(id));
}

// NM 이 없으면 부여한다. 돌려주는 값이 그 뒤의 id
Result<std::string> ensure_nm(FPDF_ANNOTATION annot) {
  std::string nm = annot_string(annot, "NM");
  if (!nm.empty()) return nm;
  nm = new_nm();
  if (!set_annot_string(annot, "NM", nm))
    return make_error(ErrorCode::kInvalidState, "cannot set /NM");
  return nm;
}

using UserStrokes = std::vector<std::vector<FS_POINTF>>;

// 펜의 InkList 전부 (사용자 좌표). 한 획이라도 읽지 못하면 kInvalidState — 바꾸기 전에 전부 읽어
// 중간 실패로 반만 남지 않게 (#217·#395 공용)
Result<UserStrokes> read_ink_list(FPDF_ANNOTATION annot) {
  UserStrokes strokes;
  const unsigned long count = FPDFAnnot_GetInkListCount(annot);
  strokes.reserve(count);
  for (unsigned long s = 0; s < count; ++s) {
    const unsigned long n = FPDFAnnot_GetInkListPath(annot, s, nullptr, 0);
    std::vector<FS_POINTF> pts(n);
    if (n > 0 && FPDFAnnot_GetInkListPath(annot, s, pts.data(), n) != n)
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetInkListPath failed");
    strokes.push_back(std::move(pts));
  }
  return strokes;
}

// InkList 를 통째로 바꾼다 (사용자 좌표). 빈 획은 건너뛴다. 실패하면 반만 바뀌었을 수 있으므로
// 호출자가 원래 획으로 되돌리기를 시도한다
Result<void> write_ink_list(FPDF_ANNOTATION annot, const UserStrokes& strokes) {
  if (!FPDFAnnot_RemoveInkList(annot))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_RemoveInkList failed");
  for (const auto& pts : strokes) {
    if (!pts.empty() && FPDFAnnot_AddInkStroke(annot, pts.data(), pts.size()) < 0)
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_AddInkStroke failed");
  }
  return {};
}

// 펜 /Rect 를 획 좌표의 경계 상자로 맞춘다 (#236). PDFium 의 펜 AP 생성은 기존 /Rect 를 선
// 굵기/2 만큼 넓히므로, AP 를 지우는 경로가 이대로 두면 모양을 다시 만들 때마다 커진다 — AP 를
// 지운 뒤 부르면 다음 렌더가 만드는 /Rect 는 언제나 획 + 굵기/2 다. 펜이 아니거나 획이 없으면
// 그대로
Result<void> fit_ink_rect(FPDF_ANNOTATION annot) {
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_INK) return {};
  bool any = false;
  FS_RECTF box{};
  auto strokes = read_ink_list(annot);
  if (!strokes) return std::unexpected(strokes.error());
  for (const auto& pts : *strokes) {
    for (const FS_POINTF& p : pts) {
      if (!any) {
        box = {p.x, p.y, p.x, p.y};
        any = true;
      }
      box.left = std::min(box.left, p.x);
      box.right = std::max(box.right, p.x);
      box.bottom = std::min(box.bottom, p.y);
      box.top = std::max(box.top, p.y);
    }
  }
  if (any && !FPDFAnnot_SetRect(annot, &box))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
  return {};
}

bool fill_color(FPDF_ANNOTATION annot, Color& color,
                FPDFANNOT_COLORTYPE type = FPDFANNOT_COLORTYPE_Color) {
  unsigned r = 0, g = 0, b = 0, a = 255;
  if (!FPDFAnnot_GetColor(annot, type, &r, &g, &b, &a)) return false;
  color = {static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b),
           static_cast<std::uint8_t>(a)};
  return true;
}

// ---- 텍스트 상자 (#390) ----

// /DA 의 숫자 (로캘 무관): "12", "-1.5", ".5". 그 밖은 nullopt
std::optional<double> da_number(std::string_view token) {
  std::string t(token);
  bool negative = false;
  if (!t.empty() && (t.front() == '-' || t.front() == '+')) {
    negative = t.front() == '-';
    t.erase(0, 1);
  }
  if (t.empty()) return std::nullopt;
  if (t.front() == '.') t.insert(0, "0");
  int dots = 0;
  for (const char c : t) {
    if (c == '.') ++dots;
    else if (c < '0' || c > '9') return std::nullopt;
  }
  if (dots > 1 || t.back() == '.') return std::nullopt;
  const double v = parse_points(t);
  return negative ? -v : v;
}

// /DA "<r g b> rg /Helv 12 Tf" → 글자색·크기·글꼴 자원 이름. 색 연산자 g·rg·k(CMYK → RGB), 없으면
// 검정. 크기 0 은 "자동" — 호출자가 기본값으로 바꾼다
struct ParsedDa {
  Color color{0, 0, 0, 255};
  double size = 0.0;
  std::string font;
};

ParsedDa parse_da(const std::string& da) {
  ParsedDa out;
  std::vector<std::string> tokens;
  std::string cur;
  for (const char c : da) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\0') {
      if (!cur.empty()) tokens.push_back(std::exchange(cur, {}));
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) tokens.push_back(cur);
  const auto byte = [](double v) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
  };
  const auto num = [&](std::size_t i) { return da_number(tokens[i]).value_or(0.0); };
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const std::string& op = tokens[i];
    if (op == "Tf" && i >= 2) {
      out.size = std::max(0.0, num(i - 1));
      if (tokens[i - 2].size() > 1 && tokens[i - 2].front() == '/') out.font = tokens[i - 2].substr(1);
    } else if (op == "g" && i >= 1) {
      out.color.r = out.color.g = out.color.b = byte(num(i - 1));
    } else if (op == "rg" && i >= 3) {
      out.color = {byte(num(i - 3)), byte(num(i - 2)), byte(num(i - 1)), 255};
    } else if (op == "k" && i >= 4) {
      const double k = num(i - 1);
      out.color = {byte((1.0 - num(i - 4)) * (1.0 - k)), byte((1.0 - num(i - 3)) * (1.0 - k)),
                   byte((1.0 - num(i - 2)) * (1.0 - k)), 255};
    }
  }
  return out;
}

std::string unit_color(std::uint8_t c) { return format_points(c / 255.0); }

// 우리가 쓰는 /DA: 글자색 rg + 글꼴 이름 + 크기 (규격 12.7.3.3 — 다른 뷰어가 AP 를 다시 만들 때 쓴다)
std::string format_da(const FreeTextStyle& s) {
  return unit_color(s.text_color.r) + " " + unit_color(s.text_color.g) + " " +
         unit_color(s.text_color.b) + " rg /" + (s.font_name.empty() ? "Helv" : s.font_name) + " " +
         format_points(s.font_size) + " Tf";
}

// /DS (Acrobat 의 기본 스타일 문자열, 정보용): 글꼴·크기·색·정렬. /Q 는 PDFium 으로 쓸 수 없어 정렬은
// 여기와 AP 에만 남는다
std::string format_ds(const FreeTextStyle& s) {
  char hex[8];
  std::snprintf(hex, sizeof hex, "%02X%02X%02X", s.text_color.r, s.text_color.g, s.text_color.b);
  const std::string family = s.font_name.empty() || s.font_name == "Helv" ? "Helvetica" : s.font_name;
  const char* align = s.align == TextAlign::kCenter ? "center"
                      : s.align == TextAlign::kRight ? "right"
                                                     : "left";
  return "font: " + family + " " + format_points(s.font_size) + "pt; color:#" + hex +
         "; text-align:" + align;
}

// /AP /N 원문 (UTF-16LE → UTF-8). 없으면 빈 문자열
std::string annot_appearance(FPDF_ANNOTATION annot) {
  const unsigned long bytes = FPDFAnnot_GetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0);
  if (bytes <= 2) return {};
  std::vector<unsigned char> buf(bytes);
  FPDFAnnot_GetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, reinterpret_cast<FPDF_WCHAR*>(buf.data()),
                  bytes);
  return detail::utf16le_to_utf8(buf.data(), buf.size());
}

bool set_annot_appearance(FPDF_ANNOTATION annot, const std::string& body) {
  const std::vector<unsigned short> wide = detail::to_wide(body);
  return FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, wide.data()) != 0;
}

// 상자 로컬 좌표 본문 → 사용자 좌표: 상자 왼쪽 아래(쪽 포인트)에 놓인 "바로 선" 기저로 감싼다. 회전
// 쪽에서도 화면 기준으로 바로 선다 (텍스트 상자 #45 와 같은 규칙). FreeText(#390)·Line(#391) 공용
std::string wrap_custom_body(const detail::PageSpace& space, const Rect& rect_pt,
                             std::string_view body) {
  const std::array<double, 6> m = space.user_matrix_at({rect_pt.x, rect_pt.y + rect_pt.h});
  std::string out = "q ";
  for (const double v : m) out += format_points(v) + " ";
  out += "cm\n";
  out += body;
  out += "\nQ";
  return out;
}

// ---- 답글 (#389) ----

// 주석의 id: /NM, 없으면 "#<index>"
std::string annot_id(FPDF_ANNOTATION annot, int index) {
  std::string id = annot_string(annot, "NM");
  return id.empty() ? "#" + std::to_string(index) : id;
}

// 답글의 부모 id: /IRT 가 같은 쪽의 주석이면 그 id(NM 또는 "#index"), 아니면 연결표(이번 세션에
// 만든 답글 — 메모리 문서에는 /IRT 가 없다). 둘 다 없으면 빈 값 = 최상위
std::string parent_id_of(FPDF_PAGE page, FPDF_ANNOTATION annot,
                         const std::map<std::string, std::string>& links) {
  if (ScopedAnnotation linked(FPDFAnnot_GetLinkedAnnot(annot, "IRT")); linked) {
    const int index = FPDFPage_GetAnnotIndex(page, linked.get());
    if (index >= 0) return annot_id(linked.get(), index);
    return {};  // 다른 쪽을 가리키는 /IRT — 규격 밖, 최상위로 본다
  }
  const std::string nm = annot_string(annot, "NM");
  if (nm.empty()) return {};
  const auto it = links.find(nm);
  return it == links.end() ? std::string{} : it->second;
}

// 답글 겉모양 (R7 실측): 아무것도 그리지 않는 AP(본문 공백 한 글자). AP 없는 Text 주석은
// PDFium·Poppler·PDFKit 모두 아이콘을 그리고, Hidden 은 Acrobat 이 댓글 목록에서 뺄 수 있다. 본문을
// 완전히 비우지 않는 이유: 재작성(qpdf)이 Flate 로 압축한 길이 0 스트림을 PDFium 이 풀지 못해 원시
// 바이트를 내용으로 쓴다(CPDF_StreamAcc — 빈 결과를 실패로 본다)
bool set_empty_appearance(FPDF_ANNOTATION annot) {
  const std::vector<unsigned short> wide = detail::to_wide(" ");
  return FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, wide.data()) &&
         FPDFAnnot_HasKey(annot, "AP");
}

// 답글이면서 Text 주석: AP 를 지우지 않고(빈 AP 유지) 복원 때 빈 AP 를 다시 준다. 다른 종류의
// 후손(묶음 /RT /Group 의 마크업 등)은 보통 주석처럼 PDFium 이 모양을 다시 만든다
bool keeps_empty_appearance(AnnotationKind kind, std::string_view parent_id) {
  return kind == AnnotationKind::kText && !parent_id.empty();
}

// ---- 답글 숨기기 (#417) ----

// 렌더에서 숨길 답글: Text 주석 ∧ 부모가 있음(/IRT, 또는 이번 세션 연결표) ∧ /RT 가 Group 이 아님.
// 검토 상태(/StateModel) 도 답글이다. Acrobat 은 이런 주석을 쪽에 그리지 않지만 PDFium 은 플래그만
// 보므로 다른 프로그램이 붙인 아이콘 AP 가 그려진다
bool is_hidden_reply(FPDF_ANNOTATION annot, const std::map<std::string, std::string>& links) {
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_TEXT) return false;
  if (annot_string(annot, "RT") == "Group") return false;
  if (FPDFAnnot_HasKey(annot, "IRT")) return true;
  if (links.empty()) return false;
  const std::string nm = annot_string(annot, "NM");
  return !nm.empty() && links.contains(nm);
}

// 쪽의 답글에 Hidden 을 건다. 돌려주는 목록 = 바꾼 주석과 원래 /F (되돌리기용). Hidden 이면 PDFium
// 이 화면·인쇄 모두 그리지 않고 딸린 Popup 도 만들지 않는다 (실측 — NoView 는 인쇄에 남는다)
struct HiddenReply {
  ScopedAnnotation annot;
  int original_flags = 0;
};

std::vector<HiddenReply> hide_replies_on(FPDF_PAGE page,
                                         const std::map<std::string, std::string>& links) {
  std::vector<HiddenReply> hidden;
  const int count = std::max(0, FPDFPage_GetAnnotCount(page));
  for (int i = 0; i < count; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (!annot || !is_hidden_reply(annot.get(), links)) continue;
    const int flags = FPDFAnnot_GetFlags(annot.get());
    if (flags & FPDF_ANNOT_FLAG_HIDDEN) continue;  // 이미 숨김
    if (!FPDFAnnot_SetFlags(annot.get(), flags | FPDF_ANNOT_FLAG_HIDDEN)) continue;
    hidden.push_back({std::move(annot), flags});
  }
  return hidden;
}

// 렌더 동안만 답글을 숨긴다 (워커 문서 — 저장본의 /F 를 바꾸지 않는다). 워커 한 스레드에서 렌더와
// 저장이 직렬이라 되돌리기 전에 저장이 끼어들지 않는다
class ScopedHiddenReplies {
 public:
  ScopedHiddenReplies(FPDF_PAGE page, const std::map<std::string, std::string>& links)
      : hidden_(hide_replies_on(page, links)) {}
  ~ScopedHiddenReplies() {
    for (HiddenReply& h : hidden_) FPDFAnnot_SetFlags(h.annot.get(), h.original_flags);
  }
  ScopedHiddenReplies(const ScopedHiddenReplies&) = delete;
  ScopedHiddenReplies& operator=(const ScopedHiddenReplies&) = delete;

 private:
  std::vector<HiddenReply> hidden_;
};

// 쪽 안 답글 트리 한 번 훑기
struct AnnotNode {
  int index = -1;
  int parent = -1;  // 부모 주석 index, -1 = 최상위(부모가 이 쪽에 없는 고아 포함)
  std::string id;
};

std::vector<AnnotNode> annot_tree(FPDF_PAGE page, const std::map<std::string, std::string>& links) {
  const int count = std::max(0, FPDFPage_GetAnnotCount(page));
  std::vector<AnnotNode> nodes(static_cast<std::size_t>(count));
  std::vector<std::string> parents(static_cast<std::size_t>(count));
  std::map<std::string, int> index_of;
  for (int i = 0; i < count; ++i) {
    AnnotNode& node = nodes[static_cast<std::size_t>(i)];
    node.index = i;
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (!annot) continue;
    node.id = annot_id(annot.get(), i);
    index_of.emplace(node.id, i);
    parents[static_cast<std::size_t>(i)] = parent_id_of(page, annot.get(), links);
  }
  for (int i = 0; i < count; ++i) {
    const std::string& parent = parents[static_cast<std::size_t>(i)];
    if (parent.empty()) continue;
    const auto it = index_of.find(parent);
    if (it != index_of.end() && it->second != i)
      nodes[static_cast<std::size_t>(i)].parent = it->second;
  }
  return nodes;
}

// root 의 후손 index 를 전위 순서(형제는 index 순)로. 순환은 방문 집합으로 끊는다
std::vector<int> descendants_of(const std::vector<AnnotNode>& nodes, int root) {
  std::vector<int> out;
  std::vector<bool> seen(nodes.size(), false);
  if (root < 0 || root >= static_cast<int>(nodes.size())) return out;
  seen[static_cast<std::size_t>(root)] = true;
  std::vector<int> stack{root};
  while (!stack.empty()) {
    const int parent = stack.back();
    stack.pop_back();
    if (parent != root) out.push_back(parent);
    for (int i = static_cast<int>(nodes.size()) - 1; i >= 0;
         --i) {  // 거꾸로 밀어 index 순으로 꺼낸다
      const std::size_t k = static_cast<std::size_t>(i);
      if (nodes[k].parent != parent || seen[k]) continue;
      seen[k] = true;
      stack.push_back(i);
    }
  }
  return out;
}

// 스냅샷의 주석 자체 필드 (id·답글 필드·후손은 호출자가). AP 가 있으면 색을 읽지 못하므로 색이
// 필요한 주석은 호출자가 먼저 AP 를 지운다
void read_snapshot_fields(FPDF_ANNOTATION annot, AnnotationSnapshot& snap) {
  snap.kind = kind_of(FPDFAnnot_GetSubtype(annot));
  FS_RECTF rect{};
  if (FPDFAnnot_GetRect(annot, &rect)) snap.rect = {rect.left, rect.bottom, rect.right, rect.top};
  const std::size_t quads = FPDFAnnot_CountAttachmentPoints(annot);
  for (std::size_t i = 0; i < quads; ++i) {
    FS_QUADPOINTSF q{};
    if (FPDFAnnot_GetAttachmentPoints(annot, i, &q))
      snap.quads.push_back({q.x1, q.y1, q.x2, q.y2, q.x3, q.y3, q.x4, q.y4});
  }
  if (auto strokes = read_ink_list(annot)) {  // 읽기 실패면 획 없이 (이전과 같다)
    for (const auto& pts : *strokes) {
      std::vector<Point> stroke;
      stroke.reserve(pts.size());
      for (const auto& p : pts) stroke.push_back({p.x, p.y});
      snap.ink.push_back(std::move(stroke));
    }
  }
  // FPDFAnnot_GetColor 는 키가 없어도 기본 검정으로 성공한다 → 키 존재를 함께 본다 (없던 /IC 를
  // 검정 채움으로 복원하지 않게)
  snap.has_color = FPDFAnnot_HasKey(annot, "C") && fill_color(annot, snap.color);
  snap.has_interior = FPDFAnnot_HasKey(annot, "IC") &&
                      fill_color(annot, snap.interior, FPDFANNOT_COLORTYPE_InteriorColor);
  snap.interior.a = snap.color.a;  // 알파는 /CA 하나 — 내부색 알파는 별도 값이 아니다
  float hr = 0, vr = 0, bw = 0;
  snap.has_border = FPDFAnnot_GetBorder(annot, &hr, &vr, &bw) != 0;
  snap.border_width = bw;
  snap.has_bs = FPDFAnnot_HasKey(annot, "BS") != 0;
  snap.flags = FPDFAnnot_GetFlags(annot);
  snap.contents = annot_string(annot, "Contents");
  snap.author = annot_string(annot, "T");
  snap.modified = annot_string(annot, "M");
  snap.subject = annot_string(annot, "Subj");
  snap.state = annot_string(annot, "State");
  snap.state_model = annot_string(annot, "StateModel");
  snap.creation_date = annot_string(annot, "CreationDate");
}

}  // namespace

Result<std::vector<AnnotationInfo>> PdfiumDocument::annotations(int page_index) const {
  return annotations(page_index, false);
}

namespace {

bool is_markup_kind(AnnotationKind kind) {
  return kind == AnnotationKind::kHighlight || kind == AnnotationKind::kUnderline ||
         kind == AnnotationKind::kStrikeOut || kind == AnnotationKind::kSquiggly;
}

// 주석의 QuadPoints 마다 그 상자 안 글을 이어 붙인다 (사용자 좌표). 공백·줄바꿈은 하나로 접는다
std::string marked_text_of(FPDF_ANNOTATION annot, FPDF_TEXTPAGE text_page) {
  constexpr std::size_t kMaxCodePoints = 200;
  std::u32string joined;
  const std::size_t quads = FPDFAnnot_CountAttachmentPoints(annot);
  for (std::size_t i = 0; i < quads && joined.size() <= kMaxCodePoints; ++i) {
    FS_QUADPOINTSF q{};
    if (!FPDFAnnot_GetAttachmentPoints(annot, i, &q)) continue;
    const double left = std::min({q.x1, q.x2, q.x3, q.x4});
    const double right = std::max({q.x1, q.x2, q.x3, q.x4});
    const double bottom = std::min({q.y1, q.y2, q.y3, q.y4});
    const double top = std::max({q.y1, q.y2, q.y3, q.y4});
    const int units = FPDFText_GetBoundedText(text_page, left, top, right, bottom, nullptr, 0);
    if (units <= 0) continue;
    std::vector<unsigned short> buffer(static_cast<std::size_t>(units) + 1, 0);
    const int got =
        FPDFText_GetBoundedText(text_page, left, top, right, bottom, buffer.data(), units + 1);
    if (got <= 0) continue;
    const std::string piece = detail::utf16le_to_utf8(
        reinterpret_cast<const unsigned char*>(buffer.data()), static_cast<std::size_t>(got) * 2);
    if (!joined.empty()) joined.push_back(U' ');
    joined += detail::utf8_to_utf32(piece);
  }
  std::string out;
  bool space = true;  // 앞 공백을 버린다
  std::size_t count = 0;
  for (const char32_t c : joined) {
    const bool blank = c == U' ' || c == U'\t' || c == U'\r' || c == U'\n' || c == 0x00A0;
    if (blank) {
      if (!space) view::append_utf8(out, U' ');
      space = true;
      continue;
    }
    if (count == kMaxCodePoints) {
      view::append_utf8(out, U'\u2026');
      return out;
    }
    view::append_utf8(out, view::sanitize_text_code(static_cast<unsigned int>(c)));
    space = false;
    ++count;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

}  // namespace

Result<std::vector<AnnotationInfo>> PdfiumDocument::annotations(int page_index,
                                                                bool with_text) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  std::vector<AnnotationInfo> out;
  const int count = std::max(0, FPDFPage_GetAnnotCount(page->get()));
  out.reserve(static_cast<std::size_t>(count));
  ScopedTextPage text_page;  // 마크업 주석이 있을 때만 연다 (#334)
  bool text_failed = false;
  for (int i = 0; i < count; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), i));
    if (!annot) continue;
    AnnotationInfo info;
    info.kind = kind_of(FPDFAnnot_GetSubtype(annot.get()));
    if (with_text && is_markup_kind(info.kind) && !text_failed) {
      if (!text_page) text_page.reset(FPDFText_LoadPage(page->get()));
      text_failed = !text_page;  // 글이 없어도 목록은 돌려준다
      if (text_page) info.marked_text = marked_text_of(annot.get(), text_page.get());
    }
    info.id = annot_string(annot.get(), "NM");
    if (info.id.empty()) info.id = "#" + std::to_string(i);
    FS_RECTF rect{};
    if (FPDFAnnot_GetRect(annot.get(), &rect))
      info.rect = space.to_rect(rect.left, rect.right, rect.bottom, rect.top);
    info.has_color = FPDFAnnot_HasKey(annot.get(), "C") && fill_color(annot.get(), info.color);
    info.contents = annot_string(annot.get(), "Contents");
    info.author = annot_string(annot.get(), "T");
    info.modified = annot_string(annot.get(), "M");
    info.flags = FPDFAnnot_GetFlags(annot.get());
    // 답글 (#389): /IRT 또는 이번 세션의 연결표. 답글은 뷰의 선택·이동 대상이 아니다
    info.in_reply_to = parent_id_of(page->get(), annot.get(), reply_links_);
    if (!info.in_reply_to.empty()) {
      info.reply_type =
          annot_string(annot.get(), "RT") == "Group" ? ReplyType::kGroup : ReplyType::kReply;
    }
    info.state = annot_string(annot.get(), "State");
    info.state_model = annot_string(annot.get(), "StateModel");
    info.creation_date = annot_string(annot.get(), "CreationDate");
    info.editable = is_editable_kind(info.kind) && info.in_reply_to.empty();
    float hr = 0, vr = 0, bw = 0;
    info.has_border = FPDFAnnot_GetBorder(annot.get(), &hr, &vr, &bw) != 0;
    info.border_width = info.has_border ? bw : 0.0f;
    float ca = 1.0f;
    if (FPDFAnnot_GetNumberValue(annot.get(), "CA", &ca)) info.opacity = std::clamp(ca, 0.0f, 1.0f);
    info.has_bs = FPDFAnnot_HasKey(annot.get(), "BS") != 0;
    info.has_appearance = FPDFAnnot_GetAP(annot.get(), FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr,
                                          0) > 2;  // 빈 문자열 = NUL 2바이트
    // 선 (#391): 표가 먼저 — 우리 선의 운반체는 SQUARE 로 보고된다. 색 = 선 색(알파 = 불투명도),
    // 두께 = 굵기
    if (auto line = line_annot_info_of(page_index, annot.get(), i, space)) {
      info.kind = line->info.polyline ? AnnotationKind::kPolyLine : AnnotationKind::kLine;
      info.color = line->color;
      info.has_color = true;
      info.opacity = static_cast<float>(line->color.a) / 255.0f;
      info.border_width = static_cast<float>(line->border_width);
      info.has_border = true;
      info.editable = is_editable_kind(info.kind) && info.in_reply_to.empty();
      info.line = std::move(line->info);
    } else if (info.kind == AnnotationKind::kInk) {  // (#395) 획을 쪽 포인트로 — 지우개 판정용
      if (auto strokes = read_ink_list(annot.get())) {
        info.ink.reserve(strokes->size());
        for (const auto& pts : *strokes) {
          std::vector<Point> stroke;
          stroke.reserve(pts.size());
          for (const FS_POINTF& p : pts) stroke.push_back(space.to_pt(p.x, p.y));
          info.ink.push_back(std::move(stroke));
        }
      }
    } else if (info.kind == AnnotationKind::kFreeText) {  // (#390) 색 = 글자색, 두께 = 상자 테두리
      info.freetext = freetext_info_of(page_index, annot.get(), i);
      info.color = info.freetext->text_color;
      info.color.a = info.freetext->opacity;
      info.has_color = true;
      info.border_width = static_cast<float>(info.freetext->border_width);
      info.has_border = true;
    } else if (info.kind == AnnotationKind::kStamp) {  // (#392) 불투명도는 마크, 색 = 글자색
      if (auto stamp = stamp_annot_info_of(annot.get(), space)) {
        info.opacity = static_cast<float>(stamp->info.opacity) / 255.0f;
        if (stamp->info.text) {
          info.color = stamp->info.text->color;
          info.has_color = true;
        }
        // 이름만 있는(/AP 없는) 도장은 어느 뷰어도 그리지 않는다 — 선택·이동 대상이 아니다
        info.editable = stamp->info.has_appearance && info.in_reply_to.empty();
        info.stamp = std::move(stamp->info);
      }
    }
    out.push_back(std::move(info));
  }
  return out;
}

Result<int> PdfiumDocument::ensure_annotation_appearances() const {
  // 새 주석은 AP 없이 만들고, 색·불투명도를 바꾸면 AP 를 지운다: PDFium 은 쪽을 렌더할 때 AP 를
  // 만들어 사전에 넣는다. 렌더되지 않은 채 저장하면 AP 가 없어 다른 뷰어가 제멋대로
  // 그린다(미리보기: /CA 무시) — 저장 전에 그 쪽만 렌더한다 (#53). OnPdf 가 만든·고친 주석(/NM
  // onpdf-…)만 본다: 다른 프로그램 주석의 AP 를 새로 만들면 서명 문서의 증분 저장에 섞인다
  // 볼 쪽 (#223): AP 를 지우거나 AP 없이 주석을 만든 쪽만. 쪽 구조를 편집한 뒤에는 모든 쪽 — 쪽마다
  // 여는 비용이 커서(352쪽 75ms) 매번 훑지 않는다
  if (ap_unknown_ == ApUnknown::kBytes) {
    // 연 뒤(바이트 교체 뒤) 쪽 구조가 그대로다: 바이트를 qpdf 로 훑어 AP 없는 OnPdf 주석이 있는
    // 쪽만 고른다 — 도면은 쪽을 여는 것만 수십 ms 다 (#376). 열 때의 한 파싱(scan_bytes)이 이미
    // 골라 두었으면 다시 열지 않는다 (#415). qpdf 가 못 읽으면 모든 쪽
    scan_bytes();
    if (scanned_missing_ap_ && scanned_missing_ap_->page_count == page_count()) {
      ap_pending_.insert(scanned_missing_ap_->pages.begin(), scanned_missing_ap_->pages.end());
    } else {
      ap_unknown_ = ApUnknown::kAll;
    }
    scanned_missing_ap_.reset();
  }
  std::vector<int> pages;
  if (ap_unknown_ != ApUnknown::kAll) {
    pages.assign(ap_pending_.begin(), ap_pending_.end());
  } else {
    pages.resize(static_cast<std::size_t>(std::max(0, page_count())));
    std::iota(pages.begin(), pages.end(), 0);
  }
  ap_pages_checked_ = 0;
  int rendered = 0;
  for (int i : pages) {
    if (i < 0 || i >= page_count()) continue;
    if (hazard_for(i) != nullptr) continue;  // 렌더 위험 쪽은 AP 없이 저장한다 (#121)
    ++ap_pages_checked_;
    auto page = load_page(i);
    if (!page) return std::unexpected(page.error());
    bool needs = false;
    const int count = std::max(0, FPDFPage_GetAnnotCount(page->get()));
    for (int a = 0; a < count && !needs; ++a) {
      ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), a));
      if (!annot || !is_editable_kind(kind_of(FPDFAnnot_GetSubtype(annot.get())))) continue;
      // 텍스트 상자(#390)·선(#391)의 AP 는 우리가 쓴다 — PDFium 의 자동 AP 는 한글을 비우고, 선의
      // 운반체(/Square, NM onpdf-…)는 사각형으로 그려진다
      if (is_custom_appearance_kind(kind_of(FPDFAnnot_GetSubtype(annot.get()))) ||
          is_line_annot(annot.get())) {
        continue;
      }
      if (annot_string(annot.get(), "NM").rfind("onpdf-", 0) != 0) continue;
      // 답글(#389)은 빈 AP 가 겉모양이다 — 만들지 않는다
      if (!parent_id_of(page->get(), annot.get(), reply_links_).empty()) continue;
      needs = FPDFAnnot_GetAP(annot.get(), FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0) <= 2;
    }
    if (!needs) continue;
    // 주석 목록을 만드는 렌더가 AP 를 생성하고, /Annots 의 직접 사전을 간접 객체로
    // 바꾼다(CPDF_AnnotList) — FPDFPage_CreateAnnot 은 직접 사전을 넣으므로 이 렌더가 규격(표 30:
    // 간접 참조) 위반도 함께 고친다 (크기 무관: 1×1)
    ScopedBitmap bitmap(FPDFBitmap_Create(1, 1, 1));
    if (!bitmap) return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_Create failed");
    FPDF_RenderPageBitmap(bitmap.get(), page->get(), 0, 0, 1, 1, 0, FPDF_ANNOT);
    note_touched(i);
    ++rendered;
  }
  ap_pending_.clear();  // 다 봤다
  ap_unknown_ = ApUnknown::kNone;
  return rendered;
}

Result<std::string> PdfiumDocument::add_annotation(int page_index, const AnnotationSpec& spec) {
  PdfiumLibrary::assert_current_thread();
  if (!is_editable_kind(spec.kind))
    return make_error(ErrorCode::kInvalidArgument, "unsupported annotation kind");
  if (is_markup(spec.kind) && spec.quads.empty())
    return make_error(ErrorCode::kInvalidArgument, "markup needs quads");
  if (spec.kind == AnnotationKind::kInk && spec.ink.empty())
    return make_error(ErrorCode::kInvalidArgument, "ink needs strokes");
  const bool is_shape =
      spec.kind == AnnotationKind::kSquare || spec.kind == AnnotationKind::kCircle;
  if (is_shape && spec.rect.empty())
    return make_error(ErrorCode::kInvalidArgument, "shape needs rect");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  if (!spec.in_reply_to.empty()) return add_reply(page->get(), spec);  // (#389) AP 를 만들지 않는다
  if (spec.kind == AnnotationKind::kFreeText) return add_freetext(page->get(), spec);  // (#390)
  if (is_line_kind(spec.kind)) return add_line(page->get(), spec);                     // (#391)
  if (spec.kind == AnnotationKind::kStamp) return add_stamp(page->get(), spec);        // (#392)
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page->get(), subtype_of(spec.kind)));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  FS_RECTF rect{};
  if (is_markup(spec.kind)) {
    bool first = true;
    for (const Rect& quad_pt : spec.quads) {
      const std::array<float, 8> q = space.quad_of(quad_pt);
      FS_QUADPOINTSF quad{q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7]};
      if (!FPDFAnnot_AppendAttachmentPoints(annot.get(), &quad)) {
        return make_error(ErrorCode::kInvalidState, "FPDFAnnot_AppendAttachmentPoints failed");
      }
      const auto u = space.user_rect_of(quad_pt);
      if (first) {
        rect = {static_cast<float>(u[0]), static_cast<float>(u[3]), static_cast<float>(u[2]),
                static_cast<float>(u[1])};
        first = false;
      } else {
        rect.left = std::min(rect.left, static_cast<float>(u[0]));
        rect.bottom = std::min(rect.bottom, static_cast<float>(u[1]));
        rect.right = std::max(rect.right, static_cast<float>(u[2]));
        rect.top = std::max(rect.top, static_cast<float>(u[3]));
      }
    }
  } else {
    const auto u = space.user_rect_of(spec.rect);
    rect = {static_cast<float>(u[0]), static_cast<float>(u[3]), static_cast<float>(u[2]),
            static_cast<float>(u[1])};
  }
  if (spec.kind == AnnotationKind::kInk) {
    for (const auto& stroke : spec.ink) {
      std::vector<FS_POINTF> pts;
      pts.reserve(stroke.size());
      for (const Point& p : stroke) {
        const Point u = space.to_user(p);
        pts.push_back({static_cast<float>(u.x), static_cast<float>(u.y)});
      }
      if (pts.empty() || FPDFAnnot_AddInkStroke(annot.get(), pts.data(), pts.size()) < 0) {
        return make_error(ErrorCode::kInvalidState, "FPDFAnnot_AddInkStroke failed");
      }
    }
  }
  // 선 폭: 펜·도형. /Border 로 쓴다 (PDFium 이 AP 를 만들 때 /BS /W → /Border 순으로 읽는다)
  if ((spec.kind == AnnotationKind::kInk || is_shape) && spec.border_width > 0 &&
      !FPDFAnnot_SetBorder(annot.get(), 0, 0, static_cast<float>(spec.border_width))) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetBorder failed");
  }
  // 내부색의 알파 인자도 /CA 에 쓰이므로 테두리 색의 알파를 그대로 준다 (불투명도는 주석당 하나)
  if (is_shape && spec.interior &&
      !FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_InteriorColor, spec.interior->r,
                          spec.interior->g, spec.interior->b, spec.color.a)) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetColor(interior) failed");
  }
  if (!FPDFAnnot_SetRect(annot.get(), &rect))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
  if (!FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_Color, spec.color.r, spec.color.g,
                          spec.color.b, spec.color.a)) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetColor failed");
  }
  if (!FPDFAnnot_SetFlags(annot.get(), spec.flags))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetFlags failed");
  const std::string nm = spec.id.empty() ? new_nm() : spec.id;
  if (!set_annot_string(annot.get(), "NM", nm))
    return make_error(ErrorCode::kInvalidState, "cannot set /NM");
  if (!spec.contents.empty() && !set_annot_string(annot.get(), "Contents", spec.contents)) {
    return make_error(ErrorCode::kInvalidState, "cannot set /Contents");
  }
  if (!spec.author.empty()) (void)set_annot_string(annot.get(), "T", spec.author);
  const std::string now = pdf_date_now();
  (void)set_annot_string(annot.get(), "M", now);
  (void)set_annot_string(annot.get(), "CreationDate", now);  // 규격 권장 (#389 부터 모든 새 주석)
  return nm;
}

Result<std::string> PdfiumDocument::add_reply(FPDF_PAGE page, const AnnotationSpec& spec) {
  if (spec.kind != AnnotationKind::kText)
    return make_error(ErrorCode::kInvalidArgument, "reply must be a text annotation");
  auto parent = find_annot(page, spec.in_reply_to);
  if (!parent) return std::unexpected(parent.error());
  if (!is_editable_kind(kind_of(FPDFAnnot_GetSubtype(parent->annot.get()))))
    return make_error(ErrorCode::kInvalidArgument, "cannot reply to this annotation");
  // 부모 NM 은 읽기만 한다 — "#index" 부모에 NM 을 붙이는 일은 답글이 다 만들어진 뒤에(리뷰 W2:
  // 중간에 실패하면 부모 id 가 바뀐 채 남아 뷰 선택이 풀린다)
  std::string parent_nm = annot_string(parent->annot.get(), "NM");
  const int parent_index = parent->index;
  FS_RECTF rect{};
  if (!FPDFAnnot_GetRect(parent->annot.get(), &rect))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetRect failed");
  parent->annot.reset();
  const int before = FPDFPage_GetAnnotCount(page);
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page, FPDF_ANNOT_TEXT));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  // 중간에 실패하면 반만 만든 주석을 남기지 않고 연결표에도 넣지 않는다
  const auto fail = [&](const char* what) -> Result<std::string> {
    annot.reset();
    FPDFPage_RemoveAnnot(page, before);
    return make_error(ErrorCode::kInvalidState, what);
  };
  if (!FPDFAnnot_SetRect(annot.get(), &rect))
    return fail("FPDFAnnot_SetRect failed");  // 부모와 같은 자리
  if (!FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_Color, spec.color.r, spec.color.g,
                          spec.color.b, spec.color.a)) {
    return fail("FPDFAnnot_SetColor failed");
  }
  if (!FPDFAnnot_SetFlags(annot.get(), spec.flags != 0 ? spec.flags : kReplyFlags))
    return fail("FPDFAnnot_SetFlags failed");
  const std::string nm = spec.id.empty() ? new_nm() : spec.id;
  if (!set_annot_string(annot.get(), "NM", nm)) return fail("cannot set /NM");
  if (!spec.contents.empty() && !set_annot_string(annot.get(), "Contents", spec.contents))
    return fail("cannot set /Contents");
  if (!spec.author.empty()) (void)set_annot_string(annot.get(), "T", spec.author);
  const std::string now = pdf_date_now();
  (void)set_annot_string(annot.get(), "M", now);
  (void)set_annot_string(annot.get(), "CreationDate", now);
  if (!spec.state.empty()) {  // 검토 상태 주석 (/StateModel /Review)
    if (!set_annot_string(annot.get(), "State", spec.state)) return fail("cannot set /State");
    const std::string model =
        spec.state_model.empty() ? std::string(kStateModelReview) : spec.state_model;
    if (!set_annot_string(annot.get(), "StateModel", model)) return fail("cannot set /StateModel");
  }
  if (!set_empty_appearance(annot.get())) return fail("cannot set empty appearance");
  if (parent_nm
          .empty()) {  // "#index" 부모: 답글이 완성된 뒤에야 NM 을 붙인다 (앞은 부모 index 그대로)
    ScopedAnnotation parent_again(FPDFPage_GetAnnot(page, parent_index));
    if (!parent_again) return fail("FPDFPage_GetAnnot failed");
    auto named = ensure_nm(parent_again.get());
    if (!named) {
      (void)fail("cannot set parent /NM");
      return std::unexpected(named.error());
    }
    parent_nm = *named;
  }
  reply_links_[nm] = parent_nm;  // /IRT·/RT 는 저장 재작성이 쓴다 (reply_plan)
  return nm;
}

Result<AnnotationSnapshot> PdfiumDocument::snapshot_annotation(int page_index,
                                                               std::string_view id) {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  AnnotationSnapshot snap;
  snap.id = *nm;
  // 답글 (#389): 부모 id — 복원이 같은 부모에 다시 붙도록 부모도 NM 을 확보한다
  const std::vector<AnnotNode> tree = annot_tree(page->get(), reply_links_);
  std::map<int, std::string> nm_of{{found->index, *nm}};
  snap.in_reply_to = parent_id_of(page->get(), annot, reply_links_);
  if (const int p = tree[static_cast<std::size_t>(found->index)].parent; p >= 0) {
    ScopedAnnotation parent(FPDFPage_GetAnnot(page->get(), p));
    if (!parent) return make_error(ErrorCode::kInvalidState, "FPDFPage_GetAnnot failed");
    auto parent_nm = ensure_nm(parent.get());
    if (!parent_nm) return std::unexpected(parent_nm.error());
    snap.in_reply_to = *parent_nm;
  }
  const AnnotationKind kind = kind_of(FPDFAnnot_GetSubtype(annot));
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  // 선 (#391): 표가 먼저 — 운반체는 SQUARE 로 보고된다
  const std::optional<LineState> line = line_annot_info_of(page_index, annot, found->index, space);
  // AP 가 있으면 색을 읽지 못한다: 스냅샷은 삭제·색 변경 직전에만 뜨므로 여기서 AP 를 지우고 읽는다
  // (다음 렌더가 다시 만든다). 답글의 빈 AP 는 겉모양 자체라 지우지 않는다 (#389). 텍스트 상자·선의
  // AP 는 우리가 쓴 것이라 지우지 않는다 (#390·#391 — 지우면 운반체의 사각형이 그려진다)
  if (!is_custom_appearance_kind(kind) && !line &&
      !keeps_empty_appearance(kind, snap.in_reply_to) &&
      !FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr)) {
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  }
  read_snapshot_fields(annot, snap);
  if (line) {  // (#391) 점은 사용자 좌표로. appearance 는 비워 둔다 — Command 가 빌더의 상자 로컬 본문을 채운다
    snap.kind = line->info.polyline ? AnnotationKind::kPolyLine : AnnotationKind::kLine;
    snap.line = line->info;
    snap.line->points.clear();
    for (const Point& p : line->info.points) snap.line->points.push_back(space.to_user(p));
    snap.color = line->color;
    snap.has_color = true;
    snap.border_width = static_cast<float>(line->border_width);
    snap.has_border = true;
    snap.has_interior = false;  // 내부색은 line->interior
  } else if (kind == AnnotationKind::kFreeText) {
    snap.freetext = static_cast<FreeTextStyle>(freetext_info_of(page_index, annot, found->index));
    snap.has_color = snap.has_interior = false;  // 채움은 freetext->fill
    // 다른 프로그램의 AP 는 보관하지 않는다 (/Resources 를 잃는다) — 다음 렌더가 다시 만든다
    const auto it = freetext_styles_.find(*nm);
    if (it != freetext_styles_.end() && it->second.ours) snap.appearance = annot_appearance(annot);
  } else if (kind == AnnotationKind::kStamp) {  // (#392) AP 는 지우지 않는다 — 우리 것은 되살릴 재료
    if (auto stamp = stamp_annot_info_of(annot, space)) {
      snap.has_color = snap.has_interior = false;  // 색은 stamp->text->color, 불투명도는 stamp->opacity
      if (stamp->info.ours) {
        if (stamp->info.kind == StampKind::kText) {
          snap.appearance = annot_appearance(annot);  // 감싼 본문 그대로 (같은 /Rect 로 다시 SetAP)
        } else {
          const auto it = stamp_table_.find(*nm);
          snap.stamp_image =
              it != stamp_table_.end() && it->second.source ? it->second.source : stamp_jpeg_source(annot);
        }
      }
      snap.stamp = std::move(stamp->info);
    }
  }
  // 후손 (#389): 부모를 지우면 함께 지워지므로 같이 보관한다 — 전위 순서(부모가 먼저), 모두 NM
  for (const int d : descendants_of(tree, found->index)) {
    ScopedAnnotation child(FPDFPage_GetAnnot(page->get(), d));
    if (!child) continue;
    auto child_nm = ensure_nm(child.get());
    if (!child_nm) return std::unexpected(child_nm.error());
    nm_of[d] = *child_nm;
    AnnotationSnapshot r;
    r.id = *child_nm;
    r.in_reply_to = nm_of.at(tree[static_cast<std::size_t>(d)].parent);
    const AnnotationKind child_kind = kind_of(FPDFAnnot_GetSubtype(child.get()));
    if (!keeps_empty_appearance(child_kind, r.in_reply_to) &&
        !FPDFAnnot_SetAP(child.get(), FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr)) {
      return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
    }
    read_snapshot_fields(child.get(), r);
    snap.replies.push_back(std::move(r));
  }
  return snap;
}

Result<void> PdfiumDocument::remove_annotation(int page_index, std::string_view id) {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  // 답글 후손(#389)은 함께 지운다 — 부모 없는 답글은 어느 뷰어도 제대로 보이지 않는다
  const std::vector<AnnotNode> tree = annot_tree(page->get(), reply_links_);
  std::vector<int> targets{found->index};
  for (const int d : descendants_of(tree, found->index)) targets.push_back(d);
  found->annot.reset();  // 지우기 전에 핸들을 닫는다
  std::set<int> indices;
  std::vector<std::string> removed_nms;
  for (const int t : targets) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), t));
    if (!annot) continue;
    indices.insert(t);
    if (std::string nm = annot_string(annot.get(), "NM"); !nm.empty())
      removed_nms.push_back(std::move(nm));
    // 외부 프로그램이 만든 메모의 /Popup 은 함께 지운다 (남으면 고아가 된다). 복원 때는 다시 만들지
    // 않는다 — 뷰어는 Popup 없이도 내용을 보여 준다
    if (ScopedAnnotation popup(FPDFAnnot_GetLinkedAnnot(annot.get(), "Popup")); popup) {
      const int popup_index = FPDFPage_GetAnnotIndex(page->get(), popup.get());
      if (popup_index >= 0) indices.insert(popup_index);
    }
  }
  const int before = FPDFPage_GetAnnotCount(page->get());
  for (auto it = indices.rbegin(); it != indices.rend();
       ++it) {  // 뒤쪽부터 — 앞 인덱스가 안 밀린다
    if (!FPDFPage_RemoveAnnot(page->get(), *it))
      return make_error(ErrorCode::kInvalidState, "FPDFPage_RemoveAnnot failed");
  }
  if (FPDFPage_GetAnnotCount(page->get()) != before - static_cast<int>(indices.size())) {
    return make_error(ErrorCode::kInvalidState, "annotation count mismatch after remove");
  }
  for (const std::string& nm : removed_nms) {
    reply_links_.erase(nm);
    freetext_styles_.erase(nm);  // (#390) 복원은 스냅샷의 스타일로 다시 채운다
    line_geometry_.erase(nm);    // (#391) 같다
    stamp_table_.erase(nm);      // (#392) 같다 — 상태 토큰 복원은 마크에서 다시 읽는다
  }
  // (#391) NM 없는 선의 (쪽, index) 열쇠도 같이 당긴다
  if (scanned_lines_) {
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
      const int removed = *it;
      std::erase_if(*scanned_lines_,
                    [&](const LineScan& s) { return s.page == page_index && s.index == removed; });
      for (LineScan& s : *scanned_lines_)
        if (s.page == page_index && s.index > removed) --s.index;
    }
  }
  // (#390) NM 없는 상자의 (쪽, index) 열쇠: 지운 자리 뒤는 앞으로 당기고 지운 것은 뺀다
  if (scanned_freetexts_) {
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
      const int removed = *it;
      std::erase_if(*scanned_freetexts_, [&](const FreeTextScan& s) {
        return s.page == page_index && s.index == removed;
      });
      for (FreeTextScan& s : *scanned_freetexts_)
        if (s.page == page_index && s.index > removed) --s.index;
    }
  }
  return {};
}

Result<void> PdfiumDocument::restore_annotation(int page_index, const AnnotationSnapshot& snap) {
  PdfiumLibrary::assert_current_thread();
  if (snap.id.empty()) return make_error(ErrorCode::kInvalidArgument, "snapshot without id");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  const int before = FPDFPage_GetAnnotCount(page->get());
  Result<void> result = restore_one(page->get(), snap);
  // 후손 (#389): 전위 순서라 부모가 늘 먼저 있다
  for (std::size_t i = 0; result && i < snap.replies.size(); ++i)
    result = restore_one(page->get(), snap.replies[i]);
  if (!result) {  // 만든 것을 전부 거둔다 (restore_one 은 자기 것만 지운다)
    for (int i = FPDFPage_GetAnnotCount(page->get()) - 1; i >= before; --i)
      FPDFPage_RemoveAnnot(page->get(), i);
    reply_links_.erase(snap.id);
    line_geometry_.erase(snap.id);  // (#391)
    stamp_table_.erase(snap.id);    // (#392)
    for (const AnnotationSnapshot& r : snap.replies) reply_links_.erase(r.id);
  }
  return result;
}

Result<void> PdfiumDocument::restore_one(FPDF_PAGE page, const AnnotationSnapshot& snap) {
  if (snap.id.empty()) return make_error(ErrorCode::kInvalidArgument, "snapshot without id");
  const int before = FPDFPage_GetAnnotCount(page);
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page, subtype_of(snap.kind)));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  // 중간에 실패하면 반만 만든 주석을 남기지 않는다
  const auto fail = [&](const char* what) -> Result<void> {
    annot.reset();
    FPDFPage_RemoveAnnot(page, before);
    return make_error(ErrorCode::kInvalidState, what);
  };
  if (is_line_kind(snap.kind)) {  // (#391) /Square 운반체 + 사전 + 우리 AP(상자 로컬 본문 — Command 가 채운다)
    if (snap.appearance.empty()) return fail("line snapshot needs an appearance");
    if (!snap.line) return fail("line snapshot needs geometry");
    const detail::PageSpace space = detail::PageSpace::of(page);
    // 본문의 기준 상자(Command 가 빌더로 계산) — 없으면 원래 /Rect
    const Rect rect_pt = !snap.line_rect.empty()
                             ? snap.line_rect
                             : space.to_rect(snap.rect[0], snap.rect[2], snap.rect[1], snap.rect[3]);
    std::vector<Point> points_pt;
    points_pt.reserve(snap.line->points.size());
    for (const Point& u : snap.line->points) points_pt.push_back(space.to_pt(u.x, u.y));
    (void)FPDFAnnot_SetFlags(annot.get(), snap.flags);
    if (!set_annot_string(annot.get(), "NM", snap.id)) return fail("cannot set /NM");
    if (!snap.contents.empty()) (void)set_annot_string(annot.get(), "Contents", snap.contents);
    if (!snap.author.empty()) (void)set_annot_string(annot.get(), "T", snap.author);
    if (!snap.subject.empty()) (void)set_annot_string(annot.get(), "Subj", snap.subject);
    if (!snap.creation_date.empty())
      (void)set_annot_string(annot.get(), "CreationDate", snap.creation_date);
    const double width = snap.has_border && snap.border_width > 0.0f ? snap.border_width : 1.0;
    if (auto written = write_line(page, annot.get(), rect_pt, points_pt, snap.line->polyline,
                                  *snap.line, snap.color, width, snap.appearance);
        !written) {
      annot.reset();
      FPDFPage_RemoveAnnot(page, before);
      line_geometry_.erase(snap.id);
      return std::unexpected(written.error());
    }
    if (!snap.modified.empty()) (void)set_annot_string(annot.get(), "M", snap.modified);
    return {};
  }
  for (const auto& q : snap.quads) {
    FS_QUADPOINTSF quad{q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7]};
    if (!FPDFAnnot_AppendAttachmentPoints(annot.get(), &quad))
      return fail("FPDFAnnot_AppendAttachmentPoints failed");
  }
  for (const auto& stroke : snap.ink) {
    std::vector<FS_POINTF> pts;
    for (const Point& p : stroke) pts.push_back({static_cast<float>(p.x), static_cast<float>(p.y)});
    if (!pts.empty() && FPDFAnnot_AddInkStroke(annot.get(), pts.data(), pts.size()) < 0)
      return fail("FPDFAnnot_AddInkStroke failed");
  }
  FS_RECTF rect{static_cast<float>(snap.rect[0]), static_cast<float>(snap.rect[3]),
                static_cast<float>(snap.rect[2]), static_cast<float>(snap.rect[1])};
  if (!FPDFAnnot_SetRect(annot.get(), &rect)) return fail("FPDFAnnot_SetRect failed");
  if (snap.kind == AnnotationKind::kFreeText) {  // (#390) 사전 + 보관한 AP 원문
    const FreeTextStyle style = normalized_freetext_style(snap.freetext.value_or(FreeTextStyle{}));
    if (!FPDFAnnot_SetBorder(annot.get(), 0, 0,
                             static_cast<float>(std::max(0.0, style.border_width))))
      return fail("FPDFAnnot_SetBorder failed");
    if (style.fill && !FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_Color, style.fill->r,
                                          style.fill->g, style.fill->b, style.opacity)) {
      return fail("FPDFAnnot_SetColor failed");
    }
    (void)FPDFAnnot_SetFlags(annot.get(), snap.flags);
    if (!set_annot_string(annot.get(), "NM", snap.id)) return fail("cannot set /NM");
    if (!set_annot_string(annot.get(), "Contents", snap.contents)) return fail("cannot set /Contents");
    if (!set_annot_string(annot.get(), "DA", format_da(style))) return fail("cannot set /DA");
    (void)set_annot_string(annot.get(), "DS", format_ds(style));
    if (!snap.author.empty()) (void)set_annot_string(annot.get(), "T", snap.author);
    if (!snap.modified.empty()) (void)set_annot_string(annot.get(), "M", snap.modified);
    if (!snap.subject.empty()) (void)set_annot_string(annot.get(), "Subj", snap.subject);
    if (!snap.creation_date.empty())
      (void)set_annot_string(annot.get(), "CreationDate", snap.creation_date);
    if (!snap.appearance.empty()) {
      if (!set_annot_appearance(annot.get(), snap.appearance)) return fail("FPDFAnnot_SetAP failed");
      ++appearance_rewrites_;
    }
    freetext_styles_[snap.id] = FreeTextEntry{style, !snap.appearance.empty()};
    return {};
  }
  if (snap.kind == AnnotationKind::kStamp) {  // (#392) 사전 + 보관한 AP 원문(텍스트) 또는 소스(이미지)
    if (!snap.stamp) return fail("stamp snapshot needs info");
    (void)FPDFAnnot_SetFlags(annot.get(), snap.flags);
    if (!set_annot_string(annot.get(), "NM", snap.id)) return fail("cannot set /NM");
    if (!snap.contents.empty()) (void)set_annot_string(annot.get(), "Contents", snap.contents);
    if (!snap.author.empty()) (void)set_annot_string(annot.get(), "T", snap.author);
    if (!snap.modified.empty()) (void)set_annot_string(annot.get(), "M", snap.modified);
    if (!snap.subject.empty()) (void)set_annot_string(annot.get(), "Subj", snap.subject);
    if (!snap.creation_date.empty())
      (void)set_annot_string(annot.get(), "CreationDate", snap.creation_date);
    if (snap.stamp->kind == StampKind::kText) {
      if (snap.appearance.empty()) return fail("stamp snapshot needs an appearance");
      Color color = snap.stamp->text ? snap.stamp->text->color : Color{0, 0, 0, 255};
      color.a = snap.stamp->opacity;
      // /C·/CA 를 먼저 — SetAP 가 /CA 를 ExtGState /GS 로 쓴다
      if (!FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_Color, color.r, color.g, color.b,
                              color.a))
        return fail("FPDFAnnot_SetColor failed");
      if (!set_annot_appearance(annot.get(), snap.appearance)) return fail("FPDFAnnot_SetAP failed");
      ++appearance_rewrites_;
      stamp_table_[snap.id] = StampEntry{*snap.stamp, nullptr};
      return {};
    }
    if (!snap.stamp_image) return fail("stamp snapshot needs an image source");
    const detail::PageSpace space = detail::PageSpace::of(page);
    const Rect rect_pt = space.to_rect(snap.rect[0], snap.rect[2], snap.rect[1], snap.rect[3]);
    annot.reset();  // write_image_stamp 이 index 로 제 핸들을 연다
    if (auto written = write_image_stamp(page, before, rect_pt, *snap.stamp, snap.stamp_image);
        !written) {
      FPDFPage_RemoveAnnot(page, before);
      stamp_table_.erase(snap.id);
      return std::unexpected(written.error());
    }
    return {};
  }
  // 보관한 /Rect 는 이미 굵기/2 만큼 넓혀진 값이다 — 펜은 획 경계로 다시 잡는다 (#236)
  if (!fit_ink_rect(annot.get())) return fail("cannot fit ink rect");
  if (snap.has_border) (void)FPDFAnnot_SetBorder(annot.get(), 0, 0, snap.border_width);
  if (snap.has_color) {
    (void)FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_Color, snap.color.r, snap.color.g,
                             snap.color.b, snap.color.a);
  }
  if (snap.has_interior) {
    (void)FPDFAnnot_SetColor(annot.get(), FPDFANNOT_COLORTYPE_InteriorColor, snap.interior.r,
                             snap.interior.g, snap.interior.b, snap.interior.a);
  }
  (void)FPDFAnnot_SetFlags(annot.get(), snap.flags);
  if (!set_annot_string(annot.get(), "NM", snap.id)) return fail("cannot set /NM");
  if (!snap.contents.empty()) (void)set_annot_string(annot.get(), "Contents", snap.contents);
  if (!snap.author.empty()) (void)set_annot_string(annot.get(), "T", snap.author);
  if (!snap.modified.empty()) (void)set_annot_string(annot.get(), "M", snap.modified);
  if (!snap.subject.empty()) (void)set_annot_string(annot.get(), "Subj", snap.subject);
  if (!snap.creation_date.empty())
    (void)set_annot_string(annot.get(), "CreationDate", snap.creation_date);
  if (!snap.state.empty()) {  // 검토 상태 (#389)
    if (!set_annot_string(annot.get(), "State", snap.state)) return fail("cannot set /State");
    const std::string model =
        snap.state_model.empty() ? std::string(kStateModelReview) : snap.state_model;
    if (!set_annot_string(annot.get(), "StateModel", model)) return fail("cannot set /StateModel");
  }
  if (!snap.in_reply_to.empty()) {  // 답글 (#389): 빈 AP 가 겉모양, /IRT 는 저장 재작성이 쓴다
    if (keeps_empty_appearance(snap.kind, snap.in_reply_to) && !set_empty_appearance(annot.get())) {
      return fail("cannot set empty appearance");
    }
    reply_links_[snap.id] = snap.in_reply_to;
  }
  return {};  // 그 밖의 AP 는 두지 않는다: 다음 렌더가 PDFium 모양으로 다시 만든다
}

Result<void> PdfiumDocument::set_annotation_color(int page_index, std::string_view id,
                                                  Color color) {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_FREETEXT)  // (#390) 글자색·채움은 AP 와 함께
    return make_error(ErrorCode::kUnsupported, "use set_freetext");
  if (is_line_annot(annot)) return make_error(ErrorCode::kUnsupported, "use set_line");  // (#391)
  if (FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_STAMP)  // (#392) 색은 AP 와 함께
    return make_error(ErrorCode::kUnsupported, "use set_stamp");
  if (auto nm = ensure_nm(annot); !nm) return std::unexpected(nm.error());
  // AP 가 있으면 SetColor 가 실패한다: 지우고 색을 쓰면 다음 렌더가 새 AP 를 만든다
  if (!FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr)) {
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  }
  if (!FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, color.r, color.g, color.b, color.a)) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetColor failed");
  }
  if (auto fit = fit_ink_rect(annot); !fit) return fit;  // 다시 만들 모양이 /Rect 를 넓히지 않게
  (void)set_annot_string(annot, "M", pdf_date_now());
  return {};
}

Result<void> PdfiumDocument::set_annotation_border_width(int page_index, std::string_view id,
                                                         double width) {
  PdfiumLibrary::assert_current_thread();
  if (!(width > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "border width must be positive");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_FREETEXT)  // (#390) 테두리는 AP 와 함께
    return make_error(ErrorCode::kUnsupported, "use set_freetext");
  if (is_line_annot(annot)) return make_error(ErrorCode::kUnsupported, "use set_line");  // (#391)
  if (FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_STAMP)  // (#392) 도장에는 테두리가 없다
    return make_error(ErrorCode::kUnsupported, "use set_stamp");
  if (auto nm = ensure_nm(annot); !nm) return std::unexpected(nm.error());
  // /BS /W 가 있으면 PDFium 은 /Border 를 무시하고, /BS 를 지울 API 는 없다 → 호출자가
  // 삭제·재생성으로 우회한다
  if (FPDFAnnot_HasKey(annot, "BS"))
    return make_error(ErrorCode::kInvalidArgument, "border width is fixed by /BS");
  // FPDFAnnot_SetBorder 도 AP 를 지우지만(실측), 색 변경과 같은 규칙을 눈에 보이게 먼저 지운다
  if (!FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr)) {
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  }
  if (!FPDFAnnot_SetBorder(annot, 0, 0, static_cast<float>(width)))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetBorder failed");
  if (auto fit = fit_ink_rect(annot); !fit) return fit;  // 새 굵기/2 만 감싸게
  (void)set_annot_string(annot, "M", pdf_date_now());
  return {};
}

Result<std::string> PdfiumDocument::move_annotation(int page_index, std::string_view id,
                                                    Point delta_pt, std::string_view appearance) {
  PdfiumLibrary::assert_current_thread();
  if (!std::isfinite(delta_pt.x) || !std::isfinite(delta_pt.y))
    return make_error(ErrorCode::kInvalidArgument, "invalid delta");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  // 선 (#391): 점 + Δ 를 set_line 으로 — 운반체(/Square)의 AP 를 지우면 사각형이 그려지고, 다른
  // 프로그램 /Line 은 PDFium 이 /L 을 옮기지 못한다
  if (is_line_annot(annot)) return make_error(ErrorCode::kUnsupported, "use set_line");
  const AnnotationKind kind = kind_of(FPDFAnnot_GetSubtype(annot));
  if (!annotation_movable(kind))
    return make_error(ErrorCode::kUnsupported, "annotation kind cannot be moved");
  // 쪽 포인트 Δ → 사용자 좌표 Δ (변환이 아핀이라 두 점의 차, 회전 쪽 포함)
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  const Point u0 = space.to_user({0.0, 0.0});
  const Point u1 = space.to_user(delta_pt);
  const auto dx = static_cast<float>(u1.x - u0.x);
  const auto dy = static_cast<float>(u1.y - u0.y);
  FS_RECTF rect{};
  if (!FPDFAnnot_GetRect(annot, &rect))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetRect failed");
  // 텍스트 상자 (#390): 사전은 그대로 두고 /Rect 와 우리 AP 를 새 자리로 다시 쓴다 — PDFium 은
  // FreeText 의 한글을 다시 그리지 못한다. 말풍선(/CL) 상자는 AP 를 다시 그리면 선을 잃으므로
  // 다른 주석처럼 PDFium 에 맡긴다
  if (kind == AnnotationKind::kFreeText) {
    const FreeTextInfo cur = freetext_info_of(page_index, annot, found->index);
    // 말풍선(/CL)은 선 좌표를 옮길 공개 API 가 없다 — /Rect 만 옮기면 선이 옛 자리를 가리키고,
    // 지운 AP 를 PDFium 이 비임베딩 글꼴로 다시 만들어 한글이 빈다 (리뷰 W2)
    if (cur.has_callout) return make_error(ErrorCode::kUnsupported, "callout");
    if (appearance.empty())
      return make_error(ErrorCode::kInvalidArgument, "freetext move needs an appearance");
    auto nm = ensure_nm(annot);
    if (!nm) return std::unexpected(nm.error());
    remember_freetext_style(*nm, cur);  // NM 이 붙은 뒤에도 같은 값을 본다 (리뷰 W4)
    const Rect moved_pt =
        space.to_rect(rect.left + dx, rect.right + dx, rect.bottom + dy, rect.top + dy);
    const std::string text = annot_string(annot, "Contents");
    if (auto written = write_freetext(page->get(), annot, moved_pt, cur, text, appearance, true);
        !written) {
      return std::unexpected(written.error());
    }
    return *nm;
  }
  // 도장 (#392): /Rect 만 — AP 는 그대로 두고 렌더가 BBox → Rect 로 맞춘다(세 엔진 같음, 스파이크
  // S4). 다른 프로그램 도장도 같다. 이름만 있는(/AP 없는) 도장은 옮길 모양이 없다
  if (kind == AnnotationKind::kStamp) {
    const auto cur = stamp_annot_info_of(annot, space);
    if (!cur || !cur->info.has_appearance)
      return make_error(ErrorCode::kUnsupported, "stamp-no-appearance");
    auto nm = ensure_nm(annot);
    if (!nm) return std::unexpected(nm.error());
    if (!stamp_table_.contains(*nm)) stamp_table_[*nm] = StampEntry{cur->info, nullptr};
    const FS_RECTF moved{rect.left + dx, rect.top + dy, rect.right + dx, rect.bottom + dy};
    if (!FPDFAnnot_SetRect(annot, &moved))
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
    (void)set_annot_string(annot, "M", pdf_date_now());
    return *nm;
  }
  note_appearance_pending(page_index);  // AP 를 지우거나 AP 없이 만든다 → 저장 전 확인 (#223)
  // 펜 획을 먼저 읽는다 (바꾸기 전에 전부 읽어 중간 실패로 반만 옮겨지지 않게)
  auto strokes = read_ink_list(annot);
  if (!strokes) return std::unexpected(strokes.error());
  for (auto& pts : *strokes) {
    for (FS_POINTF& p : pts) {
      p.x += dx;
      p.y += dy;
    }
  }
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  // AP 를 남기면 FPDFAnnot_SetRect 가 그 BBox 만 새 /Rect 로 바꾸고 안의 그림은 옛 좌표라 잘린다 →
  // 지우고 PDFium 이 다시 그린다 (색·두께 변경과 같은 규칙)
  if (!FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr))
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  if (!strokes->empty()) {
    if (auto written = write_ink_list(annot, *strokes); !written)
      return std::unexpected(written.error());
  }
  FS_RECTF moved{rect.left + dx, rect.top + dy, rect.right + dx, rect.bottom + dy};
  if (!FPDFAnnot_SetRect(annot, &moved))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
  // 펜은 옮긴 획의 경계 상자로 (그냥 옮기면 다시 만드는 모양이 굵기/2 만큼씩 넓힌다, #236)
  if (auto fit = fit_ink_rect(annot); !fit) return std::unexpected(fit.error());
  (void)set_annot_string(annot, "M", pdf_date_now());
  found->annot.reset();
  // 모양을 바로 만든다: 저장 전 AP 생성(#53)은 /NM onpdf-… 주석만 보므로, 다른 프로그램이 붙인 NM
  // 이 있는 주석은 렌더되지 않은 채 저장되면 AP 가 빠진다 (렌더 위험 쪽은 건너뛴다, #121)
  if (hazard_for(page_index) == nullptr) {
    ScopedBitmap bitmap(FPDFBitmap_Create(1, 1, 1));
    if (!bitmap) return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_Create failed");
    FPDF_RenderPageBitmap(bitmap.get(), page->get(), 0, 0, 1, 1, 0, FPDF_ANNOT);
  }
  return *nm;
}

// ---------------------------------------------------------------- 펜 획 (#395)

Result<std::string> PdfiumDocument::set_ink_strokes(
    int page_index, std::string_view id, const std::vector<std::vector<Point>>& strokes) {
  PdfiumLibrary::assert_current_thread();
  if (strokes.empty()) return make_error(ErrorCode::kInvalidArgument, "ink-strokes");
  for (const auto& stroke : strokes) {
    if (stroke.size() < 2) return make_error(ErrorCode::kInvalidArgument, "ink-strokes");
    for (const Point& p : stroke)
      if (!std::isfinite(p.x) || !std::isfinite(p.y))
        return make_error(ErrorCode::kInvalidArgument, "ink-strokes");
  }
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_INK)
    return make_error(ErrorCode::kUnsupported, "set_ink_strokes");
  // 되돌리기용 원래 획 (쓰기가 중간에 실패하면 반만 바뀐 채 남지 않게)
  auto before = read_ink_list(annot);
  if (!before) return std::unexpected(before.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  UserStrokes user;
  user.reserve(strokes.size());
  for (const auto& stroke : strokes) {
    std::vector<FS_POINTF> pts;
    pts.reserve(stroke.size());
    for (const Point& p : stroke) {
      const Point u = space.to_user(p);
      pts.push_back({static_cast<float>(u.x), static_cast<float>(u.y)});
    }
    user.push_back(std::move(pts));
  }
  note_appearance_pending(page_index);  // AP 를 지운다 → 저장 전 확인 (#223)
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  // move_annotation 의 펜 분기와 같은 순서: AP 를 지우고 PDFium 이 새 획으로 다시 그린다
  if (!FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr))
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  if (auto written = write_ink_list(annot, user); !written) {
    (void)write_ink_list(annot, *before);  // 최선 노력 — 실패해도 AP 는 지워져 다음 렌더가 그린다
    (void)fit_ink_rect(annot);
    return std::unexpected(written.error());
  }
  // 펜 /Rect = 획 경계 (#236). 다음 렌더가 굵기/2 를 더한다
  if (auto fit = fit_ink_rect(annot); !fit) return std::unexpected(fit.error());
  (void)set_annot_string(annot, "M", pdf_date_now());
  found->annot.reset();
  // 모양을 바로 만든다 (다른 프로그램 NM 의 펜은 저장 전 AP 생성 #53 대상이 아니다; 위험 쪽 제외)
  if (hazard_for(page_index) == nullptr) {
    ScopedBitmap bitmap(FPDFBitmap_Create(1, 1, 1));
    if (!bitmap) return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_Create failed");
    FPDF_RenderPageBitmap(bitmap.get(), page->get(), 0, 0, 1, 1, 0, FPDF_ANNOT);
  }
  return *nm;
}

// ---------------------------------------------------------------- 텍스트 상자 (#390)

FreeTextInfo PdfiumDocument::freetext_info_of(int page_index, FPDF_ANNOTATION annot,
                                              int index) const {
  FreeTextInfo info;
  const ParsedDa da = parse_da(annot_string(annot, "DA"));
  info.text_color = da.color;
  info.font_size = da.size > 0.0 ? da.size : 12.0;  // 0 = 자동 크기 — 기본값으로
  if (!da.font.empty()) info.font_name = da.font;
  info.ds = annot_string(annot, "DS");
  float q = 0.0f;
  if (FPDFAnnot_GetNumberValue(annot, "Q", &q)) {
    info.align = q >= 1.5f ? TextAlign::kRight : q >= 0.5f ? TextAlign::kCenter : TextAlign::kLeft;
  } else if (info.ds.find("text-align:right") != std::string::npos) {
    // PDFium 에는 정수 setter 가 없어 우리 상자의 정렬은 /DS(와 AP)에만 있다
    info.align = TextAlign::kRight;
  } else if (info.ds.find("text-align:center") != std::string::npos) {
    info.align = TextAlign::kCenter;
  }
  info.has_bs = FPDFAnnot_HasKey(annot, "BS") != 0;
  info.has_callout = FPDFAnnot_HasKey(annot, "CL") != 0;
  info.has_rich_text = FPDFAnnot_HasKey(annot, "RC") != 0;
  float ca = 1.0f;
  if (FPDFAnnot_GetNumberValue(annot, "CA", &ca))
    info.opacity = static_cast<std::uint8_t>(std::lround(std::clamp(ca, 0.0f, 1.0f) * 255.0f));
  float hr = 0, vr = 0, bw = 0;
  const bool has_border = FPDFAnnot_GetBorder(annot, &hr, &vr, &bw) != 0;
  // 채움·테두리·타자기: 이번 세션에 쓴 값 → 열 때 qpdf 가 읽은 값 → PDFium 으로 읽을 수 있는 만큼
  const std::string nm = annot_string(annot, "NM");
  if (const auto it = nm.empty() ? freetext_styles_.end() : freetext_styles_.find(nm);
      it != freetext_styles_.end()) {
    info.fill = it->second.style.fill;
    info.border_width = it->second.style.border_width;
    info.typewriter = it->second.style.typewriter;
  } else {
    const FreeTextScan* scan = nullptr;
    if (ap_unknown_ != ApUnknown::kAll) {  // 쪽 구조 편집 뒤에는 (쪽, index) 가 바이트와 다르다
      scan_bytes();
      if (scanned_freetexts_) {
        for (const FreeTextScan& s : *scanned_freetexts_) {
          if (s.page != page_index || s.index != index || s.nm != nm) continue;
          scan = &s;
          break;
        }
      }
    }
    if (scan != nullptr) {
      info.fill = scan->fill;
      info.typewriter = scan->typewriter;
      info.border_width = scan->bs_width >= 0.0 ? scan->bs_width : has_border ? bw : 1.0;
    } else {
      Color c;  // AP 가 있으면 GetColor 가 실패한다 — 채움을 모른다(없음으로 둔다)
      if (FPDFAnnot_HasKey(annot, "C") && fill_color(annot, c)) info.fill = c;
      info.border_width = has_border ? bw : 1.0;
    }
  }
  if (info.fill) info.fill->a = info.opacity;
  return info;
}

Result<FreeTextState> PdfiumDocument::freetext_info(int page_index, std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_FREETEXT)
    return make_error(ErrorCode::kInvalidArgument, "not a text box");
  FS_RECTF rect{};
  if (!FPDFAnnot_GetRect(annot, &rect))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetRect failed");
  FreeTextState state;
  state.rect = detail::PageSpace::of(page->get()).to_rect(rect.left, rect.right, rect.bottom,
                                                          rect.top);
  state.text = annot_string(annot, "Contents");
  state.info = freetext_info_of(page_index, annot, found->index);
  return state;
}

void PdfiumDocument::remember_freetext_style(const std::string& nm, const FreeTextStyle& style) {
  if (nm.empty() || freetext_styles_.contains(nm)) return;
  freetext_styles_.emplace(nm, FreeTextEntry{normalized_freetext_style(style), false});
}

Result<void> PdfiumDocument::begin_custom_appearance(FPDF_ANNOTATION annot,
                                                     const detail::PageSpace& space,
                                                     const std::optional<Rect>& rect_pt,
                                                     double border_width,
                                                     const std::optional<Color>& color,
                                                     const std::optional<Color>& interior) {
  // 옛 AP 를 먼저 지운다: SetColor 는 AP 가 있으면 실패하고, SetAP 는 그 시점의 /Rect 를 /BBox 로,
  // /CA 를 ExtGState 로 쓴다 (스파이크 E4·E6)
  if (!FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr))
    return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
  if (rect_pt) {
    const auto u = space.user_rect_of(*rect_pt);
    FS_RECTF rect{static_cast<float>(u[0]), static_cast<float>(u[3]), static_cast<float>(u[2]),
                  static_cast<float>(u[1])};
    if (!FPDFAnnot_SetRect(annot, &rect))
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
  }
  if (!FPDFAnnot_SetBorder(annot, 0, 0, static_cast<float>(std::max(0.0, border_width))))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetBorder failed");
  if (color && !FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_Color, color->r, color->g, color->b,
                                   color->a)) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetColor failed");
  }
  // 내부색의 알파 인자도 /CA 에 쓰이므로 선 색의 알파를 그대로 준다 (불투명도는 주석당 하나)
  if (interior && !FPDFAnnot_SetColor(annot, FPDFANNOT_COLORTYPE_InteriorColor, interior->r,
                                      interior->g, interior->b, color ? color->a : interior->a)) {
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetColor(interior) failed");
  }
  return {};
}

Result<void> PdfiumDocument::finish_custom_appearance(const detail::PageSpace& space,
                                                      FPDF_ANNOTATION annot, const Rect& rect_pt,
                                                      std::string_view body) {
  (void)set_annot_string(annot, "M", pdf_date_now());
  if (!set_annot_appearance(annot, wrap_custom_body(space, rect_pt, body)))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetAP failed");
  ++appearance_rewrites_;
  return {};
}

Result<void> PdfiumDocument::write_freetext(FPDF_PAGE page, FPDF_ANNOTATION annot,
                                            const Rect& rect_pt, const FreeTextStyle& raw_style,
                                            std::string_view text, std::string_view body,
                                            bool set_rect) {
  if (body.empty()) return make_error(ErrorCode::kInvalidArgument, "freetext needs an appearance");
  const FreeTextStyle style = normalized_freetext_style(raw_style);  // 채움 없으면 /CA 없음 = 255
  const detail::PageSpace space = detail::PageSpace::of(page);
  std::optional<Color> fill = style.fill;
  if (fill) fill->a = style.opacity;
  if (auto begun = begin_custom_appearance(annot, space, set_rect ? std::optional(rect_pt) : std::nullopt,
                                           style.border_width, fill, std::nullopt);
      !begun) {
    return begun;
  }
  if (!set_annot_string(annot, "Contents", std::string(text)))
    return make_error(ErrorCode::kInvalidState, "cannot set /Contents");
  if (!set_annot_string(annot, "DA", format_da(style)))
    return make_error(ErrorCode::kInvalidState, "cannot set /DA");
  (void)set_annot_string(annot, "DS", format_ds(style));
  if (auto finished = finish_custom_appearance(space, annot, rect_pt, body); !finished)
    return finished;
  if (const std::string nm = annot_string(annot, "NM"); !nm.empty())
    freetext_styles_[nm] = FreeTextEntry{style, true};
  return {};
}

Result<std::string> PdfiumDocument::add_freetext(FPDF_PAGE page, const AnnotationSpec& spec) {
  if (!spec.freetext) return make_error(ErrorCode::kInvalidArgument, "freetext needs a style");
  if (spec.appearance.empty())
    return make_error(ErrorCode::kInvalidArgument, "freetext needs an appearance");
  if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "freetext needs rect");
  const int before = FPDFPage_GetAnnotCount(page);
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page, FPDF_ANNOT_FREETEXT));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  const std::string nm = spec.id.empty() ? new_nm() : spec.id;
  const auto fail = [&](Error error) -> Result<std::string> {  // 반만 만든 주석을 남기지 않는다
    annot.reset();
    FPDFPage_RemoveAnnot(page, before);
    freetext_styles_.erase(nm);
    return std::unexpected(std::move(error));
  };
  if (!FPDFAnnot_SetFlags(annot.get(), spec.flags))
    return fail(Error{ErrorCode::kInvalidState, "FPDFAnnot_SetFlags failed"});
  if (!set_annot_string(annot.get(), "NM", nm))
    return fail(Error{ErrorCode::kInvalidState, "cannot set /NM"});
  if (!spec.author.empty()) (void)set_annot_string(annot.get(), "T", spec.author);
  (void)set_annot_string(annot.get(), "CreationDate", pdf_date_now());
  if (auto written = write_freetext(page, annot.get(), spec.rect, *spec.freetext, spec.contents,
                                    spec.appearance, true);
      !written) {
    return fail(written.error());
  }
  return nm;
}

Result<std::string> PdfiumDocument::set_freetext(int page_index, std::string_view id,
                                          const FreeTextUpdate& update) {
  PdfiumLibrary::assert_current_thread();
  if (update.appearance.empty())
    return make_error(ErrorCode::kInvalidArgument, "freetext needs an appearance");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_FREETEXT)
    return make_error(ErrorCode::kInvalidArgument, "not a text box");
  const FreeTextInfo cur = freetext_info_of(page_index, annot, found->index);
  if (cur.has_callout) return make_error(ErrorCode::kUnsupported, "callout");
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  remember_freetext_style(*nm, cur);  // "#index" 였으면 스캔 표 대신 여기서 찾는다 (리뷰 W4)
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  FS_RECTF rect{};
  if (!FPDFAnnot_GetRect(annot, &rect))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetRect failed");
  const Rect cur_rect = space.to_rect(rect.left, rect.right, rect.bottom, rect.top);
  const FreeTextStyle style =
      normalized_freetext_style(update.style.value_or(static_cast<FreeTextStyle>(cur)));
  const std::string text = update.text.value_or(annot_string(annot, "Contents"));
  const Rect rect_pt = update.rect.value_or(cur_rect);
  if (rect_pt.empty()) return make_error(ErrorCode::kInvalidArgument, "empty rect");
  // /C·/RC·/BS 는 지울 수 없다 (공개 API 에 키 삭제가 없다) → 채움을 끄거나, /RC 가 있거나, /BS 상자의
  // 두께를 바꾸면(다른 뷰어는 /BS /W 를 우선한다 — 도형 #39 와 같은 결, 리뷰 W3) 같은 NM 으로
  // 삭제·재생성한다 (/Annots 끝으로 간다). 그 밖은 제자리
  const bool recreate = (cur.fill.has_value() && !style.fill.has_value()) || cur.has_rich_text ||
                        (cur.has_bs && std::abs(style.border_width - cur.border_width) > 1e-6);
  if (!recreate) {
    found->annot.reset();
    auto again = find_annot(page->get(), *nm);
    if (!again) return std::unexpected(again.error());
    if (auto written = write_freetext(page->get(), again->annot.get(), rect_pt, style, text,
                                      update.appearance, update.rect.has_value());
        !written)
      return std::unexpected(written.error());
    return *nm;
  }
  found->annot.reset();
  auto snap = snapshot_annotation(page_index, *nm);
  if (!snap) return std::unexpected(snap.error());
  if (auto removed = remove_annotation(page_index, *nm); !removed)
    return std::unexpected(removed.error());
  AnnotationSnapshot edited = *snap;
  edited.freetext = style;
  edited.contents = text;
  const auto u = space.user_rect_of(rect_pt);
  edited.rect = {u[0], u[1], u[2], u[3]};
  edited.appearance = wrap_custom_body(space, rect_pt, update.appearance);
  if (auto restored = restore_annotation(page_index, edited); !restored) {
    (void)restore_annotation(page_index, *snap);  // 원래대로 (최선 노력)
    return std::unexpected(restored.error());
  }
  return *nm;
}

// ---------------------------------------------------------------- 선·화살표 (#391)

namespace {

// 다른 프로그램 /Line·/PolyLine 의 점 (사용자 좌표, x y 순). 운반체(/Square)는 빈 값
std::vector<double> line_points_of(FPDF_ANNOTATION annot) {
  std::vector<double> out;
  const FPDF_ANNOTATION_SUBTYPE subtype = FPDFAnnot_GetSubtype(annot);
  if (subtype == FPDF_ANNOT_LINE) {
    FS_POINTF a{}, b{};
    if (FPDFAnnot_GetLine(annot, &a, &b)) out = {a.x, a.y, b.x, b.y};
  } else if (subtype == FPDF_ANNOT_POLYLINE) {
    const unsigned long n = FPDFAnnot_GetVertices(annot, nullptr, 0);
    std::vector<FS_POINTF> pts(n);
    if (n > 0 && FPDFAnnot_GetVertices(annot, pts.data(), n) == n) {
      for (const FS_POINTF& p : pts) {
        out.push_back(p.x);
        out.push_back(p.y);
      }
    }
  }
  return out;
}

}  // namespace

bool PdfiumDocument::is_line_annot(FPDF_ANNOTATION annot) const {
  if (is_line_kind(kind_of(FPDFAnnot_GetSubtype(annot)))) return true;
  const std::string nm = annot_string(annot, "NM");
  return !nm.empty() && line_geometry_.contains(nm);
}

std::optional<LineState> PdfiumDocument::line_annot_info_of(int page_index, FPDF_ANNOTATION annot,
                                                            int index,
                                                            const detail::PageSpace& space) const {
  const AnnotationKind kind = kind_of(FPDFAnnot_GetSubtype(annot));
  const std::string nm = annot_string(annot, "NM");
  const auto entry = nm.empty() ? line_geometry_.end() : line_geometry_.find(nm);
  const bool in_table = entry != line_geometry_.end();
  if (!in_table && !is_line_kind(kind)) return std::nullopt;
  LineState state;
  float hr = 0, vr = 0, bw = 0;
  const bool has_border = FPDFAnnot_GetBorder(annot, &hr, &vr, &bw) != 0;  // /BS 만 있으면 거짓
  std::vector<double> user_points;
  if (in_table) {
    const LineEntry& e = entry->second;
    state.info.polyline = e.polyline;
    static_cast<LineStyle&>(state.info) = e.style;
    state.info.has_leader = e.has_leader;
    state.info.has_bs = e.has_bs;
    state.color = e.color;
    state.border_width = e.width >= 0.0 ? e.width : has_border ? bw : 1.0;
    user_points = e.ours ? e.points : line_points_of(annot);  // 운반체에는 /L 이 없다
  } else {
    state.info.polyline = kind == AnnotationKind::kPolyLine;
    state.info.has_bs = FPDFAnnot_HasKey(annot, "BS") != 0;
    user_points = line_points_of(annot);
    // /C(AP 가 있으면 GetColor 실패)·/LE·/BS /D·/IC·/LL·/Cap 은 열 때의 qpdf 스캔으로 — (쪽, index) 는
    // 쪽 구조 편집 뒤에는 바이트와 다르다
    const LineScan* scan = nullptr;
    if (ap_unknown_ != ApUnknown::kAll) {
      scan_bytes();
      if (scanned_lines_) {
        for (const LineScan& s : *scanned_lines_) {
          if (s.page != page_index || s.index != index || s.nm != nm) continue;
          scan = &s;
          break;
        }
      }
    }
    if (scan != nullptr) {
      static_cast<LineStyle&>(state.info) = line_style_of_scan(*scan);
      state.info.has_leader = scan->has_leader;
      state.color = scan->color;
      state.border_width = scan->bs_width >= 0.0 ? scan->bs_width : has_border ? bw : 1.0;
    } else {  // PDFium 으로 읽을 수 있는 만큼: /LE 는 못 읽는다(None), 지시선은 키 존재로 보수적으로
      state.info.has_leader = FPDFAnnot_HasKey(annot, "LL") || FPDFAnnot_HasKey(annot, "Cap");
      Color c;
      if (FPDFAnnot_HasKey(annot, "C") && fill_color(annot, c)) state.color = c;
      else state.color = Color{0, 0, 0, 255};
      float ca = 1.0f;
      if (FPDFAnnot_GetNumberValue(annot, "CA", &ca))
        state.color.a = static_cast<std::uint8_t>(std::lround(std::clamp(ca, 0.0f, 1.0f) * 255.0f));
      state.border_width = has_border ? bw : 1.0;
    }
  }
  state.info.points.reserve(user_points.size() / 2);
  for (std::size_t i = 0; i + 1 < user_points.size(); i += 2)
    state.info.points.push_back(space.to_pt(user_points[i], user_points[i + 1]));
  return state;
}

void PdfiumDocument::remember_line(const std::string& nm, const LineState& state) {
  if (nm.empty() || line_geometry_.contains(nm)) return;
  LineEntry entry;
  entry.polyline = state.info.polyline;
  entry.style = static_cast<const LineStyle&>(state.info);
  entry.color = state.color;
  entry.width = state.border_width;
  entry.has_leader = state.info.has_leader;
  entry.has_bs = state.info.has_bs;
  line_geometry_.emplace(nm, std::move(entry));
}

Result<void> PdfiumDocument::write_line(FPDF_PAGE page, FPDF_ANNOTATION annot, const Rect& rect_pt,
                                        const std::vector<Point>& points_pt, bool polyline,
                                        const LineStyle& style, Color color, double width,
                                        std::string_view body) {
  if (body.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs an appearance");
  if (points_pt.size() < 2 || (!polyline && points_pt.size() != 2))
    return make_error(ErrorCode::kInvalidArgument, "line needs two points");
  if (rect_pt.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs rect");
  for (const Point& p : points_pt)
    if (!std::isfinite(p.x) || !std::isfinite(p.y))
      return make_error(ErrorCode::kInvalidArgument, "line point is not finite");
  const double w = width > 0.0 ? width : 1.0;
  const detail::PageSpace space = detail::PageSpace::of(page);
  std::optional<Color> interior = style.interior;
  if (interior) interior->a = color.a;
  if (auto begun = begin_custom_appearance(annot, space, rect_pt, w, color, interior); !begun)
    return begun;
  if (auto finished = finish_custom_appearance(space, annot, rect_pt, body); !finished)
    return finished;
  if (const std::string nm = annot_string(annot, "NM"); !nm.empty()) {
    LineEntry& entry = line_geometry_[nm];
    entry.polyline = polyline;
    entry.points.clear();
    entry.points.reserve(points_pt.size() * 2);
    for (const Point& p : points_pt) {
      const Point u = space.to_user(p);
      entry.points.push_back(u.x);
      entry.points.push_back(u.y);
    }
    entry.style = style;
    entry.color = color;
    entry.width = w;
    entry.has_leader = false;
    entry.has_bs = FPDFAnnot_HasKey(annot, "BS") != 0;
    entry.ours = true;
  }
  return {};
}

Result<std::string> PdfiumDocument::add_line(FPDF_PAGE page, const AnnotationSpec& spec) {
  const bool polyline = spec.kind == AnnotationKind::kPolyLine;
  if (spec.line_points.size() < 2 || (!polyline && spec.line_points.size() != 2))
    return make_error(ErrorCode::kInvalidArgument, "line needs two points");
  if (spec.appearance.empty())
    return make_error(ErrorCode::kInvalidArgument, "line needs an appearance");
  if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs rect");
  const int before = FPDFPage_GetAnnotCount(page);
  // 운반체: PDFium 은 /Line·/PolyLine 을 만들지 못한다 — 저장 재작성(line_plan)이 /Subtype 을 바꾼다
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  const std::string nm = spec.id.empty() ? new_nm() : spec.id;
  const auto fail = [&](Error error) -> Result<std::string> {  // 반만 만든 주석을 남기지 않는다
    annot.reset();
    FPDFPage_RemoveAnnot(page, before);
    line_geometry_.erase(nm);
    return std::unexpected(std::move(error));
  };
  if (!FPDFAnnot_SetFlags(annot.get(), spec.flags))
    return fail(Error{ErrorCode::kInvalidState, "FPDFAnnot_SetFlags failed"});
  if (!set_annot_string(annot.get(), "NM", nm))
    return fail(Error{ErrorCode::kInvalidState, "cannot set /NM"});
  if (!spec.contents.empty() && !set_annot_string(annot.get(), "Contents", spec.contents))
    return fail(Error{ErrorCode::kInvalidState, "cannot set /Contents"});
  if (!spec.author.empty()) (void)set_annot_string(annot.get(), "T", spec.author);
  (void)set_annot_string(annot.get(), "CreationDate", pdf_date_now());
  if (auto written = write_line(page, annot.get(), spec.rect, spec.line_points, polyline,
                                spec.line_style.value_or(LineStyle{}), spec.color,
                                spec.border_width, spec.appearance);
      !written) {
    return fail(written.error());
  }
  return nm;
}

Result<LineState> PdfiumDocument::line_info(int page_index, std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  auto state = line_annot_info_of(page_index, found->annot.get(), found->index, space);
  if (!state) return make_error(ErrorCode::kInvalidArgument, "not a line");
  return *state;
}

Result<std::string> PdfiumDocument::set_line(int page_index, std::string_view id,
                                             const LineUpdate& update) {
  PdfiumLibrary::assert_current_thread();
  if (update.appearance.empty())
    return make_error(ErrorCode::kInvalidArgument, "line needs an appearance");
  if (update.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs rect");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  const auto cur = line_annot_info_of(page_index, annot, found->index, space);
  if (!cur) return make_error(ErrorCode::kInvalidArgument, "not a line");
  // 지시선·캡션(/LL·/Cap)은 우리 빌더가 그리지 않는다 — AP 를 바꾸면 치수선이 사라진다
  if (cur->info.has_leader) return make_error(ErrorCode::kUnsupported, "leader");
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  remember_line(*nm, *cur);  // "#index" 였으면 스캔 표 대신 여기서 찾는다
  const std::vector<Point> points = update.points.value_or(cur->info.points);
  const LineStyle style = update.style.value_or(static_cast<LineStyle>(cur->info));
  const Color color = update.color.value_or(cur->color);
  const double width = update.border_width.value_or(cur->border_width);
  if (!(width > 0.0)) return make_error(ErrorCode::kInvalidArgument, "border width must be positive");
  // 실패하면 옛 AP 라도 되돌린다 (최선 노력 — /Rect·/C 는 바뀌어 있을 수 있다, Command 가 재동기화)
  const std::string old_ap = annot_appearance(annot);
  if (auto written = write_line(page->get(), annot, update.rect, points, cur->info.polyline, style,
                                color, width, update.appearance);
      !written) {
    if (!old_ap.empty()) (void)set_annot_appearance(annot, old_ap);
    return std::unexpected(written.error());
  }
  return *nm;
}

// ---------------------------------------------------------------- 도장 (#392)

namespace {

// AP 의 첫 OnPdf 마크 객체 (없으면 nullptr). FPDFAnnot_GetObject 는 Ink·Stamp 에서만 동작하고 핸들에
// AP 의 CPDF_Form 을 만든다 — 이 핸들로 다시 SetAP·AppendObject 하지 않는다 (스파이크 S10)
FPDF_PAGEOBJECTMARK stamp_mark_of(FPDF_ANNOTATION annot) {
  const int count = FPDFAnnot_GetObjectCount(annot);
  for (int i = 0; i < count && i < 8; ++i) {
    FPDF_PAGEOBJECT obj = FPDFAnnot_GetObject(annot, i);
    if (obj == nullptr) continue;
    if (FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj); mark != nullptr) return mark;
  }
  return nullptr;
}

// 마크의 도장 매개변수 → StampInfo (우리 도장). Stamp 마크가 아니면 nullopt
std::optional<StampInfo> stamp_info_from_mark(FPDF_PAGEOBJECTMARK mark) {
  if (mark == nullptr) return std::nullopt;
  const std::string kind = mark_string(mark, stamp_mark::kKind);
  StampInfo info;
  if (kind == stamp_mark::kText) {
    info.kind = StampKind::kText;
  } else if (kind == stamp_mark::kImage) {
    info.kind = StampKind::kImage;
  } else {
    return std::nullopt;
  }
  const auto int_of = [&](const char* key) -> std::optional<int> {
    int value = 0;
    if (!FPDFPageObjMark_GetParamIntValue(mark, key, &value)) return std::nullopt;
    return value;
  };
  constexpr double kScale = stamp_mark::kScale;
  if (const auto v = int_of(stamp_mark::kAngle)) info.angle = *v / kScale;
  if (const auto v = int_of(stamp_mark::kWidth)) info.base_width = std::max(0, *v) / kScale;
  if (const auto v = int_of(stamp_mark::kHeight)) info.base_height = std::max(0, *v) / kScale;
  if (const auto v = int_of(stamp_mark::kAlpha))
    info.opacity = static_cast<std::uint8_t>(std::clamp(*v, 0, 255));
  if (info.kind == StampKind::kImage) {
    if (const auto v = int_of(stamp_mark::kPxW)) info.image_width_px = std::max(0, *v);
    if (const auto v = int_of(stamp_mark::kPxH)) info.image_height_px = std::max(0, *v);
  }
  info.name = mark_string(mark, stamp_mark::kName);
  if (info.kind == StampKind::kText) {
    StampTextStyle text;
    text.label = stamp_hex_decode(mark_string(mark, stamp_mark::kLabel));
    text.subtitle = stamp_hex_decode(mark_string(mark, stamp_mark::kSubtitle));
    if (const auto c = stamp_color_from_hex(mark_string(mark, stamp_mark::kColor))) text.color = *c;
    text.name = info.name;
    info.text = std::move(text);
  }
  info.ours = true;
  info.has_appearance = true;
  return info;
}

// AP 첫 객체가 /DCTDecode 이미지면 원본 JPEG 바이트 — 다시 연 문서의 이미지 도장을 회전·재생성할
// 소스. 비트맵(PNG 알파) 도장은 되읽지 않는다(/SMask·색 공간을 잃는다 → 소스 없음)
std::shared_ptr<const ImageSource> stamp_jpeg_source(FPDF_ANNOTATION annot) {
  if (FPDFAnnot_GetObjectCount(annot) < 1) return nullptr;
  FPDF_PAGEOBJECT obj = FPDFAnnot_GetObject(annot, 0);
  if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) return nullptr;
  if (FPDFImageObj_GetImageFilterCount(obj) != 1 || image_filter_of(obj) != "DCTDecode")
    return nullptr;
  unsigned int pw = 0, ph = 0;
  if (!FPDFImageObj_GetImagePixelSize(obj, &pw, &ph) || pw == 0 || ph == 0) return nullptr;
  const unsigned long size = FPDFImageObj_GetImageDataRaw(obj, nullptr, 0);
  if (size <= 2) return nullptr;
  JpegBytes jpeg;
  jpeg.width = static_cast<int>(pw);
  jpeg.height = static_cast<int>(ph);
  jpeg.bytes.resize(size);
  if (FPDFImageObj_GetImageDataRaw(obj, jpeg.bytes.data(), size) != size ||
      jpeg.bytes[0] != 0xFF || jpeg.bytes[1] != 0xD8)
    return nullptr;
  return std::make_shared<const ImageSource>(std::move(jpeg));
}

std::pair<int, int> image_source_px(const ImageSource& source) {
  if (const auto* pixels = std::get_if<ImagePixels>(&source))
    return {pixels->width, pixels->height};
  const auto& jpeg = std::get<JpegBytes>(source);
  return {jpeg.width, jpeg.height};
}

// 도장 /Rect 를 쓴다 (쪽 포인트 → 사용자 좌표)
bool set_stamp_rect(FPDF_ANNOTATION annot, const detail::PageSpace& space, const Rect& rect_pt) {
  const auto u = space.user_rect_of(rect_pt);
  FS_RECTF rect{static_cast<float>(u[0]), static_cast<float>(u[3]), static_cast<float>(u[2]),
                static_cast<float>(u[1])};
  return FPDFAnnot_SetRect(annot, &rect) != 0;
}

}  // namespace

std::optional<StampState> PdfiumDocument::stamp_annot_info_of(
    FPDF_ANNOTATION annot, const detail::PageSpace& space) const {
  if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_STAMP) return std::nullopt;
  StampState state;
  FS_RECTF rect{};
  if (FPDFAnnot_GetRect(annot, &rect))
    state.rect = space.to_rect(rect.left, rect.right, rect.bottom, rect.top);
  const std::string nm = annot_string(annot, "NM");
  const auto it = nm.empty() ? stamp_table_.end() : stamp_table_.find(nm);
  if (it != stamp_table_.end()) {
    state.info = it->second.info;
    if (!state.info.ours) {  // 다른 프로그램 도장의 크기는 늘 지금 /Rect (상태 토큰 복원 뒤에도 맞게)
      state.info.base_width = state.rect.w;
      state.info.base_height = state.rect.h;
    }
    return state;
  }
  const bool has_ap = FPDFAnnot_GetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0) > 2;
  std::optional<StampInfo> ours = has_ap ? stamp_info_from_mark(stamp_mark_of(annot)) : std::nullopt;
  if (ours) {
    state.info = std::move(*ours);
    // 마크에 크기가 없거나 깨졌으면 /Rect 를 회전 전 크기로 본다 (각도는 그대로)
    if (!(state.info.base_width > 0.0) || !(state.info.base_height > 0.0)) {
      const auto [w, h] = stamp_rotated_size(state.rect.w, state.rect.h, -state.info.angle);
      state.info.base_width = w;
      state.info.base_height = h;
    } else {
      // 크기 변경은 /Rect 만 바꾸고 마크의 W·H 는 그대로다(#392 — AP 불변) → 지금 /Rect 폭에 맞춰
      // 회전 전 크기를 비례해 맞춘다. 안 그러면 다시 연 뒤 첫 회전이 옛 크기로 돌아간다
      const auto [ew, eh] = stamp_rotated_size(state.info.base_width, state.info.base_height,
                                               state.info.angle);
      if (ew > 0.0 && state.rect.w > 0.0) {
        const double k = state.rect.w / ew;
        if (std::abs(k - 1.0) > 1e-6) {
          state.info.base_width *= k;
          state.info.base_height *= k;
        }
      }
    }
    if (state.info.kind == StampKind::kImage)
      state.info.has_source = stamp_jpeg_source(annot) != nullptr;  // 바이트는 필요할 때 다시 읽는다
  } else {  // 다른 프로그램 도장: 이름·AP 유무·불투명도만
    state.info.kind = StampKind::kImage;
    state.info.name = annot_string(annot, "Name");
    state.info.base_width = state.rect.w;
    state.info.base_height = state.rect.h;
    state.info.ours = false;
    state.info.has_source = false;
    state.info.has_appearance = has_ap;
    float ca = 1.0f;
    if (FPDFAnnot_GetNumberValue(annot, "CA", &ca))
      state.info.opacity = static_cast<std::uint8_t>(std::lround(std::clamp(ca, 0.0f, 1.0f) * 255.0f));
  }
  if (!nm.empty()) stamp_table_[nm] = StampEntry{state.info, nullptr};
  return state;
}

Result<void> PdfiumDocument::write_text_stamp(FPDF_PAGE page, FPDF_ANNOTATION annot,
                                              const Rect& rect_pt, Color color,
                                              std::string_view body) {
  if (body.empty()) return make_error(ErrorCode::kInvalidArgument, "stamp needs an appearance");
  if (rect_pt.empty()) return make_error(ErrorCode::kInvalidArgument, "stamp needs rect");
  const detail::PageSpace space = detail::PageSpace::of(page);
  // /C = 글자색, /CA = 불투명도 → SetAP 가 /CA 를 ExtGState /GS 로 써 본문의 "/GS gs" 가 듣는다
  if (auto begun = begin_custom_appearance(annot, space, rect_pt, 0.0, color, std::nullopt); !begun)
    return begun;
  return finish_custom_appearance(space, annot, rect_pt, body);
}

Result<void> PdfiumDocument::write_image_stamp(FPDF_PAGE page, int index, const Rect& rect_pt,
                                               const StampInfo& info,
                                               std::shared_ptr<const ImageSource> source) {
  if (!source) return make_error(ErrorCode::kUnsupported, "stamp-source");
  if (rect_pt.empty()) return make_error(ErrorCode::kInvalidArgument, "stamp needs rect");
  if (!(info.base_width > 0.0) || !(info.base_height > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "stamp needs a size");
  const detail::PageSpace space = detail::PageSpace::of(page);
  {  // 옛 AP 를 지우고 /Rect 를 먼저 쓴다 — AppendObject 가 만드는 AP 의 BBox 는 그때의 /Rect 다
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, index));
    if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_GetAnnot failed");
    if (!FPDFAnnot_SetAP(annot.get(), FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr))
      return make_error(ErrorCode::kInvalidState, "cannot clear appearance stream");
    if (!set_stamp_rect(annot.get(), space, rect_pt))
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
  }
  // 새 핸들: 옛 핸들은 지운 AP 의 CPDF_Form 을 쥐고 있을 수 있다 (스파이크 S10)
  ScopedAnnotation annot(FPDFPage_GetAnnot(page, index));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_GetAnnot failed");
  ScopedFPDFPageObject obj(FPDFPageObj_NewImageObj(doc_.get()));
  if (!obj) return make_error(ErrorCode::kInvalidState, "FPDFPageObj_NewImageObj failed");
  if (auto filled = fill_image_object(page, obj.get(), *source); !filled) return filled;
  // 매개변수 마크: 다시 연 문서에서 FPDFAnnot_GetObject → 마크로 되읽는다 (스파이크 S12). 정수·ASCII 만
  FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), stamp_mark::kTag);
  const auto [px_w, px_h] = image_source_px(*source);
  const auto scaled = [](double v) {
    return static_cast<int>(std::lround(v * stamp_mark::kScale));
  };
  if (mark == nullptr ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, stamp_mark::kKind,
                                      stamp_mark::kImage) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kAngle,
                                   scaled(info.angle)) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kWidth,
                                   scaled(info.base_width)) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kHeight,
                                   scaled(info.base_height)) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kAlpha,
                                   info.opacity) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kPxW, px_w) ||
      !FPDFPageObjMark_SetIntParam(doc_.get(), obj.get(), mark, stamp_mark::kPxH, px_h)) {
    return make_error(ErrorCode::kInvalidState, "cannot mark stamp image");
  }
  if (!info.name.empty() && !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark,
                                                             stamp_mark::kName, info.name.c_str())) {
    return make_error(ErrorCode::kInvalidState, "cannot mark stamp name");
  }
  // 행렬: 상자 가운데 기준 회전 × 회전 전 크기 — 보이는 쪽 기저(user_matrix_at)라 회전 쪽에서도
  // 화면 기준으로 선다. 이미지 로컬(0..1) → translate(−½,−½) → scale → R(θ) → translate(가운데)
  const Point center_pt{rect_pt.x + rect_pt.w / 2.0, rect_pt.y + rect_pt.h / 2.0};
  const std::array<double, 6> r = rotated_basis(space.user_matrix_at(center_pt), info.angle);
  const double a = r[0] * info.base_width, b = r[1] * info.base_width;
  const double c = r[2] * info.base_height, d = r[3] * info.base_height;
  const Point cu = space.to_user(center_pt);
  const FS_MATRIX matrix{static_cast<float>(a),
                         static_cast<float>(b),
                         static_cast<float>(c),
                         static_cast<float>(d),
                         static_cast<float>(cu.x - 0.5 * a - 0.5 * c),
                         static_cast<float>(cu.y - 0.5 * b - 0.5 * d)};
  if (!FPDFPageObj_SetMatrix(obj.get(), &matrix))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed");
  // 불투명도는 객체의 채움 알파(/ca) 로만 — /CA 를 함께 쓰면 두 번 곱해진다
  if (!FPDFPageObj_SetFillColor(obj.get(), 0, 0, 0, info.opacity))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetFillColor failed");
  if (!FPDFAnnot_AppendObject(annot.get(), obj.get()))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_AppendObject failed");
  (void)obj.release();  // 주석이 소유한다
  ++appearance_rewrites_;  // 옛 AP 스트림·XObject 는 고아 — 저장 때 정리 재작성 (#61)
  (void)set_annot_string(annot.get(), "M", pdf_date_now());
  if (const std::string nm = annot_string(annot.get(), "NM"); !nm.empty()) {
    StampInfo stored = info;
    stored.kind = StampKind::kImage;
    stored.image_width_px = px_w;
    stored.image_height_px = px_h;
    stored.ours = true;
    stored.has_source = true;
    stored.has_appearance = true;
    stored.text.reset();
    stamp_table_[nm] = StampEntry{std::move(stored), std::move(source)};
  }
  return {};
}

Result<std::string> PdfiumDocument::add_stamp(FPDF_PAGE page, const AnnotationSpec& spec) {
  if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "stamp needs rect");
  const bool text = spec.stamp_text.has_value();
  if (text && spec.appearance.empty())
    return make_error(ErrorCode::kInvalidArgument, "stamp needs an appearance");
  if (!text && !spec.stamp_image)
    return make_error(ErrorCode::kInvalidArgument, "stamp needs text or an image");
  const int before = FPDFPage_GetAnnotCount(page);
  ScopedAnnotation annot(FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP));
  if (!annot) return make_error(ErrorCode::kInvalidState, "FPDFPage_CreateAnnot failed");
  const std::string nm = spec.id.empty() ? new_nm() : spec.id;
  const auto fail = [&](Error error) -> Result<std::string> {  // 반만 만든 주석을 남기지 않는다
    annot.reset();
    FPDFPage_RemoveAnnot(page, before);
    stamp_table_.erase(nm);
    return std::unexpected(std::move(error));
  };
  if (!FPDFAnnot_SetFlags(annot.get(), spec.flags))
    return fail(Error{ErrorCode::kInvalidState, "FPDFAnnot_SetFlags failed"});
  if (!set_annot_string(annot.get(), "NM", nm))
    return fail(Error{ErrorCode::kInvalidState, "cannot set /NM"});
  if (!spec.contents.empty() && !set_annot_string(annot.get(), "Contents", spec.contents))
    return fail(Error{ErrorCode::kInvalidState, "cannot set /Contents"});
  if (!spec.author.empty()) (void)set_annot_string(annot.get(), "T", spec.author);
  (void)set_annot_string(annot.get(), "CreationDate", pdf_date_now());
  StampInfo info;
  info.angle = std::isfinite(spec.stamp_angle) ? spec.stamp_angle : 0.0;
  info.base_width = spec.stamp_base_width > 0.0 ? spec.stamp_base_width : spec.rect.w;
  info.base_height = spec.stamp_base_height > 0.0 ? spec.stamp_base_height : spec.rect.h;
  info.opacity = spec.color.a;
  info.ours = true;
  info.has_appearance = true;
  if (text) {
    info.kind = StampKind::kText;
    info.text = *spec.stamp_text;
    info.text->color.a = 255;
    info.name = spec.stamp_text->name;
    info.has_source = false;
    Color color = info.text->color;
    color.a = info.opacity;
    if (auto written = write_text_stamp(page, annot.get(), spec.rect, color, spec.appearance);
        !written) {
      return fail(written.error());
    }
    stamp_table_[nm] = StampEntry{info, nullptr};
    return nm;
  }
  info.kind = StampKind::kImage;
  annot.reset();  // write_image_stamp 이 index 로 제 핸들을 연다
  if (auto written = write_image_stamp(page, before, spec.rect, info, spec.stamp_image); !written) {
    FPDFPage_RemoveAnnot(page, before);
    stamp_table_.erase(nm);
    return std::unexpected(written.error());
  }
  return nm;
}

Result<StampState> PdfiumDocument::stamp_info(int page_index, std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  auto state = stamp_annot_info_of(found->annot.get(), space);
  if (!state) return make_error(ErrorCode::kInvalidArgument, "not a stamp");
  return *state;
}

Result<std::string> PdfiumDocument::set_stamp(int page_index, std::string_view id,
                                              const StampUpdate& update) {
  PdfiumLibrary::assert_current_thread();
  if ((update.angle && !std::isfinite(*update.angle)) ||
      (update.rect && (update.rect->empty() || !std::isfinite(update.rect->x) ||
                       !std::isfinite(update.rect->y)))) {
    return make_error(ErrorCode::kInvalidArgument, "invalid stamp update");
  }
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  const auto cur = stamp_annot_info_of(annot, space);
  if (!cur) return make_error(ErrorCode::kInvalidArgument, "not a stamp");
  // 이름만 있는(/AP 없는) 도장은 어느 뷰어도 그리지 않는다 — 옮기거나 돌릴 모양이 없다
  if (!cur->info.has_appearance) return make_error(ErrorCode::kUnsupported, "stamp-no-appearance");
  const bool restyle = update.angle || update.opacity || update.color;
  if (restyle && !cur->info.ours) return make_error(ErrorCode::kUnsupported, "foreign-stamp");
  if (update.color && cur->info.kind != StampKind::kText)
    return make_error(ErrorCode::kInvalidArgument, "color is for text stamps");
  auto nm = ensure_nm(annot);
  if (!nm) return std::unexpected(nm.error());
  if (!stamp_table_.contains(*nm)) stamp_table_[*nm] = StampEntry{cur->info, nullptr};
  StampInfo next = cur->info;
  if (update.angle) next.angle = *update.angle;
  if (update.opacity) next.opacity = *update.opacity;
  if (update.color && next.text) {
    next.text->color = *update.color;
    next.text->color.a = 255;
  }
  // 새 경계: 회전 전 크기를 각도만큼 돌린 상자. rect 가 오면 그 크기에 맞춰 회전 전 크기를 비례해
  // 바꾸되 비율은 고정(1% 넘게 어긋나면 거절 — PDFKit 은 BBox 를 균등 맞춤으로 그린다)
  Rect rect = cur->rect;
  auto [bw, bh] = stamp_rotated_size(next.base_width, next.base_height, next.angle);
  if (!(bw > 0.0) || !(bh > 0.0)) return make_error(ErrorCode::kInvalidState, "stamp has no size");
  if (update.rect) {
    const double k = update.rect->w / bw;
    if (std::abs(update.rect->h / (bh * k) - 1.0) > 0.01)
      return make_error(ErrorCode::kInvalidArgument, "stamp-aspect");
    next.base_width *= k;
    next.base_height *= k;
    rect = *update.rect;
  } else if (update.angle) {
    const Point center{cur->rect.x + cur->rect.w / 2.0, cur->rect.y + cur->rect.h / 2.0};
    rect = Rect{center.x - bw / 2.0, center.y - bh / 2.0, bw, bh};
  }
  if (!restyle) {  // 옮기기·크기: /Rect 만 — AP 는 그대로, 렌더가 BBox → Rect 로 맞춘다
    if (!set_stamp_rect(annot, space, rect))
      return make_error(ErrorCode::kInvalidState, "FPDFAnnot_SetRect failed");
    (void)set_annot_string(annot, "M", pdf_date_now());
    stamp_table_[*nm].info = next;
    return *nm;
  }
  if (next.kind == StampKind::kText) {
    if (update.appearance.empty())
      return make_error(ErrorCode::kInvalidArgument, "stamp needs an appearance");
    Color color = next.text ? next.text->color : Color{0, 0, 0, 255};
    color.a = next.opacity;
    // 실패하면 옛 AP 라도 되돌린다 (최선 노력 — /Rect·/C 는 바뀌어 있을 수 있다, Command 가 재동기화)
    const std::string old_ap = annot_appearance(annot);
    if (auto written = write_text_stamp(page->get(), annot, rect, color, update.appearance);
        !written) {
      if (!old_ap.empty()) (void)set_annot_appearance(annot, old_ap);
      return std::unexpected(written.error());
    }
    stamp_table_[*nm].info = next;
    return *nm;
  }
  // 이미지: 소스(표 → JPEG 되읽기)로 같은 주석의 AP 를 다시 만든다
  std::shared_ptr<const ImageSource> source = stamp_table_[*nm].source;
  if (!source) source = stamp_jpeg_source(annot);
  if (!source) return make_error(ErrorCode::kUnsupported, "stamp-source");
  const StampInfo old = cur->info;
  const Rect old_rect = cur->rect;
  const int index = found->index;
  found->annot.reset();  // write_image_stamp 이 index 로 제 핸들을 연다
  if (auto written = write_image_stamp(page->get(), index, rect, next, source); !written) {
    // 옛 매개변수로 되돌려 본다 (최선 노력)
    (void)write_image_stamp(page->get(), index, old_rect, old, source);
    return std::unexpected(written.error());
  }
  return *nm;
}

Result<DocumentStateId> PdfiumDocument::remove_annotation_keeping_state(int page_index,
                                                                        std::string_view id) {
  PdfiumLibrary::assert_current_thread();
  {  // 먼저 있는지 본다 — 없는 주석 때문에 토큰(바이트 사본)을 만들지 않게
    auto page = load_page(page_index);
    if (!page) return std::unexpected(page.error());
    auto found = find_annot(page->get(), id);
    if (!found) return std::unexpected(found.error());
  }
  auto state = capture_state();  // 서명 문서는 거절한다
  if (!state) return std::unexpected(state.error());
  if (auto removed = remove_annotation(page_index, id); !removed) {
    drop_document_state(*state);
    return std::unexpected(removed.error());
  }
  return *state;
}

std::optional<std::vector<StampPlanEntry>> PdfiumDocument::stamp_plan() const {
  PdfiumLibrary::assert_current_thread();
  const bool any_ours = std::any_of(stamp_table_.begin(), stamp_table_.end(),
                                    [](const auto& kv) { return kv.second.info.ours; });
  if (!any_ours) return std::nullopt;
  std::vector<StampPlanEntry> plan;
  std::set<std::string> planned;
  const int pages = page_count();
  for (int p = 0; p < pages; ++p) {
    // 우리 AP 는 비 const load_page 로만 쓰이므로 건드린 쪽에만 있다 (line_plan 과 같다)
    if (!all_touched_ && !page_touched(p)) continue;
    auto page = load_page(p);  // const 오버로드
    if (!page) continue;
    const int count = std::max(0, FPDFPage_GetAnnotCount(page->get()));
    for (int i = 0; i < count; ++i) {
      ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), i));
      if (!annot || FPDFAnnot_GetSubtype(annot.get()) != FPDF_ANNOT_STAMP) continue;
      const std::string nm = annot_string(annot.get(), "NM");
      if (nm.empty()) continue;
      const auto it = stamp_table_.find(nm);
      if (it == stamp_table_.end() || !it->second.info.ours) continue;
      planned.insert(nm);
      if (it->second.info.name.empty()) continue;
      plan.push_back(StampPlanEntry{p, nm, it->second.info.name});
    }
  }
  // 지금 문서에 없는 우리 도장(상태 토큰 복원·쪽 삭제)은 표에서 뺀다. 건드리지 않은 쪽은 열지
  // 않았으므로 그 쪽의 항목은 둔다 — 열 때는 표가 비어 있어 거기 있을 수 없다
  if (all_touched_) {
    std::erase_if(stamp_table_, [&](const auto& kv) {
      return kv.second.info.ours && !planned.contains(kv.first);
    });
  }
  if (plan.empty()) return std::nullopt;
  return plan;
}

// ---------------------------------------------------------------- 텍스트 객체 (#45)

Result<TextObjectsResult> PdfiumDocument::add_text_objects(int page_index,
                                                           const TextObjectsSpec& spec) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  return add_text_objects_to(page->get(), spec);
}

// 같은 쪽 핸들 안에서 넣는다 (FPDF_LoadPage 는 호출마다 새 객체 목록을 만들어 다른 핸들의 변경을
// 보지 못한다, #65)
Result<TextObjectsResult> PdfiumDocument::add_text_objects_to(FPDF_PAGE raw_page,
                                                              const TextObjectsSpec& spec) {
  if (spec.lines.empty()) return make_error(ErrorCode::kInvalidArgument, "no text lines");
  // 여러 쪽이 함께 쓰는 서브셋 (#260) — 있으면 그것
  const EmbeddedFontSpec& font_spec = spec.shared_font ? *spec.shared_font : spec.font;
  if (font_spec.key.empty() || font_spec.ttf.empty())
    return make_error(ErrorCode::kInvalidArgument, "font spec incomplete");
  if (!spec.ids.empty() && spec.ids.size() != spec.lines.size())
    return make_error(ErrorCode::kInvalidArgument, "ids/lines mismatch");
  for (const auto& line : spec.lines) {
    if (line.cids.empty()) return make_error(ErrorCode::kInvalidArgument, "empty line");
    if (!(line.font_size > 0.0))
      return make_error(ErrorCode::kInvalidArgument, "font size must be positive");
  }
  struct PageRef {
    FPDF_PAGE raw;
    FPDF_PAGE get() const { return raw; }
  } page_ref{raw_page};
  const PageRef* page = &page_ref;
  // 폰트: 같은 서브셋은 문서당 한 번만 임베딩한다 (두 번 로드 = 두 번 임베딩, #43)
  FPDF_FONT font = nullptr;
  if (auto it = fonts_.find(font_spec.key); it != fonts_.end()) {
    font = it->second.font.get();
  } else {
    ScopedFont loaded(FPDFText_LoadCidType2Font(
        doc_.get(), font_spec.ttf.data(), static_cast<uint32_t>(font_spec.ttf.size()),
        font_spec.to_unicode_cmap.c_str(), font_spec.cid_to_gid.data(),
        static_cast<uint32_t>(font_spec.cid_to_gid.size())));
    if (!loaded) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadCidType2Font failed");
    font = loaded.get();
    const bool cff = font_spec.ttf.size() >= 4 && std::memcmp(font_spec.ttf.data(), "OTTO", 4) == 0;
    if (cff) cff_keys_.insert(font_spec.key);
    fonts_.emplace(font_spec.key, LoadedFont{std::move(loaded), cff});
  }
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  std::vector<std::string> ids;
  const std::string box = spec.box.empty() ? new_box_id() : spec.box;
  std::vector<FPDF_PAGEOBJECT> inserted;  // 소유권은 쪽에 있다 (보상 때 Remove+Destroy)
  const auto fail = [&](const char* what) -> Result<TextObjectsResult> {
    for (FPDF_PAGEOBJECT obj : inserted) {
      if (FPDFPage_RemoveObject(page->get(), obj)) FPDFPageObj_Destroy(obj);
    }
    if (!inserted.empty()) (void)FPDFPage_GenerateContent(page->get());
    return make_error(ErrorCode::kInvalidState, what);
  };
  for (std::size_t i = 0; i < spec.lines.size(); ++i) {
    const TextLineSpec& line = spec.lines[i];
    ScopedFPDFPageObject obj(
        FPDFPageObj_CreateTextObj(doc_.get(), font, static_cast<float>(line.font_size)));
    if (!obj) return fail("FPDFPageObj_CreateTextObj failed");
    if (!FPDFText_SetCharcodes(obj.get(), line.cids.data(), line.cids.size()))
      return fail("FPDFText_SetCharcodes failed");
    // 알파: OnPdf 텍스트 상자는 늘 255, 꾸밈 워터마크(#260)는 불투명도 — PDFium 이 ExtGState /ca 로
    if (!FPDFPageObj_SetFillColor(obj.get(), line.color.r, line.color.g, line.color.b,
                                  line.color.a))
      return fail("FPDFPageObj_SetFillColor failed");
    const auto m = rotated_basis(space.user_matrix_at(line.origin), line.angle);
    const FS_MATRIX matrix{static_cast<float>(m[0]), static_cast<float>(m[1]),
                           static_cast<float>(m[2]), static_cast<float>(m[3]),
                           static_cast<float>(m[4]), static_cast<float>(m[5])};
    if (!FPDFPageObj_SetMatrix(obj.get(), &matrix)) return fail("FPDFPageObj_SetMatrix failed");
    const std::string id = spec.ids.empty() ? new_text_id() : spec.ids[i];
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
    if (mark == nullptr) return fail("FPDFPageObj_AddMark failed");
    if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", id.c_str()))
      return fail("cannot set mark id");
    if (spec.decoration) {  // 쪽 꾸밈 (#260): 상자가 아니다
      const DecorationMark& deco = *spec.decoration;
      const std::string role = i < deco.roles.size() ? deco.roles[i] : std::string();
      if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "deco", deco.set.c_str()) ||
          !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "role", role.c_str()))
        return fail("cannot set decoration mark");
      if (i == 0 && !deco.config.empty() &&
          !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "config",
                                        reinterpret_cast<const unsigned char*>(deco.config.data()),
                                        static_cast<unsigned long>(deco.config.size())))
        return fail("cannot set decoration config");
      FPDF_PAGEOBJECT raw = obj.release();
      FPDFPage_InsertObject(page->get(), raw);  // 소유권 이전
      inserted.push_back(raw);
      ids.push_back(id);
      continue;
    }
    if (spec.write_box &&
        !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "box", box.c_str()))
      return fail("cannot set mark box");
    if (spec.write_box && !line.text.empty() &&
        !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "text",
                                      reinterpret_cast<const unsigned char*>(line.text.data()),
                                      static_cast<unsigned long>(line.text.size()))) {
      return fail("cannot set mark text");
    }
    if (spec.write_box && i == 0 && spec.width > 0.0) {
      const std::string width = format_points(spec.width);
      if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "width", width.c_str()))
        return fail("cannot set mark width");
    }
    if (spec.write_box && i == 0 && spec.align != ParagraphAlign::kLeft &&
        (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "align",
                                         align_mark(spec.align)) ||
         !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "px",
                                         format_points(spec.first_offset).c_str())))
      return fail("cannot set mark align");
    if (spec.write_box && i == 0 && std::abs(spec.letter_spacing) > 1e-6 &&
        !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ls",
                                        format_points(spec.letter_spacing).c_str())) {
      return fail("cannot set mark ls");
    }
    if (spec.write_box && i == 0 && !spec.box_text.empty() &&
        !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "box_text",
                                      reinterpret_cast<const unsigned char*>(spec.box_text.data()),
                                      static_cast<unsigned long>(spec.box_text.size()))) {
      return fail("cannot set mark box_text");
    }
    FPDF_PAGEOBJECT raw = obj.release();
    FPDFPage_InsertObject(page->get(), raw);  // 소유권 이전
    inserted.push_back(raw);
    ids.push_back(id);
  }
  if (!FPDFPage_GenerateContent(page->get())) return fail("FPDFPage_GenerateContent failed");
  return TextObjectsResult{std::move(ids), box};
}

Result<void> PdfiumDocument::remove_text_objects(int page_index,
                                                 const std::vector<std::string>& ids) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (ids.empty()) return make_error(ErrorCode::kInvalidArgument, "no ids");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  // 전부 찾은 뒤에만 지운다 (부분 삭제 방지)
  std::vector<FPDF_PAGEOBJECT> found;
  const int count = FPDFPage_CountObjects(page->get());
  std::vector<std::string> unique_ids(
      ids);  // 중복 id 는 한 번만 (두 번째 RemoveObject 가 실패해 반만 지우지 않게, 리뷰 I11)
  std::sort(unique_ids.begin(), unique_ids.end());
  unique_ids.erase(std::unique(unique_ids.begin(), unique_ids.end()), unique_ids.end());
  for (const std::string& id : unique_ids) {
    FPDF_PAGEOBJECT hit = nullptr;
    for (int i = count - 1; i >= 0 && hit == nullptr; --i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
      if (obj != nullptr && text_object_id_of(obj) == id) hit = obj;
    }
    if (hit == nullptr)
      return make_error(ErrorCode::kInvalidArgument, "text object not found: " + id);
    found.push_back(hit);
  }
  for (FPDF_PAGEOBJECT obj : found) {
    if (!FPDFPage_RemoveObject(page->get(), obj))
      return make_error(ErrorCode::kInvalidState, "FPDFPage_RemoveObject failed");
    FPDFPageObj_Destroy(obj);
  }
  if (!FPDFPage_GenerateContent(page->get()))
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  return {};
}

Result<std::vector<TextObjectInfo>> PdfiumDocument::text_objects(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  std::vector<TextObjectInfo> out;
  const int page_rotation = FPDFPage_GetRotation(page->get());
  ScopedTextPage text_page;  // 옛 객체(원문 블롭 없음)의 글자 추출에만 연다
  const int count = FPDFPage_CountObjects(page->get());
  for (int i = 0; i < count; ++i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
    if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
    FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
    std::string id = mark_string(mark, "id");
    if (id.empty()) continue;
    if (!mark_string(mark, "deco").empty()) continue;  // 쪽 꾸밈(#260)은 상자가 아니다
    TextObjectInfo info;
    info.box = mark_string(mark, "box");
    if (info.box.empty()) info.box = id;  // #47 이전 객체: 줄 하나가 상자 하나
    info.text = mark_blob(mark, "text");
    info.box_text = mark_blob(mark, "box_text");
    if (const std::string width = mark_string(mark, "width"); !width.empty())
      info.width = parse_points(width);
    info.original_font = mark_string(mark, "ofont") == "1";
    if (const std::string ls = mark_string(mark, "ls"); !ls.empty())
      info.letter_spacing = parse_points(ls);
    if (const std::string run = mark_string(mark, "run"); !run.empty())
      info.run = std::atoi(run.c_str());
    info.paragraph = mark_string(mark, "para") == "1";
    info.align = align_of(mark_string(mark, "align"));
    if (const std::string px = mark_string(mark, "px"); !px.empty() && !info.paragraph)
      info.first_offset = parse_points(px);
    if (FPDF_FONT font = FPDFTextObj_GetFont(obj); font != nullptr) {
      const std::size_t n = FPDFFont_GetBaseFontName(font, nullptr, 0);
      if (n > 0) {
        std::string name(n, '\0');
        FPDFFont_GetBaseFontName(font, name.data(), n);
        if (!name.empty() && name.back() == '\0') name.pop_back();
        info.font_subset = name.size() > 7 && name[6] == '+';
        if (info.font_subset) name.erase(0, 7);  // 서브셋 태그
        info.font_name = std::move(name);
      }
    }
    if (info.text.empty()) {
      if (!text_page) text_page.reset(FPDFText_LoadPage(page->get()));
      if (text_page) {
        const unsigned long chars =
            FPDFTextObj_GetText(obj, text_page.get(), nullptr, 0);  // 바이트 수 (NUL 포함)
        if (chars > 2) {
          std::vector<unsigned char> buffer(chars);
          FPDFTextObj_GetText(obj, text_page.get(), reinterpret_cast<FPDF_WCHAR*>(buffer.data()),
                              chars);
          info.text = detail::utf16le_to_utf8(buffer.data(), chars);
        }
      }
    }
    info.id = std::move(id);
    info.index = i;
    float size = 0;
    if (FPDFTextObj_GetFontSize(obj, &size)) info.font_size = size;
    unsigned r = 0, g = 0, b = 0, a = 255;
    if (FPDFPageObj_GetFillColor(obj, &r, &g, &b, &a)) {
      info.color = {static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                    static_cast<std::uint8_t>(b), static_cast<std::uint8_t>(a)};
    }
    FS_MATRIX m{};
    if (FPDFPageObj_GetMatrix(obj, &m)) {
      info.baseline_origin = space.to_pt(m.e, m.f);
      // 제자리 편집기 (#342): 쪽 회전·행렬 회전이 없을 때만 화면에서 가로
      info.upright = page_rotation == 0 && std::abs(m.b) < 1e-6f && std::abs(m.c) < 1e-6f &&
                     m.a > 0 && m.d > 0;
      // 유효 크기 (#141): ofont 상자는 원본 행렬을 복사하므로 `Tf` 크기에 세로 배율을 곱해야 화면
      // 크기다 (text_lines 의 eff_size 와 같은 규칙). 예: `/F1 1 Tf` + `Tm 12 0 0 12` → 12
      const double vy = std::hypot(static_cast<double>(m.c), static_cast<double>(m.d));
      if (vy > 0.0) info.font_size *= vy;
    }
    float left = 0, bottom = 0, right = 0, top = 0;
    if (FPDFPageObj_GetBounds(obj, &left, &bottom, &right, &top))
      info.bbox = space.to_rect(left, right, bottom, top);
    out.push_back(std::move(info));
  }
  return out;
}

Result<void> PdfiumDocument::move_page_objects(int page_index, const std::vector<std::string>& ids,
                                               Point delta_pt) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (ids.empty()) return make_error(ErrorCode::kInvalidArgument, "no ids");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  std::vector<FPDF_PAGEOBJECT> found;
  std::vector<std::string> unique_ids(ids);
  std::sort(unique_ids.begin(), unique_ids.end());
  unique_ids.erase(std::unique(unique_ids.begin(), unique_ids.end()), unique_ids.end());
  for (const std::string& id : unique_ids) {
    FPDF_PAGEOBJECT hit = find_page_object(page->get(), id).first;
    if (hit == nullptr)
      return make_error(ErrorCode::kInvalidArgument, "page object not found: " + id);
    found.push_back(hit);
  }
  // 쪽 포인트 Δ → 사용자 좌표 Δ: 기저 (a,b) = +x 1pt, (c,d) = 위쪽(−y) 1pt. 쪽 안에서 기저는
  // 일정하다
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  const auto basis = space.user_matrix_at({0.0, 0.0});
  const double du = basis[0] * delta_pt.x - basis[2] * delta_pt.y;
  const double dv = basis[1] * delta_pt.x - basis[3] * delta_pt.y;
  std::vector<std::pair<FPDF_PAGEOBJECT, FS_MATRIX>> moved;  // 중간 실패 시 되돌린다
  const auto fail = [&](const char* what) -> Result<void> {
    for (auto& [obj, original] : moved) (void)FPDFPageObj_SetMatrix(obj, &original);
    if (!moved.empty()) (void)FPDFPage_GenerateContent(page->get());
    return make_error(ErrorCode::kInvalidState, what);
  };
  for (FPDF_PAGEOBJECT obj : found) {
    FS_MATRIX m{};
    if (!FPDFPageObj_GetMatrix(obj, &m)) return fail("FPDFPageObj_GetMatrix failed");
    const FS_MATRIX original = m;
    m.e += static_cast<float>(du);
    m.f += static_cast<float>(dv);
    if (!FPDFPageObj_SetMatrix(obj, &m)) return fail("FPDFPageObj_SetMatrix failed");
    moved.emplace_back(obj, original);
  }
  if (!FPDFPage_GenerateContent(page->get())) return fail("FPDFPage_GenerateContent failed");
  return {};
}

// ---------------------------------------------------------------- 이미지·쪽 객체 일반 (#49)

Result<std::string> PdfiumDocument::add_image_object(int page_index, const ImageSpec& spec) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (!(spec.rect.w > 0.0) || !(spec.rect.h > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "image rect must be positive");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  ScopedFPDFPageObject obj(FPDFPageObj_NewImageObj(doc_.get()));
  if (!obj) return make_error(ErrorCode::kInvalidState, "FPDFPageObj_NewImageObj failed");
  FPDF_PAGE raw_page = page->get();
  if (auto filled = fill_image_object(raw_page, obj.get(), spec.source); !filled)
    return std::unexpected(filled.error());
  const detail::PageSpace space = detail::PageSpace::of(raw_page);
  const FS_MATRIX matrix = image_matrix_for(space, spec.rect);
  if (!FPDFPageObj_SetMatrix(obj.get(), &matrix))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed");
  const std::string id = spec.id.empty() ? make_onpdf_id("onpdf-image-") : spec.id;
  FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
  if (mark == nullptr ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", id.c_str()) ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "kind", "image")) {
    return make_error(ErrorCode::kInvalidState, "cannot set image mark");
  }
  FPDF_PAGEOBJECT inserted = obj.release();
  FPDFPage_InsertObject(raw_page, inserted);  // 소유권 이전
  if (!FPDFPage_GenerateContent(raw_page)) {
    if (FPDFPage_RemoveObject(raw_page, inserted)) FPDFPageObj_Destroy(inserted);
    (void)FPDFPage_GenerateContent(raw_page);
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  }
  return id;
}

Result<std::vector<PageObjectInfo>> PdfiumDocument::page_objects(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto texts = text_objects(page_index);
  if (!texts) return std::unexpected(texts.error());
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  std::vector<PageObjectInfo> out;
  for (auto& t : *texts) {
    PageObjectInfo info;
    info.kind = ObjectKind::kText;
    info.id = t.id;
    info.marked = true;
    info.index = t.index;
    info.bbox = t.bbox;
    info.text = std::move(t);
    out.push_back(std::move(info));
  }
  const int count = FPDFPage_CountObjects(page->get());
  for (int i = 0; i < count; ++i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
    if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) continue;
    PageObjectInfo info;
    info.kind = ObjectKind::kImage;
    info.index = i;
    info.id = text_object_id_of(obj);
    info.marked = !info.id.empty();
    if (!info.marked) info.id = std::string(kObjIndexPrefix) + std::to_string(i);
    unsigned int pw = 0, ph = 0;
    if (FPDFImageObj_GetImagePixelSize(obj, &pw, &ph)) {
      info.pixel_width = static_cast<int>(pw);
      info.pixel_height = static_cast<int>(ph);
    }
    info.filter = image_filter_of(obj);
    float left = 0, bottom = 0, right = 0, top = 0;
    if (FPDFPageObj_GetBounds(obj, &left, &bottom, &right, &top))
      info.bbox = space.to_rect(left, right, bottom, top);
    out.push_back(std::move(info));
  }
  std::sort(out.begin(), out.end(),
            [](const PageObjectInfo& a, const PageObjectInfo& b) { return a.index < b.index; });
  return out;
}

Result<std::string> PdfiumDocument::mark_object(int page_index, std::string_view id) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (!id.starts_with(kObjIndexPrefix)) return std::string(id);  // 이미 마크 id
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto [obj, index] = find_page_object(page->get(), id);
  if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) {
    return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
  }
  if (std::string existing = text_object_id_of(obj); !existing.empty()) return existing;
  const std::string new_id = make_onpdf_id("onpdf-image-");
  FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj, "OnPdf");
  if (mark == nullptr ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj, mark, "id", new_id.c_str()) ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj, mark, "kind", "image")) {
    return make_error(ErrorCode::kInvalidState, "cannot mark image");
  }
  if (!FPDFPage_GenerateContent(page->get()))
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  return new_id;
}

Result<void> PdfiumDocument::set_object_rect(int page_index, std::string_view id, Rect rect_pt) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (!(rect_pt.w > 0.0) || !(rect_pt.h > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "rect must be positive");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  FPDF_PAGEOBJECT obj = find_page_object(page->get(), id).first;
  if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) {
    return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
  }
  FS_MATRIX original{};
  if (!FPDFPageObj_GetMatrix(obj, &original))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_GetMatrix failed");
  float l = 0, b = 0, r = 0, t = 0;
  if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_GetBounds failed");
  // 기존 행렬에 "현재 bbox → 새 bbox" 축척을 덧붙인다: 다른 프로그램 이미지의 회전·뒤집기가 남고,
  // 취소(이전 사각형으로 다시 축척)가 원래 행렬로 돌아온다 (리뷰 W2). 회전 쪽도 사용자 좌표에서
  // bbox 는 축 정렬이다
  const auto target =
      detail::PageSpace::of(page->get()).user_rect_of(rect_pt);  // {left, bottom, right, top}
  const double sx = (r - l) > 1e-6 ? (target[2] - target[0]) / (r - l) : 0.0;
  const double sy = (t - b) > 1e-6 ? (target[3] - target[1]) / (t - b) : 0.0;
  if (!(sx > 0.0) || !(sy > 0.0))
    return make_error(ErrorCode::kInvalidState, "image has an empty bounding box");
  const FS_MATRIX matrix{static_cast<float>(original.a * sx),
                         static_cast<float>(original.b * sy),
                         static_cast<float>(original.c * sx),
                         static_cast<float>(original.d * sy),
                         static_cast<float>((original.e - l) * sx + target[0]),
                         static_cast<float>((original.f - b) * sy + target[1])};
  if (!FPDFPageObj_SetMatrix(obj, &matrix))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed");
  if (!FPDFPage_GenerateContent(page->get())) {
    (void)FPDFPageObj_SetMatrix(obj, &original);
    (void)FPDFPage_GenerateContent(page->get());
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  }
  return {};
}

Result<void> PdfiumDocument::rotate_object(int page_index, std::string_view id, int quarter_turns,
                                           Point delta_pt) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  FPDF_PAGEOBJECT obj = find_marked_image(page->get(), id);
  if (obj == nullptr)
    return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
  FS_MATRIX original{};
  float l = 0, b = 0, r = 0, t = 0;
  if (!FPDFPageObj_GetMatrix(obj, &original) || !FPDFPageObj_GetBounds(obj, &l, &b, &r, &t))
    return make_error(ErrorCode::kInvalidState, "cannot read the image placement");
  // 사용자 좌표에서 돌린다: 쪽 회전은 방향(시계·반시계)을 바꾸지 않는다
  const double cx = (static_cast<double>(l) + r) / 2.0, cy = (static_cast<double>(b) + t) / 2.0;
  double m[6] = {original.a, original.b, original.c, original.d, original.e - cx, original.f - cy};
  for (int k = 0; k < ((quarter_turns % 4) + 4) % 4; ++k) {  // (x, y) → (y, −x)
    for (int i = 0; i < 6; i += 2) {
      const double x = m[i], y = m[i + 1];
      m[i] = y;
      m[i + 1] = -x;
    }
  }
  const auto basis = detail::PageSpace::of(page->get()).user_matrix_at({0.0, 0.0});
  const double du = basis[0] * delta_pt.x - basis[2] * delta_pt.y;
  const double dv = basis[1] * delta_pt.x - basis[3] * delta_pt.y;
  // 자리는 1/10000 pt 로 맞춘다 — float 오차가 쌓여 되돌린 그림의 가장자리가 1px 달라지지 않게
  const auto snapped = [](double v) { return static_cast<float>(std::round(v * 1e4) / 1e4); };
  const FS_MATRIX turned{static_cast<float>(m[0]), static_cast<float>(m[1]),
                         static_cast<float>(m[2]), static_cast<float>(m[3]),
                         snapped(m[4] + cx + du),  snapped(m[5] + cy + dv)};
  if (!FPDFPageObj_SetMatrix(obj, &turned))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed");
  if (!FPDFPage_GenerateContent(page->get())) {
    (void)FPDFPageObj_SetMatrix(obj, &original);
    (void)FPDFPage_GenerateContent(page->get());
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  }
  return {};
}

Result<DocumentStateId> PdfiumDocument::replace_image_object(int page_index, std::string_view id,
                                                             const ImageSource& source) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto [old_obj, index] = find_page_object(page->get(), id);
  if (old_obj == nullptr || find_marked_image(page->get(), id) != old_obj)
    return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
  FS_MATRIX frame{};
  if (!FPDFPageObj_GetMatrix(old_obj, &frame))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_GetMatrix failed");
  ScopedFPDFPageObject obj(FPDFPageObj_NewImageObj(doc_.get()));
  if (!obj) return make_error(ErrorCode::kInvalidState, "FPDFPageObj_NewImageObj failed");
  if (auto filled = fill_image_object(page->get(), obj.get(), source); !filled)
    return std::unexpected(filled.error());
  unsigned int pw = 0, ph = 0;
  const double fw = std::hypot(frame.a, frame.b), fh = std::hypot(frame.c, frame.d);
  if (!FPDFImageObj_GetImagePixelSize(obj.get(), &pw, &ph) || pw == 0 || ph == 0 || !(fw > 0.0) ||
      !(fh > 0.0))
    return make_error(ErrorCode::kInvalidState, "image has an empty frame");
  // 이미지 공간(단위 정사각형)에서 비율을 맞춘 뒤 옛 틀의 행렬을 곱한다 → 회전·뒤집기가 남는다
  const double scale = std::min(fw / pw, fh / ph);
  const double fx = pw * scale / fw, fy = ph * scale / fh;
  const double ox = (1.0 - fx) / 2.0, oy = (1.0 - fy) / 2.0;
  const FS_MATRIX matrix{static_cast<float>(fx * frame.a),
                         static_cast<float>(fx * frame.b),
                         static_cast<float>(fy * frame.c),
                         static_cast<float>(fy * frame.d),
                         static_cast<float>(ox * frame.a + oy * frame.c + frame.e),
                         static_cast<float>(ox * frame.b + oy * frame.d + frame.f)};
  const std::string object_id(id);
  FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
  if (!FPDFPageObj_SetMatrix(obj.get(), &matrix) || mark == nullptr ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", object_id.c_str()) ||
      !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "kind", "image"))
    return make_error(ErrorCode::kInvalidState, "cannot prepare the new image");
  auto before = capture_state();
  if (!before) return std::unexpected(before.error());
  const auto fail = [&](const char* what) -> Result<DocumentStateId> {
    drop_document_state(*before);
    return make_error(ErrorCode::kInvalidState, what);
  };
  // 토큰을 만드는 동안 떼어 둔 객체를 쪽에 넣었다 뺐다 — 새 핸들로 다시 찾는다
  page = load_page(page_index);
  if (!page) return fail("cannot reload the page");
  std::tie(old_obj, index) = find_page_object(page->get(), id);
  if (old_obj == nullptr) return fail("image not found");
  // 끼운 객체는 다음 객체(= 옛 이미지)의 스트림에 쓰인다 → 원본 콘텐츠는 재생성되지 않는다
  FPDF_PAGEOBJECT inserted = obj.get();
  if (!FPDFPage_InsertObjectAtIndex(page->get(), inserted, static_cast<std::size_t>(index)))
    return fail("FPDFPage_InsertObjectAtIndex failed");
  (void)obj.release();
  if (!FPDFPage_RemoveObject(page->get(), old_obj)) {
    if (FPDFPage_RemoveObject(page->get(), inserted)) FPDFPageObj_Destroy(inserted);
    return fail("FPDFPage_RemoveObject failed");
  }
  FPDFPageObj_Destroy(old_obj);
  if (!FPDFPage_GenerateContent(page->get())) {
    page->reset();
    (void)restore_document_state(*before);
    return fail("FPDFPage_GenerateContent failed");
  }
  return *before;
}

Result<ReorderResult> PdfiumDocument::reorder_object(int page_index, std::string_view id,
                                                     ObjectOrder order) {
  PdfiumLibrary::assert_current_thread();
  if (signature_count() > 0)
    return make_error(ErrorCode::kUnsupported, "signed document: content cannot be rewritten");
  if (hazard_for(page_index) != nullptr)
    return make_error(ErrorCode::kUnsupported, "page cannot be rendered");
  struct Placement {
    Rect bbox;
    int objects = 0;
  };
  const auto placement = [&]() -> Result<Placement> {
    auto page = load_page(page_index);
    if (!page) return std::unexpected(page.error());
    FPDF_PAGEOBJECT obj = find_marked_image(page->get(), id);
    float l = 0, b = 0, r = 0, t = 0;
    if (obj == nullptr || !FPDFPageObj_GetBounds(obj, &l, &b, &r, &t))
      return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
    return Placement{detail::PageSpace::of(page->get()).to_rect(l, r, b, t),
                     FPDFPage_CountObjects(page->get())};
  };
  if (auto found = placement(); !found) return std::unexpected(found.error());
  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  const auto fail = [&](Error error) -> Result<ReorderResult> {
    (void)unpark_detached(*parked);
    return std::unexpected(std::move(error));
  };
  RenderOptions render;
  render.scale = 1.0f;
  render.render_annotations = false;
  auto before = placement();
  if (!before) return fail(before.error());
  auto before_render = render_page(page_index, render);
  if (!before_render) return fail(before_render.error());
  auto pre = save_to_memory();
  if (!pre) return fail(pre.error());
  auto report = QpdfTools::reorder_content_stream(*pre, password_, page_index, id,
                                                  order == ObjectOrder::kToFront);
  if (!report) return fail(report.error());
  if (!report->refusal.empty()) {
    return fail(Error{ErrorCode::kUnsupported, report->refusal == "already"
                                                   ? std::string(kOrderUnchanged)
                                                   : "cannot reorder: " + report->refusal});
  }
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced)
    return fail(replaced.error());  // 옛 문서가 그대로 살아 있다
  const auto rollback = [&](Error error) -> Result<ReorderResult> {
    (void)replace_bytes(*pre);
    return fail(std::move(error));
  };
  auto after = placement();
  if (!after) return rollback(after.error());
  auto after_render = render_page(page_index, render);
  if (!after_render) return rollback(after_render.error());
  const Rect& p = before->bbox;
  const Rect& n = after->bbox;
  constexpr double kTolerance = 0.05;
  const bool same_place = std::abs(p.x - n.x) <= kTolerance && std::abs(p.y - n.y) <= kTolerance &&
                          std::abs(p.w - n.w) <= kTolerance && std::abs(p.h - n.h) <= kTolerance;
  if (!same_place || before->objects != after->objects ||
      !same_outside(*before_render, *after_render, static_cast<int>(std::floor(p.x)) - 2,
                    static_cast<int>(std::floor(p.y)) - 2,
                    static_cast<int>(std::ceil(p.right())) + 2,
                    static_cast<int>(std::ceil(p.bottom())) + 2))
    return rollback(Error{ErrorCode::kUnsupported, "cannot reorder: other content changed"});
  ReorderResult result;
  result.hidden = order == ObjectOrder::kToBack && image_hidden(page_index, id, n);
  if (auto unparked = unpark_detached(*parked); !unparked) return rollback(unparked.error());
  result.before = store_state(*pre);
  return result;
}

// 이미지를 켠 그림과 끈 그림이 같은가 (이미지 자리만, 문서는 바꾸지 않는다). 모르면 false
bool PdfiumDocument::image_hidden(int page_index, std::string_view id, const Rect& bbox) const {
  auto page = load_page(page_index);
  if (!page) return false;
  FPDF_PAGEOBJECT obj = find_marked_image(page->get(), id);
  if (obj == nullptr || !(bbox.w > 0.0) || !(bbox.h > 0.0)) return false;
  constexpr double kMaxPixels = 4e6;
  const double scale = std::min(1.0, std::sqrt(kMaxPixels / (bbox.w * bbox.h)));
  const int w = std::max(1, static_cast<int>(std::ceil(bbox.w * scale)));
  const int h = std::max(1, static_cast<int>(std::ceil(bbox.h * scale)));
  const auto draw = [&]() -> ScopedFPDFBitmap {
    ScopedFPDFBitmap bitmap(FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRx, nullptr, 0));
    if (!bitmap || !FPDFBitmap_FillRect(bitmap.get(), 0, 0, w, h, 0xFFFFFFFF)) return {};
    FPDF_RenderPageBitmap(bitmap.get(), page->get(), -static_cast<int>(bbox.x * scale),
                          -static_cast<int>(bbox.y * scale),
                          static_cast<int>(FPDF_GetPageWidthF(page->get()) * scale),
                          static_cast<int>(FPDF_GetPageHeightF(page->get()) * scale), 0, 0);
    return bitmap;
  };
  const ScopedFPDFBitmap with = draw();
  if (!with || !FPDFPageObj_SetIsActive(obj, false)) return false;
  const ScopedFPDFBitmap without = draw();
  (void)FPDFPageObj_SetIsActive(obj, true);
  if (!without) return false;
  const int stride = FPDFBitmap_GetStride(with.get());
  const auto* a = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(with.get()));
  const auto* b = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(without.get()));
  if (a == nullptr || b == nullptr || FPDFBitmap_GetStride(without.get()) != stride) return false;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const std::ptrdiff_t at = static_cast<std::ptrdiff_t>(y) * stride + x * 4;
      if (!std::equal(a + at, a + at + 3, b + at)) return false;
    }
  }
  return true;
}

Result<ImageSource> PdfiumDocument::extract_image(int page_index, std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  FPDF_PAGEOBJECT obj = find_page_object(page->get(), id).first;
  if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE)
    return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
  if (!edit_permissions().extract)  // 앱도 막지만 엔진에서 한 번 더 (리뷰 I2)
    return make_error(ErrorCode::kPermissionDenied, "copying is not allowed");
  // JPEG 2000 은 이 프로세스에서 풀지 않는다: 손상된 것은 PDFium 디코더가 CHECK 로 죽는다(#125) —
  // 렌더는 자식 프로세스지만 이 워커는 편집 상태를 갖고 있다 (리뷰 W1)
  for (int f = 0; f < FPDFImageObj_GetImageFilterCount(obj); ++f) {
    const unsigned long len = FPDFImageObj_GetImageFilter(obj, f, nullptr, 0);
    std::string name(len, '\0');
    if (len > 1 && FPDFImageObj_GetImageFilter(obj, f, name.data(), len) == len &&
        name.starts_with("JPXDecode"))
      return make_error(ErrorCode::kUnsupported, "JPEG 2000 images are not exported");
  }
  unsigned int pw = 0, ph = 0;
  if (!FPDFImageObj_GetImagePixelSize(obj, &pw, &ph) || pw == 0 || ph == 0)
    return make_error(ErrorCode::kInvalidFormat, "image has no pixels");
  if (static_cast<std::int64_t>(pw) * ph > kMaxImagePixels)
    return make_error(ErrorCode::kInvalidArgument, "image is too large");
  // 원래 픽셀 크기로 놓고 그린다 (투명도 포함). 이 쪽 핸들에서만 바뀌고 콘텐츠는 쓰지 않는다
  const FS_MATRIX pixels{static_cast<float>(pw), 0, 0, static_cast<float>(ph), 0, 0};
  if (!FPDFPageObj_SetMatrix(obj, &pixels))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed");
  ScopedFPDFBitmap bitmap(FPDFImageObj_GetRenderedBitmap(doc_.get(), page->get(), obj));
  if (!bitmap) return make_error(ErrorCode::kInvalidFormat, "image cannot be decoded");
  const int w = FPDFBitmap_GetWidth(bitmap.get()), h = FPDFBitmap_GetHeight(bitmap.get());
  const int stride = FPDFBitmap_GetStride(bitmap.get());
  const auto* data = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(bitmap.get()));
  if (w <= 0 || h <= 0 || data == nullptr || FPDFBitmap_GetFormat(bitmap.get()) != FPDFBitmap_BGRA)
    return make_error(ErrorCode::kInvalidFormat, "unexpected image bitmap");
  ImagePixels out;
  out.width = w;
  out.height = h;
  out.bgra.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
  bool opaque = true;
  for (int y = 0; y < h; ++y) {
    std::uint8_t* row =
        out.bgra.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4;
    std::memcpy(row, data + static_cast<std::ptrdiff_t>(y) * stride,
                static_cast<std::size_t>(w) * 4);
    for (int x = 0; x < w; ++x) opaque = opaque && row[x * 4 + 3] == 255;
  }
  // 원본 JPEG 바이트는 RGB·회색만: CMYK JPEG 은 PDF 와 이미지 앱의 색 해석이 달라질 수 있다 (리뷰
  // I3)
  FPDF_IMAGEOBJ_METADATA meta{};
  const bool plain_colors = FPDFImageObj_GetImageMetadata(obj, page->get(), &meta) &&
                            (meta.colorspace == FPDF_COLORSPACE_DEVICERGB ||
                             meta.colorspace == FPDF_COLORSPACE_DEVICEGRAY);
  if (opaque && plain_colors && FPDFImageObj_GetImageFilterCount(obj) == 1 &&
      image_filter_of(obj) == "DCTDecode") {
    JpegBytes jpeg;
    jpeg.width = static_cast<int>(pw);
    jpeg.height = static_cast<int>(ph);
    const unsigned long size = FPDFImageObj_GetImageDataRaw(obj, nullptr, 0);
    jpeg.bytes.resize(size);
    if (size > 2 && FPDFImageObj_GetImageDataRaw(obj, jpeg.bytes.data(), size) == size &&
        jpeg.bytes[0] == 0xFF && jpeg.bytes[1] == 0xD8)
      return jpeg;
  }
  return out;
}

Result<DetachedId> PdfiumDocument::detach_objects(int page_index,
                                                  const std::vector<std::string>& ids) {
  PdfiumLibrary::assert_current_thread();
  note_regenerated(page_index);  // 자간 재적용 후보 (#87) — 실패해도 settle 은 멱등이다
  if (ids.empty()) return make_error(ErrorCode::kInvalidArgument, "no ids");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  std::vector<std::pair<int, FPDF_PAGEOBJECT>> found;
  const auto find_all = [&]() -> Result<void> {
    found.clear();
    for (const std::string& id : ids) {
      auto [obj, index] = find_page_object(page->get(), id);
      if (obj == nullptr)
        return make_error(ErrorCode::kInvalidArgument, "page object not found: " + id);
      if (std::none_of(found.begin(), found.end(), [&](const auto& f) { return f.second == obj; }))
        found.emplace_back(index, obj);
    }
    return {};
  };
  if (auto all = find_all(); !all) return std::unexpected(all.error());
  // 원본 콘텐츠 뒤에 깔린 이미지(#331)가 있으면 객체를 보관하지 않는다: 떼어 낸 객체는 옛 스트림
  // 번호를 기억해, 다시 붙이면 그 번호가 된 원본 스트림을 PDFium 이 다시 쓴다(손실) → 토큰으로 취소
  const int total = FPDFPage_CountObjects(page->get());
  int last_foreign = -1;
  for (int i = total - 1; i >= 0 && last_foreign < 0; --i)
    if (onpdf_mark_of(FPDFPage_GetObject(page->get(), i)) == nullptr) last_foreign = i;
  const bool behind = std::any_of(found.begin(), found.end(), [&](const auto& f) {
    return f.first < last_foreign && onpdf_mark_of(f.second) != nullptr &&
           FPDFPageObj_GetType(f.second) == FPDF_PAGEOBJ_IMAGE;
  });
  DocumentStateId state = 0;
  if (behind) {
    auto captured = capture_state();
    if (!captured) return std::unexpected(captured.error());
    state = *captured;
    page = load_page(page_index);  // 토큰을 만드는 동안 쪽 콘텐츠가 바뀌었다 돌아왔다
    auto all = page ? find_all() : Result<void>(std::unexpected(page.error()));
    if (!all) {
      drop_document_state(state);
      return std::unexpected(all.error());
    }
  }
  // 뒤에서부터 떼어 앞 객체의 index 가 흔들리지 않게 한다
  std::sort(found.begin(), found.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  Detached detached;
  detached.page = page_index;
  for (auto& [index, obj] : found) {
    if (!FPDFPage_RemoveObject(page->get(), obj)) {
      // 보상: 이미 뗀 것을 원래 자리에 되돌린다 (index 오름차순)
      for (auto it = detached.objects.rbegin(); it != detached.objects.rend(); ++it) {
        (void)FPDFPage_InsertObjectAtIndex(page->get(), it->second.release(),
                                           static_cast<std::size_t>(it->first));
      }
      (void)FPDFPage_GenerateContent(page->get());
      if (state != 0) drop_document_state(state);
      return make_error(ErrorCode::kInvalidState, "FPDFPage_RemoveObject failed");
    }
    if (text_object_id_of(obj).empty())
      detached.foreign = true;  // 마크 없음: 다시 열기 뒤 찾을 수 없다 (#65)
    detached.objects.emplace_back(index, ScopedFPDFPageObject(obj));
  }
  std::reverse(detached.objects.begin(), detached.objects.end());  // index 오름차순
  if (!FPDFPage_GenerateContent(page->get())) {
    for (auto& [index, obj] : detached.objects) {
      (void)FPDFPage_InsertObjectAtIndex(page->get(), obj.release(),
                                         static_cast<std::size_t>(index));
    }
    (void)FPDFPage_GenerateContent(page->get());
    if (state != 0) drop_document_state(state);
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  }
  if (state != 0) {
    detached.objects.clear();
    detached.foreign = false;
    detached.state = state;
  }
  const DetachedId token = next_detached_++;
  detached_.emplace(token, std::move(detached));
  return token;
}

Result<void> PdfiumDocument::reattach_objects(DetachedId id) {
  PdfiumLibrary::assert_current_thread();
  auto it = detached_.find(id);
  if (it == detached_.end())
    return make_error(ErrorCode::kInvalidArgument, "unknown detached objects");
  if (it->second.lost)
    return make_error(ErrorCode::kInvalidState, "object lost by undo of a line edit");  // #65 C1
  note_regenerated(it->second.page);                                                    // #87
  if (const DocumentStateId state = it->second.state; state != 0) {                     // (#331)
    if (auto restored = restore_document_state(state); !restored)
      return std::unexpected(restored.error());
    drop_document_state(state);
    detached_.erase(id);
    return {};
  }
  auto page = load_page(it->second.page);
  if (!page) return std::unexpected(page.error());
  std::vector<FPDF_PAGEOBJECT> inserted;
  for (auto& [index, obj] :
       it->second.objects) {  // index 오름차순: 앞 것부터 넣어야 원래 자리가 맞는다
    const int count = FPDFPage_CountObjects(page->get());
    const std::size_t at = static_cast<std::size_t>(std::min(index, count));
    FPDF_PAGEOBJECT raw = obj.get();
    if (!FPDFPage_InsertObjectAtIndex(page->get(), raw, at)) {
      for (FPDF_PAGEOBJECT done : inserted)
        (void)FPDFPage_RemoveObject(page->get(), done);  // 보관 상태로 되돌림
      return make_error(ErrorCode::kInvalidState, "FPDFPage_InsertObjectAtIndex failed");
    }
    inserted.push_back(raw);
  }
  for (auto& [index, obj] : it->second.objects) (void)obj.release();  // 소유권은 쪽으로
  detached_.erase(it);
  if (!FPDFPage_GenerateContent(page->get()))
    return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  return {};
}

void PdfiumDocument::remap_detached_pages(const std::vector<int>& new_index_of_old) {
  // 쪽 번호가 바뀌고 삽입한 쪽의 주석은 모른다 → 다음 AP 확인은 전부 (#223)
  ap_pending_.clear();
  ap_unknown_ = ApUnknown::kAll;
  scanned_missing_ap_.reset();  // 바이트의 쪽 번호와 다르다 (#415)
  scanned_freetexts_.reset();   // (#390) NM 없는 상자의 (쪽, index) 열쇠가 어긋난다
  scanned_lines_.reset();       // (#391) 같은 이유 — 표(NM)는 그대로
  spacing_pending_.clear();     // 쪽 번호가 바뀐다 — 구조 편집은 콘텐츠를 재생성하지 않는다 (#87)
  spacing_widths_.clear();
  spacing_failed_pages_.clear();
  const auto remap = [&](int old) -> int {
    if (old < 0 || old >= static_cast<int>(new_index_of_old.size())) return -1;
    return new_index_of_old[static_cast<std::size_t>(old)];
  };
  for (auto& [id, d] : detached_) {
    const int now = remap(d.page);
    if (d.state != 0) {  // 토큰 복원은 문서 전체를 되돌린다 — 쪽이 지워졌다 돌아와도 된다 (#331)
      if (now >= 0) d.page = now;
    } else if (now < 0) {  // 쪽이 지워졌다: 되돌릴 자리가 없다 (쪽 삭제 취소는 스냅샷에서 새 쪽을
                           // 만들므로
      // 이 객체와 무관)
      d.objects.clear();
      d.lost = true;
    } else {
      d.page = now;
    }
  }
  std::unordered_map<int, std::unordered_set<std::string>> moved;
  for (auto& [page, marks] : dropped_marks_) {
    const int now = remap(page);
    if (now >= 0) moved[now].insert(marks.begin(), marks.end());
  }
  dropped_marks_ = std::move(moved);
  // 리댁션 영역도 쪽을 따라간다 (#207)
  std::map<int, std::vector<Rect>> moved_regions;
  for (auto& [page, rects] : redacted_regions_) {
    const int now = remap(page);
    if (now >= 0) moved_regions[now] = std::move(rects);
  }
  redacted_regions_ = std::move(moved_regions);
  // 렌더 위험 판정도 쪽을 따라간다 (#121). 지워진 쪽의 것은 버린다
  if (hazards_) {
    std::unordered_map<int, RenderHazard> kept;
    for (auto& [page, hazard] : *hazards_) {
      const int now = remap(page);
      if (now < 0) continue;
      hazard.page = now;
      kept.emplace(now, std::move(hazard));
    }
    hazards_ = std::move(kept);
  }
}

void PdfiumDocument::drop_detached(DetachedId id) noexcept {
  auto it = detached_.find(id);
  if (it == detached_.end()) return;
  for (auto& [index, obj] : it->second.objects) {
    if (const std::string mark = text_object_id_of(obj.get()); !mark.empty())
      dropped_marks_[it->second.page].insert(mark);
  }
  if (it->second.state != 0) drop_document_state(it->second.state);
  detached_.erase(it);
}

Result<void> PdfiumDocument::set_annotation_contents(int page_index, std::string_view id,
                                                     std::string_view utf8) {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto found = find_annot(page->get(), id);
  if (!found) return std::unexpected(found.error());
  FPDF_ANNOTATION annot = found->annot.get();
  if (FPDFAnnot_GetSubtype(annot) == FPDF_ANNOT_FREETEXT)  // (#390) 글은 AP 와 함께 바뀐다
    return make_error(ErrorCode::kUnsupported, "use set_freetext");
  if (auto nm = ensure_nm(annot); !nm) return std::unexpected(nm.error());
  if (!set_annot_string(annot, "Contents", std::string(utf8)))
    return make_error(ErrorCode::kInvalidState, "cannot set /Contents");
  (void)set_annot_string(annot, "M", pdf_date_now());
  return {};
}

namespace {

// FPDF_FILEWRITE → std::ofstream. PDFium 이 WriteBlock 을 여러 번 부른다
struct FileWriter : FPDF_FILEWRITE {
  std::ofstream* out = nullptr;
  static int write_block(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    auto* writer = static_cast<FileWriter*>(self);
    writer->out->write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    return writer->out->good() ? 1 : 0;
  }
};

}  // namespace

std::vector<std::string> PdfiumDocument::cff_font_keys() const {
  std::vector<std::string> keys(cff_keys_.begin(), cff_keys_.end());
  std::sort(keys.begin(), keys.end());
  return keys;
}

bool PdfiumDocument::has_unreferenced_fonts() const {
  PdfiumLibrary::assert_current_thread();
  if (fonts_.empty()) return false;
  // FPDFText_LoadCidType2Font 와 FPDFPageObj_CreateTextObj 는 같은 CPDF_Font 를 공유하므로 핸들
  // 포인터로 대조한다. OnPdf 텍스트는 쪽 직속 객체뿐이라 Form XObject 안은 보지 않는다
  std::unordered_set<FPDF_FONT> unused;
  for (const auto& [key, loaded] : fonts_) unused.insert(loaded.font.get());
  const int pages = page_count();
  for (int i = 0; i < pages && !unused.empty(); ++i) {
    auto page = load_page(i);
    if (!page) return false;
    const int n = FPDFPage_CountObjects(page->get());
    for (int k = 0; k < n && !unused.empty(); ++k) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), k);
      if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
      if (FPDF_FONT font = FPDFTextObj_GetFont(obj); font != nullptr) unused.erase(font);
    }
  }
  return !unused.empty();
}

Result<void> PdfiumDocument::save_to(const std::filesystem::path& path, bool incremental) const {
  PdfiumLibrary::assert_current_thread();
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return make_error(ErrorCode::kIoError, "cannot create: " + path_to_utf8(path));
  FileWriter writer{};
  writer.version = 1;
  writer.WriteBlock = &FileWriter::write_block;
  writer.out = &out;
  if (auto prepared = prepare_for_save(); !prepared) return prepared;
  const FPDF_DWORD flags = incremental ? FPDF_INCREMENTAL : FPDF_NO_INCREMENTAL;
  const bool ok = FPDF_SaveAsCopy(doc_.get(), &writer, flags) != 0;
  out.flush();
  if (!ok || !out.good()) {
    return make_error(ErrorCode::kIoError, "write failed: " + path_to_utf8(path));
  }
  out.close();
  if (out.fail()) return make_error(ErrorCode::kIoError, "close failed: " + path_to_utf8(path));
  return {};
}

int PdfiumDocument::signature_count() const {
  PdfiumLibrary::assert_current_thread();
  if (signature_count_) return *signature_count_;
  // PDFium: 최상위 /Fields 의 서명 칸 수(빈 칸 포함) 가운데 값(/V 의 /Contents)이 있는 것
  const int raw = std::max(0, FPDF_GetSignatureCount(doc_.get()));
  int with_value = 0;
  for (int i = 0; i < raw; ++i) {
    FPDF_SIGNATURE signature = FPDF_GetSignatureObject(doc_.get(), i);  // 문서 소유, 해제 없음
    if (signature != nullptr && FPDFSignatureObj_GetContents(signature, nullptr, 0) > 0)
      ++with_value;
  }
  // qpdf: 중첩 필드·/Perms 까지 본다. 못 열면 원시 개수 — 서명 문서를 놓치면 비증분 저장이
  // 서명을 깨뜨리므로 보수적으로. 열기(open_on_worker)는 이것을 맨 먼저 부르므로 그 한 파싱이
  // 렌더 위험·소유자 암호·목차·건강·AP 쪽 캐시도 채운다 (#415)
  scan_bytes();
  signature_count_ = signature_scan_ ? std::max(signature_scan_->preserved(), with_value) : raw;
  return *signature_count_;
}

EditPermissions PdfiumDocument::edit_permissions() const {
  PdfiumLibrary::assert_current_thread();
  return permissions_of(doc_.get());
}

DocumentMetadata PdfiumDocument::metadata() const {
  PdfiumLibrary::assert_current_thread();
  DocumentMetadata out;
  const auto text = [&](const char* key) -> std::string {
    const unsigned long bytes = FPDF_GetMetaText(doc_.get(), key, nullptr, 0);
    if (bytes <= 2) return {};  // UTF-16LE 끝 NUL 만
    std::vector<unsigned char> buffer(bytes);
    if (FPDF_GetMetaText(doc_.get(), key, buffer.data(), bytes) != bytes) return {};
    std::string utf8 = detail::utf16le_to_utf8(buffer.data(), bytes - 2);
    for (char& c : utf8)  // 줄바꿈·제어 문자는 한 줄 표시용 공백으로
      if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return utf8;
  };
  out.title = text("Title");
  out.author = text("Author");
  out.subject = text("Subject");
  out.creator = text("Creator");
  out.producer = text("Producer");
  int version = 0;
  if (FPDF_GetFileVersion(doc_.get(), &version) && version > 0) out.pdf_version = version;
  return out;
}

SecurityInfo PdfiumDocument::security_info() const {
  PdfiumLibrary::assert_current_thread();
  SecurityInfo info;
  info.revision = FPDF_GetSecurityHandlerRevision(doc_.get());  // 암호화되지 않았으면 -1
  info.encrypted = info.revision >= 0;
  if (!info.encrypted) return info;
  // 소유자 판정은 qpdf(#185): PDFium 은 소유자로 열면 모든 권한 비트(0xFFFFFFFC)를 주지만, 권한을
  // 전부 허용한 문서를 사용자 암호로 열어도 같은 값이라 권한 암호가 따로 있어도 구별하지 못한다.
  // 열 때는 서명 판정의 파싱이 채워 두고, 없으면 그 한 파싱을 지금 한다 (#415). qpdf 가 못 열면
  // PDFium 폴백
  if (!owner_checked_) scan_bytes();
  const auto granted = SecurityPermissions::from_bits(
      static_cast<std::uint32_t>(FPDF_GetDocPermissions(doc_.get())));
  info.owner_access = owner_matched_ ? *owner_matched_ : granted.all();
  info.user_permissions = SecurityPermissions::from_bits(
      static_cast<std::uint32_t>(FPDF_GetDocUserPermissions(doc_.get())));
  info.requires_open_password = !load_document(data_, "");
  return info;
}

EditPermissions PdfiumDocument::permissions_of(FPDF_DOCUMENT doc) {
  // 소유자 암호로 열었거나 암호화되지 않았으면 모든 비트가 켜져 있다
  const unsigned long p = FPDF_GetDocPermissions(doc);
  const auto bit = [p](int n) { return (p & (1UL << (n - 1))) != 0; };
  const int revision = FPDF_GetSecurityHandlerRevision(doc);  // 암호화되지 않았으면 -1
  EditPermissions permissions;
  permissions.extract = bit(5);
  permissions.modify_contents = bit(4);
  permissions.annotate = bit(6);
  permissions.fill_forms = bit(6) || (revision >= 3 && bit(9));
  permissions.assemble = revision >= 3 ? bit(11) : bit(4);
  return permissions;
}

void PdfiumDocument::note_touched(int page_index) const {
  block_read_page();
  mark_touched(page_index);
}

void PdfiumDocument::mark_touched(int page_index) const {
  ensure_page_ids();
  if (page_index >= 0 && page_index < static_cast<int>(page_ids_.size()))
    touched_pages_.insert(page_ids_[static_cast<std::size_t>(page_index)]);
}

bool PdfiumDocument::page_touched(int page_index) const {
  if (all_touched_) return true;
  ensure_page_ids();
  return page_index >= 0 && page_index < static_cast<int>(page_ids_.size()) &&
         touched_pages_.contains(page_ids_[static_cast<std::size_t>(page_index)]);
}

Result<ScopedPage> PdfiumDocument::load_page(int page_index) {
  note_touched(page_index);
  return std::as_const(*this).load_page(page_index);
}

Result<ScopedPage> PdfiumDocument::load_page(int page_index) const {
  if (page_index < 0 || page_index >= page_count()) {
    return make_error(ErrorCode::kPageNotFound,
                      "page index out of range: " + std::to_string(page_index));
  }
  ScopedPage page(FPDF_LoadPage(doc_.get(), page_index));
  if (!page) {
    return std::unexpected(last_pdfium_error("FPDF_LoadPage failed"));
  }
  return page;
}

// ---- 읽은 쪽 (#471) ----

void PdfiumDocument::drop_read_page() const noexcept {
  read_page_.reset();
  read_render_.reset();
  read_page_index_ = -1;
}

void PdfiumDocument::block_read_page() const noexcept {
  drop_read_page();
  read_page_blocked_ = true;
}

void PdfiumDocument::allow_read_page() const noexcept {
  read_page_blocked_ = false;
}

Result<std::shared_ptr<detail::ReadPage>> PdfiumDocument::read_page(int page_index) const {
  if (read_page_ != nullptr && read_page_index_ == page_index) return read_page_;
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto out = std::make_shared<detail::ReadPage>(std::move(*page));
  if (!read_page_blocked_) {
    if (read_page_index_ != page_index) drop_read_page();
    read_page_ = out;
    read_page_index_ = page_index;
  }
  return out;
}

Result<void> PdfiumDocument::warm_page_edit(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  if (read_page_blocked_ || hazard_for(page_index) != nullptr) return {};
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  (void)(*page)->analysis();
  auto bitmap = verify_render(page_index);
  if (!bitmap) return std::unexpected(bitmap.error());
  return {};
}

Result<std::shared_ptr<const Bitmap>> PdfiumDocument::verify_render(int page_index) const {
  if (read_render_ != nullptr && read_page_index_ == page_index) return read_render_;
  if (!read_page_blocked_) (void)read_page(page_index);  // 렌더가 이 쪽을 쓴다
  RenderOptions options;  // 주석은 그리지 않는다 — 글·그림 수술은 주석을 바꾸지 않는다
  options.scale = 1.0f;
  options.render_annotations = false;
  auto bitmap = render_page(page_index, options);
  if (!bitmap) return std::unexpected(bitmap.error());
  auto out = std::make_shared<const Bitmap>(std::move(*bitmap));
  if (!read_page_blocked_ && read_page_index_ == page_index) read_render_ = out;
  return out;
}

namespace {
constexpr std::int64_t kMaxRenderPageObjects = 600'000;  // 보관한 쪽의 객체 수 합 (#375)
}

void PdfiumDocument::set_render_page_cache(int capacity) {
  PdfiumLibrary::assert_current_thread();
  render_page_capacity_ = static_cast<std::size_t>(std::max(0, capacity));
  if (render_pages_.size() > render_page_capacity_) render_pages_.resize(render_page_capacity_);
}

namespace {

// ---- 어두운 종이 (#479): 그림 사각형 ----
constexpr int kMaxFormDepth = 8;

using Affine = std::array<double, 6>;  // PDF 행 벡터 규약 [a b c d e f]

Affine then(const Affine& m, const Affine& n) {  // m 다음 n
  return {m[0] * n[0] + m[1] * n[2],        m[0] * n[1] + m[1] * n[3],
          m[2] * n[0] + m[3] * n[2],        m[2] * n[1] + m[3] * n[3],
          m[4] * n[0] + m[5] * n[2] + n[4], m[4] * n[1] + m[5] * n[3] + n[5]};
}

bool holds_image(FPDF_PAGEOBJECT obj, int depth) {
  const int type = FPDFPageObj_GetType(obj);
  if (type == FPDF_PAGEOBJ_IMAGE) return true;
  if (type != FPDF_PAGEOBJ_FORM || depth >= kMaxFormDepth) return false;
  const int n = FPDFFormObj_CountObjects(obj);
  for (int i = 0; i < n; ++i) {
    FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(obj, static_cast<unsigned long>(i));
    if (child != nullptr && holds_image(child, depth + 1)) return true;
  }
  return false;
}

// to_page = 이 객체 좌표(Form 안이면 Form 공간) → 쪽 사용자 좌표
void collect_images(FPDF_PAGEOBJECT obj, const Affine& to_page, int depth,
                    const detail::PageSpace& space, std::vector<Rect>& out) {
  const int type = FPDFPageObj_GetType(obj);
  if (type == FPDF_PAGEOBJ_IMAGE) {
    float l = 0, b = 0, r = 0, t = 0;
    if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) return;
    double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
    for (const auto& [x, y] : {std::pair<double, double>{l, b}, {r, b}, {l, t}, {r, t}}) {
      const double ux = to_page[0] * x + to_page[2] * y + to_page[4];
      const double uy = to_page[1] * x + to_page[3] * y + to_page[5];
      x0 = std::min(x0, ux), x1 = std::max(x1, ux), y0 = std::min(y0, uy), y1 = std::max(y1, uy);
    }
    if (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1))
      out.push_back(space.to_rect(x0, x1, y0, y1));
    return;
  }
  if (type != FPDF_PAGEOBJ_FORM || depth >= kMaxFormDepth) return;
  // Form 안 객체의 GetBounds 는 Form 공간이다 — Form 행렬을 곱해 바깥으로
  Affine inner = to_page;
  FS_MATRIX m{};
  if (FPDFPageObj_GetMatrix(obj, &m)) inner = then({m.a, m.b, m.c, m.d, m.e, m.f}, to_page);
  const int n = FPDFFormObj_CountObjects(obj);
  for (int i = 0; i < n; ++i) {
    FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(obj, static_cast<unsigned long>(i));
    if (child != nullptr) collect_images(child, inner, depth + 1, space, out);
  }
}

// 쪽 직속 그림 + Form 안 그림 + 그림이 든 주석 AP 의 /Rect (AP 행렬은 공개 API 로 못 읽는다 —
// 이미지 도장은 /Rect 가 곧 그림). 쪽 포인트. 객체 수를 못 읽으면 빈 목록(쪽 전체 변환)
std::vector<Rect> collect_image_rects(FPDF_PAGE page) {
  std::vector<Rect> out;
  const detail::PageSpace space = detail::PageSpace::of(page);
  const Affine identity{1, 0, 0, 1, 0, 0};
  const int n = FPDFPage_CountObjects(page);
  for (int i = 0; i < n; ++i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
    if (obj != nullptr) collect_images(obj, identity, 0, space, out);
  }
  const int annots = FPDFPage_GetAnnotCount(page);
  for (int i = 0; i < annots; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (!annot) continue;
    // 그려지지 않는 주석(숨김 — 답글 숨김 #417 포함)은 빈자리에 밝은 사각형만 남긴다
    if ((FPDFAnnot_GetFlags(annot.get()) & (FPDF_ANNOT_FLAG_HIDDEN | FPDF_ANNOT_FLAG_NOVIEW)) != 0)
      continue;
    const int count = FPDFAnnot_GetObjectCount(annot.get());
    bool image = false;
    for (int k = 0; k < count && !image; ++k) {
      FPDF_PAGEOBJECT obj = FPDFAnnot_GetObject(annot.get(), k);
      image = obj != nullptr && holds_image(obj, 0);
    }
    FS_RECTF r{};
    if (image && FPDFAnnot_GetRect(annot.get(), &r))
      out.push_back(space.to_rect(r.left, r.right, r.bottom, r.top));
  }
  return out;
}

// 쪽 포인트 사각형 → 비트맵 px (origin = 비트맵 왼쪽 위의 쪽 px 자리). 바깥으로 반올림 — 그림
// 가장자리의 보간 픽셀까지 원래 색. 비트맵(width × height)과 겹치지 않는 것은 버린다 — 변환이
// 줄마다 사각형을 훑으므로 그림 많은 쪽의 타일에서 남은 것만 센다
std::vector<image::PixelRect> to_pixel_rects(const std::vector<Rect>& rects, double scale,
                                             double origin_x, double origin_y, int width,
                                             int height) {
  std::vector<image::PixelRect> out;
  const auto px = [](double v) {
    return static_cast<int>(std::clamp(v, -1.0e9, 1.0e9));
  };
  for (const Rect& r : rects) {
    const image::PixelRect p{px(std::floor(r.x * scale - origin_x)),
                             px(std::floor(r.y * scale - origin_y)),
                             px(std::ceil((r.x + r.w) * scale - origin_x)),
                             px(std::ceil((r.y + r.h) * scale - origin_y))};
    if (p.x1 <= 0 || p.y1 <= 0 || p.x0 >= width || p.y0 >= height) continue;
    out.push_back(p);
  }
  return out;
}

}  // namespace

const std::vector<Rect>& PdfiumDocument::render_image_rects(int page_index, FPDF_PAGE page,
                                                            std::vector<Rect>& scratch) const {
  if (!render_pages_.empty() && render_pages_.front().index == page_index &&
      render_pages_.front().page.get() == page) {
    auto& cached = render_pages_.front().image_rects;
    if (!cached) cached = collect_image_rects(page);
    return *cached;
  }
  scratch = collect_image_rects(page);
  return scratch;
}

Result<FPDF_PAGE> PdfiumDocument::page_for_render(int page_index, ScopedPage& owned,
                                                  bool hide_replies) const {
  // 렌더 전용 문서(#417): 답글 Hidden 을 영구로 — 저장하지 않으므로 되돌릴 필요가 없고, 핸들마다 한
  // 번만
  const bool hide_permanently = hide_replies && render_only_;
  const auto it = std::find_if(render_pages_.begin(), render_pages_.end(),
                               [&](const RenderPage& p) { return p.index == page_index; });
  if (it != render_pages_.end()) {
    std::rotate(render_pages_.begin(), it, it + 1);  // 방금 쓴 쪽을 맨 앞으로
    RenderPage& front = render_pages_.front();
    if (hide_permanently && !front.replies_hidden) {
      (void)hide_replies_on(front.page.get(), reply_links_);
      front.replies_hidden = true;
    }
    return front.page.get();
  }
  if (!hide_permanently && read_page_ != nullptr && read_page_index_ == page_index)
    return read_page_->get();  // 이미 읽은 쪽 (#471)
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  if (hide_permanently) (void)hide_replies_on(page->get(), reply_links_);
  if (render_page_capacity_ == 0) {
    owned = std::move(*page);
    return owned.get();
  }
  if (render_pages_.size() >= render_page_capacity_)
    render_pages_.resize(render_page_capacity_ - 1);  // 가장 오래 안 쓴 쪽을 닫는다
  const int objects = std::max(0, FPDFPage_CountObjects(page->get()));
  render_pages_.insert(render_pages_.begin(),
                       RenderPage{page_index, objects, hide_permanently, std::move(*page), {}});
  // 해석한 쪽은 객체 수만큼 메모리를 쓴다 (6만 개에 약 15MB). 무거운 쪽이 이어지면 덜 보관한다 —
  // 방금 연 쪽은 늘 남긴다
  std::int64_t total = 0;
  for (std::size_t i = 0; i < render_pages_.size(); ++i) {
    total += render_pages_[i].objects;
    if (i > 0 && total > kMaxRenderPageObjects) {
      render_pages_.resize(i);
      break;
    }
  }
  return render_pages_.front().page.get();
}

Result<PageSize> PdfiumDocument::page_size(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  FS_SIZEF size{};
  if (page_index < 0 || page_index >= page_count() ||
      !FPDF_GetPageSizeByIndexF(doc_.get(), page_index, &size)) {
    return make_error(ErrorCode::kPageNotFound,
                      "page index out of range: " + std::to_string(page_index));
  }
  return PageSize{size.width, size.height};
}

Result<Bitmap> PdfiumDocument::render_page(int page_index, const RenderOptions& options) const {
  PdfiumLibrary::assert_current_thread();
  if (!(options.scale > 0.0f) || !std::isfinite(options.scale)) {
    return make_error(ErrorCode::kInvalidArgument, "scale must be positive");
  }
  if (page_index >= 0 && page_index < page_count()) {
    if (const RenderHazard* h = hazard_for(page_index))
      return make_error(ErrorCode::kRenderRefused, h->detail);  // (#121)
  }
  int rotate = 0;
  switch (options.rotation) {
    case 0:
      rotate = 0;
      break;
    case 90:
      rotate = 1;
      break;
    case 180:
      rotate = 2;
      break;
    case 270:
      rotate = 3;
      break;
    default:
      return make_error(ErrorCode::kInvalidArgument, "rotation must be 0/90/180/270");
  }
  if (options.dark_paper && rotate != 0)  // 화면 타일만 쓴다 — 회전 렌더는 인쇄·썸네일 (#479)
    return make_error(ErrorCode::kInvalidArgument, "dark-paper-rotation");

  ScopedPage owned;  // 핸들 보관을 껐을 때만 쓴다 (#375)
  auto page = page_for_render(page_index, owned, options.hide_replies);
  if (!page) return std::unexpected(page.error());
  // 워커 문서는 렌더 동안만 답글을 숨긴다 (#417). 렌더 전용 문서는 page_for_render 가 영구로 걸었다
  std::optional<ScopedHiddenReplies> hidden_replies;
  if (options.hide_replies && !render_only_) hidden_replies.emplace(*page, reply_links_);

  double page_w = FPDF_GetPageWidthF(*page);
  double page_h = FPDF_GetPageHeightF(*page);
  if (rotate % 2 == 1) {
    std::swap(page_w, page_h);
  }
  const int width = std::max(1, static_cast<int>(std::lround(page_w * options.scale)));
  const int height = std::max(1, static_cast<int>(std::lround(page_h * options.scale)));

  ScopedBitmap bitmap(FPDFBitmap_CreateEx(width, height, FPDFBitmap_BGRA, nullptr, 0));
  if (!bitmap) {
    return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_CreateEx failed");
  }
  FPDFBitmap_FillRect(bitmap.get(), 0, 0, width, height, 0xFFFFFFFF);

  int flags = 0;
  if (options.render_annotations) flags |= FPDF_ANNOT;
  if (options.lcd_text) flags |= FPDF_LCD_TEXT;
  if (options.printing) flags |= FPDF_PRINTING;
  if (options.grayscale) flags |= FPDF_GRAYSCALE;
  FPDF_RenderPageBitmap(bitmap.get(), *page, 0, 0, width, height, rotate, flags);
  if (options.render_annotations)
    draw_form(bitmap.get(), *page, 0, 0, width, height, rotate, flags);  // 위젯 (#51)

  const int stride = FPDFBitmap_GetStride(bitmap.get());
  const auto* buffer = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(bitmap.get()));
  if (buffer == nullptr || stride <= 0) {
    return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_GetBuffer failed");
  }

  Bitmap out;
  out.width = width;
  out.height = height;
  out.stride = width * 4;
  out.pixels.resize(static_cast<std::size_t>(out.stride) * static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    std::memcpy(
        out.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.stride),
        buffer + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
        static_cast<std::size_t>(out.stride));
  }
  if (options.dark_paper) {
    std::vector<Rect> scratch;
    const auto keep = to_pixel_rects(render_image_rects(page_index, *page, scratch),
                                     options.scale, 0.0, 0.0, out.width, out.height);
    image::apply_dark_paper(out, *options.dark_paper, keep);
  }
  return out;
}

Result<Bitmap> PdfiumDocument::render_region(int page_index, const RenderOptions& options,
                                             const Rect& region_px) const {
  PdfiumLibrary::assert_current_thread();
  if (!(options.scale > 0.0f) || !std::isfinite(options.scale)) {
    return make_error(ErrorCode::kInvalidArgument, "scale must be positive");
  }
  const int width = static_cast<int>(std::ceil(region_px.w));
  const int height = static_cast<int>(std::ceil(region_px.h));
  if (width <= 0 || height <= 0) {
    return make_error(ErrorCode::kInvalidArgument, "region must be non-empty");
  }
  if (page_index >= 0 && page_index < page_count()) {
    if (const RenderHazard* h = hazard_for(page_index))
      return make_error(ErrorCode::kRenderRefused, h->detail);  // (#121)
  }
  ScopedPage owned;  // 핸들 보관을 껐을 때만 쓴다 (#375)
  auto page = page_for_render(page_index, owned, options.hide_replies);
  if (!page) return std::unexpected(page.error());
  // 워커 문서는 렌더 동안만 답글을 숨긴다 (#417). 렌더 전용 문서는 page_for_render 가 영구로 걸었다
  std::optional<ScopedHiddenReplies> hidden_replies;
  if (options.hide_replies && !render_only_) hidden_replies.emplace(*page, reply_links_);

  ScopedBitmap bitmap(FPDFBitmap_CreateEx(width, height, FPDFBitmap_BGRA, nullptr, 0));
  if (!bitmap) return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_CreateEx failed");
  FPDFBitmap_FillRect(bitmap.get(), 0, 0, width, height, 0xFFFFFFFF);

  // 매트릭스는 "회전 0, 쪽 크기 그대로 렌더했을 때의 장치 좌표(좌상단 원점)" 에 적용된다.
  // 배율 s 로 키우고 영역 원점이 (0,0) 에 오도록 평행이동.
  const FS_MATRIX matrix{options.scale,
                         0.0f,
                         0.0f,
                         options.scale,
                         static_cast<float>(-region_px.x),
                         static_cast<float>(-region_px.y)};
  const FS_RECTF clip{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)};
  int flags = 0;
  if (options.render_annotations) flags |= FPDF_ANNOT;
  if (options.lcd_text) flags |= FPDF_LCD_TEXT;
  if (options.printing) flags |= FPDF_PRINTING;
  if (options.grayscale) flags |= FPDF_GRAYSCALE;
  FPDF_RenderPageBitmapWithMatrix(bitmap.get(), *page, &matrix, &clip, flags);
  if (options.render_annotations) {
    // 위젯은 행렬을 받지 않는다: 쪽 전체를 그린 장치 평면에서 영역 원점만큼 음수로 시작 (#51
    // 프로브: 전체 렌더와 일치)
    const double page_w = FPDF_GetPageWidthF(*page) * options.scale;
    const double page_h = FPDF_GetPageHeightF(*page) * options.scale;
    draw_form(bitmap.get(), *page, static_cast<int>(std::lround(-region_px.x)),
              static_cast<int>(std::lround(-region_px.y)),
              std::max(1, static_cast<int>(std::lround(page_w))),
              std::max(1, static_cast<int>(std::lround(page_h))), 0, flags);
  }

  const int stride = FPDFBitmap_GetStride(bitmap.get());
  const auto* buffer = static_cast<const std::uint8_t*>(FPDFBitmap_GetBuffer(bitmap.get()));
  if (buffer == nullptr || stride <= 0) {
    return make_error(ErrorCode::kRenderFailed, "FPDFBitmap_GetBuffer failed");
  }
  Bitmap out;
  out.width = width;
  out.height = height;
  out.stride = width * 4;
  out.pixels.resize(static_cast<std::size_t>(out.stride) * static_cast<std::size_t>(height));
  for (int y = 0; y < height; ++y) {
    std::memcpy(
        out.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(out.stride),
        buffer + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
        static_cast<std::size_t>(out.stride));
  }
  if (options.dark_paper) {  // 위젯까지 그린 뒤 (#479)
    std::vector<Rect> scratch;
    const auto keep = to_pixel_rects(render_image_rects(page_index, *page, scratch),
                                     options.scale, region_px.x, region_px.y, out.width,
                                     out.height);
    image::apply_dark_paper(out, *options.dark_paper, keep);
  }
  return out;
}

Result<view::PageTextIndex> PdfiumDocument::load_text(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto text_page = TextPage::load(page->get());
  if (!text_page) return std::unexpected(text_page.error());
  return text_page->extract(doc_.get(), page->get(), page_index);
}

Result<view::Outline> PdfiumDocument::base_outline() const {
  PdfiumLibrary::assert_current_thread();
  view::Outline outline;
  FPDF_DOCUMENT doc = doc_.get();
  const int page_count = FPDF_GetPageCount(doc);

  // 명시적 스택 전위 순회: 프레임은 "아직 처리하지 않은 형제 체인의 다음 노드".
  // 자식 체인 프레임을 위에 쌓아 자식을 형제보다 먼저 처리한다 (재귀 없음 → C++ 스택 깊이와 무관)
  struct Frame {
    FPDF_BOOKMARK next;
    int parent;
    int depth;
  };
  std::vector<Frame> stack;
  std::unordered_set<FPDF_BOOKMARK> visited;
  stack.push_back({FPDFBookmark_GetFirstChild(doc, nullptr), -1, 0});

  while (!stack.empty()) {
    const std::size_t top = stack.size() - 1;
    FPDF_BOOKMARK node = stack[top].next;
    if (node == nullptr) {
      stack.pop_back();
      continue;
    }
    if (!visited.insert(node).second) {
      // 이미 본 북마크: 형제·자식 순환. 이 체인을 끊는다
      outline.cycle_detected = true;
      stack.pop_back();
      continue;
    }
    if (outline.size() >= view::Outline::kMaxItems) {
      outline.truncated = true;
      break;
    }
    const int parent = stack[top].parent;
    const int depth = stack[top].depth;
    stack[top].next = FPDFBookmark_GetNextSibling(doc, node);

    view::OutlineItem item;
    item.id = "s" + std::to_string(outline.size());  // (#256) 원본 전위 순번
    item.depth = depth;
    item.parent = parent;
    item.open = FPDFBookmark_GetCount(node) > 0;
    // 제목: UTF-16LE, 바이트 수(NUL 포함) 반환
    const unsigned long title_bytes = FPDFBookmark_GetTitle(node, nullptr, 0);
    if (title_bytes > 2) {
      std::vector<unsigned char> buf(title_bytes);
      FPDFBookmark_GetTitle(node, buf.data(), title_bytes);
      item.title = detail::utf16le_to_utf8(buf.data(), buf.size());
    }
    // 대상: /Dest 우선, 없으면 액션(GoTo/URI). Launch·RemoteGoTo 는 무시 (보안)
    view::Link link;
    bool has_target = false;
    if (FPDF_DEST dest = FPDFBookmark_GetDest(doc, node); dest != nullptr) {
      has_target = detail::fill_target_lazy(doc, dest, link);
    } else if (FPDF_ACTION action = FPDFBookmark_GetAction(node); action != nullptr) {
      const unsigned long type = FPDFAction_GetType(action);
      if (type == PDFACTION_GOTO) {
        if (FPDF_DEST d = FPDFAction_GetDest(doc, action); d != nullptr)
          has_target = detail::fill_target_lazy(doc, d, link);
      } else if (type == PDFACTION_URI) {
        link.kind = view::LinkKind::kUri;
        link.uri = detail::uri_of(doc, action);
        has_target = !link.uri.empty();
      }
    }
    if (has_target) {
      if (link.kind == view::LinkKind::kPage && link.user_location && link.page < page_count) {
        // 근사 쪽 포인트 y: 쪽을 열지 않고 높이로 뒤집기 (회전 없는 쪽에서 정확)
        FS_SIZEF size{};
        if (FPDF_GetPageSizeByIndexF(doc, link.page, &size)) {
          item.approx_y = std::clamp(static_cast<double>(size.height) - link.user_location->y, 0.0,
                                     static_cast<double>(size.height));
        }
      }
      item.target = std::move(link);
    }

    const int index = outline.size();
    outline.items.push_back(std::move(item));
    if (parent < 0) {
      outline.roots.push_back(index);
    } else {
      outline.items[static_cast<std::size_t>(parent)].children.push_back(index);
    }

    if (FPDF_BOOKMARK child = FPDFBookmark_GetFirstChild(doc, node); child != nullptr) {
      if (depth + 1 >= view::Outline::kMaxDepth) {
        outline.truncated = true;
      } else {
        stack.push_back({child, index, depth + 1});
      }
    }
  }
  outline.build_position_index();
  return outline;
}

// ---------------------------------------------------------------- 쪽 꾸밈 (#260)

Result<std::vector<DecorationObjectInfo>> PdfiumDocument::page_decorations(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  std::vector<DecorationObjectInfo> out;
  const int count = FPDFPage_CountObjects(page->get());
  for (int i = 0; i < count; ++i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
    // 글 꾸밈은 텍스트 객체, 이미지 워터마크(#268)는 공유 Form 을 참조하는 Form 객체
    if (obj == nullptr || (FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT &&
                           FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_FORM))
      continue;
    FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
    DecorationObjectInfo info;
    info.set = mark_string(mark, "deco");
    if (info.set.empty()) continue;
    info.id = mark_string(mark, "id");
    info.role = mark_string(mark, "role");
    info.config = mark_blob(mark, "config");
    if (!info.id.empty()) out.push_back(std::move(info));
  }
  return out;
}

Result<std::vector<std::string>> PdfiumDocument::add_decoration_images(
    const DecorationImageSpec& image, const std::vector<DecorationImagePlacement>& placements,
    const DecorationMark& mark) {
  PdfiumLibrary::assert_current_thread();
  if (placements.empty()) return std::vector<std::string>{};
  for (const auto& p : placements) {
    if (!(p.width > 0.0) || !(p.height > 0.0))
      return make_error(ErrorCode::kInvalidArgument, "image size must be positive");
    if (p.page < 0 || p.page >= page_count())
      return make_error(ErrorCode::kPageNotFound, "decoration image page");
  }
  // 1) 이미지 한 장을 담은 임시 문서 (쪽 = 이미지 픽셀 크기 pt, 알파는 여기 — 바깥 알파는 Form 안의
  // /ca 1 이 덮는다, 스파이크 #268)
  int px_w = 0, px_h = 0;
  if (const auto* pixels = std::get_if<ImagePixels>(&image.source)) {
    px_w = pixels->width;
    px_h = pixels->height;
  } else {
    px_w = std::get<JpegBytes>(image.source).width;
    px_h = std::get<JpegBytes>(image.source).height;
  }
  if (px_w <= 0 || px_h <= 0) return make_error(ErrorCode::kInvalidArgument, "empty image");
  ScopedDocument tmp(FPDF_CreateNewDocument());
  if (!tmp) return make_error(ErrorCode::kInvalidState, "FPDF_CreateNewDocument failed");
  {
    ScopedPage tmp_page(FPDFPage_New(tmp.get(), 0, px_w, px_h));
    if (!tmp_page) return make_error(ErrorCode::kInvalidState, "FPDFPage_New failed");
    ScopedFPDFPageObject obj(FPDFPageObj_NewImageObj(tmp.get()));
    if (!obj) return make_error(ErrorCode::kInvalidState, "FPDFPageObj_NewImageObj failed");
    if (auto filled = fill_image_object(tmp_page.get(), obj.get(), image.source); !filled)
      return std::unexpected(filled.error());
    const FS_MATRIX full{static_cast<float>(px_w), 0, 0, static_cast<float>(px_h), 0, 0};
    if (!FPDFPageObj_SetMatrix(obj.get(), &full) ||
        !FPDFPageObj_SetFillColor(obj.get(), 0, 0, 0, image.alpha))
      return make_error(ErrorCode::kInvalidState, "cannot set decoration image state");
    FPDFPage_InsertObject(tmp_page.get(), obj.release());  // 소유권 이전
    if (!FPDFPage_GenerateContent(tmp_page.get()))
      return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
  }
  // 2) Form XObject 하나 → 자리마다 참조 객체
  ScopedXObject xobject(FPDF_NewXObjectFromPage(doc_.get(), tmp.get(), 0));
  if (!xobject) return make_error(ErrorCode::kInvalidState, "FPDF_NewXObjectFromPage failed");
  std::vector<std::string> ids;
  std::vector<std::pair<int, std::string>> inserted;  // 보상용 (쪽, id)
  const auto fail = [&](Error error) -> Result<std::vector<std::string>> {
    for (auto it = inserted.rbegin(); it != inserted.rend(); ++it) {
      auto page = load_page(it->first);
      if (!page) continue;
      if (auto [obj, index] = find_page_object(page->get(), it->second); obj != nullptr) {
        if (FPDFPage_RemoveObject(page->get(), obj)) FPDFPageObj_Destroy(obj);
        (void)FPDFPage_GenerateContent(page->get());
      }
    }
    return std::unexpected(std::move(error));
  };
  for (std::size_t i = 0; i < placements.size(); ++i) {
    const DecorationImagePlacement& p = placements[i];
    note_regenerated(p.page);  // 자간 재적용 후보 (#87)
    auto page = load_page(p.page);
    if (!page) return fail(page.error());
    ScopedFPDFPageObject obj(FPDF_NewFormObjectFromXObject(xobject.get()));
    if (!obj) return fail(Error{ErrorCode::kInvalidState, "FPDF_NewFormObjectFromXObject failed"});
    // Form 공간(이미지 픽셀 pt) → 크기 → 회전 → 보이는 쪽 기저
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    const auto m = rotated_basis(space.user_matrix_at(p.origin), p.angle);
    const double sx = p.width / px_w, sy = p.height / px_h;
    const FS_MATRIX matrix{static_cast<float>(sx * m[0]), static_cast<float>(sx * m[1]),
                           static_cast<float>(sy * m[2]), static_cast<float>(sy * m[3]),
                           static_cast<float>(m[4]),      static_cast<float>(m[5])};
    if (!FPDFPageObj_SetMatrix(obj.get(), &matrix))
      return fail(Error{ErrorCode::kInvalidState, "FPDFPageObj_SetMatrix failed"});
    const std::string id = make_onpdf_id("onpdf-deco-image-");
    FPDF_PAGEOBJECTMARK onpdf = FPDFPageObj_AddMark(obj.get(), "OnPdf");
    if (onpdf == nullptr ||
        !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), onpdf, "id", id.c_str()) ||
        !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), onpdf, "deco", mark.set.c_str()) ||
        !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), onpdf, "role", "image"))
      return fail(Error{ErrorCode::kInvalidState, "cannot set decoration image mark"});
    if (!mark.config.empty() &&
        !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), onpdf, "config",
                                      reinterpret_cast<const unsigned char*>(mark.config.data()),
                                      static_cast<unsigned long>(mark.config.size())))
      return fail(Error{ErrorCode::kInvalidState, "cannot set decoration config"});
    FPDFPage_InsertObject(page->get(), obj.release());  // 소유권 이전
    inserted.emplace_back(p.page, id);
    if (!FPDFPage_GenerateContent(page->get()))
      return fail(Error{ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed"});
    ids.push_back(id);
  }
  return ids;
}

bool PdfiumDocument::render_refused(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  return hazard_for(page_index) != nullptr;
}

// ---------------------------------------------------------------- 목차 편집 (#256)

void PdfiumDocument::ensure_page_ids() const {
  const auto count = static_cast<std::size_t>(std::max(0, FPDF_GetPageCount(doc_.get())));
  if (page_ids_.size() == count) return;
  page_ids_.resize(count);
  for (auto& id : page_ids_) id = next_page_id_++;
}

std::vector<std::uint64_t> PdfiumDocument::page_ids() const {
  PdfiumLibrary::assert_current_thread();
  ensure_page_ids();
  return page_ids_;
}

std::uint64_t PdfiumDocument::page_id(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  ensure_page_ids();
  if (page_index < 0 || page_index >= static_cast<int>(page_ids_.size())) return 0;
  return page_ids_[static_cast<std::size_t>(page_index)];
}

int PdfiumDocument::page_index_of_id(std::uint64_t id) const {
  ensure_page_ids();
  const auto it = std::find(page_ids_.begin(), page_ids_.end(), id);
  return it == page_ids_.end() ? -1 : static_cast<int>(it - page_ids_.begin());
}

std::string PdfiumDocument::outline_block() const {
  if (outline_block_) return *outline_block_;
  std::string block;
  if (signature_count() > 0) {
    block = "signed";  // 증분 저장만 — 재작성이 서명을 깨뜨린다
  } else if (auto base = base_outline(); !base || base->truncated || base->cycle_detected) {
    block = "damaged";  // 원본을 그대로 다시 쓸 수 없다
  } else {
    // qpdf 가 이 바이트를 열고 같은 순회로 같은 항목을 읽는지 (재작성이 원본 사전을 찾을 수
    // 있는지). 열기의 서명 판정(signature_count) 이 같은 파싱으로 읽어 두었으면 그것을 쓴다 (리뷰
    // W1)
    std::optional<std::vector<std::string>> titles;
    if (outline_scanned_) {
      titles = scanned_outline_titles_;
    } else if (auto read = QpdfTools::outline_titles(data_, password_)) {
      titles = std::move(*read);
    }
    std::vector<std::string> expected;
    expected.reserve(base->items.size());
    for (const auto& item : base->items) expected.push_back(item.title);
    if (!titles || *titles != expected) block = "unwritable";
  }
  outline_block_ = block;
  return block;
}

// ---------------------------------------------------------------- 답글 (#389)

std::optional<std::vector<ReplyLink>> PdfiumDocument::reply_plan() const {
  PdfiumLibrary::assert_current_thread();
  if (reply_links_.empty()) return std::nullopt;
  std::vector<ReplyLink> plan;
  std::set<std::string> planned;
  const int pages = page_count();
  for (int p = 0; p < pages; ++p) {
    // 답글은 비 const load_page 로만 생기므로 건드린 쪽에만 있다 — 그 쪽만 연다 (1,000쪽 저장마다
    // 전부 열지 않게). 쪽 정체성을 잃었으면 모두
    if (!all_touched_ && !page_touched(p)) continue;
    auto page = load_page(p);  // const 오버로드 — 건드린 쪽으로 적지 않는다
    if (!page) continue;
    std::set<std::string> names;
    const int count = std::max(0, FPDFPage_GetAnnotCount(page->get()));
    for (int i = 0; i < count; ++i) {
      ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), i));
      if (!annot) continue;
      if (std::string nm = annot_string(annot.get(), "NM"); !nm.empty())
        names.insert(std::move(nm));
    }
    for (const auto& [reply_nm, parent_nm] : reply_links_) {
      if (!names.contains(reply_nm) || !names.contains(parent_nm) || reply_nm == parent_nm)
        continue;
      plan.push_back({p, reply_nm, parent_nm});
      planned.insert(reply_nm);
    }
  }
  // 지금 문서에 없는 답글(상태 토큰 복원·쪽 삭제)·부모를 잃은 답글은 연결표에서 뺀다
  std::erase_if(reply_links_, [&](const auto& kv) { return !planned.contains(kv.first); });
  if (plan.empty()) return std::nullopt;
  return plan;
}

std::string PdfiumDocument::reply_block() const {
  if (signature_count() > 0) return "signed";  // 증분 저장만 — 재작성이 서명을 깨뜨린다
  if (qpdf_health() == QpdfHealth::kUnreadable) return "unwritable";  // 재작성이 /IRT 를 못 쓴다
  return {};
}

// ---------------------------------------------------------------- 선 저장 계획 (#391)

std::optional<std::vector<LinePlanEntry>> PdfiumDocument::line_plan() const {
  PdfiumLibrary::assert_current_thread();
  const bool any_ours = std::any_of(line_geometry_.begin(), line_geometry_.end(),
                                    [](const auto& kv) { return kv.second.ours; });
  if (!any_ours) return std::nullopt;
  std::vector<LinePlanEntry> plan;
  std::set<std::string> planned;
  const int pages = page_count();
  for (int p = 0; p < pages; ++p) {
    // 우리 AP 는 비 const load_page 로만 쓰이므로 건드린 쪽에만 있다 — 그 쪽만 연다 (reply_plan 과 같다)
    if (!all_touched_ && !page_touched(p)) continue;
    auto page = load_page(p);  // const 오버로드 — 건드린 쪽으로 적지 않는다
    if (!page) continue;
    const int count = std::max(0, FPDFPage_GetAnnotCount(page->get()));
    for (int i = 0; i < count; ++i) {
      ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), i));
      if (!annot) continue;
      const std::string nm = annot_string(annot.get(), "NM");
      if (nm.empty()) continue;
      const auto it = line_geometry_.find(nm);
      if (it == line_geometry_.end() || !it->second.ours) continue;
      const LineEntry& e = it->second;
      LinePlanEntry entry;
      entry.page = p;
      entry.nm = nm;
      entry.polyline = e.polyline;
      entry.points = e.points;
      entry.le_start = std::string(line_ending_name(e.style.start));
      entry.le_end = std::string(line_ending_name(e.style.end));
      entry.width = e.width;
      entry.dash = e.style.dash;
      entry.interior = e.style.interior;
      plan.push_back(std::move(entry));
      planned.insert(nm);
    }
  }
  // 지금 문서에 없는 우리 선(상태 토큰 복원·쪽 삭제)은 표에서 뺀다
  std::erase_if(line_geometry_,
                [&](const auto& kv) { return kv.second.ours && !planned.contains(kv.first); });
  if (plan.empty()) return std::nullopt;
  return plan;
}

Result<detail::OutlineOverlay*> PdfiumDocument::outline_for_edit() {
  PdfiumLibrary::assert_current_thread();
  if (const std::string block = outline_block(); !block.empty())
    return make_error(ErrorCode::kUnsupported, "outline: " + block);
  if (!edit_permissions().assemble)
    return make_error(ErrorCode::kPermissionDenied, "outline: assembly not allowed");
  if (!outline_) {
    auto base = base_outline();
    if (!base) return std::unexpected(base.error());
    outline_ = std::make_unique<detail::OutlineOverlay>(*base);
  }
  return outline_.get();
}

Result<std::pair<std::uint64_t, Point>> PdfiumDocument::outline_target_of(
    const OutlineTarget& target) const {
  auto page = load_page(target.page);
  if (!page) return std::unexpected(page.error());
  const Point user = detail::PageSpace::of(page->get()).to_user(target.at_pt);
  return std::pair{page_id(target.page), user};
}

Result<std::string> PdfiumDocument::add_outline_item(const OutlineInsert& spec) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  auto target = outline_target_of(spec.target);
  if (!target) return std::unexpected(target.error());
  std::string id = spec.id.empty() ? make_outline_item_id() : spec.id;
  // 대상 x 는 쪽 왼쪽 끝(0) — 가로로 밀리지 않게 (Acrobat 관례)
  auto added = (*overlay)->add(spec.parent_id, spec.index, id, sanitize_outline_title(spec.title),
                               detail::OverlayTarget{target->first, 0.0, target->second.y});
  if (!added) return std::unexpected(added.error());
  return id;
}

Result<std::vector<OutlinePosition>> PdfiumDocument::detach_outline_items(
    const std::vector<std::string>& ids) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  return (*overlay)->detach(ids);
}

Result<void> PdfiumDocument::reattach_outline_items(const std::vector<OutlinePosition>& positions) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  return (*overlay)->reattach(positions);
}

Result<OutlinePosition> PdfiumDocument::move_outline_item(std::string_view id,
                                                          std::string_view parent_id, int index) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  return (*overlay)->move(id, parent_id, index);
}

Result<void> PdfiumDocument::set_outline_title(std::string_view id, std::string title) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  return (*overlay)->set_title(id, sanitize_outline_title(title));
}

Result<void> PdfiumDocument::restore_outline_title(std::string_view id) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  return (*overlay)->restore_title(id);
}

Result<OutlineTargetToken> PdfiumDocument::set_outline_target(std::string_view id,
                                                              std::optional<OutlineTarget> target) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  std::optional<detail::OverlayTarget> next;
  if (target) {
    auto resolved = outline_target_of(*target);
    if (!resolved) return std::unexpected(resolved.error());
    next = detail::OverlayTarget{resolved->first, 0.0, resolved->second.y};
  }
  auto previous = (*overlay)->set_target(id, next);
  if (!previous) return std::unexpected(previous.error());
  OutlineTargetToken token;
  if (*previous) token = {true, (*previous)->page_id, (*previous)->user_x, (*previous)->user_y};
  return token;
}

Result<void> PdfiumDocument::restore_outline_target(std::string_view id,
                                                    const OutlineTargetToken& previous) {
  auto overlay = outline_for_edit();
  if (!overlay) return std::unexpected(overlay.error());
  std::optional<detail::OverlayTarget> value;
  if (previous.overridden)
    value = detail::OverlayTarget{previous.page_id, previous.user_x, previous.user_y};
  auto restored = (*overlay)->set_target(id, value);
  if (!restored) return std::unexpected(restored.error());
  return {};
}

Result<OutlineItemState> PdfiumDocument::outline_item(std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  OutlineItemState state;
  if (!outline_) {  // 편집 전: 원본 항목만
    auto base = base_outline();
    if (!base) return std::unexpected(base.error());
    for (std::size_t i = 0; i < base->items.size(); ++i) {
      const auto& item = base->items[i];
      if (item.id != id) continue;
      state.title = item.title;
      state.position.id = item.id;
      state.position.parent_id =
          item.parent < 0 ? std::string() : base->items[static_cast<std::size_t>(item.parent)].id;
      const auto& list = item.parent < 0
                             ? base->roots
                             : base->items[static_cast<std::size_t>(item.parent)].children;
      state.position.index =
          static_cast<int>(std::find(list.begin(), list.end(), static_cast<int>(i)) - list.begin());
      return state;
    }
    return make_error(ErrorCode::kInvalidArgument, "unknown outline item");
  }
  const int index = outline_->find(id);
  if (index < 0 || !outline_->attached(index))
    return make_error(ErrorCode::kInvalidArgument, "unknown outline item");
  const detail::OverlayNode& node = outline_->node(index);
  state.position = outline_->position(index);
  state.title_overridden = node.title.has_value();
  state.title =
      node.title ? *node.title : outline_->source_titles()[static_cast<std::size_t>(node.source)];
  if (node.target) {
    const int page = page_index_of_id(node.target->page_id);
    if (page < 0) {
      state.target_lost = true;
    } else {
      auto loaded = load_page(page);
      if (!loaded) return std::unexpected(loaded.error());
      state.target_override = OutlineTarget{
          page,
          detail::PageSpace::of(loaded->get()).to_pt(node.target->user_x, node.target->user_y)};
    }
  }
  return state;
}

Result<view::Outline> PdfiumDocument::load_outline() const {
  PdfiumLibrary::assert_current_thread();
  auto base = base_outline();
  if (!base) return base;
  const std::string block = outline_block();
  auto fill_editable = [&](view::Outline& outline) {
    outline.edit_block = !block.empty()                 ? block
                         : !edit_permissions().assemble ? std::string("permission")
                                                        : std::string();
    outline.editable = outline.edit_block.empty();
  };
  if (!outline_) {
    fill_editable(*base);
    return base;
  }
  view::Outline outline;
  FPDF_DOCUMENT doc = doc_.get();
  std::unordered_map<int, int> out_of;  // 오버레이 노드 → 결과 index (부모 찾기)
  outline_->for_each([&](int n, int depth) {
    const detail::OverlayNode& node = outline_->node(n);
    view::OutlineItem item;
    if (node.source >= 0) item = base->items[static_cast<std::size_t>(node.source)];
    item.id = node.id;
    item.depth = depth;
    // 열림은 하위가 있을 때만 뜻이 있다: 하위가 없으면 저장본에 /Count 가 없어 닫힌 것으로 읽힌다
    // (리뷰 W2 — 펼친 장의 하위를 모두 지운 뒤 저장 검증이 어긋나지 않게)
    item.open = node.open && !node.children.empty();
    item.children.clear();
    if (node.title) item.title = *node.title;
    if (node.target) {
      item.target.reset();
      item.approx_y = 0.0;
      const int page = page_index_of_id(node.target->page_id);
      if (page >= 0) {
        view::Link link;
        link.kind = view::LinkKind::kPage;
        link.page = page;
        link.user_location = Point{node.target->user_x, node.target->user_y};
        FS_SIZEF size{};
        if (FPDF_GetPageSizeByIndexF(doc, page, &size)) {
          item.approx_y = std::clamp(static_cast<double>(size.height) - node.target->user_y, 0.0,
                                     static_cast<double>(size.height));
        }
        item.target = std::move(link);
      }
    }
    item.parent = node.parent < 0 ? -1 : out_of.at(node.parent);
    const int index = outline.size();
    out_of.emplace(n, index);
    outline.items.push_back(std::move(item));
    if (outline.items.back().parent < 0)
      outline.roots.push_back(index);
    else
      outline.items[static_cast<std::size_t>(outline.items.back().parent)].children.push_back(
          index);
  });
  fill_editable(outline);
  outline.build_position_index();
  return outline;
}

std::optional<OutlinePlan> PdfiumDocument::outline_plan() const {
  PdfiumLibrary::assert_current_thread();
  if (!outline_) return std::nullopt;
  OutlinePlan plan;
  plan.source_titles = outline_->source_titles();
  std::unordered_map<int, int> out_of;
  outline_->for_each([&](int n, int) {
    const detail::OverlayNode& node = outline_->node(n);
    OutlinePlanItem item;
    item.source = node.source;
    item.title = node.title;
    item.open = node.open && !node.children.empty();  // (리뷰 W2)
    if (node.target) {
      const int page = page_index_of_id(node.target->page_id);
      if (page >= 0)
        item.dest = OutlinePlanDest{page, node.target->user_x, node.target->user_y};
      else
        item.clear_target = true;  // 가리키던 쪽을 지웠다
    }
    const int index = static_cast<int>(plan.items.size());
    out_of.emplace(n, index);
    plan.items.push_back(std::move(item));
    if (node.parent < 0)
      plan.roots.push_back(index);
    else
      plan.items[static_cast<std::size_t>(out_of.at(node.parent))].children.push_back(index);
  });
  return plan;
}

Result<Point> PdfiumDocument::resolve_location(int page_index, Point user_pt) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  return detail::PageSpace::of(page->get()).to_pt(user_pt.x, user_pt.y);
}

Result<view::PrintPreferences> PdfiumDocument::print_preferences() const {
  PdfiumLibrary::assert_current_thread();
  FPDF_DOCUMENT doc = doc_.get();
  view::PrintPreferences prefs;
  // 권한: 암호화되지 않았거나 소유자 암호로 열면 모든 비트가 켜져 있다
  const unsigned long perm = FPDF_GetDocPermissions(doc);
  prefs.allowed = (perm & (1UL << 2)) != 0;
  prefs.high_quality = prefs.allowed && (perm & (1UL << 11)) != 0;

  prefs.no_scaling = !FPDF_VIEWERREF_GetPrintScaling(doc);
  prefs.copies = std::clamp(FPDF_VIEWERREF_GetNumCopies(doc), 1, 999);

  const int count = page_count();
  if (FPDF_PAGERANGE range = FPDF_VIEWERREF_GetPrintPageRange(doc); range != nullptr) {
    const std::size_t n = FPDF_VIEWERREF_GetPrintPageRangeCount(range);
    // 쌍으로만 해석한다. PDF 명세상 1 기준 쪽 번호이고 PDFium 은 값을 그대로 돌려준다 → 0 기준으로
    // 변환
    for (std::size_t i = 0; i + 1 < n && prefs.page_ranges.size() < 1000; i += 2) {
      const int first = FPDF_VIEWERREF_GetPrintPageRangeElement(range, i) - 1;
      const int last = FPDF_VIEWERREF_GetPrintPageRangeElement(range, i + 1) - 1;
      if (first < 0 || last < first || first >= count) continue;
      prefs.page_ranges.emplace_back(first, std::min(last, count - 1));
    }
  }
  switch (FPDF_VIEWERREF_GetDuplex(doc)) {
    case Simplex:
      prefs.duplex = view::Duplex::kSimplex;
      break;
    case DuplexFlipShortEdge:
      prefs.duplex = view::Duplex::kFlipShortEdge;
      break;
    case DuplexFlipLongEdge:
      prefs.duplex = view::Duplex::kFlipLongEdge;
      break;
    default:
      prefs.duplex = view::Duplex::kUndefined;
      break;
  }
  return prefs;
}

Result<view::PageSearchResult> PdfiumDocument::search_page(int page_index,
                                                           const std::string& query_utf8,
                                                           view::SearchOptions options) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto text_page = TextPage::load(page->get());
  if (!text_page) return std::unexpected(text_page.error());

  view::PageSearchResult result;
  result.page = page_index;
  result.char_count = text_page->raw_char_count();
  // 먼저 찾고, 결과가 있을 때만 인덱스를 만든다 (검색 비용의 대부분이 인덱스 추출)
  const std::vector<view::SourceRange> found = text_page->find(query_utf8, options);
  if (found.empty()) return result;
  auto index = text_page->extract(doc_.get(), page->get(), page_index);
  if (!index) return std::unexpected(index.error());
  // PDFium 검색기는 매핑 오류 글자도 PDFium 값(글자 코드)으로 맞춘다. 인덱스는 그 글자를 U+FFFD 로
  // 두므로 (복사·선택과 같은 기준으로) U+FFFD 글자를 포함한 결과는 버린다. 검색어에 U+FFFD 가
  // 있으면 그대로 둔다
  const bool query_has_replacement = query_utf8.find("\xEF\xBF\xBD") != std::string::npos;
  for (const view::SourceRange& src : found) {
    const view::TextRange range = view::map_source_range(*index, src);
    if (range.empty()) continue;
    if (!query_has_replacement) {
      const auto first = index->chars.begin() + range.start;
      const auto last = index->chars.begin() + range.end;
      if (std::any_of(first, last, [](const view::TextChar& ch) { return ch.code == U'\uFFFD'; }))
        continue;
    }
    result.ranges.push_back(range);
  }
  std::sort(result.ranges.begin(), result.ranges.end(),
            [](const view::TextRange& a, const view::TextRange& b) { return a.start < b.start; });
  result.rects.reserve(result.ranges.size());
  result.contexts.reserve(result.ranges.size());
  for (const view::TextRange& range : result.ranges) {
    result.rects.push_back(index->selection_rects(range));
    result.contexts.push_back(view::make_hit_context(*index, range));
  }
  return result;
}

// ---------------------------------------------------------------- 폼 채우기 (#51)

namespace {

using FormStringFn = unsigned long (*)(FPDF_FORMHANDLE, FPDF_ANNOTATION, FPDF_WCHAR*,
                                       unsigned long);

std::string form_string(FormStringFn fn, FPDF_FORMHANDLE form, FPDF_ANNOTATION annot) {
  const unsigned long bytes = fn(form, annot, nullptr, 0);
  if (bytes <= 2) return {};
  std::vector<FPDF_WCHAR> buf(bytes / 2 + 1, 0);
  if (fn(form, annot, buf.data(), static_cast<unsigned long>(buf.size() * 2)) == 0) return {};
  return detail::utf16le_to_utf8(reinterpret_cast<const unsigned char*>(buf.data()), bytes);
}

std::string option_label(FPDF_FORMHANDLE form, FPDF_ANNOTATION annot, int index) {
  const unsigned long bytes = FPDFAnnot_GetOptionLabel(form, annot, index, nullptr, 0);
  if (bytes <= 2) return {};
  std::vector<FPDF_WCHAR> buf(bytes / 2 + 1, 0);
  if (FPDFAnnot_GetOptionLabel(form, annot, index, buf.data(),
                               static_cast<unsigned long>(buf.size() * 2)) == 0)
    return {};
  return detail::utf16le_to_utf8(reinterpret_cast<const unsigned char*>(buf.data()), bytes);
}

FieldType field_type_of(int type) {
  switch (type) {
    case FPDF_FORMFIELD_PUSHBUTTON:
      return FieldType::kPushButton;
    case FPDF_FORMFIELD_CHECKBOX:
      return FieldType::kCheckBox;
    case FPDF_FORMFIELD_RADIOBUTTON:
      return FieldType::kRadio;
    case FPDF_FORMFIELD_COMBOBOX:
      return FieldType::kComboBox;
    case FPDF_FORMFIELD_LISTBOX:
      return FieldType::kListBox;
    case FPDF_FORMFIELD_TEXTFIELD:
      return FieldType::kText;
    case FPDF_FORMFIELD_SIGNATURE:
      return FieldType::kSignature;
    default:
      return FieldType::kUnknown;
  }
}

constexpr int kFormFlagComb = 1 << 24;

// 위젯 하나의 스냅샷. 이름이 없거나 타입을 모르면 nullopt (손상 필드는 건너뛴다)
std::optional<FormWidgetInfo> widget_info(FPDF_FORMHANDLE form, FPDF_ANNOTATION annot,
                                          const detail::PageSpace& space, int annot_index,
                                          int nth = 0) {
  FormWidgetInfo info;
  info.type = field_type_of(FPDFAnnot_GetFormFieldType(form, annot));
  info.ref.name = form_string(FPDFAnnot_GetFormFieldName, form, annot);
  if (info.type == FieldType::kUnknown || info.ref.name.empty()) return std::nullopt;
  info.ref.nth = nth;
  info.control_count = std::max(1, FPDFAnnot_GetFormControlCount(form, annot));
  info.annot_index = annot_index;
  FS_RECTF r{};
  if (FPDFAnnot_GetRect(annot, &r))
    info.rect = space.to_rect(std::min(r.left, r.right), std::max(r.left, r.right),
                              std::min(r.bottom, r.top), std::max(r.bottom, r.top));
  info.value = form_string(FPDFAnnot_GetFormFieldValue, form, annot);
  if (info.type == FieldType::kText || info.type == FieldType::kComboBox) {
    // 여러 줄 값은 PDFium 이 "\r\n"·"\r" 로 둔다 → 내부 문자열은 "\n" 하나로 (Command·앱이 같은
    // 값을 비교한다)
    std::string normalized;
    normalized.reserve(info.value.size());
    for (std::size_t i = 0; i < info.value.size(); ++i) {
      if (info.value[i] == '\r') {
        normalized.push_back('\n');
        if (i + 1 < info.value.size() && info.value[i + 1] == '\n') ++i;
      } else {
        normalized.push_back(info.value[i]);
      }
    }
    info.value = std::move(normalized);
  }
  info.export_value = form_string(FPDFAnnot_GetFormFieldExportValue, form, annot);
  info.checked = FPDFAnnot_IsChecked(form, annot);
  info.flags = std::max(0, FPDFAnnot_GetFormFieldFlags(form, annot));
  info.read_only = (info.flags & FPDF_FORMFLAG_READONLY) != 0;
  info.multiline =
      info.type == FieldType::kText && (info.flags & FPDF_FORMFLAG_TEXT_MULTILINE) != 0;
  info.password = info.type == FieldType::kText && (info.flags & FPDF_FORMFLAG_TEXT_PASSWORD) != 0;
  info.comb = info.type == FieldType::kText && (info.flags & kFormFlagComb) != 0;
  info.editable_combo =
      info.type == FieldType::kComboBox && (info.flags & FPDF_FORMFLAG_CHOICE_EDIT) != 0;
  info.multi_select =
      info.type == FieldType::kListBox && (info.flags & FPDF_FORMFLAG_CHOICE_MULTI_SELECT) != 0;
  if (info.type == FieldType::kComboBox || info.type == FieldType::kListBox) {
    const int count = std::max(0, FPDFAnnot_GetOptionCount(form, annot));
    for (int i = 0; i < count; ++i) {
      info.options.push_back(option_label(form, annot, i));
      if (FPDFAnnot_IsOptionSelected(form, annot, i)) info.selected.push_back(i);
    }
  }
  float size = 0;
  if (FPDFAnnot_GetFontSize(form, annot, &size) && size > 0) info.font_size = size;
  float max_len = 0;
  if (FPDFAnnot_GetNumberValue(annot, "MaxLen", &max_len) && max_len > 0)
    info.max_len = static_cast<int>(max_len);
  return info;
}

}  // namespace

std::vector<int> PdfiumDocument::pages_of_field(const std::string& name, int control_count,
                                                int page_index) const {
  if (control_count <= 1) return {page_index};
  if (!field_pages_ready_) {
    field_pages_.clear();
    FPDF_FORMHANDLE form = form_handle();
    for (int i = 0; form != nullptr && i < page_count(); ++i) {
      auto page = load_page(i);
      if (!page) continue;
      const int count = FPDFPage_GetAnnotCount(page->get());
      for (int a = 0; a < count; ++a) {
        ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), a));
        if (!annot || FPDFAnnot_GetSubtype(annot.get()) != FPDF_ANNOT_WIDGET) continue;
        auto& pages = field_pages_[form_string(FPDFAnnot_GetFormFieldName, form, annot.get())];
        if (pages.empty() || pages.back() != i) pages.push_back(i);
      }
    }
    field_pages_ready_ = true;
  }
  auto it = field_pages_.find(name);
  if (it == field_pages_.end() || it->second.empty()) return {page_index};
  return it->second;
}

Result<std::vector<FormWidgetInfo>> PdfiumDocument::form_widgets(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  std::vector<FormWidgetInfo> out;
  FPDF_FORMHANDLE form = form_handle();
  if (form == nullptr) return out;
  detail::FormPageView view(page->get(), form);
  const detail::PageSpace space = detail::PageSpace::of(page->get());
  const int count = FPDFPage_GetAnnotCount(page->get());
  std::unordered_map<std::string, int>
      seen;  // 이름 → 이 쪽에서 지금까지 나온 수 (find_widget 과 같은 순서)
  for (int i = 0; i < count; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page->get(), i));
    if (!annot || FPDFAnnot_GetSubtype(annot.get()) != FPDF_ANNOT_WIDGET) continue;
    const std::string name = form_string(FPDFAnnot_GetFormFieldName, form, annot.get());
    const int nth = seen[name]++;
    if (auto info = widget_info(form, annot.get(), space, i, nth)) out.push_back(std::move(*info));
  }
  return out;
}

namespace {

// 같은 이름 위젯이 다른 쪽에도 있으면 값 설정 동안 그 쪽들의 페이지 뷰를 열어 둔다 (#169).
// PDFium 은 값이 바뀌면 로드된 페이지 뷰의 위젯만 AP 를 다시 만든다(ResetFieldAppearance) — 편집한
// 쪽만 열면 다른 쪽 위젯이 옛 모양으로 저장된다. 편집한 쪽은 넣지 않는다(같은 쪽에 뷰를 두 번 열면
// 안쪽 OnBeforeClosePage 가 바깥 뷰를 닫는다). 소멸은 멤버 역순: 뷰 → 쪽
class FieldPageViews {
 public:
  // pages 가운데 skip 이 아닌 쪽을 load(p) → Result<ScopedPage> 로 열어 뷰를 붙인다. 못 연 쪽은
  // 건너뛴다(그 위젯만 옛 모양 — 편집은 계속)
  template <class Load>
  FieldPageViews(FPDF_FORMHANDLE form, const std::vector<int>& pages, int skip, Load&& load)
      : form_(form) {
    for (int p : pages) {
      if (p == skip) continue;
      if (auto page = load(p)) add(std::move(*page));
    }
  }

 private:
  // 쪽을 먼저 보관한다 — 뷰 push_back 이 던져도 임시 unique_ptr 이 뷰를 닫고 쪽은 pages_ 에 남는다
  void add(ScopedPage page) {
    pages_.push_back(std::move(page));
    views_.push_back(std::make_unique<detail::FormPageView>(pages_.back().get(), form_));
  }

  FPDF_FORMHANDLE form_;
  std::vector<ScopedPage> pages_;
  std::vector<std::unique_ptr<detail::FormPageView>> views_;  // FormPageView 는 이동 불가
};

// 쪽에서 필드 이름 + 그 쪽 안의 순서로 위젯을 찾는다 (form_widgets 와 같은 주석 순서)
ScopedAnnotation find_widget(FPDF_PAGE page, FPDF_FORMHANDLE form, const FieldRef& ref) {
  const int count = FPDFPage_GetAnnotCount(page);
  int seen = 0;
  for (int i = 0; i < count; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (!annot || FPDFAnnot_GetSubtype(annot.get()) != FPDF_ANNOT_WIDGET) continue;
    if (form_string(FPDFAnnot_GetFormFieldName, form, annot.get()) != ref.name) continue;
    if (seen++ == ref.nth) return annot;
  }
  return {};
}

}  // namespace

Result<std::vector<int>> PdfiumDocument::set_form_text(int page_index, const FieldRef& ref,
                                                       std::string_view utf8) {
  PdfiumLibrary::assert_current_thread();
  FPDF_FORMHANDLE form = form_handle();
  if (form == nullptr) return make_error(ErrorCode::kUnsupported, "document has no form");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  detail::FormPageView view(page->get(), form);
  ScopedAnnotation annot = find_widget(page->get(), form, ref);
  if (!annot) return make_error(ErrorCode::kInvalidArgument, "form field not found: " + ref.name);
  const auto info = widget_info(form, annot.get(), detail::PageSpace::of(page->get()), -1);
  if (!info || !(info->type == FieldType::kText || info->editable_combo)) {
    return make_error(ErrorCode::kInvalidArgument, "not a text field: " + ref.name);
  }
  if (info->read_only)
    return make_error(ErrorCode::kPermissionDenied, "read-only field: " + ref.name);
  const std::vector<int> pages = pages_of_field(ref.name, info->control_count, page_index);
  // 다른 쪽 같은 이름 위젯도 AP 를 다시 만들게 (#169)
  const FieldPageViews others(form, pages, page_index, [this](int p) { return load_page(p); });
  if (!FORM_SetFocusedAnnot(form, annot.get()))
    return make_error(ErrorCode::kInvalidState, "FORM_SetFocusedAnnot failed");
  // 값 설정 경로 (#51 프로브): 전체 선택 → 바꾸기 → 포커스 해제가 JS 없이 값과 AP 를 확정한다
  FORM_SelectAllText(form, page->get());
  const std::vector<unsigned short> wide = detail::to_wide(std::string(utf8));
  if (info->type == FieldType::kText) {
    FORM_ReplaceSelection(form, page->get(), wide.data());
  } else {
    // 편집 가능 콤보는 ReplaceSelection 을 무시한다: 선택을 지우고 글자를 입력한다
    constexpr int kVkBack = 0x08;
    FORM_OnKeyDown(form, page->get(), kVkBack, 0);
    FORM_OnKeyUp(form, page->get(), kVkBack, 0);
    for (std::size_t i = 0; i + 1 < wide.size(); ++i)
      FORM_OnChar(form, page->get(), wide[i], 0);  // 끝 NUL 제외
  }
  if (!FORM_ForceToKillFocus(form))
    return make_error(ErrorCode::kInvalidState, "FORM_ForceToKillFocus failed");
  form_fields_touched_.insert(ref.name);  // 저장 후처리의 임베딩 AP 대상 (#163)
  return pages;
}

Result<std::vector<int>> PdfiumDocument::set_form_checked(int page_index, const FieldRef& ref,
                                                          bool checked) {
  PdfiumLibrary::assert_current_thread();
  FPDF_FORMHANDLE form = form_handle();
  if (form == nullptr) return make_error(ErrorCode::kUnsupported, "document has no form");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  detail::FormPageView view(page->get(), form);
  ScopedAnnotation annot = find_widget(page->get(), form, ref);
  if (!annot) return make_error(ErrorCode::kInvalidArgument, "form field not found: " + ref.name);
  const int type = FPDFAnnot_GetFormFieldType(form, annot.get());
  if (type != FPDF_FORMFIELD_CHECKBOX && type != FPDF_FORMFIELD_RADIOBUTTON) {
    return make_error(ErrorCode::kInvalidArgument, "not a check box or radio button: " + ref.name);
  }
  if ((FPDFAnnot_GetFormFieldFlags(form, annot.get()) & FPDF_FORMFLAG_READONLY) != 0) {
    return make_error(ErrorCode::kPermissionDenied, "read-only field: " + ref.name);
  }
  const int control_count = std::max(1, FPDFAnnot_GetFormControlCount(form, annot.get()));
  if (static_cast<bool>(FPDFAnnot_IsChecked(form, annot.get())) == checked)
    return pages_of_field(ref.name, control_count, page_index);
  if (type == FPDF_FORMFIELD_RADIOBUTTON && !checked) {
    return make_error(ErrorCode::kUnsupported, "a radio button group cannot be cleared");
  }
  // /AS 는 문서 계층이 모든 위젯에 맞추지만 위젯 AP 재생성 경로는 텍스트·선택과 같게 (#169)
  const std::vector<int> pages = pages_of_field(ref.name, control_count, page_index);
  const FieldPageViews others(form, pages, page_index, [this](int p) { return load_page(p); });
  // 위젯 가운데를 누르고 뗀다 (체크박스는 토글, 라디오는 선택). 좌표는 사용자 좌표
  FS_RECTF r{};
  if (!FPDFAnnot_GetRect(annot.get(), &r))
    return make_error(ErrorCode::kInvalidState, "FPDFAnnot_GetRect failed");
  const double x = (r.left + r.right) / 2, y = (r.bottom + r.top) / 2;
  FORM_OnLButtonDown(form, page->get(), 0, x, y);
  FORM_OnLButtonUp(form, page->get(), 0, x, y);
  (void)FORM_ForceToKillFocus(form);
  if (static_cast<bool>(FPDFAnnot_IsChecked(form, annot.get())) != checked) {
    return make_error(ErrorCode::kInvalidState, "check state did not change: " + ref.name);
  }
  return pages;
}

Result<std::vector<int>> PdfiumDocument::set_form_selection(int page_index, const FieldRef& ref,
                                                            const std::vector<int>& indices) {
  PdfiumLibrary::assert_current_thread();
  FPDF_FORMHANDLE form = form_handle();
  if (form == nullptr) return make_error(ErrorCode::kUnsupported, "document has no form");
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  detail::FormPageView view(page->get(), form);
  ScopedAnnotation annot = find_widget(page->get(), form, ref);
  if (!annot) return make_error(ErrorCode::kInvalidArgument, "form field not found: " + ref.name);
  const auto info = widget_info(form, annot.get(), detail::PageSpace::of(page->get()), -1);
  if (!info || (info->type != FieldType::kComboBox && info->type != FieldType::kListBox)) {
    return make_error(ErrorCode::kInvalidArgument, "not a choice field: " + ref.name);
  }
  if (info->read_only)
    return make_error(ErrorCode::kPermissionDenied, "read-only field: " + ref.name);
  const int count = static_cast<int>(info->options.size());
  std::vector<int> wanted(indices);
  std::sort(wanted.begin(), wanted.end());
  wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
  if (std::any_of(wanted.begin(), wanted.end(), [&](int i) { return i < 0 || i >= count; })) {
    return make_error(ErrorCode::kInvalidArgument, "option index out of range");
  }
  if (!info->multi_select && wanted.size() > 1)
    return make_error(ErrorCode::kInvalidArgument, "field allows one selection");
  if (info->type == FieldType::kComboBox && wanted.empty())
    return make_error(ErrorCode::kInvalidArgument, "combo box needs a selection");
  const std::vector<int> pages = pages_of_field(ref.name, info->control_count, page_index);
  const FieldPageViews others(form, pages, page_index,
                              [this](int p) { return load_page(p); });  // #169
  if (!FORM_SetFocusedAnnot(form, annot.get()))
    return make_error(ErrorCode::kInvalidState, "FORM_SetFocusedAnnot failed");
  if (info->type == FieldType::kComboBox || !info->multi_select) {
    // 하나만: 원하는 것 선택 (목록에서 비우기는 현재 선택 해제)
    if (wanted.empty()) {
      for (int i : info->selected) (void)FORM_SetIndexSelected(form, page->get(), i, false);
    } else if (!FORM_SetIndexSelected(form, page->get(), wanted.front(), true)) {
      (void)FORM_ForceToKillFocus(form);
      return make_error(ErrorCode::kInvalidState, "FORM_SetIndexSelected failed");
    }
  } else {
    for (int i = 0; i < count; ++i) {
      const bool want = std::binary_search(wanted.begin(), wanted.end(), i);
      if (static_cast<bool>(FPDFAnnot_IsOptionSelected(form, annot.get(), i)) != want) {
        (void)FORM_SetIndexSelected(form, page->get(), i, want);
      }
    }
  }
  if (!FORM_ForceToKillFocus(form))
    return make_error(ErrorCode::kInvalidState, "FORM_ForceToKillFocus failed");
  form_fields_touched_.insert(ref.name);  // 저장 후처리의 임베딩 AP 대상 (#163)
  return pages;
}

Result<std::map<std::string, std::string>> PdfiumDocument::form_values() const {
  PdfiumLibrary::assert_current_thread();
  std::map<std::string, std::string> out;
  if (form_handle() == nullptr) return out;
  for (int i = 0; i < page_count(); ++i) {
    auto widgets = form_widgets(i);
    if (!widgets) return std::unexpected(widgets.error());
    for (const auto& w : *widgets) out[w.ref.name] = w.value;
  }
  return out;
}

// ---- 기존 텍스트 줄 수정 (#65) ----

namespace {

// FPDF_FILEWRITE → 메모리
struct MemoryWriter : FPDF_FILEWRITE {
  std::vector<std::uint8_t> bytes;
  static int write_block(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    auto* writer = static_cast<MemoryWriter*>(self);
    const auto* p = static_cast<const std::uint8_t*>(data);
    writer->bytes.insert(writer->bytes.end(), p, p + size);
    return 1;
  }
};

constexpr std::string_view kBoxPrefix = "onpdf-box-";

// BaseFont 에 서브셋 태그 "ABCDEF+" 가 있나 (#334)
bool has_subset_tag(FPDF_FONT font) {
  if (font == nullptr) return false;
  const std::size_t n = FPDFFont_GetBaseFontName(font, nullptr, 0);
  if (n < 9) return false;    // NUL 포함: 태그 7 + 이름 한 글자 이상
  std::string name(n, '\0');  // 버퍼가 작으면 PDFium 은 복사하지 않는다 — 전체를 받는다
  if (FPDFFont_GetBaseFontName(font, name.data(), n) != n) return false;
  for (std::size_t i = 0; i < 6; ++i)
    if (name[i] < 'A' || name[i] > 'Z') return false;
  return name[6] == '+';
}

std::string base_font_name(FPDF_FONT font) {
  if (font == nullptr) return {};
  const std::size_t n = FPDFFont_GetBaseFontName(font, nullptr, 0);
  if (n == 0) return {};
  std::string name(n, '\0');
  FPDFFont_GetBaseFontName(font, name.data(), n);
  if (!name.empty() && name.back() == '\0') name.pop_back();
  if (name.size() > 7 && name[6] == '+') name.erase(0, 7);  // 서브셋 태그 ABCDEF+
  return name;
}

// Type3 는 글리프가 콘텐츠 스트림이라 글꼴 데이터가 없다 (비임베딩 Type1·TrueType 은 대체 글꼴
// 데이터라도 돌려준다). /BaseFont 가 있는 Type3 도 잡는다 (리뷰 I7)
bool is_type3(FPDF_FONT font) {
  if (font == nullptr) return false;
  std::size_t bytes = 0;
  const bool has_data = FPDFFont_GetFontData(font, nullptr, 0, &bytes) && bytes > 0;
  return !has_data;
}

// 같은 글꼴·크기로 다시 놓았을 때의 잉크 폭 (쪽 사용자 좌표). 임시 객체는 쪽에 넣지 않는다. 못 재면
// 0 (#77) 공백 글리프가 정상인가: 그려지지 않고 폭이 (0, 0.5em]. 서브셋 글꼴에 공백이 없으면
// CharCodeFromUnicode 가 엉뚱한 코드
// (/DW 1000 또는 0 폭)를 줘 자연 폭이 어긋난다 — 그러면 자간을 재지 않는다 (리뷰 W3)
bool space_glyph_sane(FPDF_FONT font, float size) {
  float width = 0;
  if (!FPDFFont_GetGlyphWidth(font, static_cast<uint32_t>(U' '), size, &width)) return false;
  if (!(width > 0.0f) || width > size * 0.5f) return false;
  FPDF_GLYPHPATH path = FPDFFont_GetGlyphPath(font, static_cast<uint32_t>(U' '), size);
  return path == nullptr || FPDFGlyphPath_CountGlyphSegments(path) == 0;
}

double natural_ink_width(FPDF_DOCUMENT doc, const detail::AnalyzedObject& first,
                         const std::u32string& text) {
  if (first.font == nullptr || first.size <= 0 || is_type3(first.font) ||
      !detail::font_covers(first.font, text))
    return 0.0;
  if (text.find(U' ') != std::u32string::npos && !space_glyph_sane(first.font, first.size))
    return 0.0;
  ScopedFPDFPageObject tmp(FPDFPageObj_CreateTextObj(doc, first.font, first.size));
  if (!tmp) return 0.0;
  const std::vector<unsigned short> wide = detail::to_wide(detail::utf32_to_utf8(text));
  if (!FPDFText_SetText(tmp.get(), reinterpret_cast<FPDF_WIDESTRING>(wide.data()))) return 0.0;
  float l = 0, b = 0, r = 0, t = 0;
  if (!FPDFPageObj_GetBounds(tmp.get(), &l, &b, &r, &t) || r <= l) return 0.0;
  const double hx = std::hypot(
      first.matrix[0], first.matrix[1]);  // 텍스트 행렬의 가로 배율 (객체 공간 → 쪽 사용자 좌표)
  return static_cast<double>(r - l) * (hx > 0 ? hx : 1.0);
}

// 글꼴 굵기·기울임 (#239): /FontWeight → Flags ForceBold(비트 19) → 이름. 기울임은 ItalicAngle ≠ 0
// 또는 Flags Italic(비트 7) 또는 이름
FontStyle font_style_of(FPDF_FONT font) {
  FontStyle out = style_from_name(base_font_name(font));
  if (font == nullptr) return out;
  const int weight = FPDFFont_GetWeight(font);
  const int flags = FPDFFont_GetFlags(font);
  if (weight >= 100 && weight <= 1000)
    out.weight = weight;
  else if (flags >= 0 && (flags & (1 << 18)) != 0)
    out.weight = std::max(out.weight, 700);
  int angle = 0;
  if ((FPDFFont_GetItalicAngle(font, &angle) && angle != 0) ||
      (flags >= 0 && (flags & (1 << 6)) != 0))
    out.italic = true;
  return out;
}

TextLineInfo line_info_of(FPDF_DOCUMENT doc, const detail::PageAnalysis& analysis,
                          const detail::AnalyzedLine& line, const detail::PageSpace& space) {
  TextLineInfo info;
  info.id = detail::line_id_of(analysis, line);
  info.bbox = space.to_rect(line.left, line.right, line.bottom, line.top);
  info.text = detail::utf32_to_utf8(line.text);
  const auto& first = analysis.objects[static_cast<std::size_t>(line.members.front())];
  if (line.ink_chars > 0 && line.ink_right > line.ink_left) {
    const Rect unit = space.to_rect(0, 1, 0, 1);
    const double scale = std::max(unit.w, unit.h);  // 사용자 단위 → 쪽 포인트 (회전만 있는 변환)
    info.text_width = (line.ink_right - line.ink_left) * scale;
    const double natural =
        line.mixed_fonts
            ? 0.0
            : natural_ink_width(doc, first, line.text);  // 글꼴이 섞인 줄은 재지 않는다 (리뷰 W4)
    // 간격 수 = 원문 글자 수 − 1 (안쪽 공백도 Tc 가 붙는 간격이다; 앞뒤 공백은 trim 됐다)
    const double gaps = static_cast<double>(line.text.size()) - 1.0;
    if (line.ink_chars >= 2 && gaps >= 1.0 && natural > 0.0) {
      info.letter_spacing = ((line.ink_right - line.ink_left) - natural) * scale / gaps;
    }
  }
  info.font_name = base_font_name(first.font);
  info.font_size = first.eff_size;
  info.color = {static_cast<std::uint8_t>(first.r), static_cast<std::uint8_t>(first.g),
                static_cast<std::uint8_t>(first.b), 255};
  info.font_embedded = first.font != nullptr && FPDFFont_GetIsEmbedded(first.font) == 1;
  info.font_subset = has_subset_tag(first.font);
  info.font_type3 = is_type3(first.font);
  info.mixed_fonts = line.mixed_fonts;
  for (int k : line.members) {  // 채움 색 (알파 제외). 글꼴·크기와 달리 자간 계산과 무관하다
    const auto& o = analysis.objects[static_cast<std::size_t>(k)];
    if (o.r != first.r || o.g != first.g || o.b != first.b) {
      info.mixed_colors = true;
      break;
    }
  }
  info.object_count = static_cast<int>(line.members.size());
  // 제자리 편집기 (#342): 쪽이 돌아 있거나 글이 기울면 화면에서 가로가 아니다
  info.upright =
      FPDFPage_GetRotation(space.page) == 0 && line.dir_x > 0.999 && std::abs(line.dir_y) < 0.001;
  // 서식 구간 (#239)
  {
    const Rect unit = space.to_rect(0, 1, 0, 1);
    const double scale = std::max(unit.w, unit.h);
    for (const auto& run : line.runs) {
      const auto& o =
          analysis
              .objects[static_cast<std::size_t>(line.members[static_cast<std::size_t>(run.begin)])];
      TextRunInfo r;
      r.text = detail::utf32_to_utf8(run.text);
      r.font_name = base_font_name(o.font);
      const FontStyle style = font_style_of(o.font);
      r.weight = style.weight;
      r.italic = style.italic;
      r.font_size = o.eff_size;
      r.color = {static_cast<std::uint8_t>(o.r), static_cast<std::uint8_t>(o.g),
                 static_cast<std::uint8_t>(o.b), static_cast<std::uint8_t>(o.a)};
      r.font_embedded = o.font != nullptr && FPDFFont_GetIsEmbedded(o.font) == 1;
      r.font_subset = has_subset_tag(o.font);
      r.font_type3 = is_type3(o.font);
      r.baseline_origin = space.to_pt(o.matrix[4], o.matrix[5]);
      r.gap_after = run.gap * scale;
      r.gap_is_space = run.gap_space;
      // 구간 자간 (#242): 줄 자간(#77)과 같은 규칙을 구간 글꼴·구간 글(앞뒤 공백 제외)로
      if (run.ink_chars >= 2 && run.ink_right > run.ink_left) {
        std::u32string trimmed = run.text;
        while (!trimmed.empty() && trimmed.back() == U' ') trimmed.pop_back();
        while (!trimmed.empty() && trimmed.front() == U' ') trimmed.erase(trimmed.begin());
        const double gaps = static_cast<double>(trimmed.size()) - 1.0;
        const double natural = gaps >= 1.0 ? natural_ink_width(doc, o, trimmed) : 0.0;
        if (natural > 0.0)
          r.letter_spacing = ((run.ink_right - run.ink_left) - natural) * scale / gaps;
      }
      info.runs.push_back(std::move(r));
    }
    if (!info.runs.empty()) info.runs.back().gap_after = 0.0;
    info.runs_consistent = line.runs_consistent;
  }
  if (line.invisible) {
    info.editable = false;
    info.reason = "invisible";
  } else if (line.multi_line_object) {
    info.editable = false;
    info.reason = "multi-line-object";
  } else if (std::abs(line.dir_y) > 0.01 || line.dir_x < 0) {
    info.editable = false;
    info.reason = "vertical";
  }
  return info;
}

}  // namespace

Result<void> PdfiumDocument::prepare_for_save() const {
  if (FPDF_FORMHANDLE form = form_handle())
    (void)FORM_ForceToKillFocus(form);  // 편집 중 값이 남지 않게 (#51)
  if (auto ensured = ensure_annotation_appearances(); !ensured)
    return std::unexpected(ensured.error());  // 주석 AP (#53)
  return {};
}

Result<PdfiumDocument> PdfiumDocument::create_blank(PageSize first) {
  PdfiumLibrary::assert_current_thread();
  constexpr double kMaxPageSide = 14400.0;  // insert_blank_pages 와 같은 범위
  if (!(first.width >= 1.0 && first.width <= kMaxPageSide && first.height >= 1.0 &&
        first.height <= kMaxPageSide))
    return make_error(ErrorCode::kInvalidArgument, "new document: page size out of range");
  ScopedDocument doc(FPDF_CreateNewDocument());
  if (!doc) return make_error(ErrorCode::kInvalidState, "FPDF_CreateNewDocument failed");
  {
    ScopedPage page(FPDFPage_New(doc.get(), 0, first.width, first.height));
    if (!page) return make_error(ErrorCode::kInvalidState, "FPDFPage_New failed");
  }
  MemoryWriter writer{};
  writer.version = 1;
  writer.WriteBlock = &MemoryWriter::write_block;
  if (!FPDF_SaveAsCopy(doc.get(), &writer, FPDF_NO_INCREMENTAL))
    return make_error(ErrorCode::kIoError, "FPDF_SaveAsCopy failed");
  doc.reset();
  return open_from_memory(std::move(writer.bytes));
}

Result<std::vector<std::uint8_t>> PdfiumDocument::render_snapshot() const {
  PdfiumLibrary::assert_current_thread();
  MemoryWriter writer{};
  writer.version = 1;
  writer.WriteBlock = &MemoryWriter::write_block;
  if (!FPDF_SaveAsCopy(doc_.get(), &writer, FPDF_NO_INCREMENTAL))
    return make_error(ErrorCode::kIoError, "FPDF_SaveAsCopy failed");
  return std::move(writer.bytes);
}

Result<std::vector<std::uint8_t>> PdfiumDocument::save_to_memory() const {
  PdfiumLibrary::assert_current_thread();
  if (auto prepared = prepare_for_save(); !prepared) return std::unexpected(prepared.error());
  MemoryWriter writer{};
  writer.version = 1;
  writer.WriteBlock = &MemoryWriter::write_block;
  if (!FPDF_SaveAsCopy(doc_.get(), &writer, FPDF_NO_INCREMENTAL))
    return make_error(ErrorCode::kIoError, "FPDF_SaveAsCopy failed");
  return std::move(writer.bytes);
}

namespace {

// 서식 구간 하나의 원본 (#239): 새 객체를 만들 때 쓰는 글꼴·크기·색·행렬과 조회용 정보
struct RunSource {
  std::vector<FPDF_PAGEOBJECT> objects;
  FPDF_FONT font = nullptr;
  float size = 0;
  unsigned r = 0, g = 0, b = 0, a = 255;
  std::array<double, 6> matrix{1, 0, 0, 1, 0, 0};
  double eff_size = 0;
  TextRunInfo info;
};

// 객체 경계 상자의 진행 방향 범위 (쪽 사용자 좌표). 못 재면 nullopt
std::optional<std::pair<double, double>> along_bounds(FPDF_PAGEOBJECT obj, double dx, double dy) {
  float l = 0, b = 0, r = 0, t = 0;
  if (obj == nullptr || !FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) return std::nullopt;
  double lo = 1e18, hi = -1e18;
  for (const double x : {static_cast<double>(l), static_cast<double>(r)}) {
    for (const double y : {static_cast<double>(b), static_cast<double>(t)}) {
      lo = std::min(lo, x * dx + y * dy);
      hi = std::max(hi, x * dx + y * dy);
    }
  }
  return std::pair{lo, hi};
}

void fill_source_style(RunSource& src, FPDF_PAGEOBJECT obj) {
  src.font = FPDFTextObj_GetFont(obj);
  FPDFTextObj_GetFontSize(obj, &src.size);
  FPDFPageObj_GetFillColor(obj, &src.r, &src.g, &src.b, &src.a);
  FS_MATRIX m{};
  if (FPDFPageObj_GetMatrix(obj, &m)) src.matrix = {m.a, m.b, m.c, m.d, m.e, m.f};
  src.eff_size = src.size * std::hypot(src.matrix[2], src.matrix[3]);
}

constexpr std::string_view kParagraphPrefix = "q:";

// 분석한 줄의 구간 원본
std::vector<RunSource> line_sources(const detail::PageAnalysis& analysis,
                                    const detail::AnalyzedLine& line, const TextLineInfo& info) {
  std::vector<RunSource> out;
  for (std::size_t k = 0; k < line.runs.size(); ++k) {
    const auto& run = line.runs[k];
    RunSource src;
    for (int m = run.begin; m < run.end; ++m) {
      src.objects.push_back(
          analysis.objects[static_cast<std::size_t>(line.members[static_cast<std::size_t>(m)])]
              .handle);
    }
    const auto& first =
        analysis
            .objects[static_cast<std::size_t>(line.members[static_cast<std::size_t>(run.begin)])];
    src.font = first.font;
    src.size = first.size;
    src.r = first.r;
    src.g = first.g;
    src.b = first.b;
    src.a = first.a;
    src.matrix = first.matrix;
    src.eff_size = first.eff_size;
    if (k < info.runs.size()) src.info = info.runs[k];
    out.push_back(std::move(src));
  }
  return out;
}

bool same_style(const RunSource& a, const RunSource& b) {
  return a.font == b.font && std::abs(a.eff_size - b.eff_size) <= 0.01 && a.r == b.r &&
         a.g == b.g && a.b == b.b;
}

// 문단 하나 (#248): 정보 + 구간 원본(줄을 넘는 같은 서식은 합침) + 기하(쪽 사용자 좌표 — 가로
// 줄만이라 진행 방향 = +x, 다음 줄 = −y)
struct ParagraphBuild {
  std::shared_ptr<TextParagraphInfo> info;
  std::vector<RunSource> sources;
  std::vector<int> lines;  // analysis.lines index
  double ox = 0, oy = 0;   // 왼쪽(들여쓰기 없는) · 첫 줄 기준선
  double indent = 0, leading = 0, width = 0;
};

// precomputed 가 있으면(analysis.lines 와 같은 순서·길이) 줄 정보를 다시 만들지 않는다
std::vector<ParagraphBuild> build_paragraphs(
    FPDF_DOCUMENT doc, FPDF_PAGE page, const detail::PageAnalysis& analysis,
    const detail::PageSpace& space, const std::vector<TextLineInfo>* precomputed = nullptr) {
  std::vector<ParagraphBuild> out;
  if (FPDFPage_GetRotation(page) != 0)
    return out;  // 대체 글꼴 기저가 쪽 포인트라 첫 구현은 회전 0만
  std::vector<TextLineInfo> infos(analysis.lines.size());
  std::vector<bool> eligible(analysis.lines.size(), false);
  for (std::size_t i = 0; i < analysis.lines.size(); ++i) {
    const auto& line = analysis.lines[i];
    if (line.members.empty()) continue;
    infos[i] =
        precomputed != nullptr ? (*precomputed)[i] : line_info_of(doc, analysis, line, space);
    eligible[i] = infos[i].editable && infos[i].runs_consistent && line.container < 0;
  }
  const Rect unit = space.to_rect(0, 1, 0, 1);
  const double scale = std::max(unit.w, unit.h);
  for (const auto& para : detail::find_paragraphs(analysis, eligible)) {
    ParagraphBuild b;
    b.lines = para.lines;
    auto info = std::make_shared<TextParagraphInfo>();
    const auto& first_line = analysis.lines[static_cast<std::size_t>(para.lines.front())];
    const double em = std::max(first_line.size, 1.0);
    bool near_right = true, stretched = false;
    for (std::size_t n = 0; n < para.lines.size(); ++n) {
      const int li = para.lines[n];
      const auto& line = analysis.lines[static_cast<std::size_t>(li)];
      const TextLineInfo& line_info = infos[static_cast<std::size_t>(li)];
      info->line_ids.push_back(line_info.id);
      if (n > 0) info->text += ' ';
      info->text += line_info.text;
      if (n == 0) {
        info->bbox = line_info.bbox;
      } else {
        info->bbox = info->bbox.united(line_info.bbox);
      }
      if (n + 1 < para.lines.size() && para.align == detail::AnalyzedAlign::kLeft) {
        if (std::abs(line.ink_right - para.right) > 0.5 * em) near_right = false;
        // 한 구간 줄이 자연 폭보다 넓으면 늘린 줄 (Tw·TJ·Tc 어느 방식이든 잉크로 판정)
        if (line.runs.size() == 1 && line.ink_chars >= 2) {
          const auto& o = analysis.objects[static_cast<std::size_t>(line.members.front())];
          const double natural = natural_ink_width(doc, o, line.text);
          if (natural > 0.0 && (line.ink_right - line.ink_left) > natural + 0.5) stretched = true;
        }
      }
      for (RunSource& src : line_sources(analysis, line, line_info))
        b.sources.push_back(std::move(src));
      // 줄 경계 처리: 이 줄 첫 구간과 앞 줄 마지막 구간
      if (n > 0) {
        const std::size_t first_of_line = b.sources.size() - line.runs.size();
        RunSource& prev = b.sources[first_of_line - 1];
        RunSource& head = b.sources[first_of_line];
        if (same_style(prev, head)) {
          if (!prev.info.text.empty() && prev.info.text.back() != ' ') prev.info.text += ' ';
          prev.info.text += head.info.text;
          prev.objects.insert(prev.objects.end(), head.objects.begin(), head.objects.end());
          prev.info.gap_is_space = head.info.gap_is_space;
          prev.info.gap_after = head.info.gap_after;
          b.sources.erase(b.sources.begin() + static_cast<std::ptrdiff_t>(first_of_line));
        } else {
          prev.info.gap_is_space = true;
          prev.info.gap_after = 0.0;
        }
      }
    }
    if (b.sources.empty()) continue;
    const bool justified = para.align == detail::AnalyzedAlign::kLeft && near_right &&
                           (stretched || para.lines.size() >= 3);
    // 양쪽 맞춤 줄의 잉크 폭에는 늘린 낱말 간격이 들어 있어 구간 자간(#242)으로 잘못 읽힌다 —
    // 문단의 간격은 줄바꿈이 다시 정하므로 버린다 (PDFKit 은 0.1em 넘는 Tc 를 글자마다 띄어
    // 추출한다)
    if (justified)
      for (auto& src : b.sources) src.info.letter_spacing = 0.0;
    for (const auto& src : b.sources) info->runs.push_back(src.info);
    info->runs.back().gap_after = 0.0;
    info->runs.back().gap_is_space = false;
    info->line_count = static_cast<int>(para.lines.size());
    info->id = std::string(kParagraphPrefix) + info->line_ids.front() + "/" +
               std::to_string(info->line_count);
    info->width = (para.right - para.left) * scale;
    info->first_indent = std::max(0.0, para.first_left - para.left) * scale;
    info->leading = para.leading * scale;
    info->alignment = para.align == detail::AnalyzedAlign::kCenter  ? ParagraphAlign::kCenter
                      : para.align == detail::AnalyzedAlign::kRight ? ParagraphAlign::kRight
                      : justified                                   ? ParagraphAlign::kJustified
                                                                    : ParagraphAlign::kLeft;
    info->font_name = b.sources.front().info.font_name;
    info->font_size = b.sources.front().info.font_size;
    info->color = b.sources.front().info.color;
    b.ox = para.left;
    b.oy = first_line.baseline;
    b.indent = std::max(0.0, para.first_left - para.left);
    b.leading = para.leading;
    b.width = para.right - para.left;
    b.info = std::move(info);
    out.push_back(std::move(b));
  }
  return out;
}

// 줄 id 또는 OnPdf 상자 id 의 구간. 줄은 분석 결과(line_info_of 의 runs)를, 상자는 마크 run 으로
// 묶은 객체를 쓴다. 상자에 run 마크가 하나도 없으면 상자 전체가 한 구간
Result<std::vector<RunSource>> run_sources_of(FPDF_DOCUMENT doc, detail::ReadPage& read,
                                              const detail::PageSpace& space, std::string_view id) {
  FPDF_PAGE page = read.get();
  std::vector<RunSource> out;
  if (id.starts_with(kBoxPrefix)) {
    struct Item {
      FPDF_PAGEOBJECT obj;
      std::string run;
    };
    std::vector<Item> items;
    const int count = FPDFPage_CountObjects(page);
    for (int i = 0; i < count; ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
      if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
      if (mark_string(mark, "box") != id) continue;
      items.push_back({obj, mark_string(mark, "run")});
    }
    if (items.empty()) return make_error(ErrorCode::kInvalidArgument, "line not found");
    const bool has_runs =
        std::any_of(items.begin(), items.end(), [](const Item& it) { return !it.run.empty(); });
    std::vector<bool> gap_space_before;
    for (std::size_t i = 0; i < items.size(); ++i) {
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(items[i].obj);
      if (out.empty() || (has_runs && items[i].run != items[i - 1].run)) {
        RunSource src;
        fill_source_style(src, items[i].obj);
        src.info.font_name = base_font_name(src.font);
        const FontStyle style = font_style_of(src.font);
        src.info.weight = style.weight;
        src.info.italic = style.italic;
        src.info.font_size = src.eff_size;
        src.info.color = {static_cast<std::uint8_t>(src.r), static_cast<std::uint8_t>(src.g),
                          static_cast<std::uint8_t>(src.b), static_cast<std::uint8_t>(src.a)};
        src.info.font_embedded = src.font != nullptr && FPDFFont_GetIsEmbedded(src.font) == 1;
        src.info.font_subset = has_subset_tag(src.font);
        src.info.font_type3 = is_type3(src.font);
        src.info.original_font = mark_string(mark, "ofont") == "1";
        if (const std::string ls = mark_string(mark, "ls"); !ls.empty() && has_runs)
          src.info.letter_spacing = parse_points(ls);  // 구간 자간 (#242)
        src.info.baseline_origin = space.to_pt(src.matrix[4], src.matrix[5]);
        gap_space_before.push_back(mark_string(mark, "gs") == "1");
        out.push_back(std::move(src));
        if (!has_runs) {  // 옛 상자: 원문 전체가 한 구간
          const std::string box_text = mark_blob(mark, "box_text");
          out.back().info.text = box_text.empty() ? mark_blob(mark, "text") : box_text;
        }
      }
      out.back().objects.push_back(items[i].obj);
      if (has_runs) {
        if (mark_string(mark, "br") == "1")
          out.back().info.text += '\n';  // 문단 강제 줄바꿈 (#248)
        out.back().info.text += mark_blob(mark, "text");
      }
    }
    // 구간 사이 간격: 앞 구간 마지막 객체 끝 → 다음 구간 첫 객체 시작 (진행 방향)
    const double hx = std::hypot(out.front().matrix[0], out.front().matrix[1]);
    const double dx = hx > 0 ? out.front().matrix[0] / hx : 1.0;
    const double dy = hx > 0 ? out.front().matrix[1] / hx : 0.0;
    for (std::size_t i = 0; i + 1 < out.size(); ++i) {
      const auto prev = along_bounds(out[i].objects.back(), dx, dy);
      const auto next = along_bounds(out[i + 1].objects.front(), dx, dy);
      if (prev && next) out[i].info.gap_after = next->first - prev->second;
      out[i].info.gap_is_space = gap_space_before[i + 1];
    }
    return out;
  }
  const detail::PageAnalysis* analyzed = read.analysis();
  if (analyzed == nullptr) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
  const detail::PageAnalysis& analysis = *analyzed;
  if (id.starts_with(kParagraphPrefix)) {  // 문단 (#248)
    for (auto& para : build_paragraphs(doc, page, analysis, space)) {
      if (para.info->id == id) return std::move(para.sources);
    }
    return make_error(ErrorCode::kInvalidArgument, "paragraph not found");
  }
  for (const auto& line : analysis.lines) {
    if (line.members.empty() || detail::line_id_of(analysis, line) != id) continue;
    return line_sources(analysis, line, line_info_of(doc, analysis, line, space));
  }
  return make_error(ErrorCode::kInvalidArgument, "line not found");
}

// 원래 글꼴에 글리프가 없는 글자를 out(UTF-8)에 더한다 (#334). 임베딩되지 않았거나 Type3 면 "없는
// 글자" 가 아니라 글꼴 자체를 못 쓴 것이라 더하지 않는다
void collect_missing(FPDF_FONT font, const std::u32string& chars, std::string& out) {
  constexpr std::size_t kMax = 16;
  if (font == nullptr || FPDFFont_GetIsEmbedded(font) != 1 || is_type3(font)) return;
  std::u32string have = detail::utf8_to_utf32(out);
  for (const char32_t c : chars) {
    if (have.size() >= kMax) break;
    if (have.find(c) != std::u32string::npos || detail::font_covers(font, std::u32string(1, c)))
      continue;  // 공백은 font_covers 가 늘 참
    have.push_back(c);
  }
  out = detail::utf32_to_utf8(have);
}

bool source_covers(const RunSource& src, const std::u32string& chars) {
  return src.font != nullptr && FPDFFont_GetIsEmbedded(src.font) == 1 && !is_type3(src.font) &&
         detail::font_covers(src.font, chars);
}

}  // namespace

namespace {

// 문단으로 고친 OnPdf 상자 (#248): 첫 객체의 마크 para·width·lead·indent·align·px 와 그 객체의
// 현재 행렬로 문단 기하를 되살린다. 원점은 행렬에서(ox = e − indent − px, oy = f) — 상자를 끌어
// 옮기거나 아래 내용 내리기(#252)로 옮겨도 그 자리에서 다시 나뉜다 (0.15.0 은 마크 ox·oy 를 읽어 옛
// 자리로 돌아갔다; px 가 없는 0.15.0 상자는 첫 조각 x 가 늘 0). 문단 상자가 아니면 nullopt
Result<std::optional<ParagraphBuild>> box_paragraph(FPDF_DOCUMENT doc, detail::ReadPage& read,
                                                    const detail::PageSpace& space,
                                                    std::string_view id) {
  if (!id.starts_with(kBoxPrefix)) return std::optional<ParagraphBuild>{};
  auto sources = run_sources_of(doc, read, space, id);
  if (!sources) return std::unexpected(sources.error());
  FPDF_PAGEOBJECT first = sources->front().objects.front();
  FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(first);
  if (mark_string(mark, "para") != "1") return std::optional<ParagraphBuild>{};
  const Rect unit = space.to_rect(0, 1, 0, 1);
  const double scale = std::max(unit.w, unit.h);
  ParagraphBuild b;
  FS_MATRIX m{};
  if (!FPDFPageObj_GetMatrix(first, &m))
    return make_error(ErrorCode::kInvalidState, "FPDFPageObj_GetMatrix failed");
  b.width = parse_points(mark_string(mark, "width"));
  b.leading = parse_points(mark_string(mark, "lead"));
  b.indent = parse_points(mark_string(mark, "indent"));
  b.ox = m.e - b.indent - parse_points(mark_string(mark, "px"));
  b.oy = m.f;
  auto info = std::make_shared<TextParagraphInfo>();
  info->id = std::string(id);
  info->text = mark_blob(mark, "box_text");
  info->width = b.width * scale;
  info->leading = b.leading * scale;
  info->first_indent = b.indent * scale;
  info->alignment = align_of(mark_string(mark, "align"));
  int max_line = 0;
  bool has_box = false;
  for (const auto& src : *sources) {
    for (FPDF_PAGEOBJECT obj : src.objects) {
      max_line = std::max(max_line, std::atoi(mark_string(onpdf_mark_of(obj), "ln").c_str()));
      float l = 0, bt = 0, r = 0, t = 0;
      if (!FPDFPageObj_GetBounds(obj, &l, &bt, &r, &t)) continue;
      const Rect box = space.to_rect(l, r, bt, t);
      info->bbox = has_box ? info->bbox.united(box) : box;
      has_box = true;
    }
    info->runs.push_back(src.info);
  }
  info->line_count = max_line + 1;
  info->font_name = sources->front().info.font_name;
  info->font_size = sources->front().info.font_size;
  info->color = sources->front().info.color;
  b.sources = std::move(*sources);
  b.info = std::move(info);
  return std::optional<ParagraphBuild>{std::move(b)};
}

// 문단 id("q:") 또는 문단 상자 id 의 문단
Result<ParagraphBuild> paragraph_of(FPDF_DOCUMENT doc, detail::ReadPage& read,
                                    const detail::PageSpace& space, std::string_view id) {
  FPDF_PAGE page = read.get();
  if (id.starts_with(kBoxPrefix)) {
    auto box = box_paragraph(doc, read, space, id);
    if (!box) return std::unexpected(box.error());
    if (!*box) return make_error(ErrorCode::kInvalidArgument, "not a paragraph box");
    return std::move(**box);
  }
  const detail::PageAnalysis* analyzed = read.analysis();
  if (analyzed == nullptr) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
  const detail::PageAnalysis& analysis = *analyzed;
  for (auto& para : build_paragraphs(doc, page, analysis, space)) {
    if (para.info->id == id) return std::move(para);
  }
  return make_error(ErrorCode::kInvalidArgument, "paragraph not found");
}

}  // namespace

Result<int> PdfiumDocument::debug_check_object_texts(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  ScopedTextPage text_page(FPDFText_LoadPage(page->get()));
  if (!text_page) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
  return detail::count_object_text_mismatches(page->get(), text_page.get());
}

namespace {

// 수술이 고칠 객체의 PDFium 위치를 순번에 적는다 (#393). 좌표는 컨테이너 콘텐츠 좌표 (Form 안
// 객체면 Form 좌표 — container_matrix 를 곱하지 않는다). 셰이딩은 자기 위치가 없어 대조하지 않는다
void expect_place(ExpectedPlaces& out, FPDF_PAGEOBJECT obj, int ordinal) {
  FS_MATRIX m{};
  if (obj == nullptr || ordinal < 0 || !FPDFPageObj_GetMatrix(obj, &m)) return;
  const auto box_of = [&](double l, double b, double r, double t) {
    PlaceBox box{1e300, 1e300, -1e300, -1e300};
    for (const double x : {l, r}) {
      for (const double y : {b, t}) {
        const double px = m.a * x + m.c * y + m.e, py = m.b * x + m.d * y + m.f;
        box = {std::min(box[0], px), std::min(box[1], py), std::max(box[2], px),
               std::max(box[3], py)};
      }
    }
    return box;
  };
  switch (FPDFPageObj_GetType(obj)) {
    case FPDF_PAGEOBJ_TEXT: {
      float size = 0;
      FPDFTextObj_GetFontSize(obj, &size);
      out.text[ordinal] = {m.e, m.f, std::abs(size) * std::hypot(m.c, m.d)};
      break;
    }
    case FPDF_PAGEOBJ_IMAGE:
      out.images[ordinal] = box_of(0, 0, 1, 1);
      break;
    case FPDF_PAGEOBJ_FORM:
      out.forms[ordinal] = box_of(0, 0, 1, 1);
      break;
    case FPDF_PAGEOBJ_PATH: {
      // 경계 상자는 선 폭·이음새를 포함하므로 점으로 잰다
      double l = 1e300, b = 1e300, r = -1e300, t = -1e300;
      const int count = FPDFPath_CountSegments(obj);
      for (int i = 0; i < count; ++i) {
        float x = 0, y = 0;
        if (!FPDFPathSegment_GetPoint(FPDFPath_GetPathSegment(obj, i), &x, &y)) continue;
        l = std::min(l, static_cast<double>(x));
        r = std::max(r, static_cast<double>(x));
        b = std::min(b, static_cast<double>(y));
        t = std::max(t, static_cast<double>(y));
      }
      if (l <= r) out.paths[ordinal] = box_of(l, b, r, t);
      break;
    }
    default:
      break;
  }
}

void add_expected(ExpectedPlaces& to, const ExpectedPlaces& from) {
  to.text.insert(from.text.begin(), from.text.end());
  to.images.insert(from.images.begin(), from.images.end());
  to.forms.insert(from.forms.begin(), from.forms.end());
  to.paths.insert(from.paths.begin(), from.paths.end());
}

}  // namespace

Result<PdfiumDocument::ObjectMapCheck> PdfiumDocument::debug_check_object_map(
    int page_index, const std::vector<std::uint8_t>& bytes) const {
  PdfiumLibrary::assert_current_thread();
  auto page = load_page(page_index);
  if (!page) return std::unexpected(page.error());
  auto actual = QpdfTools::content_places(bytes, password_, page_index);
  if (!actual) return std::unexpected(actual.error());
  ObjectMapCheck out;
  const auto compare = [&](int container, const char* kind, const auto& got, const auto& want) {
    if (got.size() != want.size()) {
      ++out.count_mismatches;
      return;
    }
    for (const auto& [ordinal, expected] : want) {
      const double ratio = place_distance(got[static_cast<std::size_t>(ordinal)], expected) /
                           place_tolerance(expected);
      ++out.checked;
      out.worst = std::max(out.worst, ratio);
      if (ratio <= 1.0) continue;
      if (++out.mismatches == 1)
        out.first = std::to_string(container) + "/" + kind + " " + std::to_string(ordinal) + " x" +
                    std::to_string(ratio);
    }
  };
  const auto check = [&](int container, const std::vector<FPDF_PAGEOBJECT>& objects) {
    const auto it = actual->find(container);
    if (it == actual->end()) {
      ++out.count_mismatches;
      return;
    }
    ExpectedPlaces want;
    std::map<int, int> next;  // 종류 → 순번
    for (FPDF_PAGEOBJECT obj : objects) expect_place(want, obj, next[FPDFPageObj_GetType(obj)]++);
    compare(container, "text", it->second.text, want.text);
    compare(container, "image", it->second.images, want.images);
    compare(container, "form", it->second.forms, want.forms);
    compare(container, "path", it->second.paths, want.paths);
  };
  std::vector<FPDF_PAGEOBJECT> objects;
  const int count = FPDFPage_CountObjects(page->get());
  for (int i = 0; i < count; ++i)
    if (FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i)) objects.push_back(obj);
  check(-1, objects);
  int form_index = 0;
  for (FPDF_PAGEOBJECT form : objects) {
    if (FPDFPageObj_GetType(form) != FPDF_PAGEOBJ_FORM) continue;
    std::vector<FPDF_PAGEOBJECT> children;
    const int n = FPDFFormObj_CountObjects(form);
    for (int i = 0; i < n; ++i)
      if (FPDF_PAGEOBJECT obj = FPDFFormObj_GetObject(form, static_cast<unsigned long>(i)))
        children.push_back(obj);
    check(form_index++, children);
  }
  return out;
}

Result<std::vector<TextLineInfo>> PdfiumDocument::text_lines(int page_index) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageAnalysis* analyzed = (*page)->analysis();
  if (analyzed == nullptr) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
  const detail::PageAnalysis& analysis = *analyzed;
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  // 줄 정보는 한 번만 만든다 (문단 판정이 같은 값을 쓴다)
  std::vector<TextLineInfo> infos(analysis.lines.size());
  for (std::size_t i = 0; i < analysis.lines.size(); ++i) {
    if (!analysis.lines[i].members.empty())
      infos[i] = line_info_of(doc_.get(), analysis, analysis.lines[i], space);
  }
  for (auto& para : build_paragraphs(doc_.get(), (*page)->get(), analysis, space, &infos)) {
    std::shared_ptr<const TextParagraphInfo> shared = para.info;
    for (const int li : para.lines) infos[static_cast<std::size_t>(li)].paragraph = shared;
  }
  std::vector<TextLineInfo> out;
  for (std::size_t i = 0; i < analysis.lines.size(); ++i) {
    if (!analysis.lines[i].members.empty()) out.push_back(std::move(infos[i]));
  }
  return out;
}

Result<TextParagraphInfo> PdfiumDocument::text_paragraph(int page_index,
                                                         std::string_view id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  auto para = paragraph_of(doc_.get(), **page, space, id);
  if (!para) return std::unexpected(para.error());
  return *para->info;
}

namespace {

// 문단·상자·줄 id 의 서식 구간 원천 (measure_run_glyphs·run_glyph_table 공용)
Result<std::vector<RunSource>> resolve_run_sources(FPDF_DOCUMENT doc, detail::ReadPage& read,
                                                   const detail::PageSpace& space,
                                                   std::string_view id) {
  if (id.starts_with(kParagraphPrefix) || id.starts_with(kBoxPrefix)) {
    auto para = paragraph_of(doc, read, space, id);
    if (para) return std::move(para->sources);
    if (!id.starts_with(kBoxPrefix)) return std::unexpected(para.error());
  }
  return run_sources_of(doc, read, space, id);
}

// 원천 글꼴로 글자 하나의 전진 폭 (쪽 포인트, 자간 제외)
Result<double> source_glyph_width(const RunSource& src, const detail::PageSpace& space,
                                  char32_t c) {
  const Rect unit = space.to_rect(0, 1, 0, 1);
  const double scale = std::max(unit.w, unit.h);
  const double hx = std::hypot(src.matrix[0], src.matrix[1]);
  float w = 0;
  if (!FPDFFont_GetGlyphWidth(src.font, static_cast<uint32_t>(c), src.size, &w))
    return make_error(ErrorCode::kInvalidState, "FPDFFont_GetGlyphWidth failed");
  return static_cast<double>(w) * (hx > 0 ? hx : 1.0) * scale;
}

}  // namespace

Result<std::vector<double>> PdfiumDocument::measure_run_glyphs(int page_index, std::string_view id,
                                                               int run,
                                                               std::string_view utf8) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  auto sources = resolve_run_sources(doc_.get(), **page, space, id);
  if (!sources) return std::unexpected(sources.error());
  if (run < 0 || run >= static_cast<int>(sources->size()))
    return make_error(ErrorCode::kInvalidArgument, "run out of range");
  const RunSource& src = (*sources)[static_cast<std::size_t>(run)];
  if (src.font == nullptr) return make_error(ErrorCode::kInvalidState, "no font");
  std::vector<double> out;
  for (const char32_t c : detail::utf8_to_utf32(utf8)) {
    auto w = source_glyph_width(src, space, c);
    if (!w) return std::unexpected(w.error());
    out.push_back(*w);
  }
  return out;
}

namespace {
// 원천 하나의 글자별 폭 표 (원본 글꼴이 못 그리는 글자는 nullopt — 확정 때 대체 글꼴)
Result<std::vector<std::optional<double>>> glyph_table_of(const RunSource& src,
                                                          const detail::PageSpace& space,
                                                          std::string_view utf8) {
  std::vector<std::optional<double>> out;
  for (const char32_t c : detail::utf8_to_utf32(utf8)) {
    if (!source_covers(src, std::u32string(1, c))) {
      out.emplace_back(std::nullopt);
      continue;
    }
    auto w = source_glyph_width(src, space, c);
    if (!w) return std::unexpected(w.error());
    out.emplace_back(*w);
  }
  return out;
}
}  // namespace

Result<std::vector<std::optional<double>>> PdfiumDocument::run_glyph_table(
    int page_index, std::string_view id, int run, std::string_view utf8) const {
  if (run < 0) return make_error(ErrorCode::kInvalidArgument, "run out of range");
  std::vector<std::string> run_chars(static_cast<std::size_t>(run) + 1);
  run_chars.back() = std::string(utf8);
  auto tables = run_glyph_tables(page_index, id, run_chars);
  if (!tables) return std::unexpected(tables.error());
  return std::move(tables->back());
}

Result<std::vector<std::vector<std::optional<double>>>> PdfiumDocument::run_glyph_tables(
    int page_index, std::string_view id, const std::vector<std::string>& run_chars) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  auto sources = resolve_run_sources(doc_.get(), **page, space, id);  // 한 번만
  if (!sources) return std::unexpected(sources.error());
  std::vector<std::vector<std::optional<double>>> out;
  out.reserve(run_chars.size());
  for (std::size_t run = 0; run < run_chars.size(); ++run) {
    if (run_chars[run].empty()) {
      out.emplace_back();
      continue;
    }
    if (run >= sources->size()) return make_error(ErrorCode::kInvalidArgument, "run out of range");
    auto table = glyph_table_of((*sources)[run], space, run_chars[run]);
    if (!table) return std::unexpected(table.error());
    out.push_back(std::move(*table));
  }
  return out;
}

Result<LineEditResult> PdfiumDocument::replace_paragraph(int page_index, std::string_view id,
                                                         const ParagraphReplacement& replacement) {
  if (replacement.pieces.empty()) return make_error(ErrorCode::kInvalidArgument, "empty paragraph");
  return edit_line(page_index, id, nullptr, &replacement);
}

Result<std::vector<TextRunInfo>> PdfiumDocument::line_runs(int page_index,
                                                           std::string_view line_id) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  auto sources = run_sources_of(doc_.get(), **page, space, line_id);
  if (!sources) return std::unexpected(sources.error());
  std::vector<TextRunInfo> out;
  for (auto& src : *sources) out.push_back(std::move(src.info));
  return out;
}

Result<bool> PdfiumDocument::run_font_covers(int page_index, std::string_view line_id, int run,
                                             std::string_view utf8) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  const detail::PageSpace space = detail::PageSpace::of((*page)->get());
  auto sources = run_sources_of(doc_.get(), **page, space, line_id);
  if (!sources) return std::unexpected(sources.error());
  if (run < 0 || run >= static_cast<int>(sources->size()))
    return make_error(ErrorCode::kInvalidArgument, "run out of range");
  return source_covers((*sources)[static_cast<std::size_t>(run)], detail::utf8_to_utf32(utf8));
}

Result<bool> PdfiumDocument::line_font_covers(int page_index, std::string_view line_id,
                                              std::string_view utf8) const {
  PdfiumLibrary::assert_current_thread();
  auto page = read_page(page_index);
  if (!page) return std::unexpected(page.error());
  FPDF_FONT font = nullptr;
  if (line_id.starts_with(kBoxPrefix)) {
    const int count = FPDFPage_CountObjects((*page)->get());
    for (int i = 0; i < count && font == nullptr; ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject((*page)->get(), i);
      if (obj != nullptr && FPDFPageObj_GetType(obj) == FPDF_PAGEOBJ_TEXT &&
          mark_string(onpdf_mark_of(obj), "box") == line_id) {
        font = FPDFTextObj_GetFont(obj);
      }
    }
  } else {
    const detail::PageAnalysis* analyzed = (*page)->analysis();
    if (analyzed == nullptr)
      return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
    const detail::PageAnalysis& analysis = *analyzed;
    for (const auto& line : analysis.lines) {
      if (!line.members.empty() && detail::line_id_of(analysis, line) == line_id) {
        font = analysis.objects[static_cast<std::size_t>(line.members.front())].font;
        break;
      }
    }
  }
  if (font == nullptr) return make_error(ErrorCode::kInvalidArgument, "line not found");
  if (FPDFFont_GetIsEmbedded(font) != 1 || is_type3(font)) return false;
  return detail::font_covers(font, detail::utf8_to_utf32(utf8));
}

Result<LineEditResult> PdfiumDocument::remove_text_line(int page_index, std::string_view line_id) {
  return edit_line(page_index, line_id, nullptr);
}

Result<LineEditResult> PdfiumDocument::replace_text_line(int page_index, std::string_view line_id,
                                                         const LineReplacement& replacement) {
  if (replacement.utf8.empty()) return make_error(ErrorCode::kInvalidArgument, "empty replacement");
  return edit_line(page_index, line_id, &replacement);
}

namespace {

// 자간(쪽 포인트, 부호 포함)을 넣을 쪽 직속 텍스트 객체들의 Tc fit (#77·#87). Tc(텍스트 공간) =
// spacing(사용자 단위) / 가로 배율, |Tc| ≤ 0.25em. 표시 연산자가 없거나 Form 안이거나 2글자
// 미만이면 건너뛴다. glyphs_known 이면 글자 수는 호출자가 이미 확인했다 — 지우기 전 원본 글자와
// 같은 자리에 같은 글자로 겹친 새 객체는 PDFium 추출이 중복으로 버려 추출 글이 비기 때문 (#242)
std::vector<ShowOpFit> spacing_fits(const detail::PageSpace& space,
                                    const detail::PageAnalysis& analysis,
                                    const std::vector<std::pair<FPDF_PAGEOBJECT, double>>& targets,
                                    bool glyphs_known = false) {
  std::vector<ShowOpFit> fits;
  const Rect unit = space.to_rect(0, 1, 0, 1);
  const double scale = std::max(unit.w, unit.h);
  if (!(scale > 0.0)) return fits;
  for (const auto& [obj, spacing] : targets) {
    if (std::abs(spacing) <= 1e-6) continue;
    const auto it = std::find_if(analysis.objects.begin(), analysis.objects.end(),
                                 [&](const auto& o) { return o.handle == obj; });
    if (it == analysis.objects.end() || it->ordinal < 0 || it->container >= 0) continue;
    float obj_size = 0;
    FS_MATRIX m{};
    if (!FPDFTextObj_GetFontSize(obj, &obj_size) || !FPDFPageObj_GetMatrix(obj, &m)) continue;
    const double hx = std::hypot(m.a, m.b);  // Tc 는 텍스트 x 축을 따라 가로 배율로 움직인다
    if (hx <= 0.0 || obj_size <= 0.0f || (!glyphs_known && it->text.size() < 2)) continue;
    const double limit = 0.25 * obj_size;
    const double tc = std::clamp((spacing / scale) / hx, -limit, limit);
    fits.push_back({-1, it->ordinal, tc});
  }
  return fits;
}

// 자간을 넣을 표시 연산자의 PDFium 위치 (#393)
void expect_fits(ExpectedPlaces& out, const detail::PageAnalysis& analysis,
                 const std::vector<ShowOpFit>& fits) {
  for (const ShowOpFit& fit : fits) {
    const auto it = std::find_if(
        analysis.objects.begin(), analysis.objects.end(),
        [&](const auto& o) { return o.container == fit.container && o.ordinal == fit.ordinal; });
    if (it != analysis.objects.end()) expect_place(out, it->handle, it->ordinal);
  }
}

// 폭 캐시와 현재 폭이 객체 집합·값 모두 같은가 (#94)
bool widths_match(const std::unordered_map<std::string, double>& cached,
                  const std::unordered_map<std::string, double>& current) {
  if (cached.size() != current.size()) return false;
  for (const auto& [id, width] : current) {
    const auto it = cached.find(id);
    if (it == cached.end() || std::abs(it->second - width) > 1e-3) return false;
  }
  return true;
}

// 정수 픽셀 사각형 [x0,x1)×[y0,y1)
struct PixelRect {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  [[nodiscard]] bool contains(int x, int y) const noexcept {
    return x >= x0 && x < x1 && y >= y0 && y < y1;
  }
};

// 마스크 사각형들 밖의 픽셀(RGB)이 모두 같은가 — 수술 뒤 밖 보존 검증 (#65·#207)
bool same_outside_mask(const Bitmap& A, const Bitmap& B, const std::vector<PixelRect>& mask) {
  if (A.width != B.width || A.height != B.height) return false;
  if (A.width <= 0 || A.height <= 0) return true;
  // 마스크를 한 번 래스터화한다 (글리프마다 사각형 하나라 픽셀마다 전부 보면 W·H·|mask|)
  const std::size_t stride = static_cast<std::size_t>(A.width);
  std::vector<std::uint8_t> masked_px(stride * static_cast<std::size_t>(A.height), 0);
  for (const PixelRect& m : mask) {
    for (int y = std::max(0, m.y0); y < std::min(A.height, m.y1); ++y) {
      for (int x = std::max(0, m.x0); x < std::min(A.width, m.x1); ++x)
        masked_px[static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x)] = 1;
    }
  }
  for (int y = 0; y < A.height; ++y) {
    for (int x = 0; x < A.width; ++x) {
      if (masked_px[static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x)]) continue;
      const std::uint8_t* pa = A.row(y) + x * 4;
      const std::uint8_t* pb = B.row(y) + x * 4;
      if (pa[0] != pb[0] || pa[1] != pb[1] || pa[2] != pb[2]) return false;
    }
  }
  return true;
}

// [x0,x1)×[y0,y1) 밖의 픽셀(RGB)이 모두 같은가 — 수술 뒤 줄 밖 보존 검증
bool same_outside(const Bitmap& A, const Bitmap& B, int x0, int y0, int x1, int y1) {
  return same_outside_mask(A, B, {PixelRect{x0, y0, x1, y1}});
}

// 사각형들(rects) 안의 픽셀 p 가 B 의 p − (0, dy_px) 와 같은가 — 아래 내용 내리기(#252) 검증.
// p 나 그 원래 자리가 exclude 안이면 건너뛴다(문단 영역)
bool same_shifted_inside(const Bitmap& A, const Bitmap& B, const std::vector<PixelRect>& rects,
                         int dy_px, const std::vector<PixelRect>& exclude) {
  if (A.width != B.width || A.height != B.height) return false;
  const auto excluded = [&](int x, int y) {
    for (const PixelRect& e : exclude)
      if (x >= e.x0 && x < e.x1 && y >= e.y0 && y < e.y1) return true;
    return false;
  };
  for (const PixelRect& r : rects) {
    for (int y = std::max(0, r.y0); y < std::min(A.height, r.y1); ++y) {
      const int src_y = y - dy_px;
      if (src_y < 0 || src_y >= B.height) continue;
      for (int x = std::max(0, r.x0); x < std::min(A.width, r.x1); ++x) {
        if (excluded(x, y) || excluded(x, src_y)) continue;
        const std::uint8_t* pa = A.row(y) + x * 4;
        const std::uint8_t* pb = B.row(src_y) + x * 4;
        if (pa[0] != pb[0] || pa[1] != pb[1] || pa[2] != pb[2]) return false;
      }
    }
  }
  return true;
}

// 쪽 포인트 사각형 → 여유 pad 를 둔 정수 픽셀 사각형 (배율 1)
PixelRect pixel_rect_of(const Rect& r, double pad) {
  return {static_cast<int>(std::floor(r.x - pad)), static_cast<int>(std::floor(r.y - pad)),
          static_cast<int>(std::ceil(r.right() + pad)),
          static_cast<int>(std::ceil(r.bottom() + pad))};
}

}  // namespace

// ---- 원본 이미지 옮기기·크기·삭제 (#463) ----

Result<DocumentStateId> PdfiumDocument::place_original_image(int page_index, std::string_view id,
                                                             Rect rect_pt) {
  if (!(rect_pt.w > 0.0) || !(rect_pt.h > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "rect must be positive");
  return edit_original_image(page_index, id, rect_pt);
}

Result<DocumentStateId> PdfiumDocument::remove_original_image(int page_index, std::string_view id) {
  return edit_original_image(page_index, id, std::nullopt);
}

Result<DocumentStateId> PdfiumDocument::edit_original_image(int page_index, std::string_view id,
                                                            std::optional<Rect> target) {
  PdfiumLibrary::assert_current_thread();
  if (!is_original_image_id(id))
    return make_error(ErrorCode::kInvalidArgument, "not an original image: " + std::string(id));
  if (signature_count() > 0)
    return make_error(ErrorCode::kUnsupported, "signed document: content cannot be rewritten");
  if (hazard_for(page_index) != nullptr)
    return make_error(ErrorCode::kUnsupported, "page cannot be rendered");
  struct Found {
    Rect bbox;
    std::array<double, 4> user{};  // left, bottom, right, top
    int objects = 0, ordinal = 0, images = 0;
    ExpectedPlaces expected;
    std::array<double, 4> page_box{}, target{};
  };
  const auto look = [&]() -> Result<Found> {
    auto shown = read_page(page_index);
    if (!shown) return std::unexpected(shown.error());
    detail::ReadPage* page = shown->get();
    auto [obj, index] = find_page_object(page->get(), id);
    float l = 0, b = 0, r = 0, t = 0;
    if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE ||
        !text_object_id_of(obj).empty() || !FPDFPageObj_GetBounds(obj, &l, &b, &r, &t))
      return make_error(ErrorCode::kInvalidArgument, "image not found: " + std::string(id));
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    Found out;
    out.bbox = space.to_rect(l, r, b, t);
    out.user = {l, b, r, t};
    out.objects = FPDFPage_CountObjects(page->get());
    for (int i = 0; i < out.objects; ++i) {
      if (FPDFPageObj_GetType(FPDFPage_GetObject(page->get(), i)) != FPDF_PAGEOBJ_IMAGE) continue;
      if (i < index) ++out.ordinal;
      ++out.images;
    }
    expect_place(out.expected, obj, out.ordinal);
    out.page_box = space.user_rect_of(
        {0, 0, FPDF_GetPageWidthF(page->get()), FPDF_GetPageHeightF(page->get())});
    if (target) out.target = space.user_rect_of(*target);
    return out;
  };
  if (auto found = look(); !found) return std::unexpected(found.error());

  // 떼어 둔 객체는 맨 뒤에 되돌린다 — 원본 이미지의 순번은 그대로다
  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  const auto fail = [&](Error error) -> Result<DocumentStateId> {
    (void)unpark_detached(*parked);
    return std::unexpected(std::move(error));
  };
  auto before = look();
  if (!before) return fail(before.error());
  auto before_render = verify_render(page_index);
  if (!before_render) return fail(before_render.error());
  auto pre = save_to_memory();
  if (!pre) return fail(pre.error());

  std::vector<std::uint8_t> bytes;
  std::string refusal;
  if (target) {
    const auto& u = before->user;
    const auto& n = before->target;
    const double w = u[2] - u[0], h = u[3] - u[1];
    if (!(w > 1e-6) || !(h > 1e-6))
      return fail(Error{ErrorCode::kUnsupported, "image has an empty bounding box"});
    const double sx = (n[2] - n[0]) / w, sy = (n[3] - n[1]) / h;
    ContentRelocation edit;
    edit.image = before->ordinal;
    edit.image_count = before->images;
    edit.transform = {sx, 0, 0, sy, n[0] - u[0] * sx, n[1] - u[1] * sy};
    edit.page_box = before->page_box;
    edit.expected = before->expected;
    auto report = QpdfTools::relocate(*pre, password_, page_index, edit);
    if (!report) return fail(report.error());
    refusal = std::move(report->refusal);
    bytes = std::move(report->bytes);
  } else {
    RedactionSurgery surgery;
    surgery.page_index = page_index;
    surgery.image_ordinals[-1] = {before->ordinal};
    surgery.image_counts[-1] = before->images;
    surgery.expected[-1] = before->expected;
    auto report = QpdfTools::redact_content(*pre, password_, {surgery}, false);
    if (!report) return fail(report.error());
    refusal = std::move(report->refusal);
    bytes = std::move(report->bytes);
  }
  if (refusal == "clip") return fail(Error{ErrorCode::kUnsupported, std::string(kImageClipped)});
  if (!refusal.empty())
    return fail(Error{ErrorCode::kUnsupported, std::string(kOriginalImageRefused) + refusal});
  if (auto replaced = replace_bytes(std::move(bytes)); !replaced)
    return fail(replaced.error());  // 옛 문서가 그대로 살아 있다
  mark_touched(page_index);
  allow_read_page();  // 여기서부터는 읽기만 한다 (#471)
  const auto rollback = [&](Error error) -> Result<DocumentStateId> {
    (void)replace_bytes(*pre);
    return fail(std::move(error));
  };
  std::vector<PixelRect> mask{pixel_rect_of(before->bbox, 2.0)};
  if (target) {
    auto after = look();
    if (!after) return rollback(after.error());
    const auto off = [](double a, double b) { return std::abs(a - b) > 0.05; };
    if (after->objects != before->objects || off(after->bbox.x, target->x) ||
        off(after->bbox.y, target->y) || off(after->bbox.w, target->w) ||
        off(after->bbox.h, target->h))
      return rollback(Error{ErrorCode::kSaveVerifyFailed,
                            std::string(kOriginalImageRefused) + "other objects changed"});
    mask.push_back(pixel_rect_of(*target, 2.0));
  } else {
    auto shown = read_page(page_index);
    if (!shown) return rollback(shown.error());
    detail::ReadPage* page = shown->get();
    if (FPDFPage_CountObjects(page->get()) != before->objects - 1)
      return rollback(Error{ErrorCode::kSaveVerifyFailed,
                            std::string(kOriginalImageRefused) + "other objects changed"});
  }
  auto after_render = verify_render(page_index);
  if (!after_render) return rollback(after_render.error());
  if (!same_outside_mask(**before_render, **after_render, mask))
    return rollback(Error{ErrorCode::kSaveVerifyFailed,
                          std::string(kOriginalImageRefused) + "other content changed"});
  if (auto unparked = unpark_detached(*parked); !unparked) return rollback(unparked.error());
  return store_state(*pre);
}

// ---- 원본 글 옮기기 (#465) ----

Result<DocumentStateId> PdfiumDocument::move_original_text(int page_index, std::string_view id,
                                                           Point delta_pt) {
  PdfiumLibrary::assert_current_thread();
  if (signature_count() > 0)
    return make_error(ErrorCode::kUnsupported, "signed document: content cannot be rewritten");
  if (hazard_for(page_index) != nullptr)
    return make_error(ErrorCode::kUnsupported, "page cannot be rendered");
  if (!std::isfinite(delta_pt.x) || !std::isfinite(delta_pt.y))
    return make_error(ErrorCode::kInvalidArgument, "delta must be finite");
  struct Found {
    ContentRelocation edit;
    std::vector<PixelRect> mask;
    std::set<int> targets;  // 쪽 객체 index
    double du = 0, dv = 0;
  };
  const auto refused = [](std::string_view why) {
    return make_error(ErrorCode::kUnsupported,
                      std::string(kOriginalTextRefused) + std::string(why));
  };
  const auto look = [&]() -> Result<Found> {
    auto shown = read_page(page_index);
    if (!shown) return std::unexpected(shown.error());
    detail::ReadPage* page = shown->get();
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    const detail::PageAnalysis* analyzed = page->analysis();
    if (analyzed == nullptr)
      return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
    const detail::PageAnalysis& analysis = *analyzed;
    std::set<std::string> lines;
    if (id.starts_with(kParagraphPrefix)) {
      for (const auto& para : build_paragraphs(doc_.get(), page->get(), analysis, space))
        if (para.info->id == id)
          lines.insert(para.info->line_ids.begin(), para.info->line_ids.end());
    } else {
      lines.insert(std::string(id));
    }
    Found out;
    const auto basis = space.user_matrix_at({0.0, 0.0});
    out.du = basis[0] * delta_pt.x - basis[2] * delta_pt.y;
    out.dv = basis[1] * delta_pt.x - basis[3] * delta_pt.y;
    std::size_t matched = 0;
    for (const detail::AnalyzedLine& line : analysis.lines) {
      if (line.members.empty() || !lines.contains(detail::line_id_of(analysis, line))) continue;
      ++matched;
      const TextLineInfo info = line_info_of(doc_.get(), analysis, line, space);
      if (!info.movable()) return refused(info.reason);
      for (const int member : line.members) {
        const auto& o = analysis.objects[static_cast<std::size_t>(member)];
        if (o.container >= 0) return refused("form");
        if (o.ordinal < 0 || !o.has_bounds) return refused("no-objects");
        out.edit.text[o.ordinal] = {o.left, o.bottom, o.right, o.top};
        expect_place(out.edit.expected, o.handle, o.ordinal);
        out.targets.insert(o.index);
        const Rect box = space.to_rect(o.left, o.right, o.bottom, o.top);
        out.mask.push_back(pixel_rect_of(box, 2.0));
        out.mask.push_back(
            pixel_rect_of({box.x + delta_pt.x, box.y + delta_pt.y, box.w, box.h}, 2.0));
      }
    }
    if (matched == 0 || matched != lines.size())
      return make_error(ErrorCode::kInvalidArgument, "text not found: " + std::string(id));
    out.edit.text_count = analysis.page_text_objects;
    out.edit.transform = {1, 0, 0, 1, out.du, out.dv};
    out.edit.page_box = space.user_rect_of(
        {0, 0, FPDF_GetPageWidthF(page->get()), FPDF_GetPageHeightF(page->get())});
    return out;
  };
  // 쪽 객체의 종류와 자리 — 고른 글만 Δ 만큼 움직였는지 본다
  struct ObjectPlace {
    int type = 0;
    FS_MATRIX matrix{};
  };
  const auto places = [&]() -> Result<std::vector<ObjectPlace>> {
    auto shown = read_page(page_index);
    if (!shown) return std::unexpected(shown.error());
    detail::ReadPage* page = shown->get();
    std::vector<ObjectPlace> out(
        static_cast<std::size_t>(std::max(0, FPDFPage_CountObjects(page->get()))));
    for (std::size_t i = 0; i < out.size(); ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), static_cast<int>(i));
      out[i].type = FPDFPageObj_GetType(obj);
      (void)FPDFPageObj_GetMatrix(obj, &out[i].matrix);
    }
    return out;
  };
  if (auto found = look(); !found) return std::unexpected(found.error());

  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  const auto fail = [&](Error error) -> Result<DocumentStateId> {
    (void)unpark_detached(*parked);
    return std::unexpected(std::move(error));
  };
  auto found = look();
  if (!found) return fail(found.error());
  auto before = places();
  if (!before) return fail(before.error());
  auto before_render = verify_render(page_index);
  if (!before_render) return fail(before_render.error());
  auto pre = save_to_memory();
  if (!pre) return fail(pre.error());
  auto report = QpdfTools::relocate(*pre, password_, page_index, found->edit);
  if (!report) return fail(report.error());
  if (!report->refusal.empty()) return fail(refused(report->refusal).error());
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced)
    return fail(replaced.error());  // 옛 문서가 그대로 살아 있다
  mark_touched(page_index);
  allow_read_page();  // 여기서부터는 읽기만 한다 (#471)
  const auto rollback = [&](Error error) -> Result<DocumentStateId> {
    (void)replace_bytes(*pre);
    return fail(std::move(error));
  };
  const auto changed = [&](const char* what) {
    return rollback(Error{ErrorCode::kSaveVerifyFailed, std::string(kOriginalTextRefused) + what});
  };
  auto after = places();
  if (!after) return rollback(after.error());
  if (after->size() != before->size()) return changed("other objects changed");
  for (std::size_t i = 0; i < after->size(); ++i) {
    const FS_MATRIX &a = (*before)[i].matrix, &b = (*after)[i].matrix;
    const bool ours = found->targets.contains(static_cast<int>(i));
    const double ex = a.e + (ours ? found->du : 0.0), ey = a.f + (ours ? found->dv : 0.0);
    if ((*before)[i].type != (*after)[i].type || std::abs(b.e - ex) > 0.05 ||
        std::abs(b.f - ey) > 0.05 || std::abs(a.a - b.a) > 1e-3 || std::abs(a.b - b.b) > 1e-3 ||
        std::abs(a.c - b.c) > 1e-3 || std::abs(a.d - b.d) > 1e-3)
      return changed("other objects changed");
  }
  auto after_render = verify_render(page_index);
  if (!after_render) return rollback(after_render.error());
  if (!same_outside_mask(**before_render, **after_render, found->mask))
    return changed("other content changed");
  if (auto unparked = unpark_detached(*parked); !unparked) return rollback(unparked.error());
  return store_state(*pre);
}

namespace {

using UserBox = std::array<double, 4>;  // l, b, r, t (쪽 사용자 좌표)

std::optional<UserBox> user_bounds(FPDF_PAGEOBJECT obj) {
  float l = 0, b = 0, r = 0, t = 0;
  if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) return std::nullopt;
  return UserBox{l, b, r, t};
}

bool boxes_hit(const UserBox& p, const UserBox& q) {
  return p[0] < q[2] - 0.5 && q[0] < p[2] - 0.5 && p[1] < q[3] - 0.5 && q[1] < p[3] - 0.5;
}

// 아래 내용 내리기 계획 (#252)
struct PushPlan {
  std::string refusal;  // 비면 가능 ("push-…")
  ContentShift shift;
  ExpectedPlaces expected;                 // 내릴 객체의 PDFium 위치 (#393)
  double dy_pt = 0.0;                      // 내리는 거리 (정수 pt, 쪽 포인트 아래 = +)
  std::vector<Rect> moved_old, moved_new;  // 쪽 포인트
};

// 문단의 옛·새 영역(사용자 좌표)으로 같은 단의 아래 내용을 고른다. 텍스트 순번은 분석의 것.
// 아래 내용은 세로로 이어진 덩어리 단위로 위에서부터 Δ 만큼 내리고, 다음 덩어리까지의 빈칸이
// Δ + 행간 이상이면 거기서 멈춘다 — 큰 빈칸이 늘어난 만큼을 흡수하고 꼬리말·쪽 번호는 남는다
PushPlan plan_push(FPDF_PAGE page, const detail::PageSpace& space,
                   const detail::PageAnalysis& analysis,
                   const std::vector<FPDF_PAGEOBJECT>& old_objects,
                   const std::vector<FPDF_PAGEOBJECT>& inserted, const UserBox& old_area,
                   const UserBox& new_area, double leading, double page_height_pt) {
  PushPlan plan;
  const auto refuse = [&](const char* why) {
    plan.refusal = why;
    return plan;
  };
  if (FPDFPage_GetRotation(page) != 0) return refuse("push-unsupported");
  const double growth = old_area[1] - new_area[1];
  if (growth < 0.5) return refuse("push-no-growth");
  plan.dy_pt = std::ceil(growth - 1e-6);
  plan.shift.dy = -plan.dy_pt;  // 회전 0: 쪽 포인트 아래 = 사용자 y 감소
  const double lo = std::min(old_area[0], new_area[0]), hi = std::max(old_area[2], new_area[2]);
  const double old_bottom = old_area[1];
  std::map<FPDF_PAGEOBJECT, int> text_ordinal;
  for (const auto& o : analysis.objects)
    if (o.container < 0) text_ordinal[o.handle] = o.ordinal;
  const auto skip = [&](FPDF_PAGEOBJECT obj) {
    return std::find(old_objects.begin(), old_objects.end(), obj) != old_objects.end() ||
           std::find(inserted.begin(), inserted.end(), obj) != inserted.end();
  };
  struct Item {
    FPDF_PAGEOBJECT obj;
    UserBox box;
    bool moved;
    std::set<int>* target;
    int ordinal;
  };
  std::vector<Item> items;
  int images = 0, forms = 0, paths = 0, shadings = 0;
  const int count = FPDFPage_CountObjects(page);
  for (int i = 0; i < count; ++i) {
    FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
    if (obj == nullptr) continue;
    const int type = FPDFPageObj_GetType(obj);
    int ordinal = -1;
    std::set<int>* target = nullptr;
    if (type == FPDF_PAGEOBJ_IMAGE) {
      ordinal = images++;
      target = &plan.shift.image_ordinals;
    } else if (type == FPDF_PAGEOBJ_FORM) {
      ordinal = forms++;
      target = &plan.shift.form_ordinals;
    } else if (type == FPDF_PAGEOBJ_PATH) {
      ordinal = paths++;
      target = &plan.shift.path_ordinals;
    } else if (type == FPDF_PAGEOBJ_SHADING) {
      ordinal = shadings++;
      target = &plan.shift.shading_ordinals;
    } else if (type == FPDF_PAGEOBJ_TEXT) {
      const auto it = text_ordinal.find(obj);
      ordinal = it == text_ordinal.end() ? -1 : it->second;
      target = &plan.shift.text_ordinals;
    }
    if (skip(obj)) continue;
    const auto box = user_bounds(obj);
    if (!box) continue;
    const bool below = (*box)[3] <= old_bottom + 0.5 && (*box)[0] < hi && (*box)[2] > lo;
    items.push_back({obj, *box, below, target, ordinal});
  }
  plan.shift.image_count = images;
  plan.shift.form_count = forms;
  plan.shift.path_count = paths;
  plan.shift.shading_count = shadings;
  // 덩어리: 아래 후보를 위부터 보며, 앞 덩어리 아래 끝과 겹치거나 닿으면 같은 덩어리
  std::vector<Item*> below_items;
  for (Item& it : items)
    if (it.moved) below_items.push_back(&it);
  std::sort(below_items.begin(), below_items.end(),
            [](const Item* a, const Item* b) { return a->box[3] > b->box[3]; });
  double frontier = old_bottom;  // 앞(문단 또는 앞 덩어리)의 원래 아래 끝
  bool stopped = false;
  for (std::size_t k = 0; k < below_items.size();) {
    double cluster_bottom = below_items[k]->box[1];
    std::size_t end = k + 1;
    while (end < below_items.size() && below_items[end]->box[3] >= cluster_bottom - 0.5) {
      cluster_bottom = std::min(cluster_bottom, below_items[end]->box[1]);
      ++end;
    }
    const double gap = frontier - below_items[k]->box[3];
    if (stopped || gap >= plan.dy_pt + leading) stopped = true;
    for (std::size_t j = k; j < end; ++j) below_items[j]->moved = !stopped;
    frontier = cluster_bottom;
    k = end;
  }
  bool unsupported = false;
  for (const Item& it : items) {
    if (!it.moved) continue;
    if (it.target == nullptr || it.ordinal < 0) {
      unsupported = true;  // 알 수 없는 객체·빈 글
    } else {
      it.target->insert(it.ordinal);
      expect_place(plan.expected, it.obj, it.ordinal);
    }
  }
  if (unsupported) return refuse("push-unsupported");
  // 쪽 밖
  for (const Item& it : items) {
    if (!it.moved) continue;
    Rect r = space.to_rect(it.box[0], it.box[2], it.box[1], it.box[3]);
    plan.moved_old.push_back(r);
    r.y += plan.dy_pt;
    plan.moved_new.push_back(r);
    if (r.bottom() > page_height_pt + 0.5) return refuse("push-overflows-page");
  }
  // 옮긴 내용이 지나가는 띠(문단 가로 범위 × 옮긴 것의 새 아래 끝 ~ 옛 문단 아래)와 겹치는 주석·폼
  // 칸 — 쪽 내용 위에 따로 그려져 함께 움직이지 않는다
  double swept_bottom = old_bottom;
  for (const Item& it : items)
    if (it.moved) swept_bottom = std::min(swept_bottom, it.box[1] - plan.dy_pt);
  const int annots = std::max(0, FPDFPage_GetAnnotCount(page));
  for (int i = 0; i < annots; ++i) {
    ScopedAnnotation annot(FPDFPage_GetAnnot(page, i));
    if (!annot || FPDFAnnot_GetSubtype(annot.get()) == FPDF_ANNOT_POPUP) continue;
    FS_RECTF rect{};
    if (!FPDFAnnot_GetRect(annot.get(), &rect)) continue;
    const double bottom = std::min(rect.bottom, rect.top), top = std::max(rect.bottom, rect.top);
    if (bottom < old_bottom - 0.5 && top > swept_bottom + 0.5 &&
        std::min(rect.left, rect.right) < hi - 0.5 && std::max(rect.left, rect.right) > lo + 0.5)
      return refuse("push-annotations");
  }
  // 충돌: 옮기지 않는 것이 옮긴 것의 새 자리나 새 문단과 새로 겹친다
  for (const Item& still : items) {
    if (still.moved) continue;
    if (boxes_hit(still.box, new_area) && !boxes_hit(still.box, old_area))
      return refuse("push-collides");
    for (const Item& m : items) {
      if (!m.moved) continue;
      UserBox shifted = m.box;
      shifted[1] -= plan.dy_pt;
      shifted[3] -= plan.dy_pt;
      if (boxes_hit(still.box, shifted) && !boxes_hit(still.box, m.box))
        return refuse("push-collides");
    }
  }
  if (plan.moved_new.empty()) return refuse("push-no-growth");  // 내릴 것이 없다 — 겹침은 옆
  return plan;
}

}  // namespace

Result<std::optional<LineEditResult>> PdfiumDocument::swap_line_codes(int page_index,
                                                                      std::string_view line_id,
                                                                      const std::string& utf8) {
  const std::u32string wanted = detail::utf8_to_utf32(utf8);
  struct Target {
    CodeSwapPlan plan;
    Rect bbox;
    double eff_size = 0;
    int container = -1, first_index = -1;
    std::map<int, std::pair<double, double>> origins;  // 줄 객체 순번 → 원점 (쪽 사용자 좌표)
  };
  // 줄을 찾아 바꿀 글자를 고른다. 조건이 안 맞으면 nullopt (문서를 저장하기 전에 걸러 낸다)
  const auto target_of = [&]() -> Result<std::optional<Target>> {
    auto page = std::as_const(*this).read_page(page_index);
    if (!page) return std::unexpected(page.error());
    const detail::PageSpace space = detail::PageSpace::of((*page)->get());
    const detail::PageAnalysis* analyzed = (*page)->analysis();
    if (analyzed == nullptr)
      return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
    const detail::PageAnalysis& analysis = *analyzed;
    const auto line =
        std::find_if(analysis.lines.begin(), analysis.lines.end(), [&](const auto& l) {
          return !l.members.empty() && detail::line_id_of(analysis, l) == line_id;
        });
    if (line == analysis.lines.end() || line->runs.size() != 1 ||
        line->text.size() != wanted.size() || line->text == wanted)
      return std::nullopt;
    const TextLineInfo info = line_info_of(doc_.get(), analysis, *line, space);
    if (!info.editable || !info.font_embedded || info.font_type3) return std::nullopt;
    const auto& first = analysis.objects[static_cast<std::size_t>(line->members.front())];
    const std::vector<detail::GlyphInfo> glyphs = detail::collect_glyphs((*page)->text(), analysis);
    const std::vector<detail::LineChar> chars =
        detail::line_chars((*page)->text(), analysis, *line, glyphs);
    if (chars.size() != wanted.size()) return std::nullopt;
    Target out;
    std::u32string added;
    // 폭 차이로 거절될 것은 문서를 저장하기 전에 거른다 (정확한 판정은 swap_codes). 단위 em
    std::map<int, double> shift_of;
    const auto width_of = [&](char32_t c) {
      float w = 0;
      return FPDFFont_GetGlyphWidth(first.font, static_cast<uint32_t>(c), 1.0f, &w)
                 ? static_cast<double>(w)
                 : 0.0;
    };
    for (std::size_t i = 0; i < chars.size(); ++i) {
      if (chars[i].c == wanted[i]) continue;
      if (chars[i].glyph < 0) return std::nullopt;  // 위치 간격이 만든 공백
      const detail::GlyphInfo& g = glyphs[static_cast<std::size_t>(chars[i].glyph)];
      if (g.object < 0 || g.char_count != 1 || g.space || wanted[i] <= U' ' || wanted[i] == 0xA0 ||
          wanted[i] == 0x3000)
        return std::nullopt;
      const auto& o = analysis.objects[static_cast<std::size_t>(g.object)];
      if (o.actual_text || o.ordinal < 0) return std::nullopt;
      out.plan.swaps.push_back({o.container, o.ordinal, g.index,
                                detail::glyph_count_of(glyphs, g.object), chars[i].c, wanted[i]});
      expect_place(out.plan.expected[o.container], o.handle, o.ordinal);
      added += wanted[i];
      double& shift = shift_of[g.object];
      shift += width_of(wanted[i]) - width_of(chars[i].c);
      double limit = 0.26;
      if (o.has_bounds && std::abs(o.dir_y) < 0.001 && o.eff_size > 0)
        limit = std::min(limit, 0.06 * ((o.right - o.left) / o.eff_size + 0.2));
      if (std::abs(shift) > limit) return std::nullopt;
    }
    if (!detail::font_covers(first.font, added)) return std::nullopt;
    out.plan.text_counts[-1] = analysis.page_text_objects;
    for (std::size_t c = 0; c < analysis.form_text_objects.size(); ++c)
      out.plan.text_counts[static_cast<int>(c)] = analysis.form_text_objects[c];
    out.bbox = info.bbox;
    out.eff_size = first.eff_size;
    out.container = first.container;
    out.first_index = first.index;
    for (const int k : line->members) {
      const auto& o = analysis.objects[static_cast<std::size_t>(k)];
      out.origins[o.ordinal] = {o.matrix[4], o.matrix[5]};
    }
    return out;
  };
  {
    auto preview = target_of();
    if (!preview) return std::unexpected(preview.error());
    if (!*preview) return std::nullopt;
  }

  // 떼어 둔 객체를 맨 뒤에 되돌린 바이트로 수술한다 (edit_line 과 같다). 기존 순번은 그대로다
  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  const auto skip = [&]() -> Result<std::optional<LineEditResult>> {
    if (auto back = unpark_detached(*parked); !back) return std::unexpected(back.error());
    return std::nullopt;
  };
  const auto fail = [&](Error error) -> Result<std::optional<LineEditResult>> {
    (void)unpark_detached(*parked);
    return std::unexpected(std::move(error));
  };
  auto target = target_of();
  if (!target) return fail(target.error());
  if (!*target) return skip();
  auto bytes = save_to_memory();
  if (!bytes) return fail(bytes.error());
  auto report = QpdfTools::swap_codes(*bytes, password_, page_index, (*target)->plan);
  if (!report || !report->refusal.empty()) return skip();  // 보통 수술이 사유를 다시 판단한다
  auto before_render = verify_render(page_index);
  if (!before_render) return fail(before_render.error());
  const DocumentStateId before = store_state(*bytes);
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced) {
    drop_document_state(before);
    return fail(replaced.error());  // 옛 문서가 그대로 살아 있다
  }

  mark_touched(page_index);
  allow_read_page();  // 여기서부터는 읽기만 한다 (#471)
  // 검증: 줄 글이 새 글이고, 줄 객체의 자리가 그대로이고, 줄 밖 픽셀이 같다. 쪽 핸들은 람다 안에서
  // 닫는다 (되돌리기가 문서를 다시 연다)
  const auto verified = [&]() -> bool {
    auto after_render = verify_render(page_index);
    auto shown = read_page(page_index);
    if (!after_render || !shown) return false;
    detail::ReadPage* page = shown->get();
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    const detail::PageAnalysis* analyzed = page->analysis();
    if (analyzed == nullptr) return false;
    const detail::PageAnalysis& analysis = *analyzed;
    const Target& t = **target;
    const auto line =
        std::find_if(analysis.lines.begin(), analysis.lines.end(), [&](const auto& l) {
          if (l.members.empty()) return false;
          const auto& o = analysis.objects[static_cast<std::size_t>(l.members.front())];
          return o.container == t.container && o.index == t.first_index;
        });
    if (line == analysis.lines.end() || line->text != wanted ||
        line->members.size() != t.origins.size())
      return false;
    for (const int k : line->members) {
      const auto& o = analysis.objects[static_cast<std::size_t>(k)];
      const auto origin = t.origins.find(o.ordinal);
      if (origin == t.origins.end() ||
          std::hypot(o.matrix[4] - origin->second.first, o.matrix[5] - origin->second.second) >
              0.02 * std::max(t.eff_size, 1.0))
        return false;
    }
    const double pad = std::max(2.0, 0.35 * t.eff_size);
    const Rect boxes[2] = {t.bbox, space.to_rect(line->left, line->right, line->bottom, line->top)};
    std::vector<PixelRect> mask;
    for (const Rect& box : boxes)
      mask.push_back({static_cast<int>(std::floor(box.x - pad)),
                      static_cast<int>(std::floor(box.y - pad)),
                      static_cast<int>(std::ceil(box.right() + pad)),
                      static_cast<int>(std::ceil(box.bottom() + pad))});
    return same_outside_mask(**before_render, **after_render, mask);
  };
  if (!verified()) {
    auto restored = replace_bytes(ByteStore::get(states_[before].bytes));
    drop_document_state(before);
    if (!restored) return fail(restored.error());
    return skip();
  }
  if (auto unparked = unpark_detached(*parked); !unparked) {
    (void)replace_bytes(ByteStore::get(states_[before].bytes));
    drop_document_state(before);
    return fail(unparked.error());
  }
  LineEditResult result;
  result.before = before;
  return result;
}

Result<LineEditResult> PdfiumDocument::edit_line(int page_index, std::string_view line_id,
                                                 const LineReplacement* replacement,
                                                 const ParagraphReplacement* paragraph) {
  PdfiumLibrary::assert_current_thread();
  if (signature_count() > 0) return make_error(ErrorCode::kUnsupported, "signed document");
  if (page_index >= 0 && page_index < page_count() && hazard_for(page_index) != nullptr)
    return make_error(ErrorCode::kUnsupported, "page cannot be rendered");  // 검증 렌더 불가 (#121)
  for (const auto& [id, d] : detached_) {
    if (d.foreign) return make_error(ErrorCode::kInvalidState, "foreign detached object");
  }
  // ---- 0. 글자 수가 같고 서식이 그대로면 코드만 바꾼다 (#394) — TJ 커닝·열 간격이 그대로 남는다
  if (replacement != nullptr && paragraph == nullptr && replacement->runs.empty() &&
      !replacement->force_fallback && !replacement->size && !replacement->color &&
      !line_id.starts_with(kBoxPrefix) && !line_id.starts_with(kParagraphPrefix)) {
    auto swapped = swap_line_codes(page_index, line_id, replacement->utf8);
    if (!swapped) return std::unexpected(swapped.error());
    if (*swapped) return std::move(**swapped);
  }
  // ---- 1. 수술 전 바이트(떼어 둔 객체를 맨 뒤에 되돌려 포함) → 상태 토큰. 새 텍스트를 넣기 전
  // 상태다.
  //         되돌린 객체가 분석에 보이도록 쪽 핸들은 그 뒤에 연다 (리뷰 W1) ----
  const bool onpdf_box = line_id.starts_with(kBoxPrefix);
  // OnPdf 상자 재수정도 수술로 한다(#79): 옛 객체를 순번으로 지우고 새 객체에 마크 ls 의 자간(TJ
  // 커닝)을 다시 넣는다. 취소는 상태 토큰 (이전에는 수술 없이 RemoveObject + GenerateContent 라
  // 커닝이 사라졌다)
  const bool needs_surgery = true;
  std::vector<ParkedDetached> parked;
  std::vector<std::uint8_t> token_bytes;
  const auto abort = [&](Result<LineEditResult> error) -> Result<LineEditResult> {
    if (needs_surgery) (void)unpark_detached(parked);
    return error;
  };
  if (needs_surgery) {
    auto p = park_detached();
    if (!p) return std::unexpected(p.error());
    parked = std::move(*p);
    auto bytes = save_to_memory();
    if (!bytes) return abort(std::unexpected(bytes.error()));
    token_bytes = std::move(*bytes);
  }
  // 앞에서 읽은 쪽이 지금 바이트 그대로면 이어 쓴다 (#471). 떼어 둔 객체를 되돌렸거나 위의 저장
  // 준비가 문서를 다시 열었으면 이미 버려졌다 — 그래서 저장 뒤에 챙긴다
  std::shared_ptr<detail::ReadPage> page;
  std::shared_ptr<const Bitmap> before_render;
  if (parked.empty() && read_page_index_ == page_index) {
    page = read_page_;
    before_render = read_render_;
  }
  note_touched(page_index);
  if (page == nullptr) {
    auto loaded = load_page(page_index);
    if (!loaded) return abort(std::unexpected(loaded.error()));
    page = std::make_shared<detail::ReadPage>(std::move(*loaded));
  }
  const detail::PageSpace space = detail::PageSpace::of(page->get());

  // ---- 2. 원래 줄 해석: OnPdf 상자(수술 없음) 또는 분석 줄(수술) ----
  std::vector<FPDF_PAGEOBJECT> old_objects;  // 지울 객체 (쪽 또는 Form 안)
  FPDF_FONT font = nullptr;
  float size = 0;
  unsigned r = 0, g = 0, b = 0, a = 255;
  std::array<double, 6> matrix{1, 0, 0, 1, 0, 0};
  Rect line_bbox;
  double line_eff_size = 0;
  double line_spacing = 0;  // 원 줄 자간(pt) — 새 객체에 TJ 커닝으로 옮긴다 (#77)
  if (onpdf_box) {
    const int count = FPDFPage_CountObjects(page->get());
    for (int i = 0; i < count; ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
      if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
      if (mark_string(onpdf_mark_of(obj), "box") != line_id) continue;
      old_objects.push_back(obj);
      if (font == nullptr) {
        font = FPDFTextObj_GetFont(obj);
        FPDFTextObj_GetFontSize(obj, &size);
        FPDFPageObj_GetFillColor(obj, &r, &g, &b, &a);
        FS_MATRIX m{};
        if (FPDFPageObj_GetMatrix(obj, &m)) matrix = {m.a, m.b, m.c, m.d, m.e, m.f};
        line_eff_size =
            size * std::hypot(matrix[2], matrix[3]);  // 유효 크기 (서식 변경의 환산 기준)
        if (const std::string ls = mark_string(onpdf_mark_of(obj), "ls"); !ls.empty())
          line_spacing = parse_points(ls);
      }
    }
    if (old_objects.empty())
      return abort(make_error(ErrorCode::kInvalidArgument, "line not found"));
    // 줄 밖 검증 마스크의 바탕: 옛 상자 객체들의 영역 (#79: 상자 재수정도 수술)
    bool first_box = true;
    for (FPDF_PAGEOBJECT obj : old_objects) {
      float bl = 0, bb = 0, br = 0, bt = 0;
      if (!FPDFPageObj_GetBounds(obj, &bl, &bb, &br, &bt)) continue;
      const Rect box = space.to_rect(bl, br, bb, bt);
      if (first_box) {
        line_bbox = box;
        first_box = false;
      } else {
        const double x0 = std::min(line_bbox.x, box.x), y0 = std::min(line_bbox.y, box.y);
        const double x1 = std::max(line_bbox.right(), box.right()),
                     y1 = std::max(line_bbox.bottom(), box.bottom());
        line_bbox = {x0, y0, x1 - x0, y1 - y0};
      }
    }
  } else if (line_id.starts_with(kParagraphPrefix)) {  // 문단 (#248): 모든 줄의 객체
    if (paragraph == nullptr)
      return abort(make_error(ErrorCode::kInvalidArgument, "paragraph needs a paragraph edit"));
    auto para = paragraph_of(doc_.get(), *page, space, line_id);
    if (!para) return abort(std::unexpected(para.error()));
    for (const auto& src : para->sources)
      old_objects.insert(old_objects.end(), src.objects.begin(), src.objects.end());
    const RunSource& first = para->sources.front();
    font = first.font;
    size = first.size;
    r = first.r;
    g = first.g;
    b = first.b;
    a = first.a;
    matrix = first.matrix;
    line_bbox = para->info->bbox;
    line_eff_size = first.eff_size;
  } else {
    const detail::PageAnalysis* analyzed = page->analysis();
    if (analyzed == nullptr)
      return abort(make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed"));
    const detail::PageAnalysis& analysis = *analyzed;
    const detail::AnalyzedLine* target = nullptr;
    for (const auto& line : analysis.lines) {
      if (!line.members.empty() && detail::line_id_of(analysis, line) == line_id) {
        target = &line;
        break;
      }
    }
    if (target == nullptr) return abort(make_error(ErrorCode::kInvalidArgument, "line not found"));
    const TextLineInfo info = line_info_of(doc_.get(), analysis, *target, space);
    if (!info.editable) return abort(make_error(ErrorCode::kUnsupported, info.reason));
    line_spacing = info.letter_spacing;
    const auto& first = analysis.objects[static_cast<std::size_t>(target->members.front())];
    for (int k : target->members)
      old_objects.push_back(analysis.objects[static_cast<std::size_t>(k)].handle);
    font = first.font;
    size = first.size;
    r = first.r;
    g = first.g;
    b = first.b;
    a = first.a;
    matrix = first.matrix;
    line_bbox = info.bbox;
    line_eff_size = first.eff_size;
  }

  // ---- 3. 새 텍스트 (덧붙인 스트림에만 쓴다 — 원본 스트림을 더럽히지 않는다) ----
  LineEditResult result;
  // 문단 넘침 (#248·#252): 새로 늘어난 자리가 다른 내용과 겹치면 순번을 센 뒤(5단계) 내리기
  // 가능성까지 판정해 묻게 하거나 내린다
  bool paragraph_overlaps = false;
  std::optional<UserBox> paragraph_old_area, paragraph_new_area;
  double paragraph_leading = 0.0;  // 사용자 단위 (크기 비율 적용)
  std::vector<FPDF_PAGEOBJECT> inserted;
  // 구간 수정의 자간 대상 (#242): 새 객체 → 자간(pt). 비면 줄 자간(line_spacing)을 모든 새 객체에
  std::vector<std::pair<FPDF_PAGEOBJECT, double>> run_targets;
  const auto remove_inserted = [&] {
    for (FPDF_PAGEOBJECT obj : inserted) {
      if (FPDFPage_RemoveObject(page->get(), obj)) FPDFPageObj_Destroy(obj);
    }
    if (!inserted.empty()) (void)FPDFPage_GenerateContent(page->get());
    inserted.clear();
  };
  const auto fail = [&](Result<LineEditResult> error) -> Result<LineEditResult> {
    remove_inserted();
    if (needs_surgery) (void)unpark_detached(parked);
    return error;
  };

  if (paragraph != nullptr) {
    // ---- 문단 리플로우 (#248): 조각을 문단 왼쪽·첫 줄 기준선에서 (x, 줄) 자리에 놓는다 ----
    line_spacing = 0.0;
    auto para = paragraph_of(doc_.get(), *page, space, line_id);
    if (!para) return fail(std::unexpected(para.error()));
    const std::vector<RunSource>& sources = para->sources;
    const RunSource& base = sources.front();
    const ParagraphAlign align = paragraph->align.value_or(para->info->alignment);
    if (align == ParagraphAlign::kCenter || align == ParagraphAlign::kRight)
      para->indent = 0.0;  // 정렬을 바꿨다 (#331) — 원래 가운데·오른쪽이면 이미 0
    double ratio = 1.0;
    if (paragraph->size) {
      if (!(*paragraph->size > 0.0))
        return fail(make_error(ErrorCode::kInvalidArgument, "font size must be positive"));
      if (base.eff_size > 0.0) ratio = *paragraph->size / base.eff_size;
    }
    const Rect unit = space.to_rect(0, 1, 0, 1);
    const double scale = std::max(unit.w, unit.h) > 0 ? std::max(unit.w, unit.h) : 1.0;
    const double leading = para->leading * ratio;  // 글자가 커지면 행간도 같은 비율
    paragraph_leading = leading;
    const std::string box = onpdf_box ? std::string(line_id) : new_box_id();
    const auto set_mark = [&](FPDF_PAGEOBJECT obj, const char* key, const std::string& value) {
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
      return mark != nullptr &&
             FPDFPageObjMark_SetStringParam(doc_.get(), obj, mark, key, value.c_str());
    };
    for (std::size_t k = 0; k < paragraph->pieces.size(); ++k) {
      const ParagraphPiece& piece = paragraph->pieces[k];
      if (piece.source < 0 || piece.source >= static_cast<int>(sources.size()))
        return fail(make_error(ErrorCode::kInvalidArgument, "piece source out of range"));
      if (piece.utf8.empty()) return fail(make_error(ErrorCode::kInvalidArgument, "empty piece"));
      const RunSource& src = sources[static_cast<std::size_t>(piece.source)];
      const double x = piece.x / scale + (piece.line == 0 ? para->indent : 0.0);
      const double e = para->ox + x;
      const double f = para->oy - leading * piece.line;
      std::vector<FPDF_PAGEOBJECT> piece_objects;
      if (piece.fallback_line < 0) {
        if (!source_covers(src, detail::utf8_to_utf32(piece.utf8)))
          return fail(make_error(ErrorCode::kInvalidArgument,
                                 "original font cannot draw run " + std::to_string(piece.source)));
        ScopedFPDFPageObject obj(
            FPDFPageObj_CreateTextObj(doc_.get(), src.font, static_cast<float>(src.size * ratio)));
        if (!obj)
          return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_CreateTextObj failed"));
        const std::vector<unsigned short> wide = detail::to_wide(piece.utf8);
        if (!FPDFText_SetText(obj.get(), reinterpret_cast<FPDF_WIDESTRING>(wide.data())))
          return fail(make_error(ErrorCode::kInvalidState, "FPDFText_SetText failed"));
        const unsigned cr = paragraph->color ? paragraph->color->r : src.r;
        const unsigned cg = paragraph->color ? paragraph->color->g : src.g;
        const unsigned cb = paragraph->color ? paragraph->color->b : src.b;
        if (!FPDFPageObj_SetFillColor(obj.get(), cr, cg, cb, src.a))
          return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetFillColor failed"));
        FPDFPageObj_Transform(obj.get(), src.matrix[0], src.matrix[1], src.matrix[2], src.matrix[3],
                              e, f);
        FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
        const std::string id = new_text_id();
        const auto* text_bytes = reinterpret_cast<const unsigned char*>(piece.utf8.data());
        if (mark == nullptr ||
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", id.c_str()) ||
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "box", box.c_str()) ||
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ofont", "1") ||
            !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "text", text_bytes,
                                          static_cast<unsigned long>(piece.utf8.size())))
          return fail(make_error(ErrorCode::kInvalidState, "cannot set marks"));
        FPDF_PAGEOBJECT raw = obj.release();
        FPDFPage_InsertObject(page->get(), raw);
        inserted.push_back(raw);
        piece_objects.push_back(raw);
        result.ids.push_back(id);
      } else {
        const auto spec_it = paragraph->fallback_specs.find(piece.source);
        if (spec_it == paragraph->fallback_specs.end() ||
            piece.fallback_line >= static_cast<int>(spec_it->second.lines.size()))
          return fail(make_error(ErrorCode::kInvalidArgument, "missing fallback line"));
        TextObjectsSpec spec = spec_it->second;
        TextLineSpec line = spec.lines[static_cast<std::size_t>(piece.fallback_line)];
        line.origin = space.to_pt(e, f);
        line.text = piece.utf8;
        if (paragraph->color) {
          line.color.r = paragraph->color->r;
          line.color.g = paragraph->color->g;
          line.color.b = paragraph->color->b;
        }
        spec.lines = {line};
        spec.box = box;
        spec.box_text.clear();
        spec.write_box = true;
        spec.width = 0.0;
        spec.letter_spacing = 0.0;  // ls 는 아래에서 줄 맞춤 Tc 와 합쳐 쓴다
        spec.ids.clear();
        auto added = add_text_objects_to(page->get(), spec);
        if (!added) return fail(std::unexpected(added.error()));
        for (const std::string& id : added->ids) {
          if (auto [obj, index] = find_page_object(page->get(), id); obj != nullptr) {
            inserted.push_back(obj);
            piece_objects.push_back(obj);
          }
          result.ids.push_back(id);
        }
        result.used_fallback = true;
        // 글꼴을 고른 편집(#331)이면 앱이 이 값을 쓰지 않는다 (Command 의 font_chosen)
        collect_missing(src.font, detail::utf8_to_utf32(piece.utf8), result.missing_text);
        if (std::find(result.fallback_runs.begin(), result.fallback_runs.end(), piece.source) ==
            result.fallback_runs.end())
          result.fallback_runs.push_back(piece.source);
      }
      // 마크: 구간·줄·강제 줄바꿈·자간(구간 자간 + 줄 맞춤 Tc), 첫 조각에 문단 기하
      const double line_tc = piece.line < static_cast<int>(paragraph->line_tc.size())
                                 ? paragraph->line_tc[static_cast<std::size_t>(piece.line)]
                                 : 0.0;
      const double spacing = src.info.letter_spacing * ratio + line_tc;
      std::u32string glyphs = detail::utf8_to_utf32(piece.utf8);
      while (!glyphs.empty() && glyphs.back() == U' ') glyphs.pop_back();
      for (FPDF_PAGEOBJECT obj : piece_objects) {
        if (!set_mark(obj, "run", std::to_string(piece.source)) ||
            !set_mark(obj, "ln", std::to_string(piece.line)) ||
            (piece.forced_break && !set_mark(obj, "br", "1")) ||
            (std::abs(spacing) > 1e-6 && !set_mark(obj, "ls", format_points(spacing))))
          return fail(make_error(ErrorCode::kInvalidState, "cannot set paragraph marks"));
        if (std::abs(spacing) > 1e-6 && glyphs.size() >= 2) run_targets.emplace_back(obj, spacing);
      }
      if (k == 0 && !piece_objects.empty()) {
        FPDF_PAGEOBJECT obj = piece_objects.front();
        FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
        const auto* box_bytes = reinterpret_cast<const unsigned char*>(paragraph->text.data());
        if (!set_mark(obj, "para", "1") || !set_mark(obj, "width", format_points(para->width)) ||
            !set_mark(obj, "lead", format_points(leading)) ||
            !set_mark(obj, "indent", format_points(para->indent)) ||
            !set_mark(obj, "align", align_mark(align)) ||
            !set_mark(obj, "px", format_points(paragraph->pieces.front().x / scale)) ||
            mark == nullptr ||
            !FPDFPageObjMark_SetBlobParam(doc_.get(), obj, mark, "box_text", box_bytes,
                                          static_cast<unsigned long>(paragraph->text.size())))
          return fail(make_error(ErrorCode::kInvalidState, "cannot set paragraph marks"));
      }
    }
    if (!FPDFPage_GenerateContent(page->get()))
      return fail(make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed"));
    result.box = box;
    // 넘침: 쪽 밖이면 거절, 새로 늘어난 자리가 다른 내용과 겹치면 묻게 한다 (문서는 아직 그대로)
    const auto bounds_of = [](FPDF_PAGEOBJECT obj) -> std::optional<std::array<double, 4>> {
      float l = 0, bt = 0, rr = 0, t = 0;
      if (!FPDFPageObj_GetBounds(obj, &l, &bt, &rr, &t)) return std::nullopt;
      return std::array<double, 4>{l, bt, rr, t};
    };
    const auto unite = [](std::optional<std::array<double, 4>>& acc,
                          const std::array<double, 4>& v) {
      if (!acc) {
        acc = v;
        return;
      }
      (*acc)[0] = std::min((*acc)[0], v[0]);
      (*acc)[1] = std::min((*acc)[1], v[1]);
      (*acc)[2] = std::max((*acc)[2], v[2]);
      (*acc)[3] = std::max((*acc)[3], v[3]);
    };
    std::optional<std::array<double, 4>> new_area, old_area;
    for (FPDF_PAGEOBJECT obj : inserted)
      if (auto v = bounds_of(obj)) unite(new_area, *v);
    for (FPDF_PAGEOBJECT obj : old_objects)
      if (auto v = bounds_of(obj)) unite(old_area, *v);
    paragraph_old_area = old_area;
    paragraph_new_area = new_area;
    if (new_area) {
      auto page_box = page_size(page_index);
      const Rect pt = space.to_rect((*new_area)[0], (*new_area)[2], (*new_area)[1], (*new_area)[3]);
      if (page_box && (pt.x < -0.5 || pt.y < -0.5 || pt.right() > page_box->width + 0.5 ||
                       pt.bottom() > page_box->height + 0.5))
        return fail(make_error(ErrorCode::kUnsupported, "paragraph-overflows-page"));
      if (!paragraph->allow_overlap) {
        const auto hits = [](const std::array<double, 4>& p, const std::array<double, 4>& q) {
          return p[0] < q[2] - 0.5 && q[0] < p[2] - 0.5 && p[1] < q[3] - 0.5 && q[1] < p[3] - 0.5;
        };
        const int count = FPDFPage_CountObjects(page->get());
        for (int i = 0; i < count; ++i) {
          FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
          if (obj == nullptr ||
              std::find(inserted.begin(), inserted.end(), obj) != inserted.end() ||
              std::find(old_objects.begin(), old_objects.end(), obj) != old_objects.end())
            continue;
          const auto v = bounds_of(obj);
          if (!v || !hits(*v, *new_area)) continue;
          if (old_area && hits(*v, *old_area)) continue;  // 원래도 겹쳐 있던 것(배경 등)
          paragraph_overlaps = true;
          break;
        }
      }
    }
  } else if (replacement != nullptr && !replacement->runs.empty()) {
    // ---- 구간 수정 (#239): 구간마다 자기 글꼴·크기·색으로 새 객체를 만들어 이어 배치한다 ----
    line_spacing = 0.0;  // 구간별 자간은 아직 없다 (섞인 줄은 원래도 0)
    auto sources = run_sources_of(doc_.get(), *page, space, line_id);
    if (!sources) return fail(std::unexpected(sources.error()));
    const RunSource& base = sources->front();
    double ratio = 1.0;
    if (replacement->size) {
      if (!(*replacement->size > 0.0))
        return fail(make_error(ErrorCode::kInvalidArgument, "font size must be positive"));
      if (base.eff_size > 0.0) ratio = *replacement->size / base.eff_size;
    }
    const double hx = std::hypot(base.matrix[0], base.matrix[1]);
    const double dx = hx > 0 ? base.matrix[0] / hx : 1.0, dy = hx > 0 ? base.matrix[1] / hx : 0.0;
    const std::string box = onpdf_box ? std::string(line_id) : new_box_id();
    std::string full_text;
    for (std::size_t k = 0; k < replacement->runs.size(); ++k) {
      if (k > 0 && replacement->runs[k].gap_is_space) full_text += ' ';
      full_text += replacement->runs[k].utf8;
    }
    const auto set_run_marks = [&](FPDF_PAGEOBJECT obj, std::size_t k,
                                   const RunReplacement& rep) -> bool {
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
      if (mark == nullptr) return false;
      const std::string run = std::to_string(k);
      if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj, mark, "run", run.c_str())) return false;
      if (k > 0 && rep.gap_is_space &&
          !FPDFPageObjMark_SetStringParam(doc_.get(), obj, mark, "gs", "1"))
        return false;
      return true;
    };
    double prev_end = 0.0;
    // 줄 시작 (첫 구간 첫 객체 경계 상자의 진행 방향 시작). 첫 구간을 통째로 지우면 남은 첫 구간이
    // 이 자리로 온다 (S3)
    const auto line_start = base.objects.empty() ? std::optional<std::pair<double, double>>{}
                                                 : along_bounds(base.objects.front(), dx, dy);
    for (std::size_t k = 0; k < replacement->runs.size(); ++k) {
      const RunReplacement& rep = replacement->runs[k];
      if (rep.source < 0 || rep.source >= static_cast<int>(sources->size()))
        return fail(make_error(ErrorCode::kInvalidArgument, "run source out of range"));
      if (rep.utf8.empty()) return fail(make_error(ErrorCode::kInvalidArgument, "empty run text"));
      const RunSource& src = (*sources)[static_cast<std::size_t>(rep.source)];
      // 기준선: 첫 구간 기준선 시작 + (구간 기준선 − 첫 구간) × 비율. 진행 방향 자리는 아래 배치가
      // 다시 정한다 — 직각 방향(위·아래 첨자) 오프셋만 비율대로 남는다
      const double run_spacing = rep.letter_spacing * ratio;  // 자간도 크기 비율로 (#242)
      const double e = base.matrix[4] + (src.matrix[4] - base.matrix[4]) * ratio;
      const double f = base.matrix[5] + (src.matrix[5] - base.matrix[5]) * ratio;
      std::vector<FPDF_PAGEOBJECT> run_objects;
      if (!replacement->force_fallback && source_covers(src, detail::utf8_to_utf32(rep.utf8))) {
        ScopedFPDFPageObject obj(
            FPDFPageObj_CreateTextObj(doc_.get(), src.font, static_cast<float>(src.size * ratio)));
        if (!obj)
          return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_CreateTextObj failed"));
        const std::vector<unsigned short> wide = detail::to_wide(rep.utf8);
        if (!FPDFText_SetText(obj.get(), reinterpret_cast<FPDF_WIDESTRING>(wide.data())))
          return fail(make_error(ErrorCode::kInvalidState, "FPDFText_SetText failed"));
        const unsigned cr = replacement->color ? replacement->color->r : src.r;
        const unsigned cg = replacement->color ? replacement->color->g : src.g;
        const unsigned cb = replacement->color ? replacement->color->b : src.b;
        if (!FPDFPageObj_SetFillColor(obj.get(), cr, cg, cb, src.a))
          return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetFillColor failed"));
        FPDFPageObj_Transform(obj.get(), src.matrix[0], src.matrix[1], src.matrix[2], src.matrix[3],
                              e, f);
        const std::string id = new_text_id();
        FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
        if (mark == nullptr)
          return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_AddMark failed"));
        const auto* text_bytes = reinterpret_cast<const unsigned char*>(rep.utf8.data());
        const auto* box_bytes = reinterpret_cast<const unsigned char*>(full_text.data());
        if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", id.c_str()) ||
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "box", box.c_str()) ||
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ofont", "1") ||
            !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "text", text_bytes,
                                          static_cast<unsigned long>(rep.utf8.size())) ||
            (k == 0 &&
             !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "box_text", box_bytes,
                                           static_cast<unsigned long>(full_text.size())))) {
          return fail(make_error(ErrorCode::kInvalidState, "cannot set marks"));
        }
        if (!set_run_marks(obj.get(), k, rep))
          return fail(make_error(ErrorCode::kInvalidState, "cannot set run marks"));
        if (std::abs(run_spacing) > 1e-6 &&
            !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ls",
                                            format_points(run_spacing).c_str()))
          return fail(make_error(ErrorCode::kInvalidState, "cannot set mark ls"));
        FPDF_PAGEOBJECT raw = obj.release();
        FPDFPage_InsertObject(page->get(), raw);
        inserted.push_back(raw);
        run_objects.push_back(raw);
        result.ids.push_back(id);
      } else {
        if (!rep.fallback)
          return fail(make_error(ErrorCode::kInvalidArgument,
                                 "original font cannot draw run " + std::to_string(rep.source)));
        TextObjectsSpec spec = *rep.fallback;
        spec.box = box;
        spec.box_text = k == 0 ? full_text : std::string();
        spec.write_box = true;
        spec.letter_spacing = run_spacing;  // 마크 ls (Tc 는 아래 수술에서)
        spec.ids.clear();
        if (spec.lines.empty())
          return fail(make_error(ErrorCode::kInvalidArgument, "empty fallback spec"));
        spec.lines.resize(1);  // 구간은 한 줄
        spec.lines.front().origin = space.to_pt(e, f);
        spec.lines.front().text = rep.utf8;
        if (replacement->color) {
          spec.lines.front().color.r = replacement->color->r;
          spec.lines.front().color.g = replacement->color->g;
          spec.lines.front().color.b = replacement->color->b;
        }
        auto added = add_text_objects_to(page->get(), spec);
        if (!added) return fail(std::unexpected(added.error()));
        for (const std::string& id : added->ids) {
          if (auto [obj, index] = find_page_object(page->get(), id); obj != nullptr) {
            inserted.push_back(obj);
            run_objects.push_back(obj);
            if (!set_run_marks(obj, k, rep))
              return fail(make_error(ErrorCode::kInvalidState, "cannot set run marks"));
          }
          result.ids.push_back(id);
        }
        result.used_fallback = true;
        result.fallback_runs.push_back(rep.source);
        if (!replacement->force_fallback)
          collect_missing(src.font, detail::utf8_to_utf32(rep.utf8), result.missing_text);
      }
      // 진행 방향 배치: 첫 구간은 원래 기준선 시작, 다음 구간은 앞 구간 끝 + 원래 간격 × 비율
      double lo = 1e18, hi = -1e18;
      for (FPDF_PAGEOBJECT obj : run_objects) {
        if (auto range = along_bounds(obj, dx, dy)) {
          lo = std::min(lo, range->first);
          hi = std::max(hi, range->second);
        }
      }
      if (lo > hi)
        return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_GetBounds failed"));
      // 자간(Tc)은 수술이 넣으므로 지금 경계 상자에는 없다 — 늘어날 폭을 미리 더한다 (#242)
      std::u32string glyphs = detail::utf8_to_utf32(rep.utf8);
      while (!glyphs.empty() && glyphs.back() == U' ') glyphs.pop_back();
      if (std::abs(run_spacing) > 1e-6 && glyphs.size() >= 2) {
        for (FPDF_PAGEOBJECT obj : run_objects) run_targets.emplace_back(obj, run_spacing);
        const Rect unit = space.to_rect(0, 1, 0, 1);
        const double scale = std::max(unit.w, unit.h);
        float obj_size = 0;
        FS_MATRIX m{};
        if (scale > 0.0 && !run_objects.empty() &&
            FPDFTextObj_GetFontSize(run_objects.front(), &obj_size) &&
            FPDFPageObj_GetMatrix(run_objects.front(), &m)) {
          const double obj_hx = std::hypot(m.a, m.b);
          const double limit = 0.25 * obj_size;
          if (obj_hx > 0.0 && obj_size > 0.0f) {
            const double tc = std::clamp((run_spacing / scale) / obj_hx, -limit, limit);
            hi += tc * obj_hx * static_cast<double>(glyphs.size() - 1);
          }
        }
      }
      double shift = 0.0;
      if (k > 0)
        shift = prev_end + rep.gap_before * ratio - lo;
      else if (rep.source != 0 && line_start)
        shift = line_start->first - lo;
      if (shift != 0.0) {
        for (FPDF_PAGEOBJECT obj : run_objects)
          FPDFPageObj_Transform(obj, 1, 0, 0, 1, shift * dx, shift * dy);
        hi += shift;
      }
      prev_end = hi;
    }
    if (!FPDFPage_GenerateContent(page->get()))
      return fail(make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed"));
    result.box = box;
  } else if (replacement != nullptr) {
    const std::u32string chars = detail::utf8_to_utf32(replacement->utf8);
    const bool covers = !replacement->force_fallback && font != nullptr &&
                        FPDFFont_GetIsEmbedded(font) == 1 && !is_type3(font) &&
                        detail::font_covers(font, chars);
    if (covers) {
      // 크기·색 변경(#69): 행렬(기준선·스케일)은 그대로 두고 객체 크기를 유효 크기 비율로 환산한다
      float new_size = size;
      if (replacement->size) {
        if (!(*replacement->size > 0.0))
          return fail(make_error(ErrorCode::kInvalidArgument, "font size must be positive"));
        if (line_eff_size > 0.0)
          new_size = static_cast<float>(size * (*replacement->size / line_eff_size));
      }
      if (replacement->color) {
        r = replacement->color->r;
        g = replacement->color->g;
        b = replacement->color->b;
      }
      ScopedFPDFPageObject obj(FPDFPageObj_CreateTextObj(doc_.get(), font, new_size));
      if (!obj)
        return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_CreateTextObj failed"));
      const std::vector<unsigned short> wide = detail::to_wide(replacement->utf8);
      if (!FPDFText_SetText(obj.get(), reinterpret_cast<FPDF_WIDESTRING>(wide.data()))) {
        return fail(make_error(ErrorCode::kInvalidState, "FPDFText_SetText failed"));
      }
      if (!FPDFPageObj_SetFillColor(obj.get(), r, g, b, a))
        return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_SetFillColor failed"));
      FPDFPageObj_Transform(obj.get(), matrix[0], matrix[1], matrix[2], matrix[3], matrix[4],
                            matrix[5]);
      const std::string id = new_text_id();
      const std::string box = onpdf_box ? std::string(line_id) : new_box_id();
      FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj.get(), "OnPdf");
      if (mark == nullptr)
        return fail(make_error(ErrorCode::kInvalidState, "FPDFPageObj_AddMark failed"));
      const auto* text_bytes = reinterpret_cast<const unsigned char*>(replacement->utf8.data());
      const auto text_len = static_cast<unsigned long>(replacement->utf8.size());
      if (!FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "id", id.c_str()) ||
          !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "box", box.c_str()) ||
          !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ofont", "1") ||
          !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "text", text_bytes,
                                        text_len) ||
          !FPDFPageObjMark_SetBlobParam(doc_.get(), obj.get(), mark, "box_text", text_bytes,
                                        text_len)) {
        return fail(make_error(ErrorCode::kInvalidState, "cannot set marks"));
      }
      if (std::abs(line_spacing) > 1e-6 &&
          !FPDFPageObjMark_SetStringParam(doc_.get(), obj.get(), mark, "ls",
                                          format_points(line_spacing).c_str())) {
        return fail(make_error(ErrorCode::kInvalidState, "cannot set mark ls"));
      }
      FPDF_PAGEOBJECT raw = obj.release();
      FPDFPage_InsertObject(page->get(), raw);
      inserted.push_back(raw);
      if (!FPDFPage_GenerateContent(page->get()))
        return fail(make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed"));
      result.box = box;
      result.ids = {id};
    } else {
      if (!replacement->fallback)
        return fail(make_error(ErrorCode::kInvalidArgument, "original font cannot draw the text"));
      TextObjectsSpec spec = *replacement->fallback;
      if (onpdf_box) spec.box = std::string(line_id);
      spec.letter_spacing = line_spacing;
      auto added = add_text_objects_to(page->get(), spec);
      if (!added) return fail(std::unexpected(added.error()));
      result.used_fallback = true;
      if (!replacement->force_fallback) collect_missing(font, chars, result.missing_text);
      result.box = added->box;
      result.ids = added->ids;
      for (const std::string& id : result.ids) {
        if (auto [obj, index] = find_page_object(page->get(), id); obj != nullptr)
          inserted.push_back(obj);
      }
    }
  }

  // ---- 5. 수술할 바이트(새 텍스트 포함)와 수술 전 렌더 (되돌린 객체가 보이는 상태 — 수술 뒤
  // 렌더와 같은 조건) ----
  // 새 객체는 아래 마스크 안이므로 넣기 전 렌더를 써도 밖 비교는 같다 (#471)
  if (before_render == nullptr) {
    auto rendered = verify_render(page_index);
    if (!rendered) return fail(std::unexpected(rendered.error()));
    before_render = std::move(*rendered);
  }
  // 줄 밖 검증 마스크 = 원 줄 ∪ 새 객체 영역(수술 전·후). 새 객체는 커닝 주입(#77)으로 수술 전후
  // 모양이 달라질 수 있고, 그 영역은 편집의 일부다
  Rect verify_box = line_bbox;
  const auto widen = [&](const Rect& box) {
    const double nx0 = std::min(verify_box.x, box.x), ny0 = std::min(verify_box.y, box.y);
    const double nx1 = std::max(verify_box.right(), box.right()),
                 ny1 = std::max(verify_box.bottom(), box.bottom());
    verify_box = {nx0, ny0, nx1 - nx0, ny1 - ny0};
  };
  for (FPDF_PAGEOBJECT obj : inserted) {
    float bl = 0, bb = 0, br = 0, bt = 0;
    if (FPDFPageObj_GetBounds(obj, &bl, &bb, &br, &bt)) widen(space.to_rect(bl, br, bb, bt));
  }
  ShowOpSurgery ops;
  int page_text_objects = 0;
  std::vector<int> form_text_objects;
  std::optional<PushPlan> push;  // 아래 내용 내리기 (#252)
  {
    page->forget_analysis();  // 새 객체가 들어갔다
    const detail::PageAnalysis* analyzed = page->analysis();
    if (analyzed == nullptr)
      return fail(make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed"));
    const detail::PageAnalysis& analysis = *analyzed;
    page_text_objects = analysis.page_text_objects;
    form_text_objects = analysis.form_text_objects;
    for (FPDF_PAGEOBJECT old : old_objects) {
      const auto it = std::find_if(analysis.objects.begin(), analysis.objects.end(),
                                   [&](const auto& o) { return o.handle == old; });
      if (it == analysis.objects.end() || it->ordinal < 0)
        return fail(make_error(ErrorCode::kUnsupported, "line object has no show operator"));
      if (it->container < 0)
        ops.page_ordinals.insert(it->ordinal);
      else
        ops.form_ordinals[it->container].insert(it->ordinal);
      expect_place(ops.expected[it->container], old, it->ordinal);
    }
    // 원 줄 자간을 새 객체에 Tc 로 (#77). 구간 수정은 구간마다 (#242)
    if (!run_targets.empty()) {
      ops.fits = spacing_fits(space, analysis, run_targets, true);
    } else if (std::abs(line_spacing) > 1e-6) {
      std::vector<std::pair<FPDF_PAGEOBJECT, double>> targets;
      for (FPDF_PAGEOBJECT obj : inserted) targets.emplace_back(obj, line_spacing);
      ops.fits = spacing_fits(space, analysis, targets);
    }
    if (!ops.fits.empty()) expect_fits(ops.expected[-1], analysis, ops.fits);
    // 문단이 다른 내용과 겹친다 (#252): 내리기를 요청했으면 계획을 수술에 싣고, 아니면 내리기
    // 가능성(기하 + qpdf 시험 수술)을 실어 묻게 한다. 문서는 아직 그대로(새 객체만 걷어 낸다)
    if (paragraph != nullptr && paragraph_overlaps && paragraph_old_area && paragraph_new_area) {
      const auto box = page_size(page_index);
      PushPlan plan = plan_push(page->get(), space, analysis, old_objects, inserted,
                                *paragraph_old_area, *paragraph_new_area, paragraph_leading,
                                box ? box->height : std::numeric_limits<double>::max());
      if (paragraph->push_below) {
        if (!plan.refusal.empty())
          return fail(make_error(ErrorCode::kUnsupported,
                                 std::string(kParagraphPushPrefix) + plan.refusal));
        ops.shift = plan.shift;
        add_expected(ops.expected[-1], plan.expected);
        push = std::move(plan);
      } else {
        std::string why = plan.refusal;
        if (why.empty()) {
          ShowOpSurgery trial = ops;
          trial.shift = plan.shift;
          add_expected(trial.expected[-1], plan.expected);
          auto bytes = save_to_memory();
          auto trial_report =
              bytes ? QpdfTools::remove_text_show_ops(*bytes, password_, page_index, trial)
                    : Result<SurgeryReport>(std::unexpected(bytes.error()));
          if (!trial_report || trial_report->shared_content > 0 ||
              !trial_report->shift_refusal.empty() || !trial_report->place_mismatch.empty())
            why = "push-unsupported";
        }
        return fail(make_error(ErrorCode::kInvalidState,
                               std::string(kParagraphOverlaps) + (why.empty() ? "" : ":" + why)));
      }
    }
  }
  Result<SurgeryReport> report =
      [&]() -> Result<SurgeryReport> {  // 수술할 바이트(새 텍스트 포함)는 이 범위에서만 (리뷰 I6)
    auto current_bytes = save_to_memory();
    if (!current_bytes) return std::unexpected(current_bytes.error());
    return QpdfTools::remove_text_show_ops(*current_bytes, password_, page_index, ops);
  }();
  if (!report) return fail(std::unexpected(report.error()));
  if (report->shared_content > 0)  // 순번 비교 전에 — 거절한 보고서는 순번을 세지 않았다 (F2)
    return fail(make_error(ErrorCode::kUnsupported, "shared-content"));
  // 내리기 거절도 순번 비교 전에 — 거절한 보고서는 순번을 세지 않았다 (시험 수술은 통과했지만 대비,
  // #252)
  if (!report->shift_refusal.empty())
    return fail(make_error(ErrorCode::kUnsupported,
                           std::string(kParagraphPushPrefix) + "push-unsupported"));
  result.fitted = report->fitted > 0;
  bool consistent = report->page_show_ops == page_text_objects;
  std::string mismatch;
  if (!consistent)
    mismatch = " (page: qpdf " + std::to_string(report->page_show_ops) + " vs pdfium " +
               std::to_string(page_text_objects) + ")";
  for (const auto& [form, count] : report->form_show_ops) {
    if (form < 0 || form >= static_cast<int>(form_text_objects.size()) ||
        form_text_objects[static_cast<std::size_t>(form)] != count) {
      consistent = false;
      mismatch += " (form " + std::to_string(form) + ")";
    }
  }
  // 개수는 같은데 위치가 다르다: 순번이 밀렸다 — 엉뚱한 글자를 지우기 전에 거절 (#393)
  if (consistent && !report->place_mismatch.empty())
    return fail(make_error(ErrorCode::kUnsupported,
                           "object-map-mismatch (" + report->place_mismatch + ")"));
  if (!consistent || report->needs_displacement > 0 || report->shared_forms > 0) {
    return fail(make_error(ErrorCode::kUnsupported,
                           !consistent ? "content stream does not match page objects" + mismatch
                           : report->shared_forms ? "shared-form"
                                                  : "displacement"));
  }

  // ---- 6. 다시 열기 → 줄 밖 보존 검증(되돌린 객체가 보이는 상태끼리) → 떼어 둔 객체 재분리 ----
  const DocumentStateId before = store_state(token_bytes);
  page->close();  // 옛 문서의 쪽 핸들은 먼저 닫는다
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced) {
    // 옛 문서가 그대로 살아 있다: 새 객체만 걷어 내고 떼어 둔 객체를 다시 뗀다
    if (auto p = load_page(page_index)) {
      for (const std::string& id : result.ids) {
        if (auto [obj, index] = find_page_object(p->get(), id);
            obj != nullptr && FPDFPage_RemoveObject(p->get(), obj))
          FPDFPageObj_Destroy(obj);
      }
      (void)FPDFPage_GenerateContent(p->get());
    }
    (void)unpark_detached(parked);
    drop_document_state(before);
    return std::unexpected(replaced.error());
  }
  const auto rollback = [&](Result<LineEditResult> error) -> Result<LineEditResult> {
    // 토큰(되돌린 객체 포함)으로 복원한 뒤 다시 뗀다
    if (auto restored = replace_bytes(ByteStore::get(states_[before].bytes)); restored)
      (void)unpark_detached(parked);
    drop_document_state(before);
    return error;
  };
  // 여기서부터는 읽기만 한다 — 렌더·영역 확인·다음 작업의 줄 목록이 쪽 하나를 나눠 쓴다 (#471).
  // 떼어 둔 객체를 다시 떼거나 되돌리면 그때 버려진다
  allow_read_page();
  auto after_render = verify_render(page_index);
  if (!after_render) return rollback(std::unexpected(after_render.error()));
  if (auto shown = read_page(page_index)) {  // 수술 뒤(커닝 주입 뒤) 새 객체 영역
    detail::ReadPage* p = shown->get();
    const detail::PageSpace after_space = detail::PageSpace::of(p->get());
    for (const std::string& id : result.ids) {
      float bl = 0, bb = 0, br = 0, bt = 0;
      if (auto [obj, index] = find_page_object(p->get(), id);
          obj != nullptr && FPDFPageObj_GetBounds(obj, &bl, &bb, &br, &bt)) {
        widen(after_space.to_rect(bl, br, bb, bt));
      }
    }
  }
  // 마스크(여유 0.35em) 밖은 픽셀 하나도 달라지면 안 된다
  const double pad = std::max(2.0, 0.35 * line_eff_size);
  const int x0 = static_cast<int>(std::floor(verify_box.x - pad)),
            y0 = static_cast<int>(std::floor(verify_box.y - pad));
  const int x1 = static_cast<int>(std::ceil(verify_box.right() + pad)),
            y1 = static_cast<int>(std::ceil(verify_box.bottom() + pad));
  std::vector<PixelRect> mask{PixelRect{x0, y0, x1, y1}};
  std::vector<PixelRect> moved_rects;
  if (push) {  // 옮긴 내용: 옛·새 자리는 밖 비교에서 빼고, 새 자리는 옛 그림을 Δ 옮긴 것과 비교
    for (const Rect& area : push->moved_old) mask.push_back(pixel_rect_of(area, 2.0));
    for (const Rect& area : push->moved_new) {
      mask.push_back(pixel_rect_of(area, 2.0));
      moved_rects.push_back(pixel_rect_of(area, 1.0));
    }
  }
  if (!same_outside_mask(*before_render, **after_render, mask))
    return rollback(make_error(ErrorCode::kSaveVerifyFailed, "line edit changed other content"));
  if (push &&
      !same_shifted_inside(**after_render, *before_render, moved_rects,
                           static_cast<int>(std::lround(push->dy_pt)), {PixelRect{x0, y0, x1, y1}}))
    return rollback(
        make_error(ErrorCode::kSaveVerifyFailed, "paragraph push changed the moved content"));
  if (auto unparked = unpark_detached(parked); !unparked)
    return rollback(std::unexpected(unparked.error()));
  result.before = before;
  return result;
}

// ---------------------------------------------------------------- 리댁션 (#207)

namespace {

Rect user_box_to_rect(const detail::PageSpace& space, double l, double b, double r, double t) {
  return space.to_rect(l, r, b, t);
}

// 사각형의 안쪽(inset 만큼 줄인) 픽셀이 전부 color 인가 (덮개 검증). 줄여서 비면 참
bool cover_filled(const Bitmap& bmp, const Rect& rect_pt, const Color& color, int inset) {
  const int x0 = static_cast<int>(std::ceil(rect_pt.x)) + inset;
  const int y0 = static_cast<int>(std::ceil(rect_pt.y)) + inset;
  const int x1 = static_cast<int>(std::floor(rect_pt.right())) - inset;
  const int y1 = static_cast<int>(std::floor(rect_pt.bottom())) - inset;
  for (int y = std::max(0, y0); y < std::min(bmp.height, y1); ++y) {
    for (int x = std::max(0, x0); x < std::min(bmp.width, x1); ++x) {
      const std::uint8_t* p = bmp.row(y) + x * 4;  // BGRA
      if (p[0] != color.b || p[1] != color.g || p[2] != color.r) return false;
    }
  }
  return true;
}

// 수술 명세를 만드는 데 필요한 쪽 분석 값. PDFium 핸들이 없어 쪽을 닫은 뒤에도 쓸 수 있다 —
// 미리보기가 거절된 쪽의 표시를 하나씩 다시 시험할 때 (#211)
struct SurgeryInputs {
  struct Object {
    int container = -1;
    int ordinal = -1;
    float size = 0;
    double ax = 1, ay = 0;  // 텍스트 행렬 a, b (글 방향)
  };
  struct Image {
    int container = -1;
    int image_ordinal = -1;
  };
  int page_index = -1;
  std::vector<Object> objects;  // PageAnalysis::objects 와 같은 index
  std::vector<Image> images;    // PageAnalysis::images 와 같은 index
  std::vector<detail::GlyphInfo> glyphs;
  std::map<int, int> text_counts;
  std::map<int, int> image_counts;
  std::map<int, ExpectedPlaces> places;  // container → 모든 순번의 위치 (#393)
};

SurgeryInputs surgery_inputs_of(int page_index, const detail::PageAnalysis& analysis,
                                const std::vector<detail::GlyphInfo>& glyphs) {
  SurgeryInputs in;
  in.page_index = page_index;
  in.objects.reserve(analysis.objects.size());
  for (const auto& o : analysis.objects)
    in.objects.push_back({o.container, o.ordinal, o.size, o.matrix[0], o.matrix[1]});
  in.images.reserve(analysis.images.size());
  for (const auto& im : analysis.images) in.images.push_back({im.container, im.image_ordinal});
  for (const auto& o : analysis.objects) expect_place(in.places[o.container], o.handle, o.ordinal);
  for (const auto& im : analysis.images)
    if (!im.nested) expect_place(in.places[im.container], im.handle, im.image_ordinal);
  in.glyphs = glyphs;
  in.text_counts[-1] = analysis.page_text_objects;
  in.image_counts[-1] = analysis.page_image_objects;
  for (std::size_t c = 0; c < analysis.form_text_objects.size(); ++c) {
    in.text_counts[static_cast<int>(c)] = analysis.form_text_objects[c];
    in.image_counts[static_cast<int>(c)] = analysis.form_image_objects[c];
  }
  return in;
}

struct RedactPageWork {
  int page = -1;
  std::vector<int> marks;  // 입력 index
  RedactionSurgery surgery;
  // 미리보기만: 표시별 지울 글리프(객체 index → 코드 순번)·이미지(index) — marks 와 같은 순서
  // (#211)
  SurgeryInputs inputs;
  std::vector<std::map<int, std::set<int>>> mark_glyphs;
  std::vector<std::set<int>> mark_images;
  std::vector<Rect> covers;  // 표시 사각형 (쪽 포인트)
  std::vector<Rect> mask;    // 검증 마스크 (표시 ∪ 지운 글리프 ∪ 지운 이미지)
  struct KeptGlyph {
    int container = -1;
    int new_ordinal = -1;
    double origin_x = 0, origin_y = 0;
  };
  std::vector<KeptGlyph> kept;  // 건드린 객체의 남는 비공백 글리프 원점 (적용 뒤 비교)
  std::optional<Bitmap> before;
  int glyphs = 0;
  int images = 0;
};

// 지울 글리프(객체 index → 코드 순번)·이미지(index) → 수술 명세. kept 가 있으면 건드린 객체의 남는
// 비공백 글리프 원점을 적는다. 글꼴 크기를 모르는 객체가 있으면 false (TJ 보정을 계산할 수 없다)
bool build_redaction_surgery(const SurgeryInputs& in, const std::map<int, std::set<int>>& removed,
                             const std::set<int>& removed_images, RedactionSurgery& surgery,
                             std::vector<RedactPageWork::KeptGlyph>* kept) {
  surgery = RedactionSurgery{};
  surgery.page_index = in.page_index;
  surgery.text_counts = in.text_counts;
  surgery.image_counts = in.image_counts;
  const std::vector<detail::GlyphInfo>& glyphs = in.glyphs;
  // 객체의 첫 글리프 원점 (pos 의 기준)
  std::map<int, std::pair<double, double>> first_origin;
  std::map<int, int> total;
  std::map<std::pair<int, int>, double> pos_by_glyph;  // (객체, 코드 순번) → pos
  for (const detail::GlyphInfo& g : glyphs) {
    if (g.object < 0) continue;
    if (g.index == 0) first_origin[g.object] = {g.origin_x, g.origin_y};
    ++total[g.object];
    pos_by_glyph.emplace(std::make_pair(g.object, g.index), g.pos);
  }
  std::map<int, std::set<int>> whole_by_container;  // 통째로 지운 객체의 ordinal (순번 이동용)
  for (const auto& [object, indices] : removed) {
    const auto& o = in.objects[static_cast<std::size_t>(object)];
    ShowOpRedaction red;
    red.ordinal = o.ordinal;
    red.glyph_count = total[object];
    const double tfs = o.size;
    if (!(tfs > 0.0)) return false;
    const auto pos_of = [&](int index) -> std::optional<double> {
      if (auto it = pos_by_glyph.find({object, index}); it != pos_by_glyph.end()) return it->second;
      return std::nullopt;
    };
    // 다음 객체(같은 컨테이너, 다음 순번)가 같은 줄에서 이어질 때 그 첫 글리프를 이 객체 기준으로
    // 잰 위치 — 끝 구간 보정. 다른 줄(T*·Td 로 옮긴 객체)이면 보정이 필요 없고 수치도 의미가 없다
    std::optional<double> end_pos;
    {
      const double ax = o.ax, ay = o.ay;
      const double len2 = ax * ax + ay * ay;
      double last_pos = 0.0;
      for (const detail::GlyphInfo& g : glyphs)
        if (g.object == object) last_pos = std::max(last_pos, g.pos);
      for (std::size_t k = 0; k < in.objects.size() && len2 > 0; ++k) {
        const auto& next = in.objects[k];
        if (next.container != o.container || next.ordinal != o.ordinal + 1) continue;
        for (const detail::GlyphInfo& g : glyphs) {
          if (g.object == static_cast<int>(k) && g.index == 0) {
            const auto& fo = first_origin[object];
            const double dx = g.origin_x - fo.first, dy = g.origin_y - fo.second;
            const double along = (dx * ax + dy * ay) / len2;
            const double across = (dx * -ay + dy * ax) / std::sqrt(len2);
            if (std::abs(across) <= 0.05 * tfs && along >= last_pos - 0.01) end_pos = along;
            break;
          }
        }
        break;
      }
    }
    const auto adjust_between = [&](double from, double to) { return -(to - from) * 1000.0 / tfs; };
    if (static_cast<int>(indices.size()) == red.glyph_count) {
      red.whole = true;
      if (end_pos) {
        if (auto p0 = pos_of(0)) red.tail_adjust = adjust_between(*p0, *end_pos);
      }
      whole_by_container[o.container].insert(o.ordinal);
    } else {
      // 연속 구간으로
      std::vector<int> sorted(indices.begin(), indices.end());
      for (std::size_t s = 0; s < sorted.size();) {
        std::size_t e = s;
        while (e + 1 < sorted.size() && sorted[e + 1] == sorted[e] + 1) ++e;
        GlyphRun run;
        run.first = sorted[s];
        run.count = static_cast<int>(e - s + 1);
        const int next_index = sorted[e] + 1;
        const auto p_first = pos_of(run.first);
        if (!p_first) {
          run.adjust = 0;
        } else if (next_index < red.glyph_count) {
          if (auto p_next = pos_of(next_index)) run.adjust = adjust_between(*p_first, *p_next);
        } else if (end_pos) {
          red.tail_adjust = adjust_between(*p_first, *end_pos);
        }
        red.runs.push_back(run);
        s = e + 1;
      }
    }
    surgery.show_ops[o.container].push_back(red);
  }
  if (kept != nullptr) {
    // 남는 글리프의 원점 (적용 뒤 같은 자리여야 한다). 통째로 지운 객체는 순번이 당겨진다
    for (const auto& [object, indices] : removed) {
      const auto& o = in.objects[static_cast<std::size_t>(object)];
      if (static_cast<int>(indices.size()) == total[object]) continue;
      int shift = 0;
      for (int ord : whole_by_container[o.container])
        if (ord < o.ordinal) ++shift;
      for (const detail::GlyphInfo& g : glyphs) {
        if (g.object != object) continue;
        if (indices.count(g.index) != 0) continue;
        if (g.space) continue;  // 공백은 접힐 수 있고 잉크가 없다 — 원점 비교에서 뺀다
        kept->push_back({o.container, o.ordinal - shift, g.origin_x, g.origin_y});
      }
    }
  }
  for (int k : removed_images) {
    const auto& im = in.images[static_cast<std::size_t>(k)];
    surgery.image_ordinals[im.container].insert(im.image_ordinal);
  }
  // 고칠 순번의 위치 (#393) — 모든 순번 가운데 이 명세가 건드리는 것만
  for (const auto& [container, ops] : surgery.show_ops) {
    const auto at = in.places.find(container);
    if (at == in.places.end()) continue;
    for (const ShowOpRedaction& op : ops)
      if (const auto it = at->second.text.find(op.ordinal); it != at->second.text.end())
        surgery.expected[container].text.insert(*it);
  }
  for (const auto& [container, ordinals] : surgery.image_ordinals) {
    const auto at = in.places.find(container);
    if (at == in.places.end()) continue;
    for (const int ordinal : ordinals)
      if (const auto it = at->second.images.find(ordinal); it != at->second.images.end())
        surgery.expected[container].images.insert(*it);
  }
  return true;
}

}  // namespace

Result<RedactionPreview> PdfiumDocument::preview_redaction(const std::vector<RedactionMark>& marks,
                                                           const RedactionOptions& options) const {
  RedactionPreview preview;
  // 미리보기는 문서를 바꾸지 않지만 쪽·텍스트 페이지를 연다 (text_lines 와 같은 급의 const)
  auto self = const_cast<PdfiumDocument*>(this);  // NOLINT(cppcoreguidelines-pro-type-const-cast)
  if (auto r = self->redact_impl(marks, options, true, &preview, nullptr); !r)
    return std::unexpected(r.error());
  return preview;
}

Result<RedactionResult> PdfiumDocument::redact(const std::vector<RedactionMark>& marks,
                                               const RedactionOptions& options) {
  RedactionResult result;
  if (auto r = redact_impl(marks, options, false, nullptr, &result); !r)
    return std::unexpected(r.error());
  return result;
}

Result<void> PdfiumDocument::redact_impl(const std::vector<RedactionMark>& marks,
                                         const RedactionOptions& options, bool dry_run,
                                         RedactionPreview* preview, RedactionResult* result) {
  PdfiumLibrary::assert_current_thread();
  if (marks.empty()) return make_error(ErrorCode::kInvalidArgument, "redaction: no marks");
  for (const RedactionMark& m : marks) {
    if (m.page < 0 || m.page >= page_count() || m.rect.empty())
      return make_error(ErrorCode::kInvalidArgument, "redaction: invalid mark");
  }
  std::vector<MarkPreview> previews(marks.size());
  for (std::size_t i = 0; i < marks.size(); ++i) previews[i].mark = static_cast<int>(i);
  const auto skip_all = [&](RedactionSkip why) {
    for (auto& p : previews) p.skip = why;
  };
  const auto finish_preview = [&]() -> Result<void> {
    if (preview != nullptr) preview->marks = std::move(previews);
    return {};
  };
  // ---- 문서 단위 거절 ----
  if (signature_count() > 0) {
    skip_all(RedactionSkip::kSigned);
    if (dry_run) return finish_preview();
    return make_error(ErrorCode::kUnsupported, "redaction: signed document");
  }
  if (!edit_permissions().modify_contents) {
    skip_all(RedactionSkip::kPermission);
    if (dry_run) return finish_preview();
    return make_error(ErrorCode::kPermissionDenied, "redaction: content changes not allowed");
  }
  if (!dry_run) {
    for (const auto& [id, d] : detached_) {
      if (d.foreign) return make_error(ErrorCode::kInvalidState, "foreign detached object");
    }
  }
  // ---- 쪽별 묶기 ----
  std::map<int, RedactPageWork> works;
  for (std::size_t i = 0; i < marks.size(); ++i) {
    RedactPageWork& w = works[marks[i].page];
    w.page = marks[i].page;
    w.marks.push_back(static_cast<int>(i));
  }
  // ---- 1. 수술 전 바이트(떼어 둔 객체 포함) ----
  std::vector<ParkedDetached> parked;
  std::vector<std::uint8_t> token_bytes;
  const auto abort = [&](Result<void> error) -> Result<void> {
    if (!dry_run) (void)unpark_detached(parked);
    return error;
  };
  if (!dry_run) {
    auto p = park_detached();
    if (!p) return std::unexpected(p.error());
    parked = std::move(*p);
    auto bytes = save_to_memory();
    if (!bytes) return abort(std::unexpected(bytes.error()));
    token_bytes = std::move(*bytes);
  }
  // ---- 2. 쪽별 분석: 글리프·이미지 판정 → 수술 명세 ----
  const auto skip_marks = [&](const RedactPageWork& w, RedactionSkip why) {
    for (int i : w.marks) previews[static_cast<std::size_t>(i)].skip = why;
  };
  std::vector<int> page_order;
  for (auto& [page_index, w] : works) page_order.push_back(page_index);
  for (int page_index : page_order) {
    RedactPageWork& w = works[page_index];
    if (hazard_for(page_index) != nullptr) {
      skip_marks(w, RedactionSkip::kHazard);
      if (!dry_run) return abort(make_error(ErrorCode::kUnsupported, "redaction: hazard page"));
      continue;
    }
    auto page = load_page(page_index);
    if (!page) return abort(std::unexpected(page.error()));
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    ScopedTextPage text_page(FPDFText_LoadPage(page->get()));
    if (!text_page) return abort(make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed"));
    const detail::PageAnalysis analysis = detail::analyze_page(page->get(), text_page.get());
    const std::vector<detail::GlyphInfo> glyphs = detail::collect_glyphs(text_page.get(), analysis);
    w.surgery.page_index = page_index;
    // 표시와 겹치는 주석·폼 칸은 쪽 내용 위에 그려져 덮개로 가려지지 않는다 → 거절 (먼저 지우게)
    auto annots = annotations(page_index);
    if (!annots) return abort(std::unexpected(annots.error()));
    // 추출 글리프가 하나도 없는 텍스트 객체(PDFium 이 겹쳐 찍은 글자를 버린 경우 등)는 지울 수도
    // 검증할 수도 없다 → 경계가 표시와 겹치면 거절
    std::map<int, int> glyphs_per_object;
    for (const detail::GlyphInfo& g : glyphs)
      if (g.object >= 0) ++glyphs_per_object[g.object];
    // 객체별 지울 글리프 (객체 index → 코드 순번 집합)
    std::map<int, std::set<int>> removed;
    std::set<int> removed_images;  // analysis.images index
    for (int mi : w.marks) {
      MarkPreview& mp = previews[static_cast<std::size_t>(mi)];
      const Rect rect = marks[static_cast<std::size_t>(mi)].rect;
      std::map<int, std::set<int>>& mark_glyphs = w.mark_glyphs.emplace_back();
      std::set<int>& mark_images = w.mark_images.emplace_back();
      w.covers.push_back(rect);
      w.mask.push_back(rect);
      for (const AnnotationInfo& a : *annots) {
        if (!a.rect.empty() && a.rect.intersects(rect)) {
          mp.skip = RedactionSkip::kAnnotation;
          break;
        }
      }
      for (std::size_t oi = 0; oi < analysis.objects.size(); ++oi) {
        const auto& o = analysis.objects[oi];
        if (!o.has_bounds || glyphs_per_object.count(static_cast<int>(oi)) != 0) continue;
        if (user_box_to_rect(space, o.left, o.bottom, o.right, o.top).intersects(rect))
          mp.skip = RedactionSkip::kGlyphMismatch;
      }
      for (const detail::GlyphInfo& g : glyphs) {
        if (!g.has_box) continue;
        const Rect box = user_box_to_rect(space, g.left, g.bottom, g.right, g.top);
        if (!box.intersects(rect)) continue;
        if (g.object < 0) {
          mp.skip = RedactionSkip::kNestedForm;
          continue;
        }
        // 회전한 가로 글(Tm 회전)도 지운다 — pos·보정은 글 방향 기준이라 회전과 무관. 세로쓰기
        // (Identity-V)는 qpdf 가 "vertical" 로 거절한다 (리뷰 F4)
        mark_glyphs[g.object].insert(g.index);
        if (removed[g.object].insert(g.index).second) {
          ++mp.glyphs;
          w.mask.push_back(box);
        }
      }
      if (options.remove_images) {
        for (std::size_t k = 0; k < analysis.images.size(); ++k) {
          const auto& im = analysis.images[k];
          if (!im.has_bounds || im.decoration)
            continue;  // 워터마크 이미지는 덮개 아래에 둔다 (#268)
          const Rect box = user_box_to_rect(space, im.left, im.bottom, im.right, im.top);
          if (!box.intersects(rect)) continue;
          if (im.nested) {  // 2단계 이상 Form 안 — 수술 범위 밖이라 덮개 아래에 남는다
            mp.skip = RedactionSkip::kNestedForm;
            continue;
          }
          mark_images.insert(static_cast<int>(k));
          if (removed_images.insert(static_cast<int>(k)).second) {
            ++mp.images;
            w.mask.push_back(box);
            const Rect grown{rect.x - 2, rect.y - 2, rect.w + 4, rect.h + 4};
            if (box.x < grown.x || box.y < grown.y || box.right() > grown.right() ||
                box.bottom() > grown.bottom())
              ++mp.whole_images;
          }
        }
      }
    }
    // 적용할 수 없는 표시가 섞여 있으면: 미리보기는 그 표시만 건너뛰고, 적용은 거절
    if (!dry_run) {
      for (int mi : w.marks) {
        const RedactionSkip s = previews[static_cast<std::size_t>(mi)].skip;
        if (s != RedactionSkip::kNone)
          return abort(make_error(ErrorCode::kUnsupported,
                                  std::string("redaction: ") + redaction_skip_name(s)));
      }
    }
    // 수술 명세 (#211: 핸들 없는 입력으로 — 미리보기는 표시별로 다시 만들 수 있게 보관한다)
    SurgeryInputs inputs = surgery_inputs_of(page_index, analysis, glyphs);
    if (!build_redaction_surgery(inputs, removed, removed_images, w.surgery,
                                 dry_run ? nullptr : &w.kept)) {
      for (int mi : w.marks)
        previews[static_cast<std::size_t>(mi)].skip = RedactionSkip::kGlyphMismatch;
      if (!dry_run) return abort(make_error(ErrorCode::kUnsupported, "redaction: glyph-mismatch"));
    }
    if (dry_run) w.inputs = std::move(inputs);
    if (!dry_run) {
      RenderOptions render;
      render.scale = 1.0f;
      render.render_annotations = false;
      auto before = render_page(page_index, render);
      if (!before) return abort(std::unexpected(before.error()));
      w.before = std::move(*before);
    }
  }
  // ---- 3. qpdf 수술 (미리보기는 dry-run 을 거절이 없을 때까지 반복해 표시별 사유를 모은다) ----
  const auto surgeries_of = [&](bool only_applicable) {
    std::vector<RedactionSurgery> out;
    for (int page_index : page_order) {
      RedactPageWork& w = works[page_index];
      if (w.surgery.show_ops.empty() && w.surgery.image_ordinals.empty()) continue;
      if (!only_applicable) {
        out.push_back(w.surgery);
        continue;
      }
      // 쪽의 표시가 하나라도 남아 있으면 그 쪽 명세를 다시 검사한다. 거절된 쪽의 명세는
      // isolate_refused 가 통과한 표시만으로 다시 만들어 둔다 (#211)
      bool any = false;
      for (int mi : w.marks)
        if (previews[static_cast<std::size_t>(mi)].skip == RedactionSkip::kNone) any = true;
      if (any) out.push_back(w.surgery);
    }
    return out;
  };
  const auto reason_of = [](const std::string& refusal) {
    if (refusal == "shared-form") return RedactionSkip::kSharedForm;
    if (refusal == "shared-content") return RedactionSkip::kSharedContent;
    if (refusal == "alternate-text") return RedactionSkip::kAlternateText;
    if (refusal == "unsupported-encoding") return RedactionSkip::kEncoding;
    if (refusal == "vertical") return RedactionSkip::kVertical;
    if (refusal == "glyph-mismatch" || refusal == "displacement")
      return RedactionSkip::kGlyphMismatch;
    if (refusal == "image-mismatch") return RedactionSkip::kImageMismatch;
    return RedactionSkip::kBroken;
  };
  const auto skip_for_refusal = [&](const RedactionReport& rep) {
    auto it = works.find(rep.refused_page);
    if (it == works.end()) return;
    for (int mi : it->second.marks) {
      MarkPreview& mp = previews[static_cast<std::size_t>(mi)];
      if (mp.skip == RedactionSkip::kNone) mp.skip = reason_of(rep.refusal);
    }
  };
  // 거절된 쪽에 남은 표시가 둘 이상이면 표시마다 자기 글리프·이미지만으로 dry-run 해 거절되는
  // 표시만 건너뛰고, 통과한 표시로 쪽 명세를 다시 만든다 (#211 — 빈 영역 표시가 옆 표시의 사유로
  // 막히지 않게). 하나도 걸러 내지 못하면(개별로는 통과, 합치면 거절) false → 호출자가 쪽 전체를
  // 건너뛴다
  const auto isolate_refused = [&](const std::vector<std::uint8_t>& bytes,
                                   const RedactionReport& rep) -> bool {
    auto it = works.find(rep.refused_page);
    if (it == works.end()) return false;
    RedactPageWork& w = it->second;
    std::vector<std::size_t> open;  // w.marks 안 위치
    for (std::size_t j = 0; j < w.marks.size(); ++j)
      if (previews[static_cast<std::size_t>(w.marks[j])].skip == RedactionSkip::kNone)
        open.push_back(j);
    if (open.size() < 2) return false;
    std::vector<std::size_t> passing;
    for (std::size_t j : open) {
      MarkPreview& mp = previews[static_cast<std::size_t>(w.marks[j])];
      RedactionSurgery solo;
      if (!build_redaction_surgery(w.inputs, w.mark_glyphs[j], w.mark_images[j], solo, nullptr)) {
        mp.skip = RedactionSkip::kGlyphMismatch;
        continue;
      }
      if (solo.show_ops.empty() && solo.image_ordinals.empty()) {  // 덮개만 — 수술 없음
        passing.push_back(j);
        continue;
      }
      auto r = QpdfTools::redact_content(bytes, password_, {solo}, true);
      if (!r)
        mp.skip = RedactionSkip::kBroken;
      else if (!r->refusal.empty())
        mp.skip = reason_of(r->refusal);
      else
        passing.push_back(j);
    }
    if (passing.size() == open.size()) return false;
    std::map<int, std::set<int>> glyph_union;
    std::set<int> image_union;
    for (std::size_t j : passing) {
      for (const auto& [object, indices] : w.mark_glyphs[j])
        glyph_union[object].insert(indices.begin(), indices.end());
      image_union.insert(w.mark_images[j].begin(), w.mark_images[j].end());
    }
    if (!build_redaction_surgery(w.inputs, glyph_union, image_union, w.surgery, nullptr)) {
      for (std::size_t j : passing)
        previews[static_cast<std::size_t>(w.marks[j])].skip = RedactionSkip::kGlyphMismatch;
    }
    return true;
  };
  if (dry_run) {
    std::optional<std::vector<std::uint8_t>> bytes;  // 바이트는 회차 사이에 변하지 않는다
    for (int round = 0; round < static_cast<int>(marks.size()) + 1; ++round) {
      auto surgeries = surgeries_of(true);
      if (surgeries.empty()) break;
      if (!bytes) {
        auto saved = save_to_memory();
        if (!saved) return std::unexpected(saved.error());
        bytes = std::move(*saved);
      }
      auto rep = QpdfTools::redact_content(*bytes, password_, surgeries, true);
      if (!rep) {
        skip_all(RedactionSkip::kBroken);
        break;
      }
      if (rep->refusal.empty()) {
        // 공유 이미지 수를 표시에 나눠 적는다 (쪽 단위 정보라 그 쪽 첫 표시에)
        if (rep->shared_images > 0) {
          for (int page_index : page_order) {
            RedactPageWork& w = works[page_index];
            if (!w.marks.empty()) {
              previews[static_cast<std::size_t>(w.marks.front())].shared_images +=
                  rep->shared_images;
              break;
            }
          }
        }
        break;
      }
      if (!isolate_refused(*bytes, *rep)) skip_for_refusal(*rep);
    }
    return finish_preview();
  }
  auto surgeries = surgeries_of(false);
  // 지울 것이 없어도(표시만 있는 빈 영역) 덮개는 그린다 — 수술 없이 바이트는 그대로
  Result<RedactionReport> report = [&]() -> Result<RedactionReport> {
    auto current = save_to_memory();
    if (!current) return std::unexpected(current.error());
    if (surgeries.empty()) {
      RedactionReport empty;
      empty.bytes = std::move(*current);
      return empty;
    }
    return QpdfTools::redact_content(*current, password_, surgeries, false);
  }();
  if (!report) return abort(std::unexpected(report.error()));
  if (!report->refusal.empty())
    return abort(make_error(ErrorCode::kUnsupported, "redaction: " + report->refusal));
  // ---- 4. 다시 열기 → 덮개 → 검증 ----
  const DocumentStateId before = store_state(token_bytes);
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced) {
    (void)unpark_detached(parked);
    drop_document_state(before);
    return std::unexpected(replaced.error());
  }
  // 롤백은 문서를 닫고 다시 연다 → 쪽·텍스트 쪽 핸들이 살아 있는 동안 부르면 안 된다 (닫힌 문서의
  // 쪽을 닫는 use-after-free). 쪽 작업은 람다 안에서 끝내고(핸들 소멸) 그 결과로 롤백한다. 토큰
  // 복원 자체가 실패하면 떼어 둔 객체가 바이트에 남은 채 — 호출자(EditController)가 스택을 비운다
  const auto rollback = [&](Result<void> error) -> Result<void> {
    if (auto restored = replace_bytes(ByteStore::get(states_[before].bytes)); restored)
      (void)unpark_detached(parked);
    drop_document_state(before);
    return error;
  };
  const auto verify_error = [](const std::string& what) {
    return make_error(ErrorCode::kSaveVerifyFailed, "redaction verify: " + what);
  };
  const auto cover_page = [&](int page_index) -> Result<void> {
    RedactPageWork& w = works[page_index];
    auto page = load_page(page_index);
    if (!page) return std::unexpected(page.error());
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    for (const Rect& cover : w.covers) {
      const auto u = space.user_rect_of(cover);  // left, bottom, right, top
      ScopedFPDFPageObject path(FPDFPageObj_CreateNewRect(
          static_cast<float>(u[0]), static_cast<float>(u[1]), static_cast<float>(u[2] - u[0]),
          static_cast<float>(u[3] - u[1])));
      if (!path) return make_error(ErrorCode::kInvalidState, "cannot create cover");
      if (!FPDFPageObj_SetFillColor(path.get(), options.cover.r, options.cover.g, options.cover.b,
                                    255) ||
          !FPDFPath_SetDrawMode(path.get(), FPDF_FILLMODE_WINDING, false)) {
        return make_error(ErrorCode::kInvalidState, "cannot style cover");
      }
      FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(path.get(), "OnPdf");
      const std::string id = make_onpdf_id("onpdf-redact-");
      if (mark == nullptr ||
          !FPDFPageObjMark_SetStringParam(doc_.get(), path.get(), mark, "id", id.c_str()) ||
          !FPDFPageObjMark_SetStringParam(doc_.get(), path.get(), mark, "kind", "redact")) {
        return make_error(ErrorCode::kInvalidState, "cannot mark cover");
      }
      FPDFPage_InsertObject(page->get(), path.release());
    }
    if (!FPDFPage_GenerateContent(page->get()))
      return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
    note_regenerated(page_index);
    return {};
  };
  for (int page_index : page_order) {
    if (auto covered = cover_page(page_index); !covered)
      return rollback(std::unexpected(covered.error()));
  }
  if (redact_verify_hook_for_testing) redact_verify_hook_for_testing(*this);
  const auto verify_page = [&](int page_index) -> Result<void> {
    RedactPageWork& w = works[page_index];
    auto page = load_page(page_index);
    if (!page) return std::unexpected(page.error());
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    ScopedTextPage text_page(FPDFText_LoadPage(page->get()));
    if (!text_page) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
    const detail::PageAnalysis analysis = detail::analyze_page(page->get(), text_page.get());
    const std::vector<detail::GlyphInfo> glyphs = detail::collect_glyphs(text_page.get(), analysis);
    // ① 글자 잔존
    for (const detail::GlyphInfo& g : glyphs) {
      if (!g.has_box) continue;
      const Rect box = user_box_to_rect(space, g.left, g.bottom, g.right, g.top);
      for (const Rect& cover : w.covers)
        if (box.intersects(cover)) return std::unexpected(verify_error("text remains"));
    }
    // ② 이미지 잔존
    if (options.remove_images) {
      for (const auto& im : analysis.images) {
        if (!im.has_bounds || im.decoration) continue;
        const Rect box = user_box_to_rect(space, im.left, im.bottom, im.right, im.top);
        for (const Rect& cover : w.covers)
          if (box.intersects(cover)) return std::unexpected(verify_error("image remains"));
      }
    }
    // ③ 남은 글리프 원점: 같은 컨테이너·(당겨진) 순번의 객체에 같은 원점(±0.05pt)의 글리프가 있어야
    // 한다. 순번이 아니라 원점으로 찾는다 — PDFium 추출은 수술 뒤 이웃하게 된 공백을 접을 수 있다
    for (const auto& k : w.kept) {
      bool found = false;
      for (const detail::GlyphInfo& g : glyphs) {
        if (g.object < 0) continue;
        const auto& o = analysis.objects[static_cast<std::size_t>(g.object)];
        if (o.container != k.container || o.ordinal != k.new_ordinal) continue;
        if (std::abs(g.origin_x - k.origin_x) <= 0.05 &&
            std::abs(g.origin_y - k.origin_y) <= 0.05) {
          found = true;
          break;
        }
      }
      if (!found) return std::unexpected(verify_error("text moved"));
    }
    // ④ 영역 밖 렌더 동일 · ⑤ 덮개 색
    RenderOptions render;
    render.scale = 1.0f;
    render.render_annotations = false;
    auto after = render_page(page_index, render);
    if (!after) return std::unexpected(after.error());
    std::vector<PixelRect> mask;
    for (const Rect& r : w.mask) mask.push_back(pixel_rect_of(r, 2.0));
    if (!w.before || !same_outside_mask(*w.before, *after, mask))
      return std::unexpected(verify_error("content outside the marks changed"));
    for (const Rect& cover : w.covers) {
      if (!cover_filled(*after, cover, options.cover, 2))
        return std::unexpected(verify_error("cover not drawn"));
    }
    w.before.reset();  // 검증이 끝난 쪽의 비트맵은 바로 놓는다 (쪽 수만큼 쌓이지 않게)
    for (int mi : w.marks) {
      w.glyphs += previews[static_cast<std::size_t>(mi)].glyphs;
      w.images += previews[static_cast<std::size_t>(mi)].images;
    }
    return {};
  };
  for (int page_index : page_order) {
    if (auto verified = verify_page(page_index); !verified)
      return rollback(std::unexpected(verified.error()));
  }
  if (auto unparked = unpark_detached(parked); !unparked)
    return rollback(std::unexpected(unparked.error()));
  for (int page_index : page_order) {
    RedactPageWork& w = works[page_index];
    auto& regions = redacted_regions_[page_index];
    regions.insert(regions.end(), w.covers.begin(), w.covers.end());
    if (result != nullptr)
      result->pages.push_back({page_index, w.glyphs, w.images, report->shared_images});
  }
  if (result != nullptr) result->before = before;
  return {};
}

// ---------------------------------------------------------------- 자간 재적용 (#87)

SpacingSettleResult PdfiumDocument::settle_letter_spacing() noexcept {
  SpacingSettleResult result;
  std::set<int> pages;
  pages.swap(spacing_pending_);  // 재적용 자체는 기록하지 않는다
  for (const int page : pages) {
    try {
      auto reapplied = reapply_spacing(page);
      if (!reapplied)
        result.lost = true;
      else if (*reapplied)
        ++result.pages_reapplied;
    } catch (...) {  // 할당 실패 등 — 편집은 이미 끝났다
      result.lost = true;
    }
  }
  return result;
}

Result<bool> PdfiumDocument::reapply_spacing(int page_index) {
  PdfiumLibrary::assert_current_thread();
  if (page_index < 0 || page_index >= FPDF_GetPageCount(doc_.get()))
    return false;  // 실패한 편집이 남긴 범위 밖 기록
  if (spacing_failed_pages_.count(page_index) > 0)
    return false;  // 문서 구조 때문에 불가능한 쪽 — 이미 한 번 알렸다 (#94)
  // 구조적 실패(kUnsupported)는 같은 바이트에서 다시 해도 같다 → 기억해 두고 건너뛴다
  const auto remember_if_permanent = [&](Error error) {
    if (error.code == ErrorCode::kUnsupported) spacing_failed_pages_.insert(page_index);
    return error;
  };
  if (hazard_for(page_index) != nullptr)  // 검증 렌더 불가 (#121) — 한 번 알리고 건너뛴다
    return std::unexpected(
        remember_if_permanent(Error{ErrorCode::kUnsupported, "page cannot be rendered"}));

  // 쪽 직속 OnPdf 텍스트 객체 가운데 마크 ls ≠ 0 → fit, PDFium 텍스트 객체 수, 대상 영역(쪽 포인트)
  struct Plan {
    std::vector<ShowOpFit> fits;
    ExpectedPlaces expected;  // (#393)
    int page_text_objects = 0;
    Rect area;
    bool has_area = false;
    double pad = 2.0;
    std::unordered_map<std::string, double> widths;  // 대상 객체 id → 폭 (캐시용, #94)
  };
  const auto plan_of = [&]() -> Result<Plan> {
    auto page = load_page(page_index);
    if (!page) return std::unexpected(page.error());
    Plan plan;
    const detail::PageSpace space = detail::PageSpace::of(page->get());
    std::vector<std::pair<FPDF_PAGEOBJECT, double>> targets;
    const int count = FPDFPage_CountObjects(page->get());
    // 마크 ls 는 상자의 첫 줄에만 있다 → 상자 id 별 자간을 먼저 모아 같은 상자의 모든 줄에 쓴다
    // (box 마크가 없는 옛 객체는 자기 id 가 상자)
    const auto box_of = [](FPDF_PAGEOBJECTMARK mark) {
      std::string box = mark_string(mark, "box");
      return box.empty() ? mark_string(mark, "id") : box;
    };
    std::unordered_map<std::string, double> spacing_of_box;
    for (int i = 0; i < count; ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
      if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
      if (mark == nullptr) continue;
      if (const std::string ls = mark_string(mark, "ls"); !ls.empty())
        spacing_of_box[box_of(mark)] = parse_points(ls);
    }
    // 구간 객체(#242)도 ls 가 있으면 spacing_of_box 가 비지 않아 여기 든다
    for (int i = 0; i < count && !spacing_of_box.empty(); ++i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
      if (obj == nullptr || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_TEXT) continue;
      FPDF_PAGEOBJECTMARK mark = onpdf_mark_of(obj);
      if (mark == nullptr) continue;
      double spacing = 0.0;
      if (!mark_string(mark, "run").empty()) {  // 구간 객체는 자기 자간만 (#242)
        if (const std::string ls = mark_string(mark, "ls"); !ls.empty()) spacing = parse_points(ls);
      } else if (const auto found = spacing_of_box.find(box_of(mark));
                 found != spacing_of_box.end()) {
        spacing = found->second;
      }
      if (std::abs(spacing) <= 1e-6) continue;
      targets.emplace_back(obj, spacing);
      float l = 0, b = 0, r = 0, t = 0;
      if (FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) {
        plan.widths[mark_string(mark, "id")] = static_cast<double>(r) - l;
        const Rect box = space.to_rect(l, r, b, t);
        if (!plan.has_area) {
          plan.area = box;
          plan.has_area = true;
        } else {
          const double x0 = std::min(plan.area.x, box.x), y0 = std::min(plan.area.y, box.y);
          const double x1 = std::max(plan.area.right(), box.right()),
                       y1 = std::max(plan.area.bottom(), box.bottom());
          plan.area = {x0, y0, x1 - x0, y1 - y0};
        }
        plan.pad = std::max(plan.pad, 0.35 * std::min(box.h, 200.0));
      }
    }
    if (targets.empty()) return plan;
    ScopedTextPage text_page(FPDFText_LoadPage(page->get()));
    if (!text_page) return make_error(ErrorCode::kInvalidState, "FPDFText_LoadPage failed");
    const detail::PageAnalysis analysis = detail::analyze_page(page->get(), text_page.get());
    plan.page_text_objects = analysis.page_text_objects;
    plan.fits = spacing_fits(space, analysis, targets);
    expect_fits(plan.expected, analysis, plan.fits);
    return plan;
  };

  // 1. 미리 보기: 떼어 둔 객체 없이 저장한 바이트에서 고칠 것이 있는지만 본다 (대부분 여기서
  // 끝난다)
  {
    auto plan = plan_of();
    if (!plan) return std::unexpected(plan.error());
    if (plan->fits.empty()) return false;
    // 폭 캐시 (#94): 마지막 정산 때의 폭과 전부 같으면 Tc 가 남아 있다 (무관한 편집은 이 객체의
    // 스트림을 다시 쓰지 않는다) → 문서 저장·qpdf 없이 끝낸다
    if (const auto cached = spacing_widths_.find(page_index);
        cached != spacing_widths_.end() && widths_match(cached->second, plan->widths)) {
      return false;
    }
    ++spacing_previews_;
    auto bytes = save_to_memory();
    if (!bytes) return std::unexpected(bytes.error());
    ShowOpSurgery ops;
    ops.fits = plan->fits;
    auto dry = QpdfTools::remove_text_show_ops(*bytes, password_, page_index, ops);
    if (!dry) return std::unexpected(remember_if_permanent(dry.error()));
    if (dry->fitted == 0) {
      spacing_widths_[page_index] = std::move(plan->widths);
      return false;
    }
  }

  // 2. 수술: 떼어 둔 객체를 맨 뒤에 붙인 바이트(기존 순번 불변)로 → 다시 열기 → 대상 밖 픽셀 검증
  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  const auto fail = [&](Error error) -> Result<bool> {
    (void)unpark_detached(*parked);
    return std::unexpected(std::move(error));
  };
  auto plan = plan_of();
  if (!plan) return fail(plan.error());
  RenderOptions render;
  render.scale = 1.0f;
  render.render_annotations = false;
  auto before_render = render_page(page_index, render);
  if (!before_render) return fail(before_render.error());
  auto pre = save_to_memory();
  if (!pre) return fail(pre.error());
  ShowOpSurgery ops;
  ops.fits = plan->fits;
  ops.expected[-1] = plan->expected;
  auto report = QpdfTools::remove_text_show_ops(*pre, password_, page_index, ops);
  if (!report) return fail(report.error());
  if (report->shared_content > 0) {  // 다른 쪽과 공유하는 쪽 스트림에는 Tc 를 넣지 않는다 (F2)
    return fail(remember_if_permanent(
        Error{ErrorCode::kUnsupported, "content stream is shared with other pages"}));
  }
  if (report->page_show_ops != plan->page_text_objects) {
    return fail(remember_if_permanent(
        Error{ErrorCode::kUnsupported, "content stream does not match page objects"}));
  }
  if (!report->place_mismatch.empty()) {  // (#393)
    return fail(remember_if_permanent(
        Error{ErrorCode::kUnsupported, "object-map-mismatch (" + report->place_mismatch + ")"}));
  }
  if (report->fitted == 0) {
    (void)unpark_detached(*parked);
    return false;
  }
  if (auto replaced = replace_bytes(std::move(report->bytes)); !replaced)
    return fail(replaced.error());  // 옛 문서가 그대로 살아 있다
  const auto rollback = [&](Error error) -> Result<bool> {
    (void)replace_bytes(*pre);       // 실패해도 수술한 문서는 쓸 수 있다 (자간만 다르다)
    (void)unpark_detached(*parked);  // 마크 id 로 다시 뗀다 — 어느 바이트든
    return std::unexpected(std::move(error));
  };
  auto after_render = render_page(page_index, render);
  if (!after_render) return rollback(after_render.error());
  Rect area = plan->area;
  double pad = plan->pad;
  auto after_plan = plan_of();
  if (after_plan && after_plan->has_area) {
    const Rect& box = after_plan->area;
    if (plan->has_area) {
      const double x0 = std::min(area.x, box.x), y0 = std::min(area.y, box.y);
      const double x1 = std::max(area.right(), box.right()),
                   y1 = std::max(area.bottom(), box.bottom());
      area = {x0, y0, x1 - x0, y1 - y0};
    } else {
      area = box;
    }
    pad = std::max(pad, after_plan->pad);
  }
  const int x0 = static_cast<int>(std::floor(area.x - pad)),
            y0 = static_cast<int>(std::floor(area.y - pad));
  const int x1 = static_cast<int>(std::ceil(area.right() + pad)),
            y1 = static_cast<int>(std::ceil(area.bottom() + pad));
  if (!same_outside(*before_render, *after_render, x0, y0, x1, y1))
    return rollback(Error{ErrorCode::kSaveVerifyFailed, "letter spacing changed other content"});
  if (auto unparked = unpark_detached(*parked); !unparked) return rollback(unparked.error());
  if (after_plan) spacing_widths_[page_index] = std::move(after_plan->widths);  // 다시 연 뒤의 폭
  ++spacing_reapplications_;
  return true;
}

Result<void> PdfiumDocument::replace_bytes(std::vector<std::uint8_t> bytes) {
  auto doc = load_document(bytes, password_);
  if (!doc) return std::unexpected(doc.error());
  block_read_page();
  // 옛 문서에 묶인 것부터 정리: 폼 환경 → 폰트 → 필드 지도 (떼어 둔 객체는 호출자가 park 로 비웠다)
  form_.reset();
  fonts_.clear();
  field_pages_.clear();
  spacing_widths_.clear();  // 새 바이트의 폭은 정산이 다시 잰다 (#94)
  spacing_failed_pages_.clear();
  // 새 바이트의 주석 AP 는 모른다 (#223) → 다음 AP 확인이 바이트를 훑는다 (scan_bytes 를 다시,
  // #415 — 아는 값은 덮지 않는다)
  ap_pending_.clear();
  ap_unknown_ = ApUnknown::kBytes;
  scanned_missing_ap_.reset();
  scanned_freetexts_.reset();  // (#390) 재스캔이 채운다 — 스타일 표의 아는 NM 은 그대로
  scanned_lines_.reset();      // (#391) 같다 — 선 표의 아는 NM 은 그대로 (사라진 것은 line_plan 이 정리)
  bytes_scanned_ = false;
  signature_scan_.reset();  // signature_count_ 캐시는 그대로 (줄 수정은 서명 문서에서 거절된다)
  field_pages_ready_ = false;
  for (auto& [id, d] : detached_) d.objects.clear();  // 혹시 남은 것은 옛 문서와 함께 버린다
  // 렌더 위험 캐시(#121): OnPdf 는 패턴을 만들지 않으므로 쪽 수가 같으면 유지, 다르면 다시 검사
  if (hazards_ && FPDF_GetPageCount(doc->get()) != page_count()) hazards_.reset();
  if (FPDF_GetPageCount(doc->get()) != page_count()) {
    page_ids_.clear();  // (#256) 방어 — 쪽 수가 같다
    all_touched_ = true;
  }
  doc_.reset();
  data_ = std::move(bytes);
  doc_ = std::move(*doc);
  switch (FPDF_GetFormType(doc_.get())) {
    case FORMTYPE_ACRO_FORM:
      form_type_ = FormType::kAcroForm;
      break;
    case FORMTYPE_XFA_FULL:
      form_type_ = FormType::kXfaFull;
      break;
    case FORMTYPE_XFA_FOREGROUND:
      form_type_ = FormType::kXfaForeground;
      break;
    default:
      form_type_ = FormType::kNone;
      break;
  }
  form_ = detail::FormEnvironment::create(doc_.get());
  return {};
}

Result<std::vector<PdfiumDocument::ParkedDetached>> PdfiumDocument::park_detached() {
  std::vector<ParkedDetached> parked;
  std::vector<DetachedId> ids;
  for (const auto& [id, d] : detached_) ids.push_back(id);
  std::sort(ids.begin(), ids.end());
  for (DetachedId id : ids) {
    Detached& d = detached_[id];
    if (d.lost || d.objects.empty()) continue;  // 잃은 항목은 되돌릴 객체가 없다
    if (d.foreign) {
      (void)unpark_detached(parked);
      return make_error(ErrorCode::kInvalidState, "foreign detached object");
    }
    auto page = load_page(d.page);
    if (!page) {
      (void)unpark_detached(parked);
      return std::unexpected(page.error());
    }
    ParkedDetached record;
    record.id = id;
    record.page = d.page;
    // 맨 뒤에 덧붙인다: 중간에 끼우면(InsertObjectAtIndex) 이웃 객체의 원본 스트림을 물려받아 그
    // 스트림이 재생성된다(손실). 원래 index 는 기록해 두고 다시 뗄 때 되돌린다
    for (auto& [index, obj] : d.objects) {
      record.mark_ids.push_back(text_object_id_of(obj.get()));
      record.indices.push_back(index);
      FPDFPage_InsertObject(page->get(), obj.release());
    }
    d.objects.clear();  // 소유권은 쪽으로 갔다 — 실패해도 null 핸들을 남기지 않는다
    parked.push_back(std::move(record));
    if (!FPDFPage_GenerateContent(page->get())) {
      (void)unpark_detached(parked);
      return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
    }
  }
  return parked;
}

Result<void> PdfiumDocument::unpark_detached(const std::vector<ParkedDetached>& parked) {
  for (const ParkedDetached& record : parked) {
    auto page = load_page(record.page);
    if (!page) return std::unexpected(page.error());
    struct Found {
      int current = 0;
      int original = 0;
      FPDF_PAGEOBJECT obj = nullptr;
    };
    std::vector<Found> found;
    for (std::size_t k = 0; k < record.mark_ids.size(); ++k) {
      auto [obj, index] = find_page_object(page->get(), record.mark_ids[k]);
      if (obj == nullptr)
        return make_error(ErrorCode::kInvalidState, "detached object lost: " + record.mark_ids[k]);
      found.push_back({index, record.indices[k], obj});
    }
    std::sort(found.begin(), found.end(),
              [](const Found& x, const Found& y) { return x.current > y.current; });
    Detached d;
    d.page = record.page;
    for (const Found& f : found) {
      if (!FPDFPage_RemoveObject(page->get(), f.obj))
        return make_error(ErrorCode::kInvalidState, "FPDFPage_RemoveObject failed");
      d.objects.emplace_back(f.original, ScopedFPDFPageObject(f.obj));
    }
    std::sort(d.objects.begin(), d.objects.end(),
              [](const auto& x, const auto& y) { return x.first < y.first; });
    if (!FPDFPage_GenerateContent(page->get()))
      return make_error(ErrorCode::kInvalidState, "FPDFPage_GenerateContent failed");
    detached_[record.id] = std::move(d);
  }
  return {};
}

DocumentStateId PdfiumDocument::store_state(const std::vector<std::uint8_t>& bytes) {
  const DocumentStateId id = next_state_++;
  states_.emplace(id, StoredState{state_store_.add(bytes), redacted_regions_});
  state_order_.push_back(id);
  // 겹치는 조각은 한 번만 들고 있으므로 대개 바뀐 부분만 늘어난다 (#471). 상한보다 큰 문서도 방금
  // 넣은 것 위에 상한의 1/4 만큼은 앞 단계의 바뀐 부분을 남긴다
  const std::size_t limit = std::max(state_byte_limit_, bytes.size() + state_byte_limit_ / 4);
  while (state_store_.stored_bytes() > limit) {  // 방금 넣은 것과 잡아 둔 것(#467)은 남긴다
    const auto victim =
        std::find_if(state_order_.begin(), state_order_.end(),
                     [&](DocumentStateId s) { return s != id && s != pinned_state_; });
    if (victim == state_order_.end()) break;
    const DocumentStateId oldest = *victim;
    state_order_.erase(victim);
    if (auto it = states_.find(oldest); it != states_.end()) {
      state_store_.release(it->second.bytes);
      states_.erase(it);
    }
  }
  return id;
}

Result<DocumentStateId> PdfiumDocument::capture_state() {
  if (signature_count() > 0)
    return make_error(ErrorCode::kUnsupported, "signed document: content cannot be rewritten");
  auto parked = park_detached();
  if (!parked) return std::unexpected(parked.error());
  auto bytes = save_to_memory();
  if (auto unparked = unpark_detached(*parked); !unparked) return std::unexpected(unparked.error());
  if (!bytes) return std::unexpected(bytes.error());
  return store_state(*bytes);
}

Result<DocumentStateId> PdfiumDocument::capture_document_state() {
  PdfiumLibrary::assert_current_thread();
  return capture_state();
}

Result<double> PdfiumDocument::blank_right_of(int page_index, const Rect& box) const {
  auto size = page_size(page_index);
  if (!size) return std::unexpected(size.error());
  RenderOptions options;
  options.scale = 2.0f;
  options.render_annotations = false;
  auto bitmap = render_page(page_index, options);
  if (!bitmap) return std::unexpected(bitmap.error());
  const double sx = bitmap->width / size->width, sy = bitmap->height / size->height;
  // 글자 가장자리 흐림을 건너뛰고 본다
  const int x0 = std::max(0, static_cast<int>(std::ceil(box.right() * sx)) + 2);
  const int y0 = std::max(0, static_cast<int>(std::floor(box.y * sy)));
  const int y1 = std::min(bitmap->height, static_cast<int>(std::ceil(box.bottom() * sy)));
  if (x0 >= bitmap->width || y0 >= y1) return 0.0;
  const auto at = [&](int x, int y) {
    return bitmap->pixels.data() +
           static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap->stride) +
           static_cast<std::size_t>(x) * 4;
  };
  const std::uint8_t* paper = at(x0, (y0 + y1) / 2);
  for (int x = x0; x < bitmap->width; ++x) {
    for (int y = y0; y < y1; ++y) {
      const std::uint8_t* p = at(x, y);
      for (int c = 0; c < 3; ++c)
        if (std::abs(static_cast<int>(p[c]) - static_cast<int>(paper[c])) > 24)
          return std::max(0.0, x / sx - box.right() - 1.0);
    }
  }
  return std::max(0.0, size->width - box.right());
}

Result<void> PdfiumDocument::restore_document_state(DocumentStateId id) {
  PdfiumLibrary::assert_current_thread();
  auto it = states_.find(id);
  if (it == states_.end()) return make_error(ErrorCode::kInvalidState, "undo history evicted");
  std::vector<std::uint8_t> bytes = ByteStore::get(it->second.bytes);
  // 토큰 바이트에 없는 떼어 둔 객체(줄 수정 뒤에 추가했다가 뗀 것)는 되돌릴 곳이 없다 → lost 로
  // 표시하고 되돌리지 않는다. 그 객체의 reattach 는 거절된다 (리뷰 C1: 비어 있는 채로 성공을
  // 보고하면 안 된다)
  std::vector<DetachedId> lost_ids;
  {
    auto scratch = load_document(bytes, password_);
    if (!scratch) return std::unexpected(scratch.error());
    for (auto& [detached_id, d] : detached_) {
      if (d.lost || d.objects.empty()) continue;
      ScopedPage page(FPDF_LoadPage(scratch->get(), d.page));
      bool present = page != nullptr;
      for (auto& [index, obj] : d.objects) {
        if (!present) break;
        const std::string mark = text_object_id_of(obj.get());
        present = !mark.empty() && find_page_object(page.get(), mark).first != nullptr;
      }
      if (!present) {
        d.lost = true;  // park 가 건너뛴다. 객체는 replace_bytes 가 옛 문서와 함께 버린다; 복원이
                        // 실패하면 되돌린다
        lost_ids.push_back(detached_id);
      }
    }
  }
  const auto revert_lost = [&] {
    for (DetachedId lost_id : lost_ids) {
      if (auto d = detached_.find(lost_id); d != detached_.end()) d->second.lost = false;
    }
  };
  auto parked = park_detached();
  if (!parked) {
    revert_lost();
    return std::unexpected(parked.error());
  }
  if (auto replaced = replace_bytes(std::move(bytes)); !replaced) {
    (void)unpark_detached(*parked);
    revert_lost();
    return std::unexpected(replaced.error());
  }
  redacted_regions_ = it->second.redactions;  // 리댁션 영역도 그때로 (#207)
  if (auto unparked = unpark_detached(*parked); !unparked) return std::unexpected(unparked.error());
  // 토큰 이후 버린(drop) 객체가 바이트에 살아 있으면 지운다 — 버린 쪽만 연다 (리뷰 I6)
  for (auto& [page_index, marks] : dropped_marks_) {
    if (page_index < 0 || page_index >= page_count()) continue;
    auto page = load_page(page_index);
    if (!page) continue;
    bool changed = false;
    for (int i = FPDFPage_CountObjects(page->get()) - 1; i >= 0; --i) {
      FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page->get(), i);
      if (obj == nullptr) continue;
      const std::string mark = text_object_id_of(obj);
      if (!mark.empty() && marks.count(mark) != 0 && FPDFPage_RemoveObject(page->get(), obj)) {
        FPDFPageObj_Destroy(obj);
        changed = true;
      }
    }
    if (changed) (void)FPDFPage_GenerateContent(page->get());
  }
  return {};
}

void PdfiumDocument::drop_document_state(DocumentStateId id) noexcept {
  auto it = states_.find(id);
  if (it == states_.end()) return;
  state_store_.release(it->second.bytes);
  states_.erase(it);
  if (auto pos = std::find(state_order_.begin(), state_order_.end(), id); pos != state_order_.end())
    state_order_.erase(pos);
}

}  // namespace onpdf::engine

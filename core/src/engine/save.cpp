#include "onpdf/core/engine/save.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/platform/file_access.h"
#include "onpdf/core/platform/fs_sync.h"
#include "onpdf/core/platform/path.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace onpdf::engine {
namespace {

// 같은 폴더(같은 볼륨)여야 교체가 원자적이다. 이름에는 64비트 난수를 넣어 프로세스(앱 두 개)끼리도
// 겹치지 않게 한다. 원래 파일 이름은 넣지 않는다 (긴 이름에서 파일 이름 길이 한도를 넘지 않게)
std::filesystem::path temp_path_in(const std::filesystem::path& dir) {
  std::random_device random;
  const std::uint64_t nonce =
      (static_cast<std::uint64_t>(random()) << 32) ^ static_cast<std::uint64_t>(random());
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(nonce));
  return dir / path_from_utf8(std::string(".onpdf-save-") + hex + ".tmp");
}

// 저장할 실제 파일: 심볼릭 링크면 링크가 가리키는 파일 (링크를 일반 파일로 바꾸지 않도록)
Result<std::filesystem::path> resolve_save_target(const std::filesystem::path& target) {
  std::error_code ec;
  if (!std::filesystem::is_symlink(std::filesystem::symlink_status(target, ec))) return target;
  std::filesystem::path real = std::filesystem::canonical(target, ec);
  if (ec)
    return make_error(ErrorCode::kIoError,
                      "cannot resolve link " + path_to_utf8(target) + ": " + ec.message());
  return real;
}

// 실제로 쓸 수 있는지 (읽기 전용 속성·권한·잠금·다른 프로그램의 쓰기 금지 공유). 내용은 바꾸지
// 않는다
bool can_write_existing(const std::filesystem::path& file) {
  std::ofstream probe(file, std::ios::binary | std::ios::app);
  return static_cast<bool>(probe);
}

// 임시 파일을 지우는 RAII. 성공해 rename 되면 release()
class TempFile {
 public:
  explicit TempFile(std::filesystem::path path) : path_(std::move(path)) {}
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  ~TempFile() {
    if (!path_.empty()) {
      std::error_code ec;
      std::filesystem::remove(path_, ec);
    }
  }
  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
  void release() noexcept { path_.clear(); }

 private:
  std::filesystem::path path_;
};

Error verify_error(const std::string& what) {
  return Error{ErrorCode::kSaveVerifyFailed, what};
}

// 목차 비교 (#256): 제목·깊이·부모·열림·대상(종류·쪽·URI, 사용자 위치 ±0.5pt). id 는 보지 않는다
// (다시 연 문서는 전부 원본 순번)
bool same_outline(const view::Outline& a, const view::Outline& b) {
  if (a.items.size() != b.items.size()) return false;
  for (std::size_t i = 0; i < a.items.size(); ++i) {
    const auto& x = a.items[i];
    const auto& y = b.items[i];
    if (x.title != y.title || x.depth != y.depth || x.parent != y.parent || x.open != y.open)
      return false;
    if (x.target.has_value() != y.target.has_value()) return false;
    if (!x.target) continue;
    if (x.target->kind != y.target->kind || x.target->page != y.target->page ||
        x.target->uri != y.target->uri)
      return false;
    if (x.target->user_location.has_value() != y.target->user_location.has_value()) return false;
    if (x.target->user_location &&
        std::abs(x.target->user_location->y - y.target->user_location->y) > 0.5)
      return false;
  }
  return true;
}

// 저장 결과 검증: password(보통 같은 암호, 보안을 바꿨으면 새 권한 암호)로 열림, 쪽 수·크기 같음,
// 건드린 쪽(+ untouched_budget 안에서 나머지 쪽, nullopt = 전부)은 쪽 로드·객체 id 까지, (증분이면)
// 원본 바이트가 앞부분과 같음. 자세히 본 쪽 수를 돌려준다
Result<int> verify_saved(const PdfiumDocument& source, const std::filesystem::path& saved,
                         bool incremental, std::string_view password,
                         std::optional<std::chrono::milliseconds> untouched_budget,
                         const std::optional<std::vector<ReplyLink>>& reply_plan,
                         const std::optional<std::vector<LinePlanEntry>>& line_plan) {
  auto reopened = PdfiumDocument::open(saved, password);
  if (!reopened)
    return std::unexpected(verify_error("cannot reopen saved file: " + reopened.error().message));
  const int count = source.page_count();
  if (reopened->page_count() != count) return std::unexpected(verify_error("page count changed"));
  int verified = 0;
  std::chrono::steady_clock::duration untouched_spent{};
  for (int i = 0; i < count; ++i) {
    auto expected = source.page_size(i);
    auto actual = reopened->page_size(i);
    if (!expected || !actual)
      return std::unexpected(verify_error("cannot read page size " + std::to_string(i)));
    if (std::abs(expected->width - actual->width) > 0.01 ||
        std::abs(expected->height - actual->height) > 0.01) {
      return std::unexpected(verify_error("page size changed on page " + std::to_string(i + 1)));
    }
    const bool touched = source.page_touched(i);
    if (!touched && untouched_budget && untouched_spent >= *untouched_budget) continue;  // (#376)
    const auto started = std::chrono::steady_clock::now();
    // 쪽을 실제로 열 수 있어야 한다 (회전 조회가 FPDF_LoadPage 를 거친다)
    if (auto loaded = reopened->page_rotation(i); !loaded) {
      return std::unexpected(verify_error("cannot load page " + std::to_string(i + 1)));
    }
    // OnPdf 가 마크한 쪽 객체(텍스트·이미지 id)가 저장 뒤에도 같은 집합이어야 한다 (#45·#49)
    auto before_objects = source.page_objects(i);
    auto after_objects = reopened->page_objects(i);
    if (!before_objects || !after_objects)
      return std::unexpected(
          verify_error("cannot list page objects on page " + std::to_string(i + 1)));
    std::set<std::string> before_ids, after_ids;
    for (const auto& o : *before_objects)
      if (o.marked) before_ids.insert(o.id);
    for (const auto& o : *after_objects)
      if (o.marked) after_ids.insert(o.id);
    if (before_ids != after_ids)
      return std::unexpected(verify_error("page objects changed on page " + std::to_string(i + 1)));
    ++verified;
    if (!touched) untouched_spent += std::chrono::steady_clock::now() - started;
  }
  // 리댁션 영역(#207)에 글자·이미지가 되살아나지 않았어야 한다 — 저장본을 다시 열어 확인
  for (const auto& [page_index, regions] : source.redacted_regions()) {
    if (regions.empty()) continue;
    if (page_index < 0 || page_index >= count)
      return std::unexpected(verify_error("redaction region on a missing page"));
    auto text = reopened->load_text(page_index);
    if (!text) return std::unexpected(verify_error("cannot read redacted page text"));
    auto before_objects = source.page_objects(page_index);
    auto after_objects = reopened->page_objects(page_index);
    if (!before_objects || !after_objects)
      return std::unexpected(verify_error("cannot list redacted page objects"));
    // 리댁션 뒤 사용자가 덮개 위에 넣은 OnPdf 텍스트 상자("[삭제됨]" 등)는 되살아난 글이 아니다
    const auto in_onpdf_text = [&](const Rect& box) {
      for (const auto& o : *after_objects) {
        if (o.kind != ObjectKind::kText || !o.marked || o.bbox.empty()) continue;
        if (o.bbox.intersects(box)) return true;
      }
      return false;
    };
    for (const auto& ch : text->chars) {
      if (ch.generated || ch.box.empty()) continue;
      for (const Rect& r : regions)
        if (ch.box.intersects(r) && !in_onpdf_text(ch.box))
          return std::unexpected(verify_error("text remains in a redacted region on page " +
                                              std::to_string(page_index + 1)));
    }
    // 이미지는 "이미지 남기기" 옵션으로 둔 것이 있을 수 있으므로 원본보다 늘지 않았는지만 본다
    const auto images_in_regions = [&](const std::vector<PageObjectInfo>& objects) {
      int n = 0;
      for (const auto& o : objects) {
        if (o.kind != ObjectKind::kImage || o.bbox.empty()) continue;
        for (const Rect& r : regions)
          if (o.bbox.intersects(r)) {
            ++n;
            break;
          }
      }
      return n;
    };
    if (images_in_regions(*after_objects) > images_in_regions(*before_objects))
      return std::unexpected(verify_error("image remains in a redacted region on page " +
                                          std::to_string(page_index + 1)));
  }
  // 폼 필드 값이 저장 뒤에도 같아야 한다 (#51)
  {
    auto before_values = source.form_values();
    auto after_values = reopened->form_values();
    if (!before_values || !after_values)
      return std::unexpected(verify_error("cannot read form field values"));
    if (*before_values != *after_values)
      return std::unexpected(verify_error("form field values changed"));
  }
  // 목차를 편집했으면(#256) 다시 연 문서의 목차가 편집 결과와 같아야 한다
  if (source.outline_plan()) {
    auto expected = source.load_outline();
    auto actual = reopened->load_outline();
    if (!expected || !actual) return std::unexpected(verify_error("cannot read the outline"));
    if (!same_outline(*expected, *actual)) return std::unexpected(verify_error("outline differs"));
  }
  // 우리가 AP 를 쓴 주석(텍스트 상자 #390·선 #391·도장 #392)은 저장본에도 같은 NM 으로 있고 AP 가
  // 남아 있어야 한다 (PDFium 이 FreeText AP 를 다시 만들면 한글이 비고, AP 없는 /Line·/Stamp 는 아무도
  // 안 그린다). 도장은 수도 같아야 한다(/Name 만 있는 다른 프로그램 도장도 포함)
  for (int i = 0; i < count; ++i) {
    if (!source.page_touched(i)) continue;
    auto before = source.annotations(i);
    auto after = reopened->annotations(i);
    if (!before || !after) return std::unexpected(verify_error("cannot read annotations"));
    const auto stamps = [](const std::vector<AnnotationInfo>& list) {
      return std::count_if(list.begin(), list.end(), [](const AnnotationInfo& a) {
        return a.kind == AnnotationKind::kStamp;
      });
    };
    if (stamps(*before) != stamps(*after))
      return std::unexpected(verify_error("stamp count changed on page " + std::to_string(i + 1)));
    std::set<std::string> expected;
    for (const AnnotationInfo& a : *before)
      if (is_custom_appearance_kind(a.kind) && a.has_appearance && a.id.starts_with("onpdf-"))
        expected.insert(a.id);
    if (expected.empty()) continue;
    std::set<std::string> found;
    for (const AnnotationInfo& a : *after)
      if (is_custom_appearance_kind(a.kind) && a.has_appearance) found.insert(a.id);
    for (const std::string& id : expected) {
      if (!found.contains(id))
        return std::unexpected(
            verify_error("custom appearance lost on page " + std::to_string(i + 1)));
    }
  }
  // 선(#391): 다시 연 문서에는 표가 없으므로 /Subtype·/L·/LE 만으로 같은 선이어야 한다
  if (line_plan) {
    std::map<int, std::vector<AnnotationInfo>> lists;
    for (const LinePlanEntry& entry : *line_plan) {
      auto it = lists.find(entry.page);
      if (it == lists.end()) {
        auto list = reopened->annotations(entry.page);
        if (!list) return std::unexpected(verify_error("cannot read line annotations"));
        it = lists.emplace(entry.page, std::move(*list)).first;
      }
      const auto found = std::find_if(it->second.begin(), it->second.end(),
                                      [&](const AnnotationInfo& a) { return a.id == entry.nm; });
      const auto lost = [&] {
        return std::unexpected(
            verify_error("line annotation lost on page " + std::to_string(entry.page + 1)));
      };
      if (found == it->second.end() || !found->line || !found->has_appearance) return lost();
      if (found->kind != (entry.polyline ? AnnotationKind::kPolyLine : AnnotationKind::kLine))
        return lost();
      if (found->line->points.size() * 2 != entry.points.size()) return lost();
      if (line_ending_name(found->line->start) != entry.le_start ||
          line_ending_name(found->line->end) != entry.le_end) {
        return lost();
      }
      // 계획의 점은 사용자 좌표 — 다시 연 문서의 변환(resolve_location)으로 쪽 포인트로 바꿔 비교한다
      for (std::size_t k = 0; k < found->line->points.size(); ++k) {
        auto pt = reopened->resolve_location(
            entry.page, Point{entry.points[2 * k], entry.points[2 * k + 1]});
        if (!pt) return lost();
        if (std::abs(pt->x - found->line->points[k].x) > 0.02 ||
            std::abs(pt->y - found->line->points[k].y) > 0.02) {
          return lost();
        }
      }
    }
  }
  // 답글 연결(#389): 다시 연 문서에는 연결표가 없으므로 /IRT 만으로 부모를 찾아야 한다
  if (reply_plan) {
    std::map<int, std::vector<AnnotationInfo>> lists;
    for (const ReplyLink& link : *reply_plan) {
      auto it = lists.find(link.page);
      if (it == lists.end()) {
        auto list = reopened->annotations(link.page);
        if (!list) return std::unexpected(verify_error("cannot read reply annotations"));
        it = lists.emplace(link.page, std::move(*list)).first;
      }
      const auto reply =
          std::find_if(it->second.begin(), it->second.end(),
                       [&](const AnnotationInfo& a) { return a.id == link.reply_nm; });
      if (reply == it->second.end() || reply->in_reply_to != link.parent_nm ||
          reply->reply_type != ReplyType::kReply) {
        return std::unexpected(
            verify_error("reply link lost on page " + std::to_string(link.page + 1)));
      }
    }
  }
  if (incremental) {
    const auto& original = source.original_bytes();
    std::ifstream in(saved, std::ios::binary);
    std::vector<char> head(original.size());
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (static_cast<std::size_t>(in.gcount()) != original.size() ||
        !std::equal(original.begin(), original.end(), head.begin(),
                    [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); })) {
      return std::unexpected(verify_error("incremental save did not preserve original bytes"));
    }
  }
  return verified;
}

// 출력 보안 검증 (#181): 평문이면 암호 없이 열리고 암호화가 없다. 암호화면 R6, 열기 암호로 열리고
// (있으면 빈 암호로는 안 열림) 문서의 사용자 권한이 요청과 같다 — 제한이 있으면 열기 암호로는 모든
// 권한을 얻지 못한다. 권한 암호로는 모든 권한
Result<void> verify_security(const std::filesystem::path& saved, const DocumentSecurity& security) {
  if (!security.encrypted()) {
    auto plain = PdfiumDocument::open(saved, "");
    if (!plain)
      return std::unexpected(
          verify_error("cannot open without a password: " + plain.error().message));
    if (plain->security_info().encrypted) return std::unexpected(verify_error("still encrypted"));
    return {};
  }
  auto user = PdfiumDocument::open(saved, security.user_password);
  if (!user)
    return std::unexpected(
        verify_error("cannot open with the open password: " + user.error().message));
  const SecurityInfo info = user->security_info();
  if (info.revision != 6) return std::unexpected(verify_error("not AES-256 (R6) encrypted"));
  if (!security.user_password.empty() && !info.requires_open_password)
    return std::unexpected(verify_error("opens without the open password"));
  if (info.user_permissions != security.permissions)
    return std::unexpected(verify_error("permissions differ from the request"));
  if (!security.permissions.all() && info.owner_access)
    return std::unexpected(verify_error("open password grants every permission"));
  // 소유자 키 (#185, qpdf 로 직접): 권한 암호가 따로 있으면 열기 암호는 맞지 않고 권한 암호는
  // 맞는다. 열기 암호만이면(권한 암호 = 열기 암호) 열기 암호가 소유자 키에 맞는다
  const auto& bytes = user->original_bytes();
  const std::string& owner = security.effective_owner();
  if (owner != security.user_password) {
    auto by_user = QpdfTools::owner_password_matches(bytes, security.user_password);
    if (!by_user || *by_user)
      return std::unexpected(verify_error("open password matches the permissions key"));
  }
  auto by_owner = QpdfTools::owner_password_matches(bytes, owner);
  if (!by_owner || !*by_owner)
    return std::unexpected(verify_error("permissions password does not match the owner key"));
  return {};
}

}  // namespace

Result<std::vector<SaveResult>> write_files_safely(
    const std::vector<std::filesystem::path>& targets, const SafeWriteHooks& hooks) {
  if (targets.empty()) return make_error(ErrorCode::kInvalidArgument, "no target paths");
  if (!hooks.write) return make_error(ErrorCode::kInvalidArgument, "no writer");
  struct Prepared {
    std::filesystem::path real;
    std::filesystem::path dir;
    std::filesystem::path normalized;
    std::optional<std::filesystem::perms> keep_permissions;
    bool existed = false;  // 대상이 이미 있었다 (없으면 다른 볼륨일 때 복사 설치를 허용한다)
    // 임시 파일을 만들 폴더 (#360 — 보통 같은 폴더, 샌드박스면 같은 볼륨의 시스템 폴더)
    std::unique_ptr<platform::ReplacementDir> temp_dir;
  };
  // 선언 순서가 소멸 순서를 정한다: temps(임시 파일)가 prepared(임시 폴더)보다 먼저 소멸해야
  // 폴더를 지우기 전에 파일이 지워진다 — temps 를 prepared 뒤에 선언한다
  std::vector<Prepared> prepared;
  std::vector<std::filesystem::path> prepared_normalized;
  std::vector<std::unique_ptr<TempFile>> temps;
  std::vector<std::filesystem::path> temp_paths;
  for (const auto& target : targets) {
    if (target.empty() || !target.has_filename())
      return make_error(ErrorCode::kInvalidArgument, "empty target path");
    {
      // 같은 파일을 두 번 쓰지 않는다. 아직 없는 파일도 비교해야 하므로 정규화한 절대 경로로 (리뷰
      // I3)
      std::error_code norm_ec;
      const auto normalized =
          std::filesystem::weakly_canonical(std::filesystem::absolute(target, norm_ec), norm_ec)
              .lexically_normal();
      for (const auto& other : prepared) {
        if (other.normalized == normalized)
          return make_error(ErrorCode::kInvalidArgument,
                            "duplicate target path: " + path_to_utf8(target));
      }
      prepared_normalized.push_back(normalized);
    }
    auto resolved = resolve_save_target(target);
    if (!resolved) return std::unexpected(resolved.error());
    Prepared p;
    p.real = std::move(*resolved);
    p.normalized = prepared_normalized.back();
    std::error_code ec;
    p.dir = p.real.parent_path().empty() ? std::filesystem::path(".") : p.real.parent_path();
    if (!std::filesystem::is_directory(p.dir, ec)) {
      return make_error(ErrorCode::kIoError, "folder does not exist: " + path_to_utf8(p.dir));
    }
    // 기존 파일이면: 일반 파일이어야 하고, 쓸 수 있어야 하며(읽기 전용을 몰래 덮어쓰지 않는다),
    // 권한을 그대로 옮긴다
    const auto status = std::filesystem::status(p.real, ec);
    if (!ec && std::filesystem::exists(status)) {
      if (!std::filesystem::is_regular_file(status)) {
        return make_error(ErrorCode::kInvalidArgument,
                          "not a regular file: " + path_to_utf8(p.real));
      }
      if (!can_write_existing(p.real))
        return make_error(ErrorCode::kNotWritable, "cannot write " + path_to_utf8(p.real));
      p.keep_permissions = status.permissions();
      p.existed = true;
    }
    p.temp_dir = std::make_unique<platform::ReplacementDir>(
        hooks.temp_dir_for ? hooks.temp_dir_for(p.real) : platform::replacement_dir_for(p.real));
    auto temp = std::make_unique<TempFile>(temp_path_in(p.temp_dir->path()));
    // 파일은 쓸 수 있어도 폴더에 새 파일을 만들 수 없는 경우(일부 공유·클라우드 폴더, 샌드박스)를
    // 따로 알린다
    if (std::ofstream probe(temp->path(), std::ios::binary | std::ios::trunc); !probe) {
      return make_error(ErrorCode::kFolderNotWritable,
                        "cannot create files in folder " + path_to_utf8(p.temp_dir->path()));
    }
    temp_paths.push_back(temp->path());
    temps.push_back(std::move(temp));
    prepared.push_back(std::move(p));
  }

  if (auto written = hooks.write(temp_paths); !written) return std::unexpected(written.error());
  std::vector<SaveResult> results;
  for (std::size_t i = 0; i < targets.size(); ++i) {
    if (hooks.verify) {
      if (auto verified = hooks.verify(i, targets[i], temp_paths[i]); !verified)
        return std::unexpected(verified.error());
    }
    std::error_code ec;
    if (prepared[i].keep_permissions) {
      // 새 파일은 기본 권한(umask)으로 만들어진다: 0600 문서가 0644 로 넓어지지 않게 원본 권한을
      // 옮긴다. 동기화(fsync) 전에 옮겨야 권한 변경도 함께 디스크에 남는다 (POSIX 동기화는 읽기
      // 모드로 열어 권한과 무관)
      std::filesystem::permissions(temp_paths[i], *prepared[i].keep_permissions,
                                   std::filesystem::perm_options::replace, ec);
      if (ec) return make_error(ErrorCode::kIoError, "cannot copy permissions: " + ec.message());
    }
    std::error_code size_ec;
    const std::uintmax_t size = std::filesystem::file_size(temp_paths[i], size_ec);
    // 교체 전에 내용을 디스크까지 내린다: 그렇지 않으면 교체 직후 전원이 꺼질 때 원본과 새 내용을
    // 모두 잃을 수 있다
    if (auto flushed = platform::flush_file_to_disk(temp_paths[i]); !flushed)
      return std::unexpected(flushed.error());
    results.push_back(SaveResult{targets[i], false, size_ec ? 0 : size});
  }
  // 전부 검증됐다: 순서대로 교체. (여러 파일일 때 중간 실패는 이미 바뀐 파일을 되돌리지 않는다 —
  // 같은 폴더 rename 이라 드물다)
  for (std::size_t i = 0; i < targets.size(); ++i) {
    auto replaced = platform::replace_file(temp_paths[i], prepared[i].real);
    if (!replaced && !prepared[i].existed && prepared[i].temp_dir->owned()) {
      // 임시 폴더가 다른 볼륨이라 이름 바꾸기가 안 됐다(#360). 대상이 없던 새 파일이면 지킬 원본이
      // 없으므로 복사해 넣는다 — 실패하면 만든 대상을 지운다
      replaced =
          platform::install_new_file(temp_paths[i], prepared[i].real, prepared[i].keep_permissions);
    }
    if (!replaced) return std::unexpected(replaced.error());
    temps[i]->release();
  }
  // 이미 교체는 끝났으므로 실패해도 저장 실패로 보지 않는다. 샌드박스에서는 하지 않는다 (#360):
  // 권한은 파일에만 있어 폴더를 열면 실패하거나, 문서·데스크탑 폴더면 개인정보 보호 확인 창이 떠
  // 저장이 그 창을 기다리며 멈춘다
  if (!platform::is_sandboxed()) {
    for (const auto& p : prepared) (void)platform::flush_directory(p.dir);
  }
  return results;
}

Result<SaveResult> save_document_safely(const PdfiumDocument& doc,
                                        const std::filesystem::path& target,
                                        const SaveOptions& options) {
  PdfiumLibrary::assert_current_thread();
  if (options.security) {  // (#181) 쓰기 전에 거절 — 원본·임시 파일 무관
    if (options.incremental)
      return make_error(ErrorCode::kUnsupported,
                        "security cannot change in an incremental save (signatures)");
    if (!doc.security_info().owner_access)
      return make_error(ErrorCode::kPermissionDenied,
                        "changing security needs the permissions password");
    if (auto problem = security_problem(*options.security))
      return make_error(ErrorCode::kInvalidArgument, *problem);
  }
  if (options.incremental && doc.has_redactions())  // (#207) 증분 저장은 지운 내용을 남긴다
    return make_error(ErrorCode::kUnsupported, "redacted content cannot be saved incrementally");
  // (#256) 목차 편집은 재작성으로만 저장된다 — 서명 문서는 편집 자체를 막는다(방어)
  std::optional<OutlinePlan> outline_plan = doc.outline_plan();
  if (options.incremental && outline_plan)
    return make_error(ErrorCode::kUnsupported, "outline edits require a full save");
  // (#389) 답글의 /IRT 도 재작성으로만 — 계획을 만들면서 사라진 답글은 연결표에서 정리된다
  const std::optional<std::vector<ReplyLink>> reply_plan = doc.reply_plan();
  if (options.incremental && reply_plan)
    return make_error(ErrorCode::kUnsupported, "reply edits require a full save");
  // (#391) 선의 /Subtype /Line·/L·/LE 도 재작성으로만 — 운반체(/Square)가 그대로 저장되면 다른
  // 뷰어가 사각형으로 그린다. 계획을 만들면서 사라진 선은 표에서 정리된다
  const std::optional<std::vector<LinePlanEntry>> line_plan = doc.line_plan();
  if (options.incremental && line_plan)
    return make_error(ErrorCode::kUnsupported, "line annotations require a full save");
  // (#392) 도장 /Name 은 최선 노력 — 증분 저장이면 쓰지 않고, 재작성이 실패해도 저장은 성공한다
  const std::optional<std::vector<StampPlanEntry>> stamp_plan =
      options.incremental ? std::nullopt : doc.stamp_plan();
  SafeWriteHooks hooks;
  bool fonts_cleaned = false;
  bool security_changed = false;
  bool fonts_converted = false;
  int form_appearances = 0;
  bool outline_written = false;
  bool replies_written = false;
  bool lines_written = false;
  int stamps_named = 0;
  int pages_verified = 0;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    const std::filesystem::path& temp = temps.front();
    if (auto written = doc.save_to(temp, options.incremental); !written) return written;
    // 취소한 텍스트의 서브셋 폰트는 PDFium 이 저장 때 거르지 않는다(객체 번호 전부 기록, 지우는 API
    // 없음). 미참조 폰트가 있을 때만 qpdf 로 다시 써 떨어뜨린다 — 모든 저장을 재작성하지는
    // 않는다(필요 없는 구조 변경 회피). 증분 저장은 원본 바이트를 보존해야 하므로 제외. 재작성
    // 실패는 저장 실패가 아니라 PDFium 산출물로 계속한다(정리는 최선 노력) (#61) CFF 서브셋
    // 글꼴(OTTO)은 같은 재작성에서 FontFile3/OpenType + CIDFontType0 + charset 항등으로 바꾼다
    // (#73)
    RewriteOptions rewrite_options;
    if (!options.incremental && options.convert_cff_fonts)
      rewrite_options.convert_cff_keys = doc.cff_font_keys();
    // 텍스트 상자(#390)의 FPDFAnnot_SetAP 가 남긴 고아 AP 스트림도 같은 재작성이 떨어뜨린다
    const bool clean =
        !options.incremental && options.clean_unreferenced_fonts && doc.needs_cleanup_rewrite();
    // 값을 바꾼 폼 칸의 비임베딩 CJK AP 를 임베딩 서브셋으로 (#163) — 같은 재작성 한 번에
    if (!options.incremental && options.form_appearances != nullptr) {
      const auto& touched = doc.touched_form_fields();
      rewrite_options.form_fields.assign(touched.begin(), touched.end());
      if (!rewrite_options.form_fields.empty())
        rewrite_options.form_builder = options.form_appearances.get();
    }
    rewrite_options.security = options.security;                       // (#181)
    if (!options.incremental) rewrite_options.outline = outline_plan;  // (#256)
    if (!options.incremental) rewrite_options.replies = reply_plan;    // (#389)
    if (!options.incremental) rewrite_options.lines = line_plan;       // (#391)
    rewrite_options.stamps = stamp_plan;                               // (#392, 증분이면 없음)
    const bool outline = rewrite_options.outline.has_value();
    const bool replies = rewrite_options.replies.has_value();
    const bool lines = rewrite_options.lines.has_value();
    const bool stamps = rewrite_options.stamps.has_value();
    if (clean || !rewrite_options.convert_cff_keys.empty() ||
        rewrite_options.form_builder != nullptr || options.security || outline || replies ||
        lines || stamps) {
      TempFile rewritten(temp_path_in(temp.parent_path().empty() ? std::filesystem::path(".")
                                                                 : temp.parent_path()));
      int converted = 0;
      int appearances = 0;
      bool secured = false;
      int outline_items = -1;
      int reply_links = -1;
      int line_annots = -1;
      int stamp_names = -1;
      Result<void> ok =
          options.rewrite_for_testing
              ? options.rewrite_for_testing(temp, rewritten.path(), doc.password(), rewrite_options)
              : QpdfTools::rewrite(temp, rewritten.path(), doc.password(), rewrite_options)
                    .transform([&](const JobReport& r) {
                      converted = r.converted_fonts;
                      appearances = r.form_appearances;
                      secured = r.security_applied;
                      outline_items = r.outline_items;
                      reply_links = r.reply_links;
                      line_annots = r.line_annots;
                      stamp_names = r.stamp_names;
                    });
      // 보안은 최선 노력이 아니다: 재작성이 실패하면 원래 암호화 그대로 저장하지 않고 실패한다
      if (options.security && !ok) return ok;
      if (options.security && !options.rewrite_for_testing && !secured)
        return make_error(ErrorCode::kJobFailed, "security was not applied");
      // 목차도 최선 노력이 아니다 (#256): 편집이 사라진 채 저장하지 않는다
      if (outline && !ok) return ok;
      if (outline && !options.rewrite_for_testing &&
          outline_items != static_cast<int>(rewrite_options.outline->items.size()))
        return make_error(ErrorCode::kJobFailed, "outline was not rewritten");
      // 답글 연결도 최선 노력이 아니다 (#389): 답글이 부모를 잃은 채 저장하지 않는다
      if (replies && !ok) return ok;
      if (replies && !options.rewrite_for_testing &&
          reply_links != static_cast<int>(rewrite_options.replies->size()))
        return make_error(ErrorCode::kJobFailed, "replies were not linked");
      // 선도 최선 노력이 아니다 (#391): 운반체(/Square)가 그대로 저장되면 다른 뷰어가 사각형을 그린다
      if (lines && !ok) return ok;
      if (lines && !options.rewrite_for_testing &&
          line_annots != static_cast<int>(rewrite_options.lines->size()))
        return make_error(ErrorCode::kJobFailed, "line annotations were not rewritten");
      std::error_code ec;
      // 한 일이 없으면(취소로 사라진 CFF 키만 있을 때) PDFium 산출물을 둔다 — 불필요한 구조 변경
      // 회피 (리뷰 W3). 테스트 훅은 변환 수를 모르므로 한 것으로 본다
      // 도장 /Name(#392)은 최선 노력: 하나라도 썼을 때만 "한 일" 이고 실패·0개는 저장 실패가 아니다
      const bool useful = clean || converted > 0 || appearances > 0 || secured || outline ||
                          replies || lines || stamp_names > 0 ||
                          static_cast<bool>(options.rewrite_for_testing);
      if (ok && useful && std::filesystem::is_regular_file(rewritten.path(), ec)) {
        std::filesystem::rename(rewritten.path(), temp,
                                ec);  // 같은 폴더: 임시 파일을 재작성본으로 교체
        if (!ec) {
          rewritten.release();
          fonts_cleaned = clean;
          fonts_converted = converted > 0;
          form_appearances = appearances;
          security_changed = options.security.has_value();
          outline_written = outline;
          replies_written = replies;
          lines_written = lines;
          stamps_named = std::max(0, stamp_names);
        } else if (options.security || outline || replies || lines) {
          return make_error(ErrorCode::kIoError,
                            "cannot replace the temporary file: " + ec.message());
        }
      }
    }
    if (options.after_write_for_testing) options.after_write_for_testing(temp);
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    const std::string& password =
        options.security ? options.security->reopen_password() : doc.password();
    const bool every_page = options.security.has_value() || doc.has_redactions();
    auto ok = verify_saved(doc, temp, options.incremental, password,
                           every_page ? std::nullopt : options.untouched_verify_budget,
                           reply_plan, line_plan);  // 증분이면 계획이 없다 (위에서 거절)
    if (!ok) return std::unexpected(ok.error());
    pages_verified = *ok;
    if (options.security) return verify_security(temp, *options.security);
    return {};
  };
  auto results = write_files_safely({target}, hooks);
  if (!results) return std::unexpected(results.error());
  SaveResult result = results->front();
  result.incremental = options.incremental;
  result.fonts_cleaned = fonts_cleaned;
  result.fonts_converted = fonts_converted;
  result.form_appearances = form_appearances;
  result.security_changed = security_changed;
  result.outline_written = outline_written;
  result.replies_written = replies_written;
  result.lines_written = lines_written;
  result.stamps_named = stamps_named;
  result.pages_verified = pages_verified;
  return result;
}

}  // namespace onpdf::engine

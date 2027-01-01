#pragma once

#include "onpdf/core/bitmap.h"
#include "onpdf/core/byte_store.h"
#include "onpdf/core/engine/document_metadata.h"
#include "onpdf/core/engine/document_security.h"
#include "onpdf/core/engine/editable_document.h"
#include "onpdf/core/engine/form.h"
#include "onpdf/core/engine/pdfium_handles.h"
#include "onpdf/core/engine/qpdf_health.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/render_hazard.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/error.h"
#include "onpdf/core/geometry.h"
#include "onpdf/core/view/outline.h"
#include "onpdf/core/view/print_layout.h"
#include "onpdf/core/view/search.h"
#include "onpdf/core/view/text_index.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace onpdf::engine {

namespace detail {
class OutlineOverlay;
struct FormEnvironment;
struct PageSpace;
class ReadPage;
}  // namespace detail

// 열린 PDF 문서. 이동만 가능하며 PDFium 워커 스레드에서만 사용한다.
// 파일 내용은 메모리에 통째로 올린다 (M1 에서 FPDF_LoadCustomDocument 로 전환 예정).
class PdfiumDocument final : public EditableDocument {
 public:
  static Result<PdfiumDocument> open(const std::filesystem::path& path,
                                     std::string_view password = {});
  static Result<PdfiumDocument> open_from_memory(std::vector<std::uint8_t> data,
                                                 std::string_view password = {});
  // 새 문서 (#351): first 크기의 빈 쪽 하나. 각 변 1~14400pt. 열기 경로(open_from_memory)를
  // 그대로 지나므로 쪽 id·스캔 상태가 연 문서와 같다
  static Result<PdfiumDocument> create_blank(PageSize first);

  PdfiumDocument(PdfiumDocument&&) noexcept;
  // 폼 환경 → 문서 → 원본 바이트 순으로 정리한다 (기본 대입은 옛 문서를 폼 환경보다 먼저 닫는다)
  PdfiumDocument& operator=(PdfiumDocument&&) noexcept;
  PdfiumDocument(const PdfiumDocument&) = delete;
  PdfiumDocument& operator=(const PdfiumDocument&) = delete;
  ~PdfiumDocument() override;

  // AcroForm 이 있으면 폼 필 환경을 갖는다 (#51). XFA 는 AcroForm 부분만
  [[nodiscard]] FormType form_type() const noexcept { return form_type_; }
  // 저장 전: AP 가 없는 OnPdf 주석이 있는 쪽을 렌더해 PDFium 이 AP 를 만들게 한다. 렌더한 쪽 수
  // (#53)
  [[nodiscard]] Result<int> ensure_annotation_appearances() const;
  // 테스트용 (#223): 마지막 ensure_annotation_appearances 가 연 쪽 수
  [[nodiscard]] int appearance_pages_checked() const noexcept { return ap_pages_checked_; }
  // 테스트용 (#415): 이 문서가 자기 바이트를 qpdf 로 파싱한 횟수 — 연 뒤 첫 저장까지 1이어야 한다
  [[nodiscard]] int qpdf_scans() const noexcept { return qpdf_scans_; }

  // 렌더(render_page·render_region)가 최근 쪽 핸들을 capacity 개까지 다시 쓴다 (#375). 타일마다
  // 쪽을 다시 해석하지 않아 도면처럼 무거운 쪽이 몇 배 빠르다. 기본 0 = 끔. 보관한 핸들은 편집을
  // 모르므로 편집하지 않는 문서(렌더 자식·CLI 측정)에서만 켠다
  void set_render_page_cache(int capacity);
  // 쪽 하나의 글 수정을 미리 준비한다 (#471): 줄 분석과 "수술 전" 비교 렌더를 보관해 확정이
  // 빨라진다
  [[nodiscard]] Result<void> warm_page_edit(int page_index) const;
  // 읽은 쪽 보관을 다시 허용한다. 작업과 작업 사이(바꾸는 중이 아닐 때)에만 부른다
  void allow_read_page() const noexcept;
  // 렌더 전용 문서(렌더 자식, #417): 저장·편집하지 않으므로 RenderOptions::hide_replies 의 Hidden
  // 을 쪽 핸들을 만들 때 답글 /F 에 영구로 건다 — 타일마다 주석을 걷지 않는다. 끄면(기본, 워커
  // 문서) 렌더 동안만 걸고 원래 플래그로 되돌려 저장본의 /F 가 바뀌지 않는다
  void set_render_only(bool on = true) noexcept { render_only_ = on; }

  [[nodiscard]] int page_count() const noexcept override;
  [[nodiscard]] Result<PageSize> page_size(int page_index) const override;

  // ---- 편집 (EditableDocument) ----
  [[nodiscard]] Result<int> page_rotation(int page_index) const override;
  [[nodiscard]] Result<void> set_page_rotation(int page_index, int quarter_turns) override;
  // ---- 구조 편집 (EditableDocument). 스냅샷은 이 문서가 소유하는 별도 PDFium 문서다 ----
  [[nodiscard]] Result<void> delete_pages(const std::vector<int>& pages) override;
  [[nodiscard]] Result<void> move_pages(const std::vector<int>& pages, int dest) override;
  [[nodiscard]] Result<SnapshotId> copy_pages_to_snapshot(const std::vector<int>& pages) override;
  [[nodiscard]] Result<SnapshotId> open_snapshot(const std::filesystem::path& file,
                                                 std::string_view password) override;
  [[nodiscard]] Result<SnapshotInfo> snapshot_info(SnapshotId id) const override;
  [[nodiscard]] Result<void> insert_from_snapshot(SnapshotId id, const std::vector<int>& src_pages,
                                                  int at) override;
  void drop_snapshot(SnapshotId id) noexcept override;
  [[nodiscard]] Result<void> insert_blank_pages(int at, PageSize size, int count) override;
  // ---- 주석 (EditableDocument) ----
  [[nodiscard]] Result<std::vector<AnnotationInfo>> annotations(int page_index) const override;
  // with_text 면 마크업 주석이 덮은 글도 (#334 주석 카드). 마크업이 없는 쪽은 텍스트 쪽을 열지
  // 않는다
  [[nodiscard]] Result<std::vector<AnnotationInfo>> annotations(int page_index,
                                                                bool with_text) const;
  [[nodiscard]] Result<std::string> add_annotation(int page_index,
                                                   const AnnotationSpec& spec) override;
  [[nodiscard]] Result<AnnotationSnapshot> snapshot_annotation(int page_index,
                                                               std::string_view id) override;
  [[nodiscard]] Result<void> remove_annotation(int page_index, std::string_view id) override;
  [[nodiscard]] Result<void> restore_annotation(int page_index,
                                                const AnnotationSnapshot& snapshot) override;
  [[nodiscard]] Result<void> set_annotation_color(int page_index, std::string_view id,
                                                  Color color) override;
  [[nodiscard]] Result<void> set_annotation_contents(int page_index, std::string_view id,
                                                     std::string_view utf8) override;
  [[nodiscard]] Result<void> set_annotation_border_width(int page_index, std::string_view id,
                                                         double width) override;
  [[nodiscard]] Result<std::string> move_annotation(int page_index, std::string_view id,
                                                    Point delta_pt,
                                                    std::string_view appearance = {}) override;
  // ---- 텍스트 상자 (FreeText, #390) ----
  [[nodiscard]] Result<FreeTextState> freetext_info(int page_index,
                                                    std::string_view id) const override;
  [[nodiscard]] Result<std::string> set_freetext(int page_index, std::string_view id,
                                          const FreeTextUpdate& update) override;
  // ---- 선·화살표 (Line·PolyLine, #391) ----
  // 메모리 문서에서 우리 선은 /Square 운반체 + 우리 AP 이고 line_geometry_ 가 기하·스타일의 진실이다.
  // AP 를 지우는 모든 경로는 is_custom_appearance_kind·is_line_annot 를 보고 건너뛴다
  [[nodiscard]] Result<LineState> line_info(int page_index, std::string_view id) const override;
  [[nodiscard]] Result<std::string> set_line(int page_index, std::string_view id,
                                             const LineUpdate& update) override;
  // 저장 재작성 계획 (#391, reply_plan 과 같은 규칙): 이번 세션에 우리 AP 를 쓴 선 가운데 지금 문서의
  // 건드린 쪽에 있는 것만. 없으면 nullopt. 쪽 삭제·상태 토큰 복원으로 사라진 항목은 표에서 지운다
  [[nodiscard]] std::optional<std::vector<LinePlanEntry>> line_plan() const;
  // ---- 도장 (Stamp, #392) ----
  // /Subtype /Stamp + 우리 AP(운반체 없음). stamp_table_ 이 각도·회전 전 크기·불투명도·소스의 진실이고
  // 표에 없는 도장(다시 연 문서)은 AP 의 "/OnPdf" 마크를 PDFium 마크 API 로 되읽어 표에 넣는다
  [[nodiscard]] Result<StampState> stamp_info(int page_index, std::string_view id) const override;
  [[nodiscard]] Result<std::string> set_stamp(int page_index, std::string_view id,
                                              const StampUpdate& update) override;
  [[nodiscard]] Result<std::string> set_ink_strokes(
      int page_index, std::string_view id,
      const std::vector<std::vector<Point>>& strokes) override;  // #395
  [[nodiscard]] Result<DocumentStateId> remove_annotation_keeping_state(
      int page_index, std::string_view id) override;
  // 저장 재작성 계획 (#392, 최선 노력): 건드린 쪽에 있는 우리 도장 가운데 /Name 이 있는 것. 없으면
  // nullopt. 지금 문서에 없는 우리 항목은 표에서 지운다(line_plan 과 같다)
  [[nodiscard]] std::optional<std::vector<StampPlanEntry>> stamp_plan() const;
  // 저장 뒤 비증분 정리 재작성이 필요한가 (#61·#390): 미참조 서브셋 글꼴, 또는 FPDFAnnot_SetAP 가
  // 남긴 고아 AP 스트림(부를 때마다 새 스트림 객체를 만들고 옛 것은 그대로 써진다)
  [[nodiscard]] bool needs_cleanup_rewrite() const {
    return appearance_rewrites_ > 0 || has_unreferenced_fonts();
  }
  [[nodiscard]] int appearance_rewrites() const noexcept { return appearance_rewrites_; }  // 테스트용
  [[nodiscard]] Result<TextObjectsResult> add_text_objects(int page_index,
                                                           const TextObjectsSpec& spec) override;
  [[nodiscard]] Result<void> remove_text_objects(int page_index,
                                                 const std::vector<std::string>& ids) override;
  [[nodiscard]] Result<std::vector<TextObjectInfo>> text_objects(int page_index) const override;
  [[nodiscard]] Result<void> move_page_objects(int page_index, const std::vector<std::string>& ids,
                                               Point delta_pt) override;
  [[nodiscard]] Result<std::string> add_image_object(int page_index,
                                                     const ImageSpec& spec) override;
  [[nodiscard]] Result<std::vector<PageObjectInfo>> page_objects(int page_index) const override;
  // "#obj<n>" 이미지에 마크를 붙인다. 원본 스트림이 재생성되므로(#57) 편집에는 쓰지 않는다 —
  // 재생성 손실을 재는 스파이크 전용
  [[nodiscard]] Result<std::string> mark_object(int page_index, std::string_view id);
  [[nodiscard]] Result<DocumentStateId> place_original_image(int page_index, std::string_view id,
                                                             Rect rect_pt) override;
  [[nodiscard]] Result<DocumentStateId> remove_original_image(int page_index,
                                                              std::string_view id) override;
  [[nodiscard]] Result<void> set_object_rect(int page_index, std::string_view id,
                                             Rect rect_pt) override;
  [[nodiscard]] Result<void> rotate_object(int page_index, std::string_view id, int quarter_turns,
                                           Point delta_pt) override;
  [[nodiscard]] Result<DocumentStateId> replace_image_object(int page_index, std::string_view id,
                                                             const ImageSource& source) override;
  [[nodiscard]] Result<ReorderResult> reorder_object(int page_index, std::string_view id,
                                                     ObjectOrder order) override;
  // 이미지의 원래 그림 (#331, 내보내기): 불투명한 JPEG 이면 원본 바이트, 아니면 원래 픽셀 크기의
  // BGRA. 쪽에서 돌린 각도·크기는 반영하지 않는다. 문서를 바꾸지 않는다
  [[nodiscard]] Result<ImageSource> extract_image(int page_index, std::string_view id) const;
  [[nodiscard]] Result<DetachedId> detach_objects(int page_index,
                                                  const std::vector<std::string>& ids) override;
  [[nodiscard]] Result<void> reattach_objects(DetachedId id) override;
  void drop_detached(DetachedId id) noexcept override;
  [[nodiscard]] Result<std::vector<FormWidgetInfo>> form_widgets(int page_index) const override;
  [[nodiscard]] Result<std::vector<int>> set_form_text(int page_index, const FieldRef& ref,
                                                       std::string_view utf8) override;
  [[nodiscard]] Result<std::vector<int>> set_form_checked(int page_index, const FieldRef& ref,
                                                          bool checked) override;
  [[nodiscard]] Result<std::vector<int>> set_form_selection(
      int page_index, const FieldRef& ref, const std::vector<int>& indices) override;
  // 문서 전체 필드 값 (이름 → 값, 체크·라디오는 상태 이름). 저장 검증용. 폼이 없으면 빈 지도
  [[nodiscard]] Result<std::map<std::string, std::string>> form_values() const;
  [[nodiscard]] int detached_count() const noexcept {
    return static_cast<int>(detached_.size());
  }  // 테스트용
  [[nodiscard]] int snapshot_count() const noexcept {
    return static_cast<int>(snapshots_.size());
  }  // 테스트용
  [[nodiscard]] int font_cache_size() const noexcept {
    return static_cast<int>(fonts_.size());
  }  // 테스트용

  // 폰트 캐시(fonts_)의 글꼴 가운데 어느 쪽의 텍스트 객체도 쓰지 않는 것이 있는가 (취소한 텍스트의
  // 서브셋 — #61). 캐시가 비어 있으면 쪽을 열지 않고 false. 쪽을 못 열면 보수적으로 false (쓰이는지
  // 모르면 지우지 않는다)
  [[nodiscard]] bool has_unreferenced_fonts() const;
  // 폰트 캐시 가운데 OTF(CFF) 서브셋의 key (#73). 저장 후처리가 FontFile2 바이트 해시로 찾아
  // 규격(FontFile3)으로 바꾼다. 미참조여도 포함한다 (재작성이 어차피 떨어뜨린다)
  [[nodiscard]] std::vector<std::string> cff_font_keys() const;
  // 이 문서를 연 뒤 값을 바꾼 텍스트·선택 필드의 전체 이름 (#163). 저장 후처리가 이 필드의 PDFium
  // AP 가운데 비임베딩 CJK 글꼴로 그린 것을 임베딩 서브셋으로 다시 그린다. 실행 취소도 값을 만진
  // 것이라 남는다(줄 수정의 다시 열기·구조 편집에도 이름은 그대로)
  [[nodiscard]] const std::set<std::string>& touched_form_fields() const noexcept {
    return form_fields_touched_;
  }

  // ---- 기존 텍스트 줄 수정 (#65) ----
  [[nodiscard]] Result<std::vector<TextLineInfo>> text_lines(int page_index) const override;
  // 테스트용 (#252): 쪽의 텍스트 객체 가운데 한 번 훑기 글이 FPDFTextObj_GetText 와 다른 객체 수
  [[nodiscard]] Result<int> debug_check_object_texts(int page_index) const;
  // 테스트·측정용 (#393): 쪽의 모든 객체(Form 1단계 포함)를 qpdf 가 계산한 위치와 대조한다
  struct ObjectMapCheck {
    int checked = 0;           // 대조한 객체 수 (개수가 다른 컨테이너는 빼고)
    int count_mismatches = 0;  // 종류별 개수가 달라 원래도 거절하는 컨테이너 수
    int mismatches = 0;        // 허용 오차 밖
    double worst = 0.0;        // 가장 큰 어긋남 ÷ 허용 오차
    std::string first;         // 처음 어긋난 것
  };
  [[nodiscard]] Result<ObjectMapCheck> debug_check_object_map(
      int page_index, const std::vector<std::uint8_t>& bytes) const;
  [[nodiscard]] Result<bool> line_font_covers(int page_index, std::string_view line_id,
                                              std::string_view utf8) const override;
  [[nodiscard]] Result<TextParagraphInfo> text_paragraph(int page_index,
                                                         std::string_view id) const override;
  [[nodiscard]] Result<std::vector<double>> measure_run_glyphs(
      int page_index, std::string_view id, int run, std::string_view utf8) const override;
  [[nodiscard]] Result<std::vector<std::optional<double>>> run_glyph_table(
      int page_index, std::string_view id, int run, std::string_view utf8) const override;
  // 여러 구간을 한 번에 (#342): 쪽 줄 분석(구간 원천 찾기)을 한 번만 한다 — 구간마다
  // run_glyph_table 을 부르면 구간 수만큼 분석한다. run_chars[i] 가 비면 결과 [i] 도 빈 표
  [[nodiscard]] Result<std::vector<std::vector<std::optional<double>>>> run_glyph_tables(
      int page_index, std::string_view id, const std::vector<std::string>& run_chars) const;
  [[nodiscard]] Result<LineEditResult> replace_paragraph(
      int page_index, std::string_view id, const ParagraphReplacement& replacement) override;
  [[nodiscard]] Result<std::vector<TextRunInfo>> line_runs(int page_index,
                                                           std::string_view line_id) const override;
  [[nodiscard]] Result<bool> run_font_covers(int page_index, std::string_view line_id, int run,
                                             std::string_view utf8) const override;
  [[nodiscard]] Result<DocumentStateId> move_original_text(int page_index, std::string_view id,
                                                           Point delta_pt) override;
  [[nodiscard]] Result<LineEditResult> remove_text_line(int page_index,
                                                        std::string_view line_id) override;
  [[nodiscard]] Result<LineEditResult> replace_text_line(
      int page_index, std::string_view line_id, const LineReplacement& replacement) override;
  // ---- 리댁션 (#207) ----
  [[nodiscard]] Result<RedactionPreview> preview_redaction(
      const std::vector<RedactionMark>& marks, const RedactionOptions& options) const override;
  [[nodiscard]] Result<RedactionResult> redact(const std::vector<RedactionMark>& marks,
                                               const RedactionOptions& options) override;
  [[nodiscard]] bool has_redactions() const noexcept override { return !redacted_regions_.empty(); }
  // 현재 바이트에 적용돼 있는 리댁션 영역 (쪽 → 쪽 포인트 사각형). 저장 검증이 다시 확인한다.
  // 취소하면 토큰의 것으로 돌아가고 구조 편집은 쪽 번호를 따라간다
  [[nodiscard]] const std::map<int, std::vector<Rect>>& redacted_regions() const noexcept {
    return redacted_regions_;
  }
  // 테스트용: 적용 검증 직전에 불린다 (검증 실패 → 롤백 경로 확인)
  std::function<void(PdfiumDocument&)> redact_verify_hook_for_testing;
  [[nodiscard]] Result<void> restore_document_state(DocumentStateId id) override;
  void drop_document_state(DocumentStateId id) noexcept override;
  [[nodiscard]] Result<DocumentStateId> capture_document_state() override;
  void pin_document_state(DocumentStateId id) noexcept override { pinned_state_ = id; }
  [[nodiscard]] Result<double> blank_right_of(int page_index, const Rect& box) const override;
  [[nodiscard]] int document_state_count() const noexcept {
    return static_cast<int>(states_.size());
  }  // 테스트용
  // 상태 토큰들이 실제로 쓰는 바이트 (겹치는 부분은 한 번, #471)
  [[nodiscard]] std::size_t document_state_bytes() const noexcept {
    return state_store_.stored_bytes();
  }
  void set_state_byte_limit(std::size_t bytes) noexcept { state_byte_limit_ = bytes; }  // 테스트용
  // 자간 재적용 (#87): 이번 편집에서 재생성한 쪽의 OnPdf 객체 가운데 Tc 를 잃은 것에 마크 ls 로
  // 다시 넣는다 (qpdf 유효 Tc 추적으로 멱등, 고칠 것이 없으면 다시 열지 않는다)
  [[nodiscard]] SpacingSettleResult settle_letter_spacing() noexcept override;
  [[nodiscard]] int spacing_reapplications() const noexcept {
    return spacing_reapplications_;
  }  // 테스트용: 실제로 수술·다시 열기를 한 횟수
  [[nodiscard]] int spacing_previews() const noexcept {
    return spacing_previews_;
  }  // 테스트용: 저장 + qpdf 미리 보기를 한 횟수 (#94 — 폭 캐시가 맞으면 하지 않는다)
  // 현재 문서를 메모리에 저장 (FPDF_SaveAsCopy, 비증분). 수술·상태 토큰용
  [[nodiscard]] Result<std::vector<std::uint8_t>> save_to_memory() const;
  // 렌더 자식 재동기화용 (#221): 저장 전처리(폼 포커스 해제, AP 없는 주석을 찾으려고 모든 쪽을 여는
  // ensure_annotation_appearances — 큰 문서에서 비용의 대부분) 없이 지금 상태를 직렬화한다. 문서를
  // 바꾸지 않는다. 자식은 그리기만 하고 AP 없는 주석은 그릴 때 PDFium 이 만든다 (워커 렌더와 같다)
  [[nodiscard]] Result<std::vector<std::uint8_t>> render_snapshot() const;

  // ---- 저장 ----
  // 파일에 스트림으로 저장한다 (FPDF_SaveAsCopy). incremental 이면 원본 바이트 뒤에 변경만
  // 덧붙인다(서명 보존). 원자적 교체·검증은 save_document_safely 가 맡는다
  [[nodiscard]] Result<void> save_to(const std::filesystem::path& path, bool incremental) const;
  // 보존할 서명 수 (#165): 값(/V)이 있는 서명 칸(/Kids 아래 포함) + /Perms(DocMDP·UR3). 빈 서명
  // 칸은 세지 않는다. qpdf 판정과 PDFium 의 값 있는 서명 수 중 큰 값, qpdf 가 못 열면 PDFium 원시
  // 개수(빈 칸 포함 — 놓치지 않는 쪽). 첫 호출(열기) 때 원본 바이트로 정해 고정한다. 0 보다 크면
  // 저장은 증분(서명 보존)
  [[nodiscard]] int signature_count() const;
  // 편집 권한 (보안 처리기 리비전에 따라 비트 해석). 암호화되지 않았거나 소유자 암호로 열었으면
  // 모두 참
  [[nodiscard]] EditPermissions edit_permissions() const;
  // 현재 보안 (#181): 암호화·R·소유자 권한으로 열었는지·문서의 사용자 권한·열기 암호 필요 여부
  // (암호화된 문서면 빈 암호로 한 번 더 열어 본다)
  [[nodiscard]] SecurityInfo security_info() const;
  // 문서 정보 사전과 PDF 판 (#334). 읽지 못한 값은 비워 둔다
  [[nodiscard]] DocumentMetadata metadata() const;
  // 열 때 쓴 암호 (저장 검증에서 같은 암호로 다시 열기 위해)
  [[nodiscard]] const std::string& password() const noexcept { return password_; }
  // 열 때 읽은 원본 바이트 (증분 저장 검증: 새 파일 앞부분과 같아야 한다)
  [[nodiscard]] const std::vector<std::uint8_t>& original_bytes() const noexcept { return data_; }
  // 렌더 위험(#121): PDFium 이 끝내지 못하는 쪽(타일링 패턴 폭탄). 첫 호출(또는 첫 렌더·구조
  // 편집) 때 qpdf 로 한 번 검사해 쪽별로 캐시한다. 그 쪽의 render_page/render_region 은 PDFium 을
  // 부르지 않고 kRenderRefused. 쪽 번호 순
  [[nodiscard]] std::vector<RenderHazard> render_hazards() const;
  // 열 때의 qpdf 건강 스냅샷 (#281): 서명 판정(signature_count)의 scan_document 같은 파싱이
  // 채운다(추가 비용 0). kWarned 면 qpdf 가 손상을 복구하며 열었고(경고 원문은 qpdf_warnings),
  // kUnreadable 이면 qpdf 가 못 열었다. 아직 스캔 전이면 kOk(열기는 늘 서명 판정을 지난다)
  [[nodiscard]] QpdfHealth qpdf_health() const noexcept {
    return qpdf_health_ ? *qpdf_health_ : QpdfHealth::kOk;
  }
  [[nodiscard]] const std::vector<std::string>& qpdf_warnings() const noexcept {
    return qpdf_warnings_;
  }
  [[nodiscard]] Result<Bitmap> render_page(int page_index, const RenderOptions& options) const;
  // 쪽을 options.scale 로 렌더한 픽셀 평면에서 region_px 사각형만 그린다 (타일 렌더).
  // options.rotation 은 무시한다 — 쪽 크기(page_size)가 이미 /Rotate 를 반영하므로 회전 0 기준.
  [[nodiscard]] Result<Bitmap> render_region(int page_index, const RenderOptions& options,
                                             const Rect& region_px) const;
  // 쪽의 텍스트 인덱스(글자·줄·링크). 좌표는 쪽 포인트(좌상단 원점, 회전 반영)
  [[nodiscard]] Result<view::PageTextIndex> load_text(int page_index) const;
  // 문서 목차. 순환·깊이(32)·노드 수(10만) 제한. 대상 위치는 사용자 좌표(user_location)로만 보관.
  // 목차를 편집했으면(#256) 오버레이를 적용한 트리. editable·edit_block 을 채운다
  [[nodiscard]] Result<view::Outline> load_outline() const;

  // ---- 쪽 꾸밈 (#260) ----
  [[nodiscard]] Result<std::vector<DecorationObjectInfo>> page_decorations(
      int page_index) const override;
  [[nodiscard]] bool render_refused(int page_index) const override;
  [[nodiscard]] Result<std::vector<std::string>> add_decoration_images(
      const DecorationImageSpec& image, const std::vector<DecorationImagePlacement>& placements,
      const DecorationMark& mark) override;

  // ---- 목차 편집 (#256): EditableDocument 참고 ----
  [[nodiscard]] Result<std::string> add_outline_item(const OutlineInsert& spec) override;
  [[nodiscard]] Result<std::vector<OutlinePosition>> detach_outline_items(
      const std::vector<std::string>& ids) override;
  [[nodiscard]] Result<void> reattach_outline_items(
      const std::vector<OutlinePosition>& positions) override;
  [[nodiscard]] Result<OutlinePosition> move_outline_item(std::string_view id,
                                                          std::string_view parent_id,
                                                          int index) override;
  [[nodiscard]] Result<void> set_outline_title(std::string_view id, std::string title) override;
  [[nodiscard]] Result<void> restore_outline_title(std::string_view id) override;
  [[nodiscard]] Result<OutlineTargetToken> set_outline_target(
      std::string_view id, std::optional<OutlineTarget> target) override;
  [[nodiscard]] Result<void> restore_outline_target(std::string_view id,
                                                    const OutlineTargetToken& previous) override;
  [[nodiscard]] Result<OutlineItemState> outline_item(std::string_view id) const override;
  // 저장 재작성 계획: 목차를 편집했을 때만 값이 있다 (오버레이가 없으면 nullopt — 재작성하지 않음)
  [[nodiscard]] std::optional<OutlinePlan> outline_plan() const;
  // 답글 연결 계획 (#389): 이번 세션에 만든 답글(연결표)의 /IRT 를 저장 재작성이 쓴다. 답글과
  // 부모가 지금 문서의 같은 쪽에 둘 다 있는 항목만 남기고 나머지(상태 토큰 복원·쪽 삭제로 사라진
  // 것)는 연결표에서 지운다. 쓸 것이 없으면 nullopt. 건드린 쪽만 훑는다 — 답글은 비 const load_page
  // 로만 생긴다
  [[nodiscard]] std::optional<std::vector<ReplyLink>> reply_plan() const;
  // 답글 편집을 막는 사유 ("signed"·"unwritable"), 빈 값 = 가능. 권한(annotate)은 따로
  [[nodiscard]] std::string reply_block() const;
  // 쪽 id (#256): 쪽 구조 편집과 그 취소를 따라가는 쪽 정체성 (테스트·진단용)
  [[nodiscard]] std::uint64_t page_id(int page_index) const;
  // 연 뒤 내용을 바꿨을 수 있는 쪽 (#376 저장 검증). 삽입한 쪽 포함, 순서만 바뀐 쪽은 아니다
  [[nodiscard]] bool page_touched(int page_index) const;
  // 모든 쪽의 id, 쪽 순서 (#344 — 전후 비교가 원본 쪽과 맞춘다. 연 직후 1..N)
  [[nodiscard]] std::vector<std::uint64_t> page_ids() const;
  // 인쇄 권한(FPDF_GetDocPermissions)과 문서가 정한 인쇄 기본값(/ViewerPreferences)
  [[nodiscard]] Result<view::PrintPreferences> print_preferences() const;
  // 쪽의 사용자 좌표 → 쪽 포인트(좌상단 원점, 회전 반영)
  [[nodiscard]] Result<Point> resolve_location(int page_index, Point user_pt) const;
  // 쪽 검색: 텍스트 페이지를 한 번 열어 인덱스 추출 + PDFium 검색 + 인덱스 범위 매핑
  [[nodiscard]] Result<view::PageSearchResult> search_page(int page_index,
                                                           const std::string& query_utf8,
                                                           view::SearchOptions options) const;

 private:
  // 원본 이미지 수술의 공통 경로 (#463). target 이 없으면 지운다
  [[nodiscard]] Result<DocumentStateId> edit_original_image(int page_index, std::string_view id,
                                                            std::optional<Rect> target);
  PdfiumDocument(std::vector<std::uint8_t> data, ScopedDocument doc);

  Result<ScopedPage> load_page(int page_index) const;
  // 문서를 바꾸는(비 const) 함수에서 부르면 이쪽이 골라져 그 쪽을 "건드린 쪽" 으로 적는다 (#376) —
  // 편집 함수마다 따로 적지 않아도 빠지지 않는다. 읽기만 한 쪽이 섞일 수 있지만 더 검사할 뿐이다
  Result<ScopedPage> load_page(int page_index);
  void note_touched(int page_index) const;  // 바꾸려고 쪽을 연다
  void mark_touched(int page_index) const;  // 저장 검증이 볼 쪽으로만 적는다
  // ---- 읽은 쪽 (#471) ---- 마지막으로 읽은 쪽 하나의 핸들·줄 분석·비교 렌더. 문서를 건드리면
  // (note_touched·replace_bytes·쪽 구조) 버리고 **그 작업이 끝날 때까지 새로 보관하지 않는다** —
  // 바꾸는 도중에 읽은 쪽은 곧 옛것이 된다. DocumentHandle 이 작업마다 다시 허용한다
  [[nodiscard]] Result<std::shared_ptr<detail::ReadPage>> read_page(int page_index) const;
  // 수술 전후 비교용 쪽 렌더 (배율 1, 주석 없이). 보관한 것이 있으면 그것
  [[nodiscard]] Result<std::shared_ptr<const Bitmap>> verify_render(int page_index) const;
  void drop_read_page() const noexcept;
  void block_read_page() const noexcept;
  // 렌더할 쪽: 보관한 핸들이 있으면 그것을, 없으면 연다. 보관을 껐으면 owned 가 소유한다 (#375)
  // hide_replies 면 답글을 Hidden 으로 — 렌더 전용 문서는 영구(핸들에 표시), 아니면 호출자가 RAII
  // 로 걸고 되돌린다 (#417)
  [[nodiscard]] Result<FPDF_PAGE> page_for_render(int page_index, ScopedPage& owned,
                                                  bool hide_replies) const;
  // 어두운 종이 (#479) 에서 원래 색으로 둘 그림 사각형(쪽 포인트). 보관한 렌더 핸들이 그 쪽이면
  // 거기에 한 번만 센다, 아니면 scratch 에 센다
  [[nodiscard]] const std::vector<Rect>& render_image_rects(int page_index, FPDF_PAGE page,
                                                            std::vector<Rect>& scratch) const;
  [[nodiscard]] static EditPermissions permissions_of(FPDF_DOCUMENT doc);
  [[nodiscard]] FPDF_FORMHANDLE form_handle() const noexcept;
  // 구조 편집(쪽 삭제·이동·삽입) 뒤 필드·페이지 뷰를 다시 맞춘다
  void reset_form();
  // 필드 이름 → 위젯이 있는 쪽들 (첫 사용 때 전체 쪽을 훑는다, reset_form 이 비운다)
  [[nodiscard]] std::vector<int> pages_of_field(const std::string& name, int control_count,
                                                int page_index) const;
  // 쪽 위젯을 그린다 (렌더 뒤). start·size 는 쪽 전체를 그렸을 때의 장치 좌표
  void draw_form(FPDF_BITMAP bitmap, FPDF_PAGE page, int start_x, int start_y, int size_x,
                 int size_y, int rotate, int flags) const;
  [[nodiscard]] Result<SnapshotId> store_snapshot(std::vector<std::uint8_t> data,
                                                  ScopedDocument doc);
  // 저장 전처리 (포커스 해제·주석 AP) — save_to 와 save_to_memory 공용
  [[nodiscard]] Result<void> prepare_for_save() const;
  [[nodiscard]] Result<TextObjectsResult> add_text_objects_to(FPDF_PAGE page,
                                                              const TextObjectsSpec& spec);
  // 답글 추가 (#389, add_annotation 의 spec.in_reply_to 경로): 부모 /Rect 를 복사한 Text 주석 +
  // 빈 AP + 연결표. 부모는 같은 쪽의 편집 가능한 종류여야 한다
  [[nodiscard]] Result<std::string> add_reply(FPDF_PAGE page, const AnnotationSpec& spec);
  // 스냅샷 하나를 주석으로 되살린다 (후손은 restore_annotation 이 차례로). 실패하면 반만 만든
  // 주석을 지운다
  [[nodiscard]] Result<void> restore_one(FPDF_PAGE page, const AnnotationSnapshot& snap);
  // ---- 우리가 그리는 AP 의 공용 뼈대 (#390 FreeText · #391 Line) ----
  // 1단계: 옛 AP 를 지우고(SetColor 는 AP 가 있으면 실패하고, SetAP 는 그 시점의 /Rect 를 /BBox 로,
  // /CA 를 ExtGState 로 쓴다 — 스파이크 E4·E6) → (있으면) /Rect → /Border → /C(+/CA = color.a) →
  // /IC(알파는 color.a 와 같다 — 불투명도는 주석당 하나). rect_pt 는 쪽 포인트
  [[nodiscard]] Result<void> begin_custom_appearance(FPDF_ANNOTATION annot,
                                                     const detail::PageSpace& space,
                                                     const std::optional<Rect>& rect_pt,
                                                     double border_width,
                                                     const std::optional<Color>& color,
                                                     const std::optional<Color>& interior);
  // 마지막 단계: /M → SetAP(q <user_matrix_at(rect 왼쪽 아래)> cm body Q) → appearance_rewrites_.
  // body 는 상자 로컬 좌표(원점 = 상자 왼쪽 아래, y 위) 본문. 실패하면 호출자가 되돌린다
  [[nodiscard]] Result<void> finish_custom_appearance(const detail::PageSpace& space,
                                                      FPDF_ANNOTATION annot, const Rect& rect_pt,
                                                      std::string_view body);
  // ---- FreeText (#390) ----
  // 상자 사전 + AP 를 한 번에 쓴다: begin_custom_appearance → /Contents·/DA·/DS →
  // finish_custom_appearance. 실패하면 상자가 반만 바뀐 채 남을 수 있어 호출자가 되돌린다
  // 텍스트 상자 만들기 (add_annotation 의 kFreeText 경로): 사전 + 우리 AP. 실패하면 만든 주석을
  // 지운다
  [[nodiscard]] Result<std::string> add_freetext(FPDF_PAGE page, const AnnotationSpec& spec);
  // NM 을 막 붙인 외부 상자의 스타일을 표에 둔다 — 스캔 표는 NM 없는 (쪽, index) 로만 찾으므로 (리뷰 W4)
  void remember_freetext_style(const std::string& nm, const FreeTextStyle& style);
  [[nodiscard]] Result<void> write_freetext(FPDF_PAGE page, FPDF_ANNOTATION annot,
                                            const Rect& rect_pt, const FreeTextStyle& style,
                                            std::string_view text, std::string_view body,
                                            bool set_rect);
  // 상자의 현재 스타일·성질: /DA(글자색·크기·글꼴 이름)·/Q 는 PDFium 으로, 채움·/BS W·/IT·/CL·/RC
  // 는 freetext_styles_(이번 세션에 쓴 값) → 열 때 qpdf 스캔(scanned_freetexts_) → HasKey 순
  [[nodiscard]] FreeTextInfo freetext_info_of(int page_index, FPDF_ANNOTATION annot,
                                              int index) const;
  // ---- 선·화살표 (#391) ----
  // 이 주석이 선인가: /Line·/PolyLine 이거나 운반체(/Square)의 NM 이 표에 있다
  [[nodiscard]] bool is_line_annot(FPDF_ANNOTATION annot) const;
  // 선의 현재 값: 표(NM, ours 면 점도 표에서) → /Line·/PolyLine 이면 GetLine/GetVertices + 열 때 qpdf
  // 스캔(scanned_lines_, (쪽, index)) → 기본값(끝 모양 없음, 검정, 폭 /Border 또는 1). 선이 아니면 nullopt
  [[nodiscard]] std::optional<LineState> line_annot_info_of(int page_index, FPDF_ANNOTATION annot,
                                                            int index,
                                                            const detail::PageSpace& space) const;
  // NM 을 막 붙인 외부 선의 값을 표에 둔다(ours=false) — 스캔 표는 NM 없는 (쪽, index) 로만 찾으므로
  void remember_line(const std::string& nm, const LineState& state);
  // 선 사전 + AP 를 한 번에 쓴다: begin_custom_appearance(rect, 굵기, 색, 내부색) →
  // finish_custom_appearance(body) → 표 ours=true. points_pt 는 쪽 포인트(표에는 사용자 좌표로)
  [[nodiscard]] Result<void> write_line(FPDF_PAGE page, FPDF_ANNOTATION annot, const Rect& rect_pt,
                                        const std::vector<Point>& points_pt, bool polyline,
                                        const LineStyle& style, Color color, double width,
                                        std::string_view body);
  // 선 만들기 (add_annotation 의 kLine·kPolyLine 경로): /Square 운반체 + 우리 AP. 실패하면 지운다
  [[nodiscard]] Result<std::string> add_line(FPDF_PAGE page, const AnnotationSpec& spec);
  // ---- 도장 (#392) ----
  // 도장의 현재 값: 표(NM) → AP 첫 객체의 "/OnPdf" 마크(우리 도장 — 다시 연 문서) → /Name·AP 유무만
  // (다른 프로그램 도장, ours=false). 도장이 아니면 nullopt. NM 이 있으면 표에 캐시한다
  [[nodiscard]] std::optional<StampState> stamp_annot_info_of(FPDF_ANNOTATION annot,
                                                              const detail::PageSpace& space) const;
  // 텍스트 도장 AP: begin_custom_appearance(rect, 0, color(a = 불투명도)) → finish_custom_appearance
  [[nodiscard]] Result<void> write_text_stamp(FPDF_PAGE page, FPDF_ANNOTATION annot,
                                              const Rect& rect_pt, Color color,
                                              std::string_view body);
  // 이미지 도장 AP: /Annots 의 index 번째 주석에 SetAP(nullptr) → SetRect → 핸들을 닫고 다시 열어
  // (스파이크 S10 — 옛 핸들의 CPDF_Form 에 붙이면 안 된다) 새 이미지 객체(마크 + 행렬 + 채움 알파)를
  // FPDFAnnot_AppendObject. base_w·base_h 는 회전 전 크기(쪽 포인트), rect_pt 는 회전 경계
  [[nodiscard]] Result<void> write_image_stamp(FPDF_PAGE page, int index, const Rect& rect_pt,
                                               const StampInfo& info,
                                               std::shared_ptr<const ImageSource> source);
  // 도장 만들기 (add_annotation 의 kStamp 경로). 실패하면 만든 주석을 지운다
  [[nodiscard]] Result<std::string> add_stamp(FPDF_PAGE page, const AnnotationSpec& spec);
  // 줄 삭제·교체 공용 (replacement == nullptr 이면 삭제)
  [[nodiscard]] Result<LineEditResult> edit_line(int page_index, std::string_view line_id,
                                                 const LineReplacement* replacement,
                                                 const ParagraphReplacement* paragraph = nullptr);
  // 글자 수가 같은 줄 수정을 코드 치환으로 (#394). nullopt 면 문서는 그대로 — edit_line 의 수술로
  [[nodiscard]] Result<std::optional<LineEditResult>> swap_line_codes(int page_index,
                                                                      std::string_view line_id,
                                                                      const std::string& utf8);
  // 문서를 새 바이트로 다시 연다 (같은 객체 안에서). 실패하면 옛 문서 유지. 폼 환경·폰트 캐시·필드
  // 지도는 재설정
  [[nodiscard]] Result<void> replace_bytes(std::vector<std::uint8_t> bytes);
  // 떼어 둔 객체를 원래 자리에 임시로 되돌려 저장 바이트에 포함시키고(park), 다시 연 뒤 마크 id 로
  // 다시 떼어 낸다(unpark)
  struct ParkedDetached {
    DetachedId id = 0;
    int page = 0;
    std::vector<std::string> mark_ids;
    std::vector<int> indices;  // 원래 쪽 객체 index (되돌릴 때 복원)
  };
  [[nodiscard]] Result<std::vector<ParkedDetached>> park_detached();
  [[nodiscard]] Result<void> unpark_detached(const std::vector<ParkedDetached>& parked);
  // 쪽 구조 편집(삭제·이동·삽입) 뒤 떼어 둔 객체·버린 마크의 쪽 번호를 새 번호로 옮긴다 (#66).
  // 지워진 쪽의 것은 lost
  void remap_detached_pages(const std::vector<int>& new_index_of_old);
  [[nodiscard]] bool image_hidden(int page_index, std::string_view id, const Rect& bbox) const;
  // 상태 토큰 저장 (상한을 넘으면 오래된 것부터 폐기). 리댁션 영역도 함께 (복원 때 되돌린다)
  DocumentStateId store_state(const std::vector<std::uint8_t>& bytes);
  // 지금 상태(떼어 둔 객체 포함)를 토큰으로 (#331). 서명 문서는 kUnsupported — 복원이 문서를 다시
  // 쓰므로 증분 저장을 할 수 없게 된다
  [[nodiscard]] Result<DocumentStateId> capture_state();
  // 리댁션 미리보기·적용 공용 (#207). dry_run 이면 문서를 바꾸지 않고 preview 만 채운다
  [[nodiscard]] Result<void> redact_impl(const std::vector<RedactionMark>& marks,
                                         const RedactionOptions& options, bool dry_run,
                                         RedactionPreview* preview, RedactionResult* result);
  // 쪽 콘텐츠를 재생성할 수 있는 편집이 이 쪽을 건드렸다 (#87, settle 대상)
  void note_regenerated(int page_index) { spacing_pending_.insert(page_index); }
  // 한 쪽의 자간 재적용. true = 수술·다시 열기를 했다, false = 할 일 없음. 오류면 문서는 그대로
  [[nodiscard]] Result<bool> reapply_spacing(int page_index);

  // 보조 문서: 삭제 취소용 쪽 사본 또는 삽입 소스 파일. data 가 doc 보다 오래 살아야 한다 (선언
  // 순서). hazards 는 스냅샷 쪽별 렌더 위험(#121) — 삽입할 때 끼운 쪽에 이식한다 (쪽 사본은
  // 바이트가 없어 재검사할 수 없으므로 복사할 때 함께 담는다)
  struct Snapshot {
    std::vector<std::uint8_t> data;
    ScopedDocument doc;
    std::vector<std::optional<RenderHazard>> hazards;
    // 스냅샷 쪽의 쪽 id (#256): 쪽 사본은 원래 쪽의 id, 파일은 새 id. 삽입할 때 문서에 없는 id 면
    // 그대로 써서 삭제 취소·삽입 다시 실행이 같은 쪽 정체성을 되찾는다
    std::vector<std::uint64_t> page_ids;
  };
  // ---- 목차 편집 (#256) ----
  // 원본 목차 (PDFium 전위 순회, id "s<n>") — 오버레이와 무관
  [[nodiscard]] Result<view::Outline> base_outline() const;
  // 편집을 막는 사유 ("signed"·"damaged"·"unwritable"), 빈 값 = 편집 가능. 권한은 따로 (permission)
  [[nodiscard]] std::string outline_block() const;
  // 쓰기 전 공통: 막힘·권한 확인 후 오버레이를 만든다
  [[nodiscard]] Result<detail::OutlineOverlay*> outline_for_edit();
  // 쪽 포인트 → 덮어쓸 대상 (쪽 id + 사용자 좌표)
  [[nodiscard]] Result<std::pair<std::uint64_t, Point>> outline_target_of(
      const OutlineTarget& target) const;
  [[nodiscard]] int page_index_of_id(std::uint64_t id) const;  // 없으면 -1
  void ensure_page_ids() const;
  std::unique_ptr<detail::OutlineOverlay> outline_;
  mutable std::optional<std::string> outline_block_;  // 판정 캐시 (빈 값 = 가능)
  // 열 때 scan_document 가 읽은 qpdf 목차 제목 (리뷰 W1). outline_scanned_ 이 거짓이면 아직 안 읽음
  // — outline_block 이 따로 읽는다. 참인데 값이 없으면 qpdf 가 읽지 못했다
  mutable std::optional<std::vector<std::string>> scanned_outline_titles_;
  mutable bool outline_scanned_ = false;
  // 답글 연결표 (#389): 이번 세션에 만든 답글 NM → 부모 NM. PDFium 공개 API 로 /IRT 를 못 써서
  // 메모리 문서에는 없고 저장 재작성(reply_plan)이 쓴다. 바이트 교체·상태 토큰과 무관 — 사라진
  // 항목은 reply_plan 이 정리한다
  mutable std::map<std::string, std::string>
      reply_links_;                              // reply_plan(const 저장 경로)이 정리한다
  // 텍스트 상자 스타일 표 (#390): NM → 이번 세션에 쓴(또는 열 때 qpdf 가 읽은) 채움·테두리·타자기.
  // /C 는 AP 가 있으면 PDFium 으로 못 읽고 /BS W·/IT 는 아예 못 읽어서 메모리 진실은 여기다.
  // 바이트 교체 뒤 재스캔은 아는 NM 을 덮지 않는다
  struct FreeTextEntry {
    FreeTextStyle style;
    bool ours = false;  // 이번 세션에 우리 AP(외곽선 본문)를 썼다 → 스냅샷이 AP 를 보관한다
  };
  mutable std::map<std::string, FreeTextEntry> freetext_styles_;
  // 열 때 qpdf 가 읽은 FreeText 사전 값 (#390). NM 없는 다른 프로그램 상자는 (쪽, index) 로
  // 찾는다 — 쪽 구조 편집 뒤(ap_unknown_ == kAll)에는 쪽 번호가 바이트와 달라 쓰지 않는다
  mutable std::optional<std::vector<FreeTextScan>> scanned_freetexts_;
  // 선 표 (#391): NM → 기하·스타일·색·굵기. 메모리 문서의 운반체(/Square)에는 /L·/LE 가 없고
  // 다른 프로그램 /Line 의 /C·/LE·/BS 는 PDFium 으로 못 읽어 진실은 여기다. ours 면 점도 표가
  // 진실(운반체의 /Rect 만 PDFium 에 있다)이고 저장 재작성(line_plan)이 /Subtype /Line·/L·/LE·/BS·/IC
  // 를 쓴다; ours 가 아니면(열 때 스캔·첫 편집 전 외부 선) 점은 GetLine/GetVertices 로 읽는다.
  // 바이트 교체·상태 토큰과 무관 — 사라진 항목은 line_plan 이 정리한다
  struct LineEntry {
    bool polyline = false;
    std::vector<double> points;  // 사용자 좌표 x0 y0 x1 y1 … (ours 일 때만 채운다)
    LineStyle style;
    Color color;
    double width = 1.0;  // < 0 = 모른다 (외부 선: /Border 로 본다)
    bool has_leader = false;
    bool has_bs = false;
    bool ours = false;  // 이번 세션에 우리 AP 를 썼다 → 저장 재작성 대상
  };
  mutable std::map<std::string, LineEntry> line_geometry_;
  // 열 때 qpdf 가 읽은 Line·PolyLine 사전 값 (#391). NM 없는 외부 선은 (쪽, index) 로 찾는다 —
  // scanned_freetexts_ 와 같은 수명
  mutable std::optional<std::vector<LineScan>> scanned_lines_;
  // 도장 표 (#392): NM → 각도·회전 전 크기·불투명도·텍스트 스타일·이미지 소스. 다시 연 문서의 우리
  // 도장은 AP 마크에서 되읽어 채우고(소스 없음 — JPEG 은 되읽기 가능), 다른 프로그램 도장은
  // ours=false 로 캐시한다. 바이트 교체·상태 토큰과 무관 — 사라진 우리 항목은 stamp_plan 이 정리한다
  struct StampEntry {
    StampInfo info;
    std::shared_ptr<const ImageSource> source;  // 이번 세션에 넣은 이미지 (재생성용)
  };
  mutable std::map<std::string, StampEntry> stamp_table_;
  // FPDFAnnot_SetAP 로 AP 를 쓴 횟수 (#390). > 0 이면 저장 뒤 고아 스트림 정리 재작성(#61)
  int appearance_rewrites_ = 0;
  mutable std::vector<std::uint64_t> page_ids_;  // 쪽 순서대로 (비면 처음 쓸 때 1..N)
  mutable std::uint64_t next_page_id_ = 1;
  // 연 뒤 건드린 쪽의 쪽 id (#376). 줄지 않는다 — 저장 검증이 이 쪽들을 자세히 본다
  mutable std::unordered_set<std::uint64_t> touched_pages_;
  bool all_touched_ = false;  // 쪽 정체성을 잃었다 (방어)

  // 현재 바이트(data_)의 qpdf 한 파싱 (#415): 렌더 위험(#121)·서명(#165)·소유자 암호(#185)·목차
  // 제목(#256)·건강(#281)·AP 없는 OnPdf 주석 쪽(#376)을 QpdfTools::scan_document 한 번으로 채운다
  // — 어느 값이 먼저 필요하든 같은 바이트를 두 번 열지 않는다(파싱이 비용의 전부: 65k 객체 문서가
  // 디버그 1초). 이미 아는 값은 덮지 않는다. replace_bytes 가 bytes_scanned_ 를 되돌린다
  void scan_bytes() const;
  mutable bool bytes_scanned_ = false;
  mutable int qpdf_scans_ = 0;  // 테스트용 계수
  // 렌더 위험 캐시 (#121). nullopt = 아직 검사 안 함. 렌더는 const 라 mutable
  void ensure_hazards() const;
  [[nodiscard]] const RenderHazard* hazard_for(int page_index) const;
  mutable std::optional<std::unordered_map<int, RenderHazard>> hazards_;
  mutable std::optional<int> signature_count_;  // 서명 판정 캐시 (#165)
  mutable std::optional<SignatureScan>
      signature_scan_;  // scan_bytes 의 qpdf 서명 판정 (실패면 없음)
  // qpdf 소유자(권한) 암호 판정 캐시 (#185) — 열 때 서명 판정과 같은 파싱으로 채운다. 같은
  // 암호·같은 보안이라 줄 수술의 replace_bytes 뒤에도 유효
  mutable std::optional<bool> owner_matched_;
  // 열 때의 qpdf 건강 스냅샷 (#281). nullopt = 스캔 전. 한 번 채우면 덮어쓰지 않는다 — 수술
  // (replace_bytes) 뒤의 재스캔이 열 때의 안내 근거를 바꾸지 않게
  mutable std::optional<QpdfHealth> qpdf_health_;
  mutable std::vector<std::string> qpdf_warnings_;
  // 저장 전 AP 확인(#53)이 볼 쪽 (#223): AP 를 지우거나 AP 없이 주석을 만든 쪽. 다 본 뒤에는 빈
  // 집합
  mutable std::set<int> ap_pending_;
  // 그 밖에 아직 모르는 것: 문서 바이트에 있던 주석(연 직후·바이트 교체 — qpdf 로 훑는다, #376)
  // 또는 모든 쪽(쪽 구조 편집 — 쪽 번호가 바이트와 다르다)
  enum class ApUnknown { kNone, kBytes, kAll };
  mutable ApUnknown ap_unknown_ = ApUnknown::kBytes;
  // scan_bytes 가 kBytes 일 때 읽어 둔 "AP 없는 OnPdf 주석이 있는 쪽" (#415). 첫 AP 확인이
  // 쓰고 비운다. 없으면(qpdf 가 못 읽음) 모든 쪽
  mutable std::optional<MissingAppearances> scanned_missing_ap_;
  mutable int ap_pages_checked_ = 0;
  void note_appearance_pending(int page_index) const { ap_pending_.insert(page_index); }
  mutable bool owner_checked_ = false;  // qpdf 판정을 이미 시도했다 (실패해도 — 같은 바이트면 같다)

  // 선언 순서 중요: doc_ 가 data_ 를 참조하므로 doc_ 가 먼저 소멸해야 한다.
  std::vector<std::uint8_t> data_;
  ScopedDocument doc_;
  std::string password_;
  std::unordered_map<SnapshotId, Snapshot> snapshots_;
  SnapshotId next_snapshot_ = 1;
  // 임베딩 폰트 캐시: 서브셋 key → 문서에 로드된 폰트. doc_ 보다 뒤에 선언 → 먼저 닫힌다
  struct LoadedFont {
    ScopedFont font;
    bool cff = false;  // 서브셋 바이트가 OTTO (#73 저장 후처리 대상)
  };
  std::unordered_map<std::string, LoadedFont> fonts_;
  // 이 문서에 넣은 CFF 서브셋의 key 전부 (#73). 줄 수정이 replace_bytes 로 다시 열면 fonts_ 는
  // 비지만 글꼴은 바이트에 남아 있으므로 따로 기억한다. 취소로 사라진 key 는 재작성이 그냥
  // 지나친다(변환 0)
  std::unordered_set<std::string> cff_keys_;
  std::set<std::string> form_fields_touched_;  // 값을 바꾼 폼 필드 이름 (#163)
  // 떼어 낸 쪽 객체 (삭제·추가 취소, #49). doc_ 보다 뒤에 선언 → 문서보다 먼저 Destroy 된다
  struct Detached {
    int page = 0;
    // 원본 콘텐츠 뒤에 깔린 이미지를 지웠다 (#331): 객체를 들고 있지 않고 토큰 복원으로 되돌린다
    DocumentStateId state = 0;
    std::vector<std::pair<int, ScopedFPDFPageObject>>
        objects;  // (원래 쪽 객체 index, 객체) — index 오름차순
    bool foreign =
        false;  // 마크 없는 기존 객체가 섞여 있다 → 줄 수정의 다시 열기에서 이월할 수 없다 (#65)
    bool lost =
        false;  // 줄 수정 취소로 이 객체가 없던 바이트로 돌아갔다 → 다시 붙일 수 없다 (#65 리뷰 C1)
  };
  std::unordered_map<DetachedId, Detached> detached_;
  DetachedId next_detached_ = 1;
  // 줄 수정·리댁션의 상태 토큰 (#65·#207): 수술 전 문서 바이트 + 그때의 리댁션 영역. 합계 상한을
  // 넘으면 오래된 것부터 폐기한다
  struct StoredState {
    ByteStore::Entry bytes;
    std::map<int, std::vector<Rect>> redactions;
  };
  std::unordered_map<DocumentStateId, StoredState> states_;
  std::map<int, std::vector<Rect>> redacted_regions_;  // 현재 바이트의 리댁션 영역 (#207)
  std::deque<DocumentStateId> state_order_;
  ByteStore state_store_;             // 단계 사이에 겹치는 부분은 한 번만 (#471)
  DocumentStateId pinned_state_ = 0;  // (#467)
  std::size_t state_byte_limit_ = static_cast<std::size_t>(256) << 20;
  DocumentStateId next_state_ = 1;
  std::set<int> spacing_pending_;  // 자간 재적용 후보 쪽 (#87)
  // 마지막 정산에서 자간이 맞다고 확인한 객체 폭 (쪽 → 객체 id → 사용자 단위, #94). 현재 폭이 전부
  // 같으면 Tc 가 남아 있는 것이라(잃으면 자연 폭으로 바뀐다) 저장·qpdf 없이 건너뛴다. 문서를 다시
  // 열거나(replace_bytes) 쪽 번호가 바뀌면(구조 편집) 비운다
  std::unordered_map<int, std::unordered_map<std::string, double>> spacing_widths_;
  // 문서 구조 때문에 재적용이 불가능한 쪽(kUnsupported — PDFium 객체 수 ≠ qpdf 표시 연산자 수,
  // #94): 한 번 알리고 다음 replace_bytes 전까지 건너뛴다
  std::set<int> spacing_failed_pages_;
  int spacing_reapplications_ = 0;  // 테스트용 카운터
  int spacing_previews_ = 0;        // 테스트용 카운터
  std::unordered_map<int, std::unordered_set<std::string>>
      dropped_marks_;  // 쪽 → drop_detached 로 버린 마크 id (복원 뒤 되살아나면 지운다)
  // 폼 필 환경 (#51). 문서보다 뒤에 선언 → 먼저 소멸 (FPDFDOC_ExitFormFillEnvironment 는 문서를
  // 닫기 전에)
  FormType form_type_ = FormType::kNone;
  std::unique_ptr<detail::FormEnvironment> form_;
  // 렌더용으로 보관한 쪽 핸들, 최근에 쓴 것이 앞 (#375). 문서보다 먼저 닫히게 마지막에 선언한다
  struct RenderPage {
    int index = -1;
    int objects = 0;
    bool replies_hidden = false;  // 렌더 전용 문서에서 답글 Hidden 을 걸었다 (#417)
    ScopedPage page;
    std::optional<std::vector<Rect>> image_rects;  // 어두운 종이의 그림 사각형 (#479)
  };
  mutable std::vector<RenderPage> render_pages_;
  mutable std::shared_ptr<detail::ReadPage> read_page_;  // (#471) 쪽 번호는 read_page_index_
  mutable std::shared_ptr<const Bitmap> read_render_;
  mutable int read_page_index_ = -1;
  mutable bool read_page_blocked_ = false;
  std::size_t render_page_capacity_ = 0;
  bool render_only_ = false;
  mutable std::unordered_map<std::string, std::vector<int>> field_pages_;
  mutable bool field_pages_ready_ = false;
};

}  // namespace onpdf::engine

#pragma once

// 워커 스레드에 사는 PdfiumDocument 를 가리키는 스레드 안전 핸들.
// UI 는 이 헤더만 보고 PDFium 헤더나 PdfiumDocument 를 보지 않는다.
//
//  - open()/open_from_memory() 는 워커에 열기를 맡긴다. 콜백 오버로드(UI 용)와 future
//  오버로드(CLI·테스트)가 있다.
//  - info() 는 열 때 찍은 스냅샷이라 잠금 없이 어디서나 읽을 수 있다. (M2 편집 시 갱신 경로 추가)
//  - render_page() 콜백은 정확히 한 번 호출된다. 보통은 워커 스레드에서 호출되지만,
//    빈 핸들이거나 워커가 이미 멈춘 경우에는 호출 스레드에서 즉시 호출된다.
//    UI 는 두 경우 모두 자기 스레드로 넘겨서 처리한다.
//  - 핸들은 복사 가능하다. 마지막 복사가 사라지거나 close() 가 호출되면 워커에 해제를 맡긴다.
//  - 핸들은 워커보다 오래 살아도 안전하다 (내부적으로 weak 참조). 워커가 멈추거나 소멸한 뒤의
//    render_page 는 각각 kCancelled / kInvalidState 로 끝난다.

#include "onpdf/core/bitmap.h"
#include "onpdf/core/engine/document_metadata.h"
#include "onpdf/core/engine/editable_document.h"
#include "onpdf/core/engine/form.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_health.h"
#include "onpdf/core/engine/render_hazard.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/error.h"
#include "onpdf/core/geometry.h"
#include "onpdf/core/view/outline.h"
#include "onpdf/core/view/print_layout.h"
#include "onpdf/core/view/search.h"
#include "onpdf/core/view/text_index.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace onpdf::engine {

// 문서 정보 스냅샷. 워커는 열 때만 채우고(핸들이 만들어지기 전), 그 뒤에는 메인 스레드만 읽고
// apply_change 로 고친다. 워커 작업은 이 값을 읽지 않는다 (잠금 없이 공유하는 근거)
struct DocumentInfo {
  int page_count = 0;
  std::vector<PageSize> page_sizes;
  view::PrintPreferences print;  // 인쇄 권한·문서 인쇄 기본값
  EditPermissions
      permissions;  // 편집 권한 (종류별). 소유자 암호로 열었거나 암호화되지 않았으면 모두 참
  int signature_count = 0;  // 보존할 서명 수(빈 서명 칸 제외, #165). 0 보다 크면 저장은 증분 저장
  FormType form_type = FormType::kNone;  // AcroForm·XFA (#51)
  std::vector<RenderHazard> hazards;  // 열 때 찾은 렌더 위험 쪽 (#121). 구조 편집 뒤에는 갱신 안 함
  SecurityInfo security;              // 열 때의 보안 (#181). 저장으로 바뀐 디스크 보안은 반영 안 함
  // 열 때의 qpdf 건강 상태 (#281): kWarned 면 손상을 복구하며 열었다(경고 원문은 qpdf_warnings) —
  // 앱이 복구 저장을 안내한다. kUnreadable 은 qpdf 가 못 연 입력(복구 저장도 실패할 수 있다)
  QpdfHealth qpdf_health = QpdfHealth::kOk;
  std::vector<std::string> qpdf_warnings;
  DocumentMetadata metadata;  // (#334) 속성 패널의 문서 정보. 읽지 못한 값은 빈 문자열
  // 답글 편집을 막는 사유 (#389): "signed"(증분 저장만)·"unwritable"(qpdf 가 못 읽음), 빈 값 =
  // 가능. 주석 권한(permissions.annotate)은 따로 본다
  std::string reply_block;
};

class RenderProcess;

class DocumentHandle {
 public:
  DocumentHandle() = default;  // 빈 핸들

  using OpenCallback = std::function<void(Result<DocumentHandle>)>;

  // 콜백 방식. on_done 은 정확히 한 번 호출된다. 보통 워커 스레드에서, 워커가 멈췄으면
  // 호출 스레드에서 즉시 kCancelled 로 호출된다.
  static TaskHandle open(PdfiumWorker& worker, std::filesystem::path path, std::string password,
                         Priority priority, OpenCallback on_done);
  static TaskHandle open_from_memory(PdfiumWorker& worker, std::vector<std::uint8_t> data,
                                     std::string password, Priority priority, OpenCallback on_done);

  // future 방식 (CLI·테스트용).
  static std::future<Result<DocumentHandle>> open(PdfiumWorker& worker, std::filesystem::path path,
                                                  std::string password = {},
                                                  Priority priority = Priority::kHigh);
  static std::future<Result<DocumentHandle>> open_from_memory(PdfiumWorker& worker,
                                                              std::vector<std::uint8_t> data,
                                                              std::string password = {},
                                                              Priority priority = Priority::kHigh);

  [[nodiscard]] bool valid() const noexcept;
  [[nodiscard]] DocumentId id() const noexcept;
  [[nodiscard]] const DocumentInfo& info() const;

  // 콜백 방식. on_done 은 정확히 한 번 호출된다 (취소·실패·예외 포함). 호출 스레드는 위 설명 참고.
  // 앱의 렌더는 늘 답글을 숨긴다(RenderOptions::hide_replies 를 켠다, #417) — 렌더 자식·워커 모두
  TaskHandle render_page(int page_index, const RenderOptions& options, Priority priority,
                         std::function<void(Result<Bitmap>)> on_done) const;

  // future 방식 (CLI·테스트용).
  [[nodiscard]] std::future<Result<Bitmap>> render_page(
      int page_index, const RenderOptions& options, Priority priority = Priority::kNormal) const;

  // 쪽의 일부(타일)만 렌더. 계약은 render_page 와 같다.
  TaskHandle render_region(int page_index, const RenderOptions& options, const Rect& region_px,
                           Priority priority, std::function<void(Result<Bitmap>)> on_done) const;
  [[nodiscard]] std::future<Result<Bitmap>> render_region(
      int page_index, const RenderOptions& options, const Rect& region_px,
      Priority priority = Priority::kNormal) const;

  // 쪽의 주석 목록 (뷰 hit-test·선택용 스냅샷). 계약은 render_page 와 같다. with_text 면 마크업이
  // 덮은 글도 읽는다 (#334 주석 카드 — 텍스트 쪽을 여는 비용이 있어 뷰는 쓰지 않는다)
  TaskHandle load_annotations(int page_index, Priority priority,
                              std::function<void(Result<std::vector<AnnotationInfo>>)> on_done,
                              bool with_text = false) const;
  [[nodiscard]] std::future<Result<std::vector<AnnotationInfo>>> load_annotations(
      int page_index, Priority priority = Priority::kLow, bool with_text = false) const;
  // OnPdf 텍스트 객체 목록 (뷰 선택·이동용 스냅샷, #47). 계약은 load_annotations 와 같다
  TaskHandle load_text_objects(
      int page_index, Priority priority,
      std::function<void(Result<std::vector<TextObjectInfo>>)> on_done) const;
  [[nodiscard]] std::future<Result<std::vector<TextObjectInfo>>> load_text_objects(
      int page_index, Priority priority = Priority::kLow) const;
  // 쪽 꾸밈 설정 (#260): 앞쪽부터 훑어 첫 설정 원문을 찾으면 멈춘다 (#264). 꾸밈이 없으면 모든 쪽
  // preferred_page 가 있으면 그 쪽 묶음의 설정을 먼저 본다 (#268 — 범위마다 다른 꾸밈)
  TaskHandle load_page_decorations(Priority priority,
                                   std::function<void(Result<PageDecorationsInfo>)> on_done,
                                   int preferred_page = -1) const;
  [[nodiscard]] std::future<Result<PageDecorationsInfo>> load_page_decorations(
      Priority priority = Priority::kNormal, int preferred_page = -1) const;
  // 기존 텍스트 줄 목록 (뷰 hover·선택용 스냅샷, #65). 계약은 load_annotations 와 같다
  TaskHandle load_text_lines(int page_index, Priority priority,
                             std::function<void(Result<std::vector<TextLineInfo>>)> on_done) const;
  [[nodiscard]] std::future<Result<std::vector<TextLineInfo>>> load_text_lines(
      int page_index, Priority priority = Priority::kLow) const;
  // 글 수정 준비 (#471): 쪽 분석과 비교 렌더를 미리 해 둔다. 결과는 쓰지 않는다 — 없어도 수정은
  // 된다
  TaskHandle warm_page_edit(int page_index, Priority priority = Priority::kLow) const;
  // 제자리 편집기 (#342): 구간마다 글자별 원본 글꼴 폭(없으면 nullopt — run_glyph_table) 을 작업
  // 하나로. run_chars[i] 는 구간 i 의 글자들(UTF-8), 결과도 같은 순서
  using GlyphTables = std::vector<std::vector<std::optional<double>>>;
  TaskHandle load_glyph_tables(int page_index, std::string id, std::vector<std::string> run_chars,
                               Priority priority,
                               std::function<void(Result<GlyphTables>)> on_done) const;
  // 문단 id 또는 문단으로 고친 OnPdf 상자 id 의 문단 기하 (#342 — EditableDocument::text_paragraph)
  TaskHandle load_text_paragraph(int page_index, std::string id, Priority priority,
                                 std::function<void(Result<TextParagraphInfo>)> on_done) const;
  // 모든 쪽의 id (#344 — PdfiumDocument::page_ids)
  TaskHandle load_page_ids(Priority priority,
                           std::function<void(Result<std::vector<std::uint64_t>>)> on_done) const;
  // 쪽 객체(텍스트·이미지) 목록 (뷰 선택·이동·크기용 스냅샷, #49). 계약은 load_annotations 와 같다
  TaskHandle load_page_objects(
      int page_index, Priority priority,
      std::function<void(Result<std::vector<PageObjectInfo>>)> on_done) const;
  // 쪽 폼 위젯 스냅샷 (#51). 계약은 load_annotations 와 같다
  TaskHandle load_form_widgets(
      int page_index, Priority priority,
      std::function<void(Result<std::vector<FormWidgetInfo>>)> on_done) const;
  // 쪽 텍스트 인덱스. 계약은 render_page 와 같다 (콜백은 정확히 한 번).
  TaskHandle load_text(int page_index, Priority priority,
                       std::function<void(Result<view::PageTextIndex>)> on_done) const;
  [[nodiscard]] std::future<Result<view::PageTextIndex>> load_text(
      int page_index, Priority priority = Priority::kNormal) const;

  // 쪽 검색. 계약은 render_page 와 같다.
  TaskHandle search_page(int page_index, std::string query, view::SearchOptions options,
                         Priority priority,
                         std::function<void(Result<view::PageSearchResult>)> on_done) const;
  [[nodiscard]] std::future<Result<view::PageSearchResult>> search_page(
      int page_index, std::string query, view::SearchOptions options,
      Priority priority = Priority::kNormal) const;

  // 문서 목차 / 사용자 좌표 → 쪽 포인트. 계약은 render_page 와 같다.
  TaskHandle load_outline(Priority priority,
                          std::function<void(Result<view::Outline>)> on_done) const;
  [[nodiscard]] std::future<Result<view::Outline>> load_outline(
      Priority priority = Priority::kNormal) const;
  TaskHandle resolve_location(int page_index, Point user_pt, Priority priority,
                              std::function<void(Result<Point>)> on_done) const;
  [[nodiscard]] std::future<Result<Point>> resolve_location(
      int page_index, Point user_pt, Priority priority = Priority::kHigh) const;

  // 리댁션 미리보기 (#207): 표시별 적용 가능 여부·지울 글리프·이미지 수. 문서를 바꾸지 않는다
  TaskHandle preview_redaction(std::vector<RedactionMark> marks, RedactionOptions options,
                               Priority priority,
                               std::function<void(Result<RedactionPreview>)> on_done) const;
  [[nodiscard]] std::future<Result<RedactionPreview>> preview_redaction(
      std::vector<RedactionMark> marks, RedactionOptions options,
      Priority priority = Priority::kHigh) const;

  // 이미지의 원래 그림 (#331, 내보내기). 문서를 바꾸지 않는다
  TaskHandle extract_image(int page_index, std::string id, Priority priority,
                           std::function<void(Result<ImageSource>)> on_done) const;
  [[nodiscard]] std::future<Result<ImageSource>> extract_image(
      int page_index, std::string id, Priority priority = Priority::kHigh) const;

  // ---- 편집·저장 ----
  // 문서를 바꾼다 (edit::Command 실행 전용 — 다른 경로로 문서를 바꾸지 않는다). edit 는 워커
  // 스레드에서 실행된다. kHigh: 다음 화면 타일보다 먼저 끝나 새 상태로 그려진다. 계약은 render_page
  // 와 같다
  TaskHandle modify(std::function<Result<ChangeSet>(EditableDocument&)> edit,
                    std::function<void(Result<ChangeSet>)> on_done) const;
  [[nodiscard]] std::future<Result<ChangeSet>> modify(
      std::function<Result<ChangeSet>(EditableDocument&)> edit) const;
  // 안전 저장 (임시 → 검증 → 교체). 서명 문서면 options.incremental 을 강제로 참으로 한다
  TaskHandle save(std::filesystem::path target, SaveOptions options,
                  std::function<void(Result<SaveResult>)> on_done) const;
  [[nodiscard]] std::future<Result<SaveResult>> save(std::filesystem::path target,
                                                     SaveOptions options = {}) const;
  // 메인 스레드 전용: 편집 결과로 문서 정보(쪽 크기)를 고친다. 같은 문서의 모든 핸들 사본에 보인다.
  // 렌더 자식이 붙어 있으면 재동기화(워커 save_to_memory → 자식 Replace)도 시작한다 (#137)
  void apply_change(const ChangeSet& change);

  // 렌더 자식 프로세스 (#137): 붙이면 render_page/render_region 이 자식으로 간다(워커는 편집·
  // 텍스트·저장만). path·password 는 자식이 같은 문서를 열 때 쓴다. 자식을 쓸 수 없게 되면
  // (spawn 실패·바이트 생성 실패) 워커 렌더로 조용히 돌아간다
  void attach_render_process(std::shared_ptr<RenderProcess> process, std::filesystem::path path,
                             std::string password);
  [[nodiscard]] bool uses_render_process() const noexcept;
  // 렌더 자식을 뗀다 (#485 — 오래 안 본 탭): 이후 렌더는 워커로 간다. 뗀 프로세스를 돌려준다
  // (없으면 nullptr). 메인 스레드. 지우는 곳은 받은 쪽이 정한다(RenderProcessReaper — 소멸은 막힐
  // 수 있다). 같은 문서의 모든 핸들 사본에 보인다
  std::shared_ptr<RenderProcess> detach_render_process();
  // 새 자식을 붙인다 (#485 — 탭으로 돌아왔다). 워커 작업 하나에서: 연 뒤 편집이 없고 attach 때의
  // 파일이 남아 있으면 그 경로로, 아니면 지금 바이트(render_snapshot, 원래 암호화 — 문서 암호로)로
  // 자식에 열게 한 뒤 붙인다. 그 전까지의 렌더는 워커로 간다. 바이트를 못 만들면 붙이지 않는다.
  // 그 사이 detach 가 불리면 붙이지 않는다. process 의 참조는 부르는 쪽이 계속 쥔다(워커에서 마지막
  // 참조가 사라지지 않게)
  void reattach_render_process(std::shared_ptr<RenderProcess> process);

  // 워커에 문서 해제를 맡긴다. 이후 render_page 는 kInvalidState.
  void close() noexcept;

 private:
  struct State;
  friend struct DocumentHandleAccess;  // .cpp 내부 구현용
  explicit DocumentHandle(std::shared_ptr<State> state) : state_(std::move(state)) {}
  std::shared_ptr<State> state_;
};

}  // namespace onpdf::engine

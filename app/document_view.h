#pragma once

// 연속 스크롤 뷰. 모든 쪽을 세로로 이어 붙여 타일 단위로 그린다.
// 레이아웃·캐시·스케줄러(core/view)를 소유하고, 타일은 DocumentTileSource 를 통해 워커에서
// 렌더된다.
//
// 좌표계
//  - 논리 px: Qt 위젯·스크롤바 (dpr 제외)
//  - 문서 px: core::PageLayout (dpr 포함 물리 px). 변환: 문서 = 논리 × dpr
//  - 타일 배율 scale_q = quantize(zoom × dpr)

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/form.h"
#include "onpdf/core/engine/redaction.h"
#include "onpdf/core/engine/text_line.h"
#include "onpdf/core/view/page_layout.h"
#include "onpdf/core/view/search.h"
#include "onpdf/core/view/text_index.h"
#include "onpdf/core/view/text_selection.h"
#include "onpdf/core/view/tile_cache.h"
#include "onpdf/core/view/tile_scheduler.h"

#include "ui_dispatcher.h"
#include <QAbstractScrollArea>
#include <QElapsedTimer>
#include <QImage>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QRegion>
#include <QString>
#include <QTimer>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class QContextMenuEvent;

namespace onpdf::app {

class DocumentTileSource;
class FormFieldEditor;
class InlineTextEditor;

enum class ZoomMode { kFitWidth, kFitPage, kCustom };

// 주석 도구. kSelect 는 기존 동작(텍스트 선택·링크) + 주석 선택
enum class AnnotationTool {
  kSelect,
  kHighlight,
  kUnderline,
  kStrikeOut,
  kNote,
  kPen,
  kSquare,
  kCircle,
  kText,
  kImage,
  kRedact,     // 리댁션 표시 (#207): 사각형 드래그 또는 글자 드래그 → 줄별 사각형
  kEraser,     // 지우개 (#330): 누른 주석 하나를 지운다
  kFreeText,    // 텍스트 상자 (#390): 사각형 드래그(클릭이면 기본 크기) → 문서 위 편집기
  kTypewriter,  // 타자기 (#390): 클릭 자리에서 한 줄, 테두리·채움 없음
  kLine,        // 선 (#391): 끌어 긋기 (Shift = 45° 단위), 4pt 미만은 무시
  kArrow,       // 화살표 (#391): 선과 같되 끝 모양이 설정의 화살표 머리
  kStamp,       // 도장 (#392): 사각형 끌기(클릭이면 기본 크기) → 고른 프리셋·이미지로 찍는다
  kSnapshot     // 스냅숏 (#395): 끌어 고른 영역을 그림으로 클립보드에 (문서 불변, 모든 탭)
};
constexpr int kAnnotationToolCount = 18;
static_assert(kAnnotationToolCount == static_cast<int>(AnnotationTool::kSnapshot) + 1,
              "도구를 추가하면 수를 맞춘다");
[[nodiscard]] constexpr bool is_line_tool(AnnotationTool tool) noexcept {
  return tool == AnnotationTool::kLine || tool == AnnotationTool::kArrow;
}
// 마크업 요청: (쪽, 줄별 사각형(쪽 포인트))
using MarkupItems = std::vector<std::pair<int, std::vector<onpdf::Rect>>>;

class DocumentView : public QAbstractScrollArea {
  Q_OBJECT
 public:
  explicit DocumentView(QWidget* parent = nullptr);
  ~DocumentView() override;

  void set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher);
  void clear_document(const QString& placeholder);
  // 편집으로 쪽 내용·크기가 바뀌었다: 그 쪽의 타일·텍스트를 버리고, 크기가 바뀌었으면 레이아웃을 새
  // 쪽 크기로 다시 만든다(보던 위치 유지). 진행 중인 이전 모양의 타일 요청은 스케줄러를 새로 만들어
  // 버린다
  void invalidate_pages(const std::vector<int>& pages, bool sizes_changed);
  // 쪽 수·순서가 바뀌었다(삭제·이동·삽입): 타일·텍스트·선택을 전부 버리고 문서 정보의 새 쪽 크기로
  // 레이아웃을 다시 만든다. 배율은 유지하고 keep_page(새 범위로 클램프)의 맨 위로 간다.
  // current_page_changed 를 낸다
  void rebuild_pages(int keep_page);
  [[nodiscard]] bool has_document() const noexcept { return layout_ != nullptr; }

  // ---- 주석 ----
  void set_tool(AnnotationTool tool);
  [[nodiscard]] AnnotationTool tool() const noexcept { return tool_; }
  // 현재 텍스트 선택을 마크업 항목으로 (인덱스가 없는 쪽은 빠진다). 비면 선택 없음
  // 선택 범위의 줄별 사각형. 마크업 주석은 글꼴 높이 상자(취소선·밑줄 높이가 고른 글자와 무관,
  // #215), 리댁션 표시는 글리프 상자(glyph_boxes = true — 이웃 줄을 건드리지 않게)
  [[nodiscard]] MarkupItems selection_markup_items(bool glyph_boxes = false) const;
  [[nodiscard]] const std::vector<engine::AnnotationInfo>* annotations(
      int page) const;  // 캐시에 있을 때만
  [[nodiscard]] std::optional<engine::AnnotationInfo> selected_annotation() const;
  [[nodiscard]] int selected_annotation_page() const noexcept {
    return selected_annot_ ? selected_annot_->page : -1;
  }
  void clear_annotation_selection();
  // ---- 텍스트 상자 (#47): OnPdf 가 넣은 텍스트 객체를 상자(마크 box) 단위로 고르고 끌어 옮긴다
  // ---- 선택한 쪽 객체 (#47 텍스트 상자 · #49 이미지). 텍스트는 box(상자 id) 로, 이미지는 id 로
  // 가리킨다 (box = id)
  struct SelectedObject {
    engine::ObjectKind kind = engine::ObjectKind::kText;
    int page = -1;
    std::string box;  // 텍스트: 상자 id / 이미지: 객체 id (마크 없는 기존 이미지는 "#obj<n>")
    std::vector<std::string> ids;  // 텍스트: 줄 순서 / 이미지: {id}
    onpdf::Rect bbox;              // 쪽 포인트 (텍스트는 줄 bbox 합집합)
    double font_size = 0.0;        // 텍스트
    engine::Color color;
    int lines = 0;
    std::string text;     // 줄을 '\n' 으로 이은 원문
    int pixel_width = 0;  // 이미지
    int pixel_height = 0;
    std::string filter;
    bool marked = true;  // 이미지: 기존(다른 프로그램) 이미지면 false
    bool original_font =
        false;  // 텍스트: 기존 줄을 원본 글꼴로 고친 상자 (#65) — 재수정도 원본 글꼴 경로
    std::string font_name;   // 텍스트: 첫 줄 객체 글꼴의 BaseFont — 재수정의 대체 글꼴 후보 (#73)
    bool paragraph = false;  // 텍스트: 문단으로 고친 상자 (#248) — 재수정도 문단 리플로우
    // 텍스트: 서식 구간을 지켜 고친 줄(마크 run)의 구간 (#239). 2개 이상이면 재수정도 구간 수정
    std::vector<engine::TextRunInfo> runs;
    engine::ParagraphAlign align = engine::ParagraphAlign::kLeft;  // 텍스트 상자 정렬 (#331)
    double width = 0.0;   // 텍스트 상자 폭 (0 = 줄바꿈 없음)
    bool upright = true;  // 텍스트: 화면에서 가로 (#342 — 아니면 모달 입력 창)
    // 구간 목록. 구간이 없으면 상자 전체가 한 구간
    [[nodiscard]] std::vector<engine::TextRunInfo> style_runs() const;
  };
  using SelectedTextBox = SelectedObject;
  [[nodiscard]] const std::vector<engine::TextObjectInfo>* text_objects(
      int page) const;  // 캐시에 있을 때만
  [[nodiscard]] const std::vector<engine::PageObjectInfo>* page_objects(
      int page) const;  // 캐시에 있을 때만
  // 그 지점의 OnPdf 텍스트 상자 또는 이미지 (위에 그려진 것 먼저, 받아 둔 쪽만)
  [[nodiscard]] std::optional<SelectedTextBox> text_box_at(int page, onpdf::Point pt) const;
  // 텍스트 상자가 선택돼 있을 때만 (이미지 선택은 selected_object)
  [[nodiscard]] std::optional<SelectedObject> selected_text_box() const {
    if (selected_text_ && selected_text_->kind == engine::ObjectKind::kText) return selected_text_;
    return std::nullopt;
  }
  [[nodiscard]] std::optional<SelectedObject> selected_object() const { return selected_text_; }
  // 문서에 원래 있던(마크 없는) 이미지: 옮기기·크기·삭제만 된다 (#463, 제자리 수술)
  [[nodiscard]] bool selected_object_original() const {
    return selected_text_ && selected_text_->kind == engine::ObjectKind::kImage &&
           !selected_text_->marked;
  }
  // 그 가운데 선택만 되는 것: 콘텐츠를 다시 쓸 수 없는 문서(서명)이거나 쪽을 거의 다 덮는 이미지
  // (스캔한 쪽 — 실수로 끌면 쪽이 통째로 움직인다)
  [[nodiscard]] bool selected_object_locked() const {
    return selected_object_original() &&
           (!original_images_editable_ || covers_page(*selected_text_));
  }
  // 서명된 문서면 false
  void set_original_images_editable(bool editable);
  [[nodiscard]] bool original_images_editable() const noexcept { return original_images_editable_; }
  // 편집(추가) 뒤 새 목록이 오면 이 객체를 고른다 (이미지 추가 직후 선택)
  void select_after_refresh(int page, const std::string& key);
  void clear_text_box_selection();

  // ---- 기존 텍스트 줄 (#65): 다른 프로그램이 만든 줄의 hover·선택. 선택은 상자·주석과 동시에 되지
  // 않는다 ----
  struct SelectedLine {
    int page = -1;
    engine::TextLineInfo info;
    bool paragraph = false;  // 줄이 속한 문단 전체를 골랐다 (#248 — 세 번 클릭·편집 > 문단 선택)
  };
  // 선택한 줄이 문단에 속하면 문단 선택으로 넓힌다 (#248). 넓혔으면 true
  bool select_paragraph();
  [[nodiscard]] std::optional<SelectedLine> selected_line() const { return selected_line_; }
  [[nodiscard]] const std::vector<engine::TextLineInfo>* text_lines(
      int page) const;  // 캐시에 있을 때만
  void clear_line_selection();
  // 고른 줄·문단을 옮기는 편집을 시작했다 (#465): 그 편집으로 쪽이 바뀌어도 선택을 한 번 남기고, 새
  // 줄 목록에서 같은 id 를 다시 찾는다 (이동은 줄 id 를 바꾸지 않는다)
  void keep_line_selection() { keep_line_selection_ = selected_line_.has_value(); }
  // 옮기지 못했다: 미리 옮긴 선택 테두리를 목록의 자리로 되돌린다
  void line_move_failed() {
    keep_line_selection_ = false;
    resync_line_selection();
  }

  // ---- 리댁션 표시 (#207): 세션 상태 — 문서를 바꾸지 않는다. 적용은 MainWindow 가 Command 로 ----
  [[nodiscard]] const std::vector<engine::RedactionMark>& redaction_marks() const noexcept {
    return redaction_marks_;
  }
  void add_redaction_marks(std::vector<engine::RedactionMark> marks);  // 빈 사각형은 버린다
  void set_redaction_marks(
      std::vector<engine::RedactionMark> marks);  // 전부 교체 (적용 뒤 남은 것)
  void clear_redaction_marks();
  [[nodiscard]] int selected_redaction_mark() const noexcept { return selected_mark_; }
  // 그 쪽들의 표시만 지운다 (쪽 회전 — 좌표가 더는 맞지 않는다). 지운 것이 있으면 true
  bool remove_redaction_marks_on(const std::vector<int>& pages);
  // 그 쪽의 표시를 뷰와 같은 규칙으로 그린다 (#395 스냅숏 — 렌더에는 표시가 없다). page_logical =
  // 쪽 전체가 놓이는 사각형, k = 쪽 포인트 → 그릴 단위 배율. 선택 강조 없음
  void paint_redaction_marks_on(QPainter& painter, int page, const QRectF& page_logical,
                                double k) const;
  // 표시 목록이 바뀔 때마다 증가 — 워커 미리보기·모달 대화상자를 거친 뒤 같은 목록인지 확인용
  [[nodiscard]] int redaction_marks_generation() const noexcept { return marks_generation_; }
  void remove_selected_redaction_mark();

  // ---- 폼 채우기 (#51) ----
  [[nodiscard]] const std::vector<engine::FormWidgetInfo>* form_widgets(int page) const;
  // 채울 수 있을 때(권한) 칸을 옅게 강조한다. 클릭 신호는 권한과 무관하게 보낸다 (수신자가 안내)
  void set_form_fillable(bool fillable);
  [[nodiscard]] bool form_fillable() const noexcept { return form_fillable_; }
  // 텍스트 칸 위에 오버레이 편집기를 연다 (열려 있던 편집기는 먼저 확정)
  void open_form_editor(int page, const engine::FormWidgetInfo& widget);
  void commit_form_editor();  // 열려 있으면 확정 (저장·다른 문서 열기·인쇄 전에)
  void cancel_form_editor();
  [[nodiscard]] FormFieldEditor* form_editor() const;
  [[nodiscard]] QRectF page_rect_to_viewport(int page, const onpdf::Rect& r) const;
  // 쪽 사각형 둘레(바깥 6px 고리)에 가장 많은 화면 색 — 편집기 바탕색. 잴 수 없으면 무효 색
  [[nodiscard]] QColor background_around(int page, const onpdf::Rect& target);
  // ---- 문서 위 텍스트 편집기 (#342) ----
  // 편집기를 뷰포트 위에 띄운다 (뷰포트가 Qt 부모로 소유). 열려 있던 것은 버린다(호출자가 먼저
  // 확정)
  void open_inline_editor(InlineTextEditor* editor);
  [[nodiscard]] InlineTextEditor* inline_editor() const;
  // 닫기만 한다 (확정·취소는 MainWindow). 대상이 사라져 뷰가 닫으면 inline_editor_discarded
  void close_inline_editor();
  // 선택 도구로 편집할 수 있는 기존 줄을 두 번 누르면 수정 (#342·#469: 페이지 탭 말고 모든 탭)
  void set_double_click_edits(bool on) { double_click_edits_ = on; }
  [[nodiscard]] bool double_click_edits() const noexcept { return double_click_edits_; }
  // 마지막 수정 요청을 만든 두 번 클릭 자리 (쪽, 쪽 pt). 한 번 읽으면 비운다 — 커서 놓기
  [[nodiscard]] std::optional<std::pair<int, onpdf::Point>> take_edit_click() {
    return std::exchange(edit_click_, std::nullopt);
  }
  // 내용 수정 권한·바쁨에 따라 상자 이동 드래그·커서를 막는다 (선택·정보 표시는 그대로). 썸네일
  // set_editable 과 같은 역할
  void set_text_editable(bool editable);
  // 화살표 이동은 권한만 본다: 바쁜 동안 누른 키는 MainWindow 가 모아 두었다가 실행한다 (#49)
  void set_nudge_enabled(bool enabled) { nudge_enabled_ = enabled; }
  [[nodiscard]] bool text_editable() const noexcept { return text_editable_; }
  // 주석 이동 (#217): 주석 권한·바쁨으로 끌기를 막는다 (선택은 그대로). 화살표는 권한만 — 바쁜 동안
  // 누른 키는 MainWindow 가 모았다가 실행한다
  void set_annotation_movable(bool movable);
  void set_annotation_nudge_enabled(bool enabled) { annotation_nudge_enabled_ = enabled; }
  // 텍스트 상자(#390) 모서리 핸들·Enter 수정: 주석 권한 ∧ 글꼴 ∧ 바쁘지 않음
  void set_freetext_editable(bool editable);
  // 선(#391) 끝점 핸들: 주석 권한 ∧ 저장이 /Subtype 을 쓸 수 있음(서명·qpdf 불가 아님) ∧ 바쁘지 않음
  void set_line_editable(bool editable);
  [[nodiscard]] bool line_editable() const noexcept { return line_editable_; }
  // 도장(#392) 모서리 핸들(비율 고정): 주석 권한 ∧ 바쁘지 않음
  void set_stamp_editable(bool editable);
  [[nodiscard]] bool stamp_editable() const noexcept { return stamp_editable_; }
  // 편집 뒤 그 주석을 다시 고른다 (첫 편집에서 NM 이 붙은 "#index" 주석 — 새 목록이 오면 고른다)
  void reselect_annotation(int page, const std::string& id);

  void set_zoom_mode(ZoomMode mode);
  [[nodiscard]] ZoomMode zoom_mode() const noexcept { return mode_; }
  // 논리 배율(px/pt). anchor 는 뷰포트 논리 좌표; 그 아래 문서 지점이 고정된다
  void set_zoom(double zoom, QPointF anchor_viewport);
  void set_zoom(double zoom);  // 뷰포트 중앙 앵커
  void zoom_in();              // 5% 눈금의 다음 값 (#353)
  void zoom_out();             // 5% 눈금의 앞 값
  [[nodiscard]] static double next_zoom_step(double zoom, int direction);
  [[nodiscard]] double zoom() const noexcept { return zoom_; }
  // 두 쪽 보기 (UX 계획 2단계): 한 줄에 쪽 두 개. 보던 쪽을 유지하고 맞춤 배율을 다시 계산한다
  void set_two_page(bool on);
  // 위쪽에 떠 있는 도구 줄이 가리는 높이 (#330, 논리 px). 문서 위 여백을 그만큼 늘리고 쪽 이동도 그
  // 아래에 맞춘다. 스크롤 값은 그대로라 읽던 자리(reading_position)가 바뀌지 않는다
  void set_top_inset(int inset);
  [[nodiscard]] int top_inset() const noexcept { return top_inset_; }
  // 지우개가 가리키는 주석 (쪽, id)
  [[nodiscard]] const std::optional<std::pair<int, std::string>>& hovered_annotation()
      const noexcept {
    return hovered_annot_;
  }
  [[nodiscard]] bool two_page() const noexcept { return two_page_; }
  // 어두운 종이 (#479): 엔진이 글·바탕만 어둡게 그린다(그림은 원래 색). 화면 타일에서만 — 문서·
  // 인쇄·내보내기는 그대로, 선택·검색·주석 강조도 그대로. 켜고 끌 때 타일을 다시 요청
  void set_dark_paper(bool on);
  [[nodiscard]] bool dark_paper() const noexcept { return dark_paper_; }

  void go_to_page(int page);
  // 쪽 포인트 좌표(좌상단 원점)가 뷰포트 상단에 오도록 스크롤 (링크 /XYZ 이동)
  void scroll_to_page_point(int page, onpdf::Point pt);
  [[nodiscard]] int current_page() const;  // 뷰포트 세로 중앙이 속한 쪽, 문서 없으면 -1
  [[nodiscard]] int page_count() const;

  // ---- 텍스트 선택·링크 ----
  [[nodiscard]] bool has_selection() const noexcept { return !selection_.empty(); }
  // 미로드 쪽은 동기 로드(상한 200쪽). 상한을 넘겨 잘렸으면 *truncated = true
  [[nodiscard]] QString selected_text(bool* truncated = nullptr) const;
  void select_all_on_current_page();
  void clear_selection();
  [[nodiscard]] const view::PageTextIndex* text_index(int page) const;  // 캐시에 있을 때만
  [[nodiscard]] const view::TextSelection& selection() const noexcept { return selection_; }
  // 그 지점이 글자 선택 안인가 / 글자(추출 글자 또는 줄) 위인가 — 받아 둔 쪽만 (오른쪽 클릭, #328)
  [[nodiscard]] bool selection_contains(int page, onpdf::Point pt) const;
  [[nodiscard]] bool has_text_at(int page, onpdf::Point pt) const;

  // ---- 검색 ----
  // 하이라이트할 검색 세션 (비소유). nullptr 이면 검색 하이라이트 없음
  void set_search(const view::SearchSession* search);
  // 사각형(쪽 포인트)이 뷰포트 밖이면 뷰포트 세로 1/3 지점에 오도록 스크롤
  void reveal(int page, const std::vector<onpdf::Rect>& rects);
  // 테스트·도구용: 쪽 포인트 → 뷰포트 논리 좌표 (쪽이 뷰포트 밖이어도 계산)
  [[nodiscard]] QPointF page_point_to_viewport(int page, onpdf::Point pt) const;
  [[nodiscard]] std::optional<std::pair<int, onpdf::Point>> page_point_at(
      QPointF viewport_pos) const;
  // 읽는 위치: 뷰포트 상단 여백 바로 아래의 (쪽, 쪽 포인트). 쪽 사이 간격이면 다음 쪽 맨 위.
  // go_to_page·scroll_to_page_point 직후에는 그 대상 지점이 된다 (목차 현재 항목 판정용)
  [[nodiscard]] std::optional<std::pair<int, onpdf::Point>> reading_position() const;

  // 안 보는 탭 (#485): 끄면 타일 요청을 버리고(스케줄러 교체 — 늦은 타일도 버려진다) 쪽 미리보기
  // 타일만 남기며, 켤 때까지 타일·글·주석을 요청하지 않는다. 켜면 보이는 곳을 다시 요청한다
  void set_active(bool active);
  [[nodiscard]] bool is_active() const noexcept { return active_; }
  // 쪽 미리보기 타일인가 (꺼질 때 남기는 것 — 스케줄러가 쓰는 키와 같은 규칙)
  [[nodiscard]] bool is_preview_key(const view::TileKey& key) const;

  [[nodiscard]] view::TileCache::Stats cache_stats() const { return cache_.stats(); }
  // 타일 캐시 상한 (#129 설정 "고급"). 줄이면 바로 밀어낸다
  void set_cache_limit(std::size_t bytes) { cache_.set_max_bytes(bytes); }
  [[nodiscard]] std::size_t cache_limit() const noexcept { return cache_.max_bytes(); }
  [[nodiscard]] std::vector<view::TileKey> cache_keys() const { return cache_.keys(); }
  // 렌더가 거부된 쪽(kRenderRefused, #121)과 사유 — 쪽 자리에 안내를 그리고 다시 요청하지 않는다
  [[nodiscard]] const std::map<int, QString>& refused_pages() const { return refused_; }
  [[nodiscard]] view::TileScheduler::Stats scheduler_stats() const;
  [[nodiscard]] int pending_visible_tiles() const;

  static constexpr double kMinZoom = 0.25;
  static constexpr double kMaxZoom = 8.0;

 signals:
  void current_page_changed(int page);
  void zoom_changed(double zoom);
  // 보이는 타일이 전부 도착한 최초 시점 (문서마다 한 번). 스크린샷·테스트용
  void first_view_rendered();
  void tiles_changed();  // 타일이 캐시에 들어왔다 (통계 갱신용, 자주 온다)
  void page_refused(int page, const QString& reason);  // 쪽 렌더 거부 (#121, 쪽마다 처음 한 번)
  void tool_changed(onpdf::app::AnnotationTool tool);
  // 지울 선택·그리던 것이 없는데 Esc: 선택 도구로 돌아가자는 요청 (UX 개선 계획 3단계)
  void select_tool_requested();
  void tool_blocked(int page);  // 거부된 쪽에 주석·텍스트·이미지를 넣으려 했다 (#121) — 안내용
  void selection_changed(bool has_selection);
  void text_index_ready(int page);
  void link_activated(const onpdf::view::Link& link);  // 안전 검사 전. 수신자가 is_safe_uri 로 판단
  // 오른쪽 클릭 (UX 계획 4단계, #328). 선택 도구면 누른 주석·텍스트 상자·이미지를 먼저 고르고(빈
  // 곳이면 선택을 풀고) 보낸다. page = -1 은 쪽 밖이거나 키보드 메뉴 키 — pt 를 쓰지 않는다
  void context_menu_requested(const QPoint& global_pos, int page, onpdf::Point pt);
  void link_hovered(const QString& target);  // 빈 문자열 = 호버 해제
  // ---- 주석 (MainWindow 가 Command 로 바꾼다) ----
  void markup_requested(onpdf::engine::AnnotationKind kind, const onpdf::app::MarkupItems& items);
  void note_requested(int page, onpdf::Point pt);  // 쪽 포인트 (쪽 안으로 클램프됨)
  void text_requested(int page,
                      onpdf::Point pt);  // 텍스트 상자 왼쪽 위 (쪽 포인트, 클램프됨) — #45
  void ink_requested(int page, const std::vector<onpdf::Point>& points, onpdf::Rect bbox);
  void shape_requested(int page, onpdf::engine::AnnotationKind kind,
                       onpdf::Rect rect);  // 쪽 포인트, 4pt 이상
  // 텍스트 상자 (#390): 끌어 만든 사각형(클릭이면 기본 크기), 타자기는 (x, y, 0, 0) 왼쪽 위
  void freetext_requested(int page, onpdf::Rect rect, bool typewriter);
  // 선택한 텍스트 상자·도장의 모서리 핸들을 놓았다 (쪽 포인트, 새 사각형 — 도장은 비율 고정)
  void annotation_resize_requested(int page, const QString& id, onpdf::Rect rect);
  // 도장 (#392): 끌어 만든 사각형. 4pt 미만(클릭)이면 (x, y, 0, 0) = 왼쪽 위만
  void stamp_requested(int page, onpdf::Rect rect);
  // 선·화살표 (#391): 끌어 그은 선분 (쪽 포인트, 4pt 이상), arrow 면 화살표 도구
  void line_requested(int page, onpdf::Point from, onpdf::Point to, bool arrow);
  // 선택한 선의 끝점 핸들을 놓았다 (쪽 포인트, 점 전부 — 옮긴 점만 다르다)
  void line_endpoints_requested(int page, const QString& id,
                                const std::vector<onpdf::Point>& points);
  void annotation_selected(bool has, const onpdf::engine::AnnotationInfo& info);
  // 편집 뒤 같은 NM 을 다시 골랐다 (사용자 조작이 아니므로 상태 표시줄 안내를 덮지 않는다)
  void annotation_reselected(const onpdf::engine::AnnotationInfo& info);
  void annotation_delete_requested(int page, const QString& id);
  // 지우개 (#330): 누른 주석 / 누른 자리에 지울 수 없는 것(링크·폼 칸 등)만 있다
  void annotation_erase_requested(int page, const QString& id);
  void erase_refused();
  // 지우개 끌기 (#395): 펜 위에서 시작해 4pt 넘게 끌었다 — path 는 지우개 중심 경로(쪽 포인트),
  // radius_pt 는 반지름. MainWindow 가 edit::erase_ink 로 자른다
  void ink_erase_requested(int page, const QString& id, const std::vector<onpdf::Point>& path,
                           double radius_pt);
  // 스냅숏 (#395): 끌어 고른 영역 (쪽 포인트, 4pt 이상) — MainWindow 가 렌더해 클립보드에
  void snapshot_requested(int page, onpdf::Rect rect);
  // 펜·도형·메모 이동 (#217, 쪽 포인트 Δ): 끌기 / 화살표 키
  void annotation_move_requested(int page, const QString& id, onpdf::Point delta);
  void annotation_nudge_requested(int page, const QString& id, onpdf::Point delta);
  // ---- 텍스트 상자 (#47) ----
  void text_box_selected(bool has, const SelectedTextBox& box);
  void text_box_reselected(const SelectedTextBox& box);  // 편집 뒤 같은 상자를 조용히 다시 골랐다
  void text_move_requested(int page, const std::vector<std::string>& ids,
                           onpdf::Point delta);  // 쪽 포인트
  void text_delete_requested(int page, const QString& box);
  void text_edit_requested(int page, const SelectedTextBox& box);  // 두 번 클릭
  void image_requested(int page, onpdf::Point pt);  // 이미지 도구 클릭 (쪽 포인트, 클램프됨) — #49
  void object_resize_requested(int page, const QString& id, onpdf::Rect before,
                               onpdf::Rect after);  // 이미지 핸들
  void text_width_requested(int page, const QString& box, double left_x,
                            double width);  // 텍스트 상자 폭 핸들
  void object_nudge_requested(int page, const std::vector<std::string>& ids,
                              onpdf::Point delta);  // 화살표 키 (쪽 포인트)
  void
  locked_object_edit_attempted();  // 잠긴 원본 이미지를 옮기거나 지우려 했다 (#57) — 수신자가 안내
  // ---- 기존 텍스트 줄 (#65) ----
  void text_line_selected(bool has, int page, const onpdf::engine::TextLineInfo& info);
  // 문단 수정 (#248): line.paragraph 가 그 문단
  void text_paragraph_edit_requested(int page, const onpdf::engine::TextLineInfo& line);
  void text_line_edit_requested(int page,
                                const onpdf::engine::TextLineInfo& info);  // 두 번 클릭·Enter
  void text_line_delete_requested(int page, const onpdf::engine::TextLineInfo& info);  // Delete
  // 기존 줄·문단 옮기기 (#465, 쪽 포인트 Δ): 끌기 / 화살표 키. id 는 줄 또는 문단("q:…")
  void text_line_move_requested(int page, const QString& id, onpdf::Point delta);
  void text_line_nudge_requested(int page, const QString& id, onpdf::Point delta);
  void annotation_edit_requested(int page, const onpdf::engine::AnnotationInfo& info);
  void form_field_clicked(
      int page, const onpdf::engine::FormWidgetInfo& widget);  // 선택 도구로 칸 클릭 (#51)
  void form_text_committed(int page, const onpdf::engine::FormWidgetInfo& widget,
                           const QString& text);  // 오버레이 확정
  // 문서 교체·쪽 재구성·그 쪽 편집으로 편집 대상이 사라져 편집기를 닫았다 (#342)
  void inline_editor_discarded();
  // ---- 리댁션 (#207) ----
  void redaction_marks_changed(int count);  // 표시 추가·삭제·전부 지움 (문서 교체 포함)

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void scrollContentsBy(int dx, int dy) override;
  void wheelEvent(QWheelEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void keyReleaseEvent(QKeyEvent* event) override;
  void focusOutEvent(QFocusEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  bool viewportEvent(QEvent* event) override;  // 핀치(NativeGesture)는 viewport 로 온다
  bool event(QEvent* event) override;          // DPR 변경

 private:
  [[nodiscard]] double dpr() const;
  [[nodiscard]] onpdf::Rect viewport_doc() const;  // 문서 px
  [[nodiscard]] double horizontal_offset_logical()
      const;        // 문서가 뷰보다 좁을 때 가운데 정렬 오프셋
  void relayout();  // 배율 계산 → 스크롤바 → 스케줄러
  void reset_tiles();  // 타일 캐시·편집 전 타일을 버리고 스케줄러를 새로 만든다
  void reset_scheduler();       // 캐시는 두고 스케줄러만 새로 (걸린 요청·늦은 타일을 버린다)
  void cancel_page_requests();  // 글·주석·상자·줄·폼 요청을 취소한다 (캐시는 그대로)
  [[nodiscard]] std::optional<engine::DarkPaper> dark_paper_colors() const;  // 꺼졌으면 nullopt
  void apply_scale_q(int scale_q);
  void update_scrollbars();
  void schedule_update();
  void paint_page(QPainter& painter, int page, const QRectF& page_logical);
  void on_tile_ready(const view::TileKey& key);
  void emit_page_if_changed();
  // 쪽 이동 명령의 공통 끝: 목표 스크롤 값을 자르고 "이동 고정 쪽" 으로 기억한 뒤 스크롤한다
  void scroll_to_anchored(int page, double value_logical);
  // 드래그 위치 → 글자 위치. 그 쪽 텍스트 인덱스가 아직 없으면 pending 에 쪽 포인트를 보관한다
  view::TextPos drag_position(QPointF viewport_pos,
                              std::optional<std::pair<int, onpdf::Point>>& pending);
  // 인덱스가 도착한 쪽의 보류된 드래그 지점을 실제 글자 위치로 바꾼다
  void resolve_pending_drag(int page, const view::PageTextIndex& index);
  // 보이는 쪽의 선택 사각형이 차지하는 뷰포트 영역 (부분 다시 그리기용)
  [[nodiscard]] QRegion selection_region() const;
  // 텍스트
  void request_text_indexes();
  void on_text_index(int page, int generation, std::shared_ptr<const view::PageTextIndex> index,
                     bool cancelled);
  void paint_selection(QPainter& painter, int page, const QRectF& page_logical);
  void paint_search(QPainter& painter, int page, const QRectF& page_logical);
  void paint_annotations(QPainter& painter, int page,
                         const QRectF& page_logical);  // 선택 테두리·펜 미리보기
  void request_annotations();                          // 텍스트 인덱스와 같은 범위의 쪽 주석 목록
  void on_annotations(int page, int generation,
                      std::shared_ptr<const std::vector<engine::AnnotationInfo>> list,
                      bool cancelled);
  [[nodiscard]] const engine::AnnotationInfo* annotation_at(
      int page, onpdf::Point pt) const;  // 위에 그려진 것 먼저
  // 지울 수 없는 주석(링크·팝업 등)이 그 자리에 있나 (#330)
  [[nodiscard]] bool locked_annotation_at(int page, onpdf::Point pt) const;
  void request_text_boxes();  // 주석과 같은 범위의 텍스트 상자 목록
  void on_text_boxes(int page, int generation,
                     std::shared_ptr<const std::vector<engine::PageObjectInfo>> list,
                     bool cancelled);
  [[nodiscard]] std::string text_box_id_at(
      int page, onpdf::Point pt) const;  // 뒤(위)에 있는 것 먼저. 없으면 빈 문자열
  void select_text_box_internal(int page, const SelectedTextBox& box);         // 선택 + 신호 (#141)
  void select_annotation_internal(int page, const engine::AnnotationInfo& a);  // 다른 선택은 해제
  void select_for_context_menu(QPointF viewport_pos);  // 오른쪽 클릭 선택 규칙 (#328)
  [[nodiscard]] std::optional<SelectedTextBox> text_box_by_id(int page,
                                                              const std::string& box) const;
  void cancel_text_drag();
  [[nodiscard]] onpdf::Point clamp_to_page(int page, onpdf::Point pt) const;
  [[nodiscard]] onpdf::Point page_point_on(
      int page, QPointF viewport_pos) const;  // 특정 쪽 좌표로 투영 (쪽 밖도 음수·초과로)
  void update_page(int page);                 // 그 쪽 영역만 다시 그린다
  [[nodiscard]] view::TextPos position_at(
      QPointF viewport_pos) const;  // 가장 가까운 선택 위치 (쪽 밖은 clamp)
  void update_hover(QPointF viewport_pos);
  void set_selection(view::TextPos anchor, view::TextPos focus);
  void autoscroll_step();

  std::unique_ptr<view::PageLayout> layout_;
  view::TileCache cache_;
  // 편집 전 그림 (#219): invalidate_pages 가 지운 쪽의 타일. 새 타일이 올 때까지 빈 곳을 메우는
  // 대체 그림으로만 그리고(새 타일 위에는 그리지 않는다), 보이는 타일이 다 오거나 쪽이 화면 밖으로
  // 나가면 버린다 — 지우기만 하면 새 타일이 올 때까지 흰 쪽이 깜박인다
  std::unordered_map<int,
                     std::vector<std::pair<view::TileKey, std::shared_ptr<const onpdf::Bitmap>>>>
      stale_tiles_;
  std::unique_ptr<DocumentTileSource> source_;
  std::unique_ptr<view::TileScheduler> scheduler_;
  ZoomMode mode_ = ZoomMode::kFitWidth;
  bool two_page_ = false;
  bool dark_paper_ = false;
  [[nodiscard]] std::unique_ptr<view::PageLayout> make_layout() const;
  double zoom_ = 1.0;
  int last_page_ = -1;
  // 이동 고정 쪽: go_to_page·scroll_to_page_point 직후 스크롤 값이 그대로인 동안 현재 쪽으로 쓴다.
  // 짧은 쪽(명함)이나 문서 끝처럼 뷰포트 중앙이 다른 쪽에 걸려도 사용자가 고른 쪽이 유지된다
  struct NavAnchor {
    int page = 0;
    int scroll = 0;
  };
  std::optional<NavAnchor> nav_anchor_;
  // 텍스트 인덱스가 없는 쪽에서 시작·이동한 드래그 지점 (쪽, 쪽 포인트)
  std::optional<std::pair<int, onpdf::Point>> pending_anchor_;
  std::optional<std::pair<int, onpdf::Point>> pending_focus_;
  bool first_view_pending_ = false;
  bool active_ = true;  // 안 보는 탭이면 거짓 (#485)
  QString placeholder_;
  QTimer resize_timer_;
  std::map<int, QString> refused_;  // 렌더 거부 쪽 → 사유 (#121)
  void on_tile_refused(int page, const QString& reason);

  // 텍스트 인덱스·선택 (메인 스레드 전용)
  engine::DocumentHandle handle_;
  UiDispatcher* dispatcher_ = nullptr;
  int doc_generation_ = 0;
  std::unordered_map<int, std::shared_ptr<const view::PageTextIndex>> text_cache_;
  std::unordered_map<int, engine::TaskHandle> text_requested_;  // 쪽 → 취소 핸들
  view::TextSelection selection_;
  enum class Drag {
    kNone,
    kText,
    kMaybeLink,
    kInk,
    kShape,
    kMoveText,
    kResize,
    kMoveAnnotation,  // 선택한 주석 끌기 (#217) — move_start_pt_·move_delta_ 를 텍스트 상자와 같이
                      // 쓴다
    kMoveLine,          // 고른 기존 줄·문단 끌기 (#465)
    kResizeAnnotation,  // 선택한 텍스트 상자의 모서리 핸들 (#390)
    kLine,              // 선·화살표 긋기 (#391) — shape_page_·anchor_·corner_ 를 쓴다
    kLineEndpoint,      // 선택한 선의 끝점 핸들 (#391)
    kErase,  // 지우개 끌기 (#395): 펜 위에서 시작, ink_page_·ink_points_ 에 지우개 경로를 모은다
    kPan     // 화면 끌기 (#384): 스페이스 + 왼쪽 단추, 휠 단추
  } drag_ = Drag::kNone;
  bool begin_pan(QMouseEvent* event);  // 끌기를 시작했으면 true
  void end_pan();
  bool space_held_ = false;
  Qt::MouseButton pan_button_ = Qt::NoButton;
  QPointF pan_last_;
  bool annotation_movable_ = false;
  bool annotation_nudge_enabled_ = false;
  bool freetext_editable_ = false;
  bool stamp_editable_ = false;  // (#392)
  void cancel_annotation_drag();
  // 텍스트 상자(#390)·도장(#392) 크기 조절: 선택한 주석의 모서리 핸들 0 좌상 · 1 우상 · 2 좌하 ·
  // 3 우하. 도장은 비율을 지킨다
  int annot_resize_handle_ = -1;
  onpdf::Rect annot_resize_preview_{};  // 쪽 포인트
  [[nodiscard]] bool annotation_resizable() const noexcept;
  [[nodiscard]] int annotation_handle_at(QPointF viewport_pos) const;  // 없으면 -1
  [[nodiscard]] onpdf::Rect resized_annotation_rect(onpdf::Point pt) const;
  // 선·화살표 (#391): 선택한 선의 끝점 핸들(점 순서)과 끌기 중인 점 목록
  bool line_editable_ = false;
  int line_handle_ = -1;
  std::vector<onpdf::Point> line_drag_points_;  // 쪽 포인트
  [[nodiscard]] bool line_handles_shown() const noexcept;
  // 끌기·화살표로 옮길 수 있는 주석: 종류 + 말풍선 아님 + 선이면 line_editable_(서명 문서에서 선을
  // 옮기면 set_line 이 /Subtype 재작성을 요구해 증분 저장이 막힌다, #391 리뷰)
  [[nodiscard]] bool can_move_annotation(const engine::AnnotationInfo& info) const noexcept;
  [[nodiscard]] int line_handle_at(QPointF viewport_pos) const;  // 없으면 -1
  // 선 주석이 그 지점에 닿는가: 선분 거리 ≤ max(6px, 굵기/2 + 2pt), 끝 모양이 있는 끝점은 머리 길이
  [[nodiscard]] bool line_hit(const engine::AnnotationInfo& info, onpdf::Point pt) const;
  // 긋는 중인 선분 (Shift 면 45° 단위로 맞춘 끝점)
  [[nodiscard]] onpdf::Point snapped_line_end() const noexcept;
  bool line_snap_ = false;
  // 주석 (메인 스레드 전용)
  AnnotationTool tool_ = AnnotationTool::kSelect;
  std::unordered_map<int, std::shared_ptr<const std::vector<engine::AnnotationInfo>>> annot_cache_;
  std::unordered_map<int, engine::TaskHandle> annot_requested_;
  struct SelectedAnnotation {
    int page = -1;
    engine::AnnotationInfo info;
  };
  std::optional<SelectedAnnotation> selected_annot_;
  int reselect_page_ =
      -1;  // 편집으로 목록이 바뀐 뒤 같은 NM 을 다시 고른다 (속성을 연달아 바꿀 수 있게)
  std::string reselect_id_;
  int ink_page_ = -1;
  std::vector<onpdf::Point> ink_points_;  // 그리는 중인 펜 스트로크 또는 지우개 경로 (쪽 포인트)
  std::string erase_id_;                  // 지우개 끌기(#395)가 시작된 펜의 id
  // 지우개 반지름 (쪽 포인트): 화면 8px, 최소 3pt
  [[nodiscard]] double erase_radius_pt() const;
  // 지우개 끌기로 자를 수 있는 펜: 획에서 (굵기/2 + 화면 4px) 안 (#395). 위에 그려진 것 먼저
  [[nodiscard]] const engine::AnnotationInfo* erasable_ink_at(int page, onpdf::Point pt) const;
  // 지우개가 가리키는 주석 (#330·#395): 획이 있는 펜은 획 거리로, 그 밖은 annotation_at 과
  // 같은 /Rect·선분 판정 — 펜 상자 안 빈 곳은 아무것도 아니다
  [[nodiscard]] const engine::AnnotationInfo* eraser_target_at(int page, onpdf::Point pt) const;
  // 텍스트 상자 (#47)
  struct ObjectCache {
    std::vector<engine::PageObjectInfo> objects;  // 쪽 객체 순서 (z)
    std::vector<engine::TextObjectInfo> texts;    // 텍스트만 (기존 접근자 text_objects 용)
  };
  std::unordered_map<int, std::shared_ptr<const ObjectCache>> text_box_cache_;
  int resize_handle_ =
      -1;  // 이미지: 0 좌상 · 1 우상 · 2 좌하 · 3 우하 / 텍스트 상자: 4 왼쪽 · 5 오른쪽 (#49)
  onpdf::Rect resize_preview_{};                            // 크기 조절 미리보기 (쪽 포인트)
  [[nodiscard]] int handle_at(QPointF viewport_pos) const;  // 선택한 이미지의 핸들 (없으면 -1)
  [[nodiscard]] onpdf::Rect resized_rect(onpdf::Point pt, bool keep_aspect) const;
  std::unordered_map<int, engine::TaskHandle> text_box_requested_;
  // 기존 텍스트 줄 (#65)
  std::unordered_map<int, std::shared_ptr<const std::vector<engine::TextLineInfo>>> line_cache_;
  std::unordered_map<int, engine::TaskHandle> line_requested_;
  std::optional<std::pair<int, std::string>> hovered_line_;   // (쪽, 줄 id)
  std::optional<std::pair<int, std::string>> hovered_annot_;  // 지우개 아래의 주석 (쪽, id)
  int top_inset_ = 0;
  std::optional<SelectedLine> selected_line_;
  bool keep_line_selection_ = false;                    // (#465)
  [[nodiscard]] onpdf::Rect selected_line_box() const;  // 줄 또는 문단 상자
  [[nodiscard]] QString selected_line_id() const;       // 줄 또는 문단 id
  void resync_line_selection();  // 줄 목록에서 같은 id 를 다시 찾는다 (없으면 선택 해제)
  void start_line_drag(int page, QPointF viewport_pos);  // 이미 고른 줄을 눌렀다
  void shift_selected_line(onpdf::Point delta);
  [[nodiscard]] onpdf::Point clamp_line_delta(onpdf::Point delta) const;
  QTimer line_edit_timer_;  // 문단에 속한 줄의 두 번 클릭 수정은 세 번째 클릭을 기다린다 (#248)
  void request_text_lines();
  void on_text_lines(int page, int generation,
                     std::shared_ptr<const std::vector<engine::TextLineInfo>> list, bool cancelled);
  [[nodiscard]] const engine::TextLineInfo* text_line_at(int page, onpdf::Point pt) const;
  std::optional<SelectedTextBox> selected_text_;
  bool text_editable_ = false;
  bool nudge_enabled_ = false;
  bool original_images_editable_ = true;  // (#463)
  [[nodiscard]] bool covers_page(const SelectedObject& object) const;
  int reselect_text_page_ = -1;
  std::string reselect_text_box_;
  bool reselect_announce_ =
      false;  // select_after_refresh: 조용한 재선택이 아니라 새 선택으로 알린다 (상태 표시줄)
  onpdf::Point move_start_pt_{};  // 이동 드래그 시작점 (쪽 포인트)
  onpdf::Point move_delta_{};
  int shape_page_ = -1;  // 그리는 중인 도형·리댁션 사각형 (쪽 포인트)
  onpdf::Point shape_anchor_{}, shape_corner_{};
  [[nodiscard]] onpdf::Rect shape_rect() const noexcept;
  void cancel_shape_drag();
  // 리댁션 표시 (#207)
  std::vector<engine::RedactionMark> redaction_marks_;
  int selected_mark_ = -1;  // redaction_marks_ index (리댁션 도구에서만)
  int marks_generation_ = 0;
  [[nodiscard]] int redaction_mark_at(int page, onpdf::Point pt) const;  // 위(뒤)에 있는 것 먼저
  void select_redaction_mark(int index);
  void paint_redaction_marks(QPainter& painter, int page, const QRectF& page_logical);
  QPointF press_pos_;
  std::optional<view::Link> pressed_link_;
  QString hovered_target_;
  QTimer autoscroll_timer_;
  QPointF last_drag_pos_;
  QElapsedTimer click_timer_;
  int click_count_ = 0;

  // 폼 (#51): 보이는 쪽 ±1 위젯 스냅샷, 오버레이 편집기, Tab 이동 대상
  void request_form_widgets();
  void on_form_widgets(int page, int generation,
                       std::shared_ptr<const std::vector<engine::FormWidgetInfo>> list,
                       bool cancelled);
  [[nodiscard]] const engine::FormWidgetInfo* widget_at(int page, onpdf::Point pt) const;
  void paint_form(QPainter& painter, int page, const QRectF& page_logical);
  void place_form_editor();
  void place_inline_editor();
  void discard_inline_editor();  // 대상이 사라졌다: 닫고 알린다
  void on_form_editor_done(bool commit, int advance);
  void go_to_adjacent_text_widget(int page, const engine::FieldRef& from, bool backward);
  void open_pending_form_editor();
  std::unordered_map<int, std::shared_ptr<const std::vector<engine::FormWidgetInfo>>> form_cache_;
  std::unordered_map<int, engine::TaskHandle> form_requested_;
  bool form_fillable_ = false;
  QPointer<FormFieldEditor> form_editor_;
  QPointer<InlineTextEditor> inline_editor_;  // (#342)
  bool double_click_edits_ = false;
  std::optional<std::pair<int, onpdf::Point>> edit_click_;
  struct PendingFormOpen {
    int page = -1;
    bool backward = false;  // 그 쪽의 마지막(true)·첫(false) 텍스트 칸
  };
  std::optional<PendingFormOpen> pending_form_open_;
  QPointF last_click_pos_;
  static constexpr int kTextKeepPages = 5;
  const view::SearchSession* search_ = nullptr;
};

}  // namespace onpdf::app

#include "document_view.h"

#include "onpdf/core/font_style.h"
#include "onpdf/core/view/tile.h"
#include "onpdf/edit/ink_erase.h"
#include "onpdf/edit/line_appearance.h"

#include "design/components.h"
#include "design/theme.h"
#include "document_tile_source.h"
#include "form_field_editor.h"
#include "inline_text_editor.h"
#include "qt_image.h"
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFont>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QResizeEvent>
#include <QScrollBar>
#include <QToolTip>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace onpdf::app {

namespace {
constexpr int kSingleStep = 40;
constexpr double kMoveThresholdPt = 4.0;  // 이보다 짧은 드래그는 이동이 아니다
constexpr double kLinkClickSlop = 4.0;    // 이 거리(논리 px) 미만 이동이면 클릭
constexpr int kMultiClickMs = 500;
constexpr int kAutoscrollMs = 30;
constexpr int kMaxCopyPages = 200;
constexpr double kLineHandlePx = 6.0;  // 선 끝점 핸들의 반지름 (논리 px, #391)

// 점에서 선분 ab 까지의 거리 (쪽 포인트)
double distance_to_segment(onpdf::Point p, onpdf::Point a, onpdf::Point b) {
  const double dx = b.x - a.x, dy = b.y - a.y;
  const double len2 = dx * dx + dy * dy;
  double t = len2 > 0.0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2 : 0.0;
  t = std::clamp(t, 0.0, 1.0);
  return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

double distance_to_polyline(onpdf::Point p, const std::vector<onpdf::Point>& points) {
  if (points.empty()) return std::numeric_limits<double>::infinity();
  if (points.size() == 1) return std::hypot(p.x - points[0].x, p.y - points[0].y);
  double best = std::numeric_limits<double>::infinity();
  for (std::size_t i = 1; i < points.size(); ++i)
    best = std::min(best, distance_to_segment(p, points[i - 1], points[i]));
  return best;
}

// 끝점을 시작점 기준 45° 단위로 맞춘다 (Shift 긋기, #391). 길이는 그대로
onpdf::Point snap_to_45(onpdf::Point from, onpdf::Point to) {
  const double dx = to.x - from.x, dy = to.y - from.y;
  const double len = std::hypot(dx, dy);
  if (len <= 0.0) return to;
  const double step = std::numbers::pi / 4.0;
  const double angle = std::round(std::atan2(dy, dx) / step) * step;
  return {from.x + len * std::cos(angle), from.y + len * std::sin(angle)};
}

QPolygonF to_polygon(const std::vector<onpdf::Point>& points, const QRectF& page_logical,
                     double k, onpdf::Point delta = {}) {
  QPolygonF poly;
  for (const onpdf::Point& p : points)
    poly << QPointF(page_logical.x() + (p.x + delta.x) * k, page_logical.y() + (p.y + delta.y) * k);
  return poly;
}
}  // namespace

DocumentView::DocumentView(QWidget* parent) : QAbstractScrollArea(parent) {
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  verticalScrollBar()->setSingleStep(kSingleStep);
  horizontalScrollBar()->setSingleStep(kSingleStep);
  viewport()->setAutoFillBackground(false);
  setFocusPolicy(Qt::StrongFocus);
  resize_timer_.setSingleShot(true);
  resize_timer_.setInterval(100);
  connect(&resize_timer_, &QTimer::timeout, this, &DocumentView::relayout);
  line_edit_timer_.setSingleShot(true);
  line_edit_timer_.setInterval(kMultiClickMs);
  connect(&line_edit_timer_, &QTimer::timeout, this, [this] {
    if (selected_line_ && !selected_line_->paragraph)
      emit text_line_edit_requested(selected_line_->page, selected_line_->info);
  });
  autoscroll_timer_.setInterval(kAutoscrollMs);
  connect(&autoscroll_timer_, &QTimer::timeout, this, &DocumentView::autoscroll_step);
  viewport()->setMouseTracking(true);
}

DocumentView::~DocumentView() = default;

// ---------------------------------------------------------------- 문서

void DocumentView::set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher) {
  // 이전 스케줄러 소멸 → in-flight 취소, 늦은 콜백은 weak_ptr 로 무시
  scheduler_.reset();
  source_.reset();
  cache_.clear();
  stale_tiles_.clear();
  ++doc_generation_;
  handle_ = handle;
  dispatcher_ = &dispatcher;
  text_cache_.clear();
  for (auto& [page, h] : text_requested_) h.cancel();
  text_requested_.clear();
  annot_cache_.clear();
  for (auto& [page, h] : annot_requested_) h.cancel();
  annot_requested_.clear();
  selected_annot_.reset();
  reselect_page_ = -1;
  reselect_id_.clear();
  text_box_cache_.clear();
  for (auto& [page, h] : text_box_requested_) h.cancel();
  text_box_requested_.clear();
  line_cache_.clear();
  for (auto& [page, h] : line_requested_) h.cancel();
  line_requested_.clear();
  hovered_line_.reset();
  hovered_annot_.reset();
  selected_line_.reset();
  selected_text_.reset();
  reselect_text_page_ = -1;
  reselect_text_box_.clear();
  form_cache_.clear();
  for (auto& [page, h] : form_requested_) h.cancel();
  form_requested_.clear();
  cancel_form_editor();
  discard_inline_editor();
  pending_form_open_.reset();
  ink_points_.clear();
  ink_page_ = -1;
  clear_redaction_marks();
  clear_selection();
  pressed_link_.reset();
  drag_ = Drag::kNone;
  // 스크롤바는 스케줄러를 만들기 전에 초기화한다 (setValue 가 scrollContentsBy → 요청을 일으키므로)
  verticalScrollBar()->setValue(0);
  horizontalScrollBar()->setValue(0);
  layout_ = make_layout();
  source_ = std::make_unique<DocumentTileSource>(handle, dispatcher, this);
  source_->set_on_refused(
      [this](int page, const QString& reason) { on_tile_refused(page, reason); });
  source_->set_dark_paper(dark_paper_colors());
  refused_.clear();
  scheduler_ = std::make_unique<view::TileScheduler>(*source_, cache_);
  scheduler_->set_layout(layout_.get());
  scheduler_->set_on_tile([this](const view::TileKey& key) { on_tile_ready(key); });
  placeholder_.clear();
  last_page_ = -1;
  nav_anchor_.reset();
  first_view_pending_ = true;
  relayout();
  emit_page_if_changed();
}

void DocumentView::invalidate_pages(const std::vector<int>& pages, bool sizes_changed) {
  for (int p : pages) refused_.erase(p);  // 편집 뒤 다시 요청해 판정을 새로 받는다 (#121)
  if (!layout_ || !source_) return;
  // 진행 중인 텍스트 추출은 이전 모양 기준이다: 세대를 올려 늦은 결과를 버리고, 보이는 쪽은 다시
  // 요청한다. 주석·상자·줄·폼 칸도 편집하지 않은 쪽까지 전부 — 옛 세대 결과는 요청 표시를 지우지
  // 않고 버려지므로, 남겨 두면 그 쪽은 멀어질 때까지 다시 요청되지 않는다 (#432)
  ++doc_generation_;
  cancel_page_requests();
  bool selection_hit = false;
  for (int page : pages) {
    // 새 타일이 올 때까지 옛 그림을 대체 그림으로 남긴다 (#219). 크기가 바뀐 쪽(회전)은 모양이
    // 맞지 않아 버린다. 같은 키는 새 것으로 (연달아 편집해도 쌓이지 않는다)
    if (sizes_changed) {
      stale_tiles_.erase(page);
    } else {
      auto& stale = stale_tiles_[page];
      for (auto& tile : cache_.tiles_for_page(page)) {
        std::erase_if(stale, [&](const auto& s) { return s.first == tile.first; });
        stale.push_back(std::move(tile));
      }
      if (stale.empty()) stale_tiles_.erase(page);
    }
    cache_.remove_page(page);
    text_cache_.erase(page);
    annot_cache_.erase(page);
    text_box_cache_.erase(page);
    line_cache_.erase(page);
    // 그 쪽의 줄 id·상자가 바뀌었다: 열린 편집기의 대상은 더 없다 (#342)
    if (inline_editor_ && inline_editor_->page() == page) discard_inline_editor();
    if (hovered_line_ && hovered_line_->first == page) hovered_line_.reset();
    // "#index" 주석은 지운 뒤 번호가 당겨져 다른 주석을 가리킨다
    if (hovered_annot_ && hovered_annot_->first == page) hovered_annot_.reset();
    if (selected_line_ &&
        selected_line_->page ==
            page) {  // 편집 뒤 줄 id 가 바뀐다 → 해제 (새 상자는 select_after_refresh 로)
      // 옮기기만 한 줄은 id 가 그대로다: 새 목록이 오면 on_text_lines 가 맞춘다 (#465)
      if (!std::exchange(keep_line_selection_, false)) {
        selected_line_.reset();
        emit text_line_selected(false, page, engine::TextLineInfo{});
      }
    }
    form_cache_.erase(page);  // 값·외형이 바뀌었다 (열린 편집기는 칸 위치만 쓰므로 그대로)
    if (selected_text_ && selected_text_->page == page) {  // 편집 뒤 같은 상자를 조용히 다시 고른다
      reselect_text_page_ = page;
      reselect_text_box_ = selected_text_->box;
      selected_text_.reset();
    }
    if (selected_annot_ && selected_annot_->page == page) {
      // NM 이 있는 주석은 새 목록이 오면 조용히 다시 고른다 (두께 → 불투명도처럼 연달아 바꿀 수
      // 있게; 안내 문구를 지우지 않게 해제 신호는 내지 않는다). "#index" 는 밀릴 수 있어 해제
      const std::string id = selected_annot_->info.id;
      if (!id.empty() && id.front() != '#') {
        selected_annot_.reset();
        reselect_page_ = page;
        reselect_id_ = id;
      } else {
        clear_annotation_selection();
      }
    }
    if (!selection_.empty() && page >= selection_.start().page && page <= selection_.end().page)
      selection_hit = true;
  }
  if (selection_hit) clear_selection();
  pending_anchor_.reset();
  pending_focus_.reset();
  nav_anchor_.reset();
  // 이전 스케줄러를 버리면 대기 요청은 취소되고, 이미 렌더 중인 결과는 weak_ptr 로 무시된다
  reset_scheduler();
  if (sizes_changed) {
    // 보던 쪽과 그 안의 위치(비율)를 기억해 새 레이아웃에서 복원한다
    const int page = std::max(0, current_page());
    const onpdf::Rect old_rect = layout_->page_rect(page);
    const double fraction = (viewport_doc().y - old_rect.y) / std::max(1.0, old_rect.h);
    const int scale_q = layout_->scale_q();
    layout_ = make_layout();
    layout_->set_scale_q(scale_q);
    scheduler_->set_layout(layout_.get());
    relayout();  // 맞춤 배율 재계산 (가장 넓은 쪽이 바뀌었을 수 있다)
    const onpdf::Rect rect = layout_->page_rect(page);
    verticalScrollBar()->setValue(
        static_cast<int>(std::lround((rect.y + fraction * rect.h) / dpr())));
  } else {
    scheduler_->set_layout(layout_.get());
  }
  schedule_update();
  request_text_indexes();  // 보이는 쪽 ±1 의 주석 목록도 다시 요청한다
  // 재선택은 지금 요청된 쪽에서만: 보이지 않는 쪽이면 한참 뒤 스크롤할 때 갑자기 선택이 생기지 않게
  // 포기한다
  if (reselect_page_ >= 0 && !annot_requested_.contains(reselect_page_)) {
    reselect_page_ = -1;
    reselect_id_.clear();
    emit annotation_selected(false, engine::AnnotationInfo{});
  }
  if (reselect_text_page_ >= 0 && !text_box_requested_.contains(reselect_text_page_)) {
    reselect_text_page_ = -1;
    reselect_text_box_.clear();
    emit text_box_selected(false, SelectedTextBox{});
  }
  viewport()->update();
}

void DocumentView::rebuild_pages(int keep_page) {
  refused_.clear();  // 쪽 번호가 바뀐다 — 다시 요청하면 엔진이 재배치된 판정으로 답한다 (#121)
  if (!layout_ || !source_) return;
  ++doc_generation_;  // 진행 중인 텍스트 추출·타일은 옛 쪽 번호 기준이다
  for (auto& [page, task] : text_requested_) task.cancel();
  text_requested_.clear();
  text_cache_.clear();
  annot_cache_.clear();
  for (auto& [page, task] : annot_requested_) task.cancel();
  annot_requested_.clear();
  clear_annotation_selection();
  hovered_annot_.reset();
  form_cache_.clear();  // 쪽 번호가 바뀌었다
  for (auto& [page, task] : form_requested_) task.cancel();
  form_requested_.clear();
  cancel_form_editor();
  discard_inline_editor();
  pending_form_open_.reset();
  ink_points_.clear();
  ink_page_ = -1;
  clear_redaction_marks();  // 쪽 번호가 바뀐다 — 수신자(MainWindow)가 안내한다 (#207)
  clear_selection();
  pending_anchor_.reset();
  pending_focus_.reset();
  nav_anchor_.reset();
  pressed_link_.reset();
  drag_ = Drag::kNone;
  const int scale_q = layout_->scale_q();
  layout_ = make_layout();
  layout_->set_scale_q(scale_q);
  reset_tiles();
  relayout();
  const int count = layout_->page_count();
  if (count > 0) go_to_page(std::clamp(keep_page, 0, count - 1));
  last_page_ = -1;  // 같은 번호라도 다른 쪽일 수 있다: 쪽 번호·썸네일 강조를 다시 맞춘다
  emit_page_if_changed();
  schedule_update();
  request_text_indexes();
  viewport()->update();
}

void DocumentView::clear_document(const QString& placeholder) {
  scheduler_.reset();
  source_.reset();
  form_cache_.clear();
  for (auto& [page, h] : form_requested_) h.cancel();
  form_requested_.clear();
  cancel_form_editor();
  discard_inline_editor();
  pending_form_open_.reset();
  annot_cache_.clear();
  for (auto& [page, h] : annot_requested_) h.cancel();
  annot_requested_.clear();
  selected_annot_.reset();
  reselect_page_ = -1;
  reselect_id_.clear();
  text_box_cache_.clear();
  for (auto& [page, h] : text_box_requested_) h.cancel();
  text_box_requested_.clear();
  line_cache_.clear();
  for (auto& [page, h] : line_requested_) h.cancel();
  line_requested_.clear();
  hovered_line_.reset();
  hovered_annot_.reset();
  selected_line_.reset();
  selected_text_.reset();
  reselect_text_page_ = -1;
  reselect_text_box_.clear();
  line_cache_.clear();
  for (auto& [page, h] : line_requested_) h.cancel();
  line_requested_.clear();
  hovered_line_.reset();
  hovered_annot_.reset();
  selected_line_.reset();
  ink_points_.clear();
  ink_page_ = -1;
  cancel_shape_drag();
  clear_redaction_marks();
  layout_.reset();
  cache_.clear();
  stale_tiles_.clear();
  ++doc_generation_;
  handle_ = engine::DocumentHandle{};
  text_cache_.clear();
  for (auto& [page, h] : text_requested_) h.cancel();
  text_requested_.clear();
  clear_selection();
  pressed_link_.reset();
  drag_ = Drag::kNone;
  autoscroll_timer_.stop();
  placeholder_ = placeholder;
  last_page_ = -1;
  nav_anchor_.reset();
  first_view_pending_ = false;
  update_scrollbars();
  viewport()->update();
}

// ---------------------------------------------------------------- 배율

std::unique_ptr<view::PageLayout> DocumentView::make_layout() const {
  view::LayoutOptions options;
  options.columns = two_page_ ? 2 : 1;
  auto layout = std::make_unique<view::PageLayout>(handle_.info().page_sizes, options);
  layout->set_top_inset(top_inset_ * dpr());
  return layout;
}

void DocumentView::set_top_inset(int inset) {
  if (top_inset_ == inset) return;
  top_inset_ = inset;
  if (!layout_) return;
  layout_->set_top_inset(top_inset_ * dpr());
  if (mode_ == ZoomMode::kFitPage) {
    const int page = std::max(0, current_page());
    relayout();  // 남은 높이에 다시 맞춘다
    go_to_page(page);
    return;
  }
  update_scrollbars();
  schedule_update();
  viewport()->update();
}

void DocumentView::set_two_page(bool on) {
  if (two_page_ == on) return;
  two_page_ = on;
  if (!layout_ || !scheduler_) return;  // 다음 문서부터 (set_document 가 make_layout 을 부른다)
  const int page = std::max(0, current_page());
  const int scale_q = layout_->scale_q();
  layout_ = make_layout();
  layout_->set_scale_q(scale_q);
  scheduler_->set_layout(layout_.get());
  relayout();  // 맞춤 배율은 줄 폭 기준으로 다시
  go_to_page(page);
}

void DocumentView::reset_tiles() {
  // 타일을 모두 버리고 스케줄러를 새로 만든다 — 옛 스케줄러에 걸린 늦은 타일(옛 모양·옛 색)은
  // 스케줄러의 weak_ptr 가 죽어 버려진다 (#219)
  cache_.clear();
  stale_tiles_.clear();
  reset_scheduler();
}

void DocumentView::reset_scheduler() {
  if (!source_) return;
  scheduler_ = std::make_unique<view::TileScheduler>(*source_, cache_);
  scheduler_->set_on_tile([this](const view::TileKey& key) { on_tile_ready(key); });
  scheduler_->set_layout(layout_.get());
}

void DocumentView::cancel_page_requests() {
  for (auto& [page, task] : text_requested_) task.cancel();
  text_requested_.clear();
  for (auto& [page, task] : annot_requested_) task.cancel();
  annot_requested_.clear();
  for (auto& [page, task] : text_box_requested_) task.cancel();
  text_box_requested_.clear();
  for (auto& [page, task] : line_requested_) task.cancel();
  line_requested_.clear();
  for (auto& [page, task] : form_requested_) task.cancel();
  form_requested_.clear();
}

bool DocumentView::is_preview_key(const view::TileKey& key) const {
  if (!layout_ || key.page < 0 || key.page >= layout_->page_count()) return false;
  if (key.tx != 0 || key.ty != 0) return false;
  return key.scale_q ==
         view::preview_scale_q_for(layout_->page_size_pt(key.page),
                                   view::SchedulerOptions{}.preview_scale_q);
}

void DocumentView::set_active(bool active) {
  if (active_ == active) return;
  active_ = active;
  if (active) {
    schedule_update();  // 보이는 곳을 다시 요청한다 (미리보기는 남아 바로 보인다)
    return;
  }
  // 안 보는 탭: 메모리는 쪽 미리보기만. 스케줄러를 바꿔야 워커·자식에서 이미 끝난 타일도 버려진다
  // (cancel_all 만 하면 늦은 결과가 캐시에 들어간다)
  if (scheduler_) reset_scheduler();
  cache_.retain_if([this](const view::TileKey& key) { return is_preview_key(key); });
  stale_tiles_.clear();
  cancel_page_requests();  // 글·주석 캐시는 이미 주변 쪽만 — 돌아오면 바로 쓴다
  autoscroll_timer_.stop();
}

std::optional<engine::DarkPaper> DocumentView::dark_paper_colors() const {
  if (!dark_paper_) return std::nullopt;
  const auto argb = [](const design::Rgba& c) {
    return 0xFF000000u | (std::uint32_t{c.r} << 16) | (std::uint32_t{c.g} << 8) | c.b;
  };
  const design::ColorRoles& colors = design::current().colors;
  return engine::DarkPaper{argb(colors.dark_page), argb(colors.dark_page_text)};
}

void DocumentView::set_dark_paper(bool on) {
  if (dark_paper_ == on) return;
  dark_paper_ = on;
  // 엔진이 색을 바꿔 그린다 (#479): 그림은 원래 색, 글·바탕만. 다른 색의 타일을 섞지 않게 다시 요청
  if (source_ && layout_) {
    source_->set_dark_paper(dark_paper_colors());
    reset_tiles();
    schedule_update();
  }
  viewport()->update();
}

void DocumentView::set_zoom_mode(ZoomMode mode) {
  mode_ = mode;
  relayout();
}

void DocumentView::set_zoom(double zoom) {
  set_zoom(zoom, QPointF(viewport()->width() / 2.0, viewport()->height() / 2.0));
}

void DocumentView::set_zoom(double zoom, QPointF anchor_viewport) {
  zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
  mode_ = ZoomMode::kCustom;
  if (!layout_) {
    zoom_ = zoom;
    return;
  }
  // 앵커 아래 문서 지점을 (쪽, 쪽 내 비율) 로 기록
  const double d = dpr();
  const onpdf::Rect vp = viewport_doc();
  // 문서가 뷰보다 좁으면 가운데 정렬 오프셋만큼 뷰 x 와 문서 x 가 어긋난다
  const double hoff_before = horizontal_offset_logical();
  const onpdf::Point doc_before{vp.x + (anchor_viewport.x() - hoff_before) * d,
                                vp.y + anchor_viewport.y() * d};
  const int page = layout_->page_at(doc_before);
  const onpdf::Rect r0 = layout_->page_rect(page);
  const double fx = (doc_before.x - r0.x) / std::max(1.0, r0.w);
  const double fy = (doc_before.y - r0.y) / std::max(1.0, r0.h);

  zoom_ = zoom;
  apply_scale_q(view::quantize_scale(zoom_ * d));

  const onpdf::Rect r1 = layout_->page_rect(page);
  const onpdf::Point doc_after{r1.x + fx * r1.w, r1.y + fy * r1.h};
  verticalScrollBar()->setValue(
      static_cast<int>(std::lround(doc_after.y / d - anchor_viewport.y())));
  horizontalScrollBar()->setValue(static_cast<int>(
      std::lround(doc_after.x / d - (anchor_viewport.x() - horizontal_offset_logical()))));
  schedule_update();
  viewport()->update();
  emit zoom_changed(zoom_);
}

// −/+ (#353): 지금 배율에 곱하지 않고 5% 단위 눈금의 다음·앞 값으로 (100 → 105 → 110, 맞춤 배율
// 103% → 105 / 100). 핀치·Ctrl+휠은 그대로 연속 배율
double DocumentView::next_zoom_step(double zoom, int direction) {
  constexpr double kStep = 0.05;
  constexpr double kEps = 1e-6;
  const double steps = zoom / kStep;
  const double next = direction > 0 ? (std::floor(steps + kEps) + 1.0) * kStep
                                    : (std::ceil(steps - kEps) - 1.0) * kStep;
  return std::clamp(next, kMinZoom, kMaxZoom);
}

void DocumentView::zoom_in() {
  set_zoom(next_zoom_step(zoom_, +1));
}
void DocumentView::zoom_out() {
  set_zoom(next_zoom_step(zoom_, -1));
}

// ---------------------------------------------------------------- 쪽 이동

void DocumentView::go_to_page(int page) {
  if (!layout_ || layout_->page_count() == 0) return;
  page = std::clamp(page, 0, layout_->page_count() - 1);
  const onpdf::Rect r = layout_->page_rect(page);
  scroll_to_anchored(page, (r.y - layout_->top_margin()) / dpr());
}

void DocumentView::scroll_to_anchored(int page, double value_logical) {
  QScrollBar* bar = verticalScrollBar();
  const int value =
      std::clamp(static_cast<int>(std::lround(value_logical)), bar->minimum(), bar->maximum());
  nav_anchor_ =
      NavAnchor{page, value};  // 스크롤 전에 둬야 이번 이동의 쪽 변경 신호가 이 쪽을 알린다
  if (bar->value() != value) bar->setValue(value);  // → scrollContentsBy → emit_page_if_changed
  emit_page_if_changed();
}

int DocumentView::current_page() const {
  if (!layout_ || layout_->page_count() == 0) return -1;
  if (nav_anchor_ && nav_anchor_->scroll == verticalScrollBar()->value() &&
      nav_anchor_->page < layout_->page_count()) {
    return nav_anchor_->page;
  }
  const onpdf::Rect vp = viewport_doc();
  return layout_->page_at(vp.y + vp.h / 2.0);
}

int DocumentView::page_count() const {
  return layout_ ? layout_->page_count() : 0;
}

view::TileScheduler::Stats DocumentView::scheduler_stats() const {
  return scheduler_ ? scheduler_->stats() : view::TileScheduler::Stats{};
}

int DocumentView::pending_visible_tiles() const {
  return scheduler_ ? scheduler_->pending_visible() : 0;
}

// ---------------------------------------------------------------- 레이아웃

double DocumentView::dpr() const {
  return viewport()->devicePixelRatioF();
}

onpdf::Rect DocumentView::viewport_doc() const {
  const double d = dpr();
  return {horizontalScrollBar()->value() * d, verticalScrollBar()->value() * d,
          viewport()->width() * d, viewport()->height() * d};
}

double DocumentView::horizontal_offset_logical() const {
  if (!layout_) return 0.0;
  const double doc_w = layout_->document_width() / dpr();
  return doc_w < viewport()->width() ? std::floor((viewport()->width() - doc_w) / 2.0) : 0.0;
}

void DocumentView::relayout() {
  if (!layout_) {
    update_scrollbars();
    viewport()->update();
    return;
  }
  const double d = dpr();
  layout_->set_top_inset(top_inset_ * d);  // 화면 배율이 바뀌었을 수 있다
  int scale_q = layout_->scale_q();
  switch (mode_) {
    case ZoomMode::kFitWidth:
      scale_q = layout_->fit_width_scale_q(viewport()->width() * d);
      break;
    case ZoomMode::kFitPage: {
      const int page = std::max(0, current_page());
      scale_q = layout_->fit_page_scale_q(viewport()->width() * d, viewport()->height() * d, page);
      break;
    }
    case ZoomMode::kCustom:
      scale_q = view::quantize_scale(zoom_ * d);
      break;
  }
  const double min_q = kMinZoom * d * view::kScaleQuantum;
  const double max_q = kMaxZoom * d * view::kScaleQuantum;
  scale_q = static_cast<int>(std::clamp<double>(scale_q, min_q, max_q));
  zoom_ = view::dequantize_scale(scale_q) / d;

  // 현재 쪽의 상단을 유지하며 배율 적용
  const bool at_top = verticalScrollBar()->value() == 0;
  const int page = std::max(0, current_page());
  const double top_fraction = [&] {
    const onpdf::Rect r = layout_->page_rect(page);
    return (viewport_doc().y - r.y) / std::max(1.0, r.h);
  }();
  apply_scale_q(scale_q);
  const onpdf::Rect r1 = layout_->page_rect(page);
  // 문서 맨 위에 있었으면 그대로 맨 위: 여백은 배율을 따라 줄지 않아 비율로 옮기면 몇 px 밀린다
  verticalScrollBar()->setValue(
      at_top ? 0 : static_cast<int>(std::lround((r1.y + top_fraction * r1.h) / d)));
  schedule_update();
  viewport()->update();
  emit zoom_changed(zoom_);
}

void DocumentView::apply_scale_q(int scale_q) {
  if (layout_->scale_q() != scale_q) {
    layout_->set_scale_q(scale_q);
    scheduler_->set_layout(layout_.get());  // 실패 집합 초기화
    // 배율이 바뀌면 같은 스크롤 값이라도 보이는 내용이 달라진다 → 이동 고정 쪽 해제
    nav_anchor_.reset();
  }
  update_scrollbars();
}

void DocumentView::update_scrollbars() {
  if (!layout_) {
    verticalScrollBar()->setRange(0, 0);
    horizontalScrollBar()->setRange(0, 0);
    return;
  }
  const double d = dpr();
  const int doc_h = static_cast<int>(std::ceil(layout_->total_height() / d));
  const int doc_w = static_cast<int>(std::ceil(layout_->document_width() / d));
  verticalScrollBar()->setRange(0, std::max(0, doc_h - viewport()->height()));
  verticalScrollBar()->setPageStep(viewport()->height());
  horizontalScrollBar()->setRange(0, std::max(0, doc_w - viewport()->width()));
  horizontalScrollBar()->setPageStep(viewport()->width());
}

void DocumentView::schedule_update() {
  if (!scheduler_ || !active_) return;  // 안 보는 탭은 요청하지 않는다 (#485)
  if (!stale_tiles_.empty() && layout_) {  // 화면 밖으로 나간 쪽의 편집 전 그림은 버린다 (#219)
    const std::vector<int> visible = layout_->pages_in(viewport_doc());
    std::erase_if(stale_tiles_, [&](const auto& entry) {
      return std::find(visible.begin(), visible.end(), entry.first) == visible.end();
    });
  }
  scheduler_->update(viewport_doc());
  request_text_indexes();
  place_form_editor();  // 스크롤·확대·크기 변경 때 칸을 따라간다
  place_inline_editor();
  if (first_view_pending_ && scheduler_->pending_visible() == 0) {
    first_view_pending_ = false;
    emit first_view_rendered();
  }
}

void DocumentView::on_tile_refused(int page, const QString& reason) {
  if (!layout_ || refused_.contains(page)) return;
  refused_.emplace(page, reason);
  const double d = dpr();
  const onpdf::Rect rect = layout_->page_rect(page);
  const QRectF logical(horizontal_offset_logical() + rect.x / d - horizontalScrollBar()->value(),
                       rect.y / d - verticalScrollBar()->value(), rect.w / d, rect.h / d);
  const int shadow = design::page_shadow_extent();
  viewport()->update(logical.toAlignedRect().adjusted(-shadow, -shadow, shadow, shadow));
  emit page_refused(page, reason);
}

void DocumentView::on_tile_ready(const view::TileKey& key) {
  if (!layout_) return;
  const double d = dpr();
  const onpdf::Rect page = layout_->page_rect(key.page);
  // 어떤 배율의 타일이든 현재 배율 기준 쪽 사각형 전체를 다시 그리면 충분히 싸다(쪽은 뷰포트와
  // 교차하는 것만)
  const QRectF logical(horizontal_offset_logical() + page.x / d - horizontalScrollBar()->value(),
                       page.y / d - verticalScrollBar()->value(), page.w / d, page.h / d);
  const int shadow = design::page_shadow_extent();
  viewport()->update(logical.toAlignedRect().adjusted(-shadow, -shadow, shadow, shadow));
  emit tiles_changed();
  if (first_view_pending_ && scheduler_ && scheduler_->pending_visible() == 0) {
    first_view_pending_ = false;
    emit first_view_rendered();
  }
}

void DocumentView::emit_page_if_changed() {
  const int page = current_page();
  if (page != last_page_) {
    last_page_ = page;
    emit current_page_changed(page);
  }
}

// ---------------------------------------------------------------- 그리기

void DocumentView::paintEvent(QPaintEvent* event) {
  QPainter painter(viewport());
  const design::Theme& theme = design::current();
  painter.fillRect(event->rect(), design::to_qcolor(theme.colors.canvas));
  if (!layout_) {
    painter.setPen(design::to_qcolor(theme.colors.canvas_text));
    painter.drawText(viewport()->rect(), Qt::AlignCenter, placeholder_);
    return;
  }
  const double d = dpr();
  const onpdf::Rect vp = viewport_doc();
  const double ox = horizontal_offset_logical() - horizontalScrollBar()->value();
  const double oy = -verticalScrollBar()->value();
  for (int page : layout_->pages_in(vp)) {
    const onpdf::Rect r = layout_->page_rect(page);
    const QRectF logical(ox + r.x / d, oy + r.y / d, r.w / d, r.h / d);
    const int shadow = design::page_shadow_extent(theme);
    if (!logical.adjusted(-shadow, -shadow, shadow, shadow).intersects(QRectF(event->rect())))
      continue;
    paint_page(painter, page, logical);
  }
}

void DocumentView::paint_page(QPainter& painter, int page, const QRectF& page_logical) {
  const double d = dpr();
  const bool refused = refused_.contains(page);
  // 어두운 종이 (#479): 타일이 오기 전에도 종이가 어둡다. 거부 쪽 안내는 흰 종이 위에 쓴다
  const design::Rgba dark_paper = design::current().colors.dark_page;
  design::paint_page_surface(painter, page_logical, design::current(),
                             dark_paper_ && !refused ? &dark_paper : nullptr);
  if (refused) {  // 렌더 거부 쪽 (#121): 타일 대신 안내만
    design::paint_page_notice(painter, page_logical, tr("This page cannot be displayed"), font());
    return;
  }

  const int scale_q = layout_->scale_q();
  const engine::PageSize pt = layout_->page_size_pt(page);
  const double cur = view::dequantize_scale(scale_q);

  // 뷰포트와 교차하는 현재 배율 타일 범위 (쪽 픽셀 좌표)
  const onpdf::Rect vp = viewport_doc();
  const onpdf::Rect pr = layout_->page_rect(page);
  const onpdf::Rect vis = vp.intersected(pr).translated(-pr.x, -pr.y);
  if (vis.empty()) return;
  const onpdf::Size px = view::page_pixel_size(pt, scale_q);
  const int tx0 = static_cast<int>(vis.x) / view::kTileSize;
  const int ty0 = static_cast<int>(vis.y) / view::kTileSize;
  const int tx1 = std::min(view::tiles_across(px.w) - 1,
                           static_cast<int>(std::ceil(vis.right()) - 1) / view::kTileSize);
  const int ty1 = std::min(view::tiles_across(px.h) - 1,
                           static_cast<int>(std::ceil(vis.bottom()) - 1) / view::kTileSize);

  // 1. 현재 배율 타일을 모으고, 빠진 것이 있는지 본다
  struct Ready {
    view::TileKey key;
    std::shared_ptr<const onpdf::Bitmap> bitmap;
  };
  std::vector<Ready> ready;
  bool missing = false;
  for (int ty = ty0; ty <= ty1; ++ty) {
    for (int tx = tx0; tx <= tx1; ++tx) {
      const view::TileKey key{page, scale_q, tx, ty};
      if (auto bitmap = cache_.get(key)) {
        ready.push_back({key, std::move(bitmap)});
      } else {
        missing = true;
      }
    }
  }

  // 2. 빠진 타일이 있을 때만 대체 타일(미리보기·이전 배율)을 뷰포트와 교차하는 것만 늘려 그린다.
  //    흐린 것(작은 배율)부터 그려 선명한 것이 위에 오게 한다
  const auto draw_fallback = [&](const view::TileKey& key,
                                 const std::shared_ptr<const onpdf::Bitmap>& bitmap) {
    const double factor = cur / view::dequantize_scale(key.scale_q);
    const onpdf::Rect src = view::tile_rect_px(key, pt);
    const onpdf::Rect in_cur{src.x * factor, src.y * factor, src.w * factor, src.h * factor};
    if (!in_cur.intersects(vis)) return;
    const QRectF target(page_logical.x() + in_cur.x / d, page_logical.y() + in_cur.y / d,
                        in_cur.w / d, in_cur.h / d);
    painter.drawImage(target, to_qimage_shared(bitmap, 1.0));  // 복사 없음
  };
  const auto by_scale = [](const auto& a, const auto& b) {
    return a.first.scale_q < b.first.scale_q;
  };
  const auto stale = stale_tiles_.find(page);
  if (missing) {
    auto others = cache_.tiles_for_page(page);
    std::sort(others.begin(), others.end(), by_scale);
    for (const auto& [key, bitmap] : others) {
      if (key.scale_q != scale_q) draw_fallback(key, bitmap);
    }
    // 편집 전 그림 (#219): 새 미리보기보다 선명해 그 위에, 새 현재 배율 타일(3) 아래에
    if (stale != stale_tiles_.end()) {
      std::stable_sort(stale->second.begin(), stale->second.end(), by_scale);
      for (const auto& [key, bitmap] : stale->second) draw_fallback(key, bitmap);
    }
  } else if (stale != stale_tiles_.end()) {
    stale_tiles_.erase(stale);  // 보이는 타일이 다 왔다
  }

  // 3. 현재 배율 타일
  for (const auto& [key, bitmap] : ready) {
    const onpdf::Rect src = view::tile_rect_px(key, pt);
    painter.drawImage(QPointF(page_logical.x() + src.x / d, page_logical.y() + src.y / d),
                      to_qimage_shared(bitmap, d));  // 복사 없음
  }

  // 4. 폼 칸 강조 (#51), 검색 결과 (선택 아래)
  paint_form(painter, page, page_logical);
  paint_search(painter, page, page_logical);
  // 5. 선택 하이라이트
  paint_selection(painter, page, page_logical);
  paint_annotations(painter, page, page_logical);
  paint_redaction_marks(painter, page, page_logical);
}

// ---------------------------------------------------------------- 폼 (#51)

const std::vector<engine::FormWidgetInfo>* DocumentView::form_widgets(int page) const {
  auto it = form_cache_.find(page);
  return it == form_cache_.end() ? nullptr : it->second.get();
}

void DocumentView::set_form_fillable(bool fillable) {
  if (form_fillable_ == fillable) return;
  form_fillable_ = fillable;
  viewport()->update();
}

void DocumentView::request_form_widgets() {
  if (!layout_ || !handle_.valid() || dispatcher_ == nullptr) return;
  if (handle_.info().form_type == engine::FormType::kNone) return;
  const std::vector<int> visible = layout_->pages_in(viewport_doc());
  if (visible.empty()) return;
  const int first = std::max(0, visible.front() - 1);
  const int last = std::min(layout_->page_count() - 1, visible.back() + 1);
  const int keep = std::max(kTextKeepPages, last - first + 1);
  const int center = current_page();
  for (auto it = form_requested_.begin(); it != form_requested_.end();) {
    const bool wanted = (it->first >= first && it->first <= last) ||
                        (pending_form_open_ && pending_form_open_->page == it->first);
    if (!wanted) {
      it->second.cancel();
      it = form_requested_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = form_cache_.begin(); it != form_cache_.end();) {
    const bool editing = form_editor_ && form_editor_->page() == it->first;
    if (std::abs(it->first - center) > keep && !editing) {
      it = form_cache_.erase(it);
    } else {
      ++it;
    }
  }
  std::vector<int> pages;
  for (int page = first; page <= last; ++page) pages.push_back(page);
  if (pending_form_open_) pages.push_back(pending_form_open_->page);
  for (int page : pages) {
    if (form_cache_.contains(page) || form_requested_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<DocumentView> self(this);
    const int generation = doc_generation_;
    engine::TaskHandle handle = handle_.load_form_widgets(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page,
         generation](onpdf::Result<std::vector<engine::FormWidgetInfo>> result) {
          std::shared_ptr<const std::vector<engine::FormWidgetInfo>> list;
          const bool cancelled =
              !result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                          result.error().code == onpdf::ErrorCode::kInvalidState);
          if (result)
            list = std::make_shared<const std::vector<engine::FormWidgetInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, list, cancelled](DocumentView* view) {
            view->on_form_widgets(page, generation, list, cancelled);
          });
        });
    form_requested_[page] = std::move(handle);
  }
}

void DocumentView::on_form_widgets(int page, int generation,
                                   std::shared_ptr<const std::vector<engine::FormWidgetInfo>> list,
                                   bool cancelled) {
  if (generation != doc_generation_) return;
  form_requested_.erase(page);
  if (cancelled) return;
  form_cache_[page] =
      list ? std::move(list) : std::make_shared<const std::vector<engine::FormWidgetInfo>>();
  update_page(page);
  if (pending_form_open_ && pending_form_open_->page == page) open_pending_form_editor();
}

const engine::FormWidgetInfo* DocumentView::widget_at(int page, onpdf::Point pt) const {
  const auto* list = form_widgets(page);
  if (list == nullptr) return nullptr;
  for (auto it = list->rbegin(); it != list->rend(); ++it) {  // 뒤의 주석이 위에 그려진다
    if (engine::is_fillable(it->type) && it->rect.contains(pt)) return &*it;
  }
  return nullptr;
}

QRectF DocumentView::page_rect_to_viewport(int page, const onpdf::Rect& r) const {
  const QPointF a = page_point_to_viewport(page, {r.x, r.y});
  const QPointF b = page_point_to_viewport(page, {r.right(), r.bottom()});
  return QRectF(a, b).normalized();
}

void DocumentView::paint_form(QPainter& painter, int page, const QRectF& page_logical) {
  if (!form_fillable_) return;
  const auto* list = form_widgets(page);
  if (list == nullptr) return;
  const double k = layout_->scale() / dpr();  // 포인트 → 논리 px
  painter.setPen(Qt::NoPen);
  painter.setBrush(design::to_qcolor(design::current().colors.form_field_fill));
  for (const auto& w : *list) {
    if (!engine::is_fillable(w.type) || w.read_only) continue;
    if (form_editor_ && form_editor_->page() == page && form_editor_->widget().ref == w.ref)
      continue;
    painter.drawRect(QRectF(page_logical.x() + w.rect.x * k, page_logical.y() + w.rect.y * k,
                            w.rect.w * k, w.rect.h * k));
  }
  painter.setBrush(Qt::NoBrush);
}

void DocumentView::open_form_editor(int page, const engine::FormWidgetInfo& widget) {
  commit_form_editor();
  pending_form_open_.reset();
  auto* editor = new FormFieldEditor(page, widget, viewport());  // 뷰포트가 소유 (Qt 부모)
  form_editor_ = editor;
  connect(editor, &FormFieldEditor::committed, this,
          [this](int advance) { on_form_editor_done(true, advance); });
  connect(editor, &FormFieldEditor::cancelled, this, [this] { on_form_editor_done(false, 0); });
  place_form_editor();
  editor->show();
  editor->focus_editor();
  update_page(page);
}

void DocumentView::place_form_editor() {
  if (!form_editor_ || !layout_) return;
  form_editor_->place(page_rect_to_viewport(form_editor_->page(), form_editor_->widget().rect),
                      layout_->scale() / dpr());
}

void DocumentView::commit_form_editor() {
  if (form_editor_) form_editor_->commit(0);
}

void DocumentView::cancel_form_editor() {
  if (!form_editor_) return;
  FormFieldEditor* editor = form_editor_.data();
  form_editor_.clear();
  editor->disconnect(this);
  editor->hide();
  editor->deleteLater();
}

FormFieldEditor* DocumentView::form_editor() const {
  return form_editor_.data();
}

void DocumentView::open_inline_editor(InlineTextEditor* editor) {
  close_inline_editor();
  inline_editor_ = editor;
  // 바탕색은 줄 둘레의 렌더 색 — 편집기를 띄우기 전에(그 자리를 가리기 전에) 잰다. 색 띠 위의
  // 흰 글이 흰 종이 바탕에 묻혀 고른 글이 반전되지 않은 것처럼 보였다 (#353)
  if (layout_) editor->set_paper(background_around(editor->page(), editor->target()));
  editor->setParent(viewport());  // 뷰포트가 소유 (Qt 부모)
  place_inline_editor();
  editor->show();
  editor->raise();
  editor->focus_editor();
  update_page(editor->page());  // 편집기 자리의 줄·상자 테두리를 지운다
}

QColor DocumentView::background_around(int page, const onpdf::Rect& target) {
  // 선택 테두리(−3..−1px) 바깥 고리의 픽셀에서 가장 많은 색 (16단계로 묶어 세고 그 묶음의 평균)
  constexpr int kRing = 6;
  const QRect r =
      page_rect_to_viewport(page, target).toAlignedRect().adjusted(-kRing, -kRing, kRing, kRing);
  const QRect clipped = r & viewport()->rect();
  if (clipped.width() < 3 || clipped.height() < 3) return {};
  const QImage image = viewport()->grab(clipped).toImage().convertToFormat(QImage::Format_RGB32);
  if (image.isNull()) return {};
  struct Bucket {
    int count = 0;
    long long r = 0, g = 0, b = 0;
  };
  std::map<int, Bucket> buckets;
  const auto add = [&](int x, int y) {
    const QRgb c = image.pixel(x, y);
    const int key = (qRed(c) >> 4) << 8 | (qGreen(c) >> 4) << 4 | (qBlue(c) >> 4);
    Bucket& b = buckets[key];
    ++b.count;
    b.r += qRed(c);
    b.g += qGreen(c);
    b.b += qBlue(c);
  };
  const int w = image.width();
  const int h = image.height();
  for (int x = 0; x < w; ++x) {
    add(x, 0);
    add(x, h - 1);
  }
  for (int y = 1; y + 1 < h; ++y) {
    add(0, y);
    add(w - 1, y);
  }
  const Bucket* best = nullptr;
  for (const auto& [key, b] : buckets)
    if (best == nullptr || b.count > best->count) best = &b;
  if (best == nullptr || best->count == 0) return {};
  return QColor(static_cast<int>(best->r / best->count), static_cast<int>(best->g / best->count),
                static_cast<int>(best->b / best->count));
}

InlineTextEditor* DocumentView::inline_editor() const {
  return inline_editor_.data();
}

void DocumentView::place_inline_editor() {
  if (!inline_editor_ || !layout_) return;
  const QRectF r = page_rect_to_viewport(inline_editor_->page(), inline_editor_->target());
  inline_editor_->place(r.topLeft(), layout_->scale() / dpr());
}

void DocumentView::close_inline_editor() {
  if (!inline_editor_) return;
  InlineTextEditor* editor = inline_editor_.data();
  inline_editor_.clear();
  update_page(editor->page());  // 가렸던 줄·상자 테두리를 다시 그린다
  const bool had_focus = editor->isAncestorOf(QApplication::focusWidget());
  editor->disconnect(this);
  editor->hide();
  editor->deleteLater();  // 신호를 보내는 중일 수 있다: 이벤트 루프에서 지운다
  if (had_focus) setFocus(Qt::OtherFocusReason);
}

void DocumentView::discard_inline_editor() {
  if (!inline_editor_) return;
  close_inline_editor();
  emit inline_editor_discarded();
}

void DocumentView::on_form_editor_done(bool commit, int advance) {
  if (!form_editor_) return;
  FormFieldEditor* editor = form_editor_.data();
  const int page = editor->page();
  const engine::FormWidgetInfo widget = editor->widget();
  const QString text = editor->text();
  form_editor_.clear();
  editor->disconnect(this);
  editor->hide();
  editor->deleteLater();  // 신호를 보내는 중인 객체: 이벤트 루프에서 지운다
  update_page(page);
  if (commit) emit form_text_committed(page, widget, text);
  if (commit && advance != 0) {
    go_to_adjacent_text_widget(page, widget.ref, advance < 0);
  } else {
    setFocus(Qt::OtherFocusReason);
  }
}

namespace {
bool typeable(const engine::FormWidgetInfo& w) {
  return !w.read_only && (w.type == engine::FieldType::kText || w.editable_combo);
}
}  // namespace

void DocumentView::go_to_adjacent_text_widget(int page, const engine::FieldRef& from,
                                              bool backward) {
  // 같은 쪽: 주석 순서로 다음(이전) 입력 칸. 없으면 이웃 쪽의 첫(마지막) 입력 칸 (목록이 없으면
  // 받아서 연다)
  if (const auto* list = form_widgets(page)) {
    std::vector<const engine::FormWidgetInfo*> order;
    for (const auto& w : *list)
      if (typeable(w)) order.push_back(&w);
    std::sort(order.begin(), order.end(),
              [](const auto* a, const auto* b) { return a->annot_index < b->annot_index; });
    auto it =
        std::find_if(order.begin(), order.end(), [&](const auto* w) { return w->ref == from; });
    if (it != order.end()) {
      if (!backward && it + 1 != order.end()) {
        open_form_editor(page, **(it + 1));
        return;
      }
      if (backward && it != order.begin()) {
        open_form_editor(page, **(it - 1));
        return;
      }
    }
  }
  const int next = page + (backward ? -1 : 1);
  if (!layout_ || next < 0 || next >= layout_->page_count()) {
    setFocus(Qt::OtherFocusReason);
    return;
  }
  pending_form_open_ = PendingFormOpen{next, backward};
  if (form_cache_.contains(next)) {
    open_pending_form_editor();
  } else {
    request_form_widgets();
  }
}

void DocumentView::open_pending_form_editor() {
  if (!pending_form_open_) return;
  const PendingFormOpen pending = *pending_form_open_;
  const auto* list = form_widgets(pending.page);
  if (list == nullptr) return;
  pending_form_open_.reset();
  std::vector<const engine::FormWidgetInfo*> order;
  for (const auto& w : *list)
    if (typeable(w)) order.push_back(&w);
  std::sort(order.begin(), order.end(),
            [](const auto* a, const auto* b) { return a->annot_index < b->annot_index; });
  if (order.empty()) {  // 입력 칸이 없는 쪽은 건너뛴다
    const int next = pending.page + (pending.backward ? -1 : 1);
    if (layout_ && next >= 0 && next < layout_->page_count()) {
      pending_form_open_ = PendingFormOpen{next, pending.backward};
      if (form_cache_.contains(next)) {
        open_pending_form_editor();
      } else {
        request_form_widgets();
      }
    }
    return;
  }
  const engine::FormWidgetInfo target = pending.backward ? *order.back() : *order.front();
  scroll_to_page_point(pending.page, {target.rect.x, target.rect.y});
  open_form_editor(pending.page, target);
}

// ---------------------------------------------------------------- 텍스트 인덱스

void DocumentView::request_text_indexes() {
  if (!layout_ || !handle_.valid() || dispatcher_ == nullptr) return;
  const std::vector<int> visible = layout_->pages_in(viewport_doc());
  if (visible.empty()) return;
  const int first = std::max(0, visible.front() - 1);
  const int last = std::min(layout_->page_count() - 1, visible.back() + 1);
  const int center = current_page();
  // 유지 반경은 가시 범위보다 넓어야 저배율에서 해제·재요청이 반복되지 않는다
  const int keep = std::max(kTextKeepPages, last - first + 1);

  // 범위를 벗어난 대기 요청은 취소 (지나간 쪽을 전부 추출하지 않도록)
  for (auto it = text_requested_.begin(); it != text_requested_.end();) {
    if (it->first < first || it->first > last) {
      it->second.cancel();
      it = text_requested_.erase(it);
    } else {
      ++it;
    }
  }
  // 멀어진 쪽의 인덱스는 해제. 선택에 포함된 쪽은 유지 (링크 포인터는 복사본이라 안전)
  for (auto it = text_cache_.begin(); it != text_cache_.end();) {
    const bool far = std::abs(it->first - center) > keep;
    if (far && !selection_.contains_page(it->first)) {
      it = text_cache_.erase(it);
    } else {
      ++it;
    }
  }

  for (int page = first; page <= last; ++page) {
    if (text_cache_.contains(page) || text_requested_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<DocumentView> self(this);
    const int generation = doc_generation_;
    engine::TaskHandle handle = handle_.load_text(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page, generation](onpdf::Result<view::PageTextIndex> result) {
          std::shared_ptr<const view::PageTextIndex> index;
          // 취소·문서 닫힘(kInvalidState) 은 일시적 — 캐시하지 않는다. 추출 실패만 빈 인덱스로 캐시
          const bool cancelled =
              !result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                          result.error().code == onpdf::ErrorCode::kInvalidState);
          if (result) {
            index = std::make_shared<const view::PageTextIndex>(std::move(*result));
          } else if (!cancelled) {
            std::fprintf(stderr, "[onpdf] text index failed for page %d: %s\n", page,
                         result.error().message.c_str());
          }
          dispatcher->post_to(self, [page, generation, index, cancelled](DocumentView* v) {
            v->on_text_index(page, generation, cancelled ? nullptr : index, cancelled);
          });
        });
    text_requested_.emplace(page, std::move(handle));
  }
  request_annotations();
  request_text_boxes();
  request_form_widgets();
  request_text_lines();
}

void DocumentView::request_annotations() {
  if (!layout_ || !handle_.valid() || dispatcher_ == nullptr) return;
  const std::vector<int> visible = layout_->pages_in(viewport_doc());
  if (visible.empty()) return;
  const int first = std::max(0, visible.front() - 1);
  const int last = std::min(layout_->page_count() - 1, visible.back() + 1);
  const int keep = std::max(kTextKeepPages, last - first + 1);
  const int center = current_page();
  for (auto it = annot_requested_.begin(); it != annot_requested_.end();) {
    if (it->first < first || it->first > last) {
      it->second.cancel();
      it = annot_requested_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = annot_cache_.begin(); it != annot_cache_.end();) {
    const bool far = std::abs(it->first - center) > keep;
    const bool selected = selected_annot_ && selected_annot_->page == it->first;
    if (far && !selected) {
      it = annot_cache_.erase(it);
    } else {
      ++it;
    }
  }
  for (int page = first; page <= last; ++page) {
    if (annot_cache_.contains(page) || annot_requested_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<DocumentView> self(this);
    const int generation = doc_generation_;
    engine::TaskHandle handle = handle_.load_annotations(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page,
         generation](onpdf::Result<std::vector<engine::AnnotationInfo>> result) {
          std::shared_ptr<const std::vector<engine::AnnotationInfo>> list;
          const bool cancelled =
              !result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                          result.error().code == onpdf::ErrorCode::kInvalidState);
          if (result)
            list = std::make_shared<const std::vector<engine::AnnotationInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, list, cancelled](DocumentView* view) {
            view->on_annotations(page, generation, list, cancelled);
          });
        });
    annot_requested_[page] = std::move(handle);
  }
}

void DocumentView::on_annotations(int page, int generation,
                                  std::shared_ptr<const std::vector<engine::AnnotationInfo>> list,
                                  bool cancelled) {
  if (generation != doc_generation_) return;
  annot_requested_.erase(page);
  if (cancelled) return;
  if (!list)
    list = std::make_shared<const std::vector<engine::AnnotationInfo>>();  // 실패: 빈 목록으로
                                                                           // 재요청 방지
  annot_cache_[page] = std::move(list);
  if (reselect_page_ == page) {
    reselect_page_ = -1;
    const std::string id = std::move(reselect_id_);
    reselect_id_.clear();
    if (!selected_annot_ && tool_ == AnnotationTool::kSelect) {
      for (const engine::AnnotationInfo& a : *annot_cache_[page]) {
        if (a.id != id || !a.editable) continue;
        selected_annot_ = SelectedAnnotation{page, a};
        update_page(page);
        break;
      }
    }
    if (selected_annot_ && selected_annot_->page == page && selected_annot_->info.id == id) {
      emit annotation_reselected(selected_annot_->info);
    } else {
      emit annotation_selected(
          false, engine::AnnotationInfo{});  // 지워졌거나 못 찾음: 버튼·메뉴 상태를 맞춘다
    }
  }
}

const std::vector<engine::AnnotationInfo>* DocumentView::annotations(int page) const {
  auto it = annot_cache_.find(page);
  return it == annot_cache_.end() ? nullptr : it->second.get();
}

// ---------------------------------------------------------------- 텍스트 상자 (#47)

void DocumentView::request_text_boxes() {
  if (!layout_ || !handle_.valid() || dispatcher_ == nullptr) return;
  const std::vector<int> visible = layout_->pages_in(viewport_doc());
  if (visible.empty()) return;
  const int first = std::max(0, visible.front() - 1);
  const int last = std::min(layout_->page_count() - 1, visible.back() + 1);
  const int keep = std::max(kTextKeepPages, last - first + 1);
  const int center = current_page();
  for (auto it = text_box_requested_.begin(); it != text_box_requested_.end();) {
    if (it->first < first || it->first > last) {
      it->second.cancel();
      it = text_box_requested_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = text_box_cache_.begin(); it != text_box_cache_.end();) {
    const bool far = std::abs(it->first - center) > keep;
    const bool selected = selected_text_ && selected_text_->page == it->first;
    if (far && !selected) {
      it = text_box_cache_.erase(it);
    } else {
      ++it;
    }
  }
  for (int page = first; page <= last; ++page) {
    if (text_box_cache_.contains(page) || text_box_requested_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<DocumentView> self(this);
    const int generation = doc_generation_;
    engine::TaskHandle handle = handle_.load_page_objects(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page,
         generation](onpdf::Result<std::vector<engine::PageObjectInfo>> result) {
          std::shared_ptr<const std::vector<engine::PageObjectInfo>> list;
          const bool cancelled =
              !result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                          result.error().code == onpdf::ErrorCode::kInvalidState);
          if (result)
            list = std::make_shared<const std::vector<engine::PageObjectInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, list, cancelled](DocumentView* view) {
            view->on_text_boxes(page, generation, list, cancelled);
          });
        });
    text_box_requested_[page] = std::move(handle);
  }
}

void DocumentView::on_text_boxes(int page, int generation,
                                 std::shared_ptr<const std::vector<engine::PageObjectInfo>> list,
                                 bool cancelled) {
  if (generation != doc_generation_) return;
  text_box_requested_.erase(page);
  if (cancelled) return;
  auto cache = std::make_shared<ObjectCache>();
  if (list) {
    cache->objects = *list;
    for (const auto& o : cache->objects)
      if (o.kind == engine::ObjectKind::kText) cache->texts.push_back(o.text);
  }
  text_box_cache_[page] = std::move(cache);
  if (reselect_text_page_ == page) {
    reselect_text_page_ = -1;
    const std::string box = std::move(reselect_text_box_);
    reselect_text_box_.clear();
    if (!selected_text_ && tool_ == AnnotationTool::kSelect) {
      if (auto found = text_box_by_id(page, box)) {
        selected_text_ = found;
        update_page(page);
        const bool announce = std::exchange(reselect_announce_, false);
        if (announce) {
          emit text_box_selected(true, *selected_text_);
        } else {
          emit text_box_reselected(*selected_text_);
        }
        return;
      }
    }
    reselect_announce_ = false;
    emit text_box_selected(false, SelectedTextBox{});  // 지워졌거나 못 찾음
  }
}

const std::vector<engine::TextObjectInfo>* DocumentView::text_objects(int page) const {
  auto it = text_box_cache_.find(page);
  return it == text_box_cache_.end() ? nullptr : &it->second->texts;
}

const std::vector<engine::PageObjectInfo>* DocumentView::page_objects(int page) const {
  auto it = text_box_cache_.find(page);
  return it == text_box_cache_.end() ? nullptr : &it->second->objects;
}

void DocumentView::select_after_refresh(int page, const std::string& key) {
  clear_annotation_selection();
  clear_text_box_selection();
  reselect_text_page_ = page;
  reselect_text_box_ = key;
  reselect_announce_ = true;
}

std::vector<engine::TextRunInfo> DocumentView::SelectedObject::style_runs() const {
  if (!runs.empty()) return runs;
  engine::TextRunInfo run;
  run.text = text;
  run.font_name = font_name;
  run.font_size = font_size;
  run.color = color;
  run.original_font = original_font;
  return {run};
}

std::optional<DocumentView::SelectedTextBox> DocumentView::text_box_by_id(
    int page, const std::string& box) const {
  const auto* objects = page_objects(page);
  if (objects == nullptr) return std::nullopt;
  for (const engine::PageObjectInfo& o : *objects) {  // 이미지: id 로 바로
    if (o.kind != engine::ObjectKind::kImage || o.id != box) continue;
    SelectedObject image;
    image.kind = engine::ObjectKind::kImage;
    image.page = page;
    image.box = o.id;
    image.ids = {o.id};
    image.bbox = o.bbox;
    image.pixel_width = o.pixel_width;
    image.pixel_height = o.pixel_height;
    image.filter = o.filter;
    image.marked = o.marked;
    return image;
  }
  const auto* list = text_objects(page);
  if (list == nullptr) return std::nullopt;
  SelectedTextBox out;
  out.page = page;
  out.box = box;
  bool first = true;
  int last_run = -1;
  std::string box_text;
  for (const engine::TextObjectInfo& t : *list) {
    if (t.box != box) continue;
    out.ids.push_back(t.id);
    if (first) {
      out.bbox = t.bbox;
      out.font_size = t.font_size;
      out.color = t.color;
      out.text = t.text;
      first = false;
      out.original_font = t.original_font;
      out.font_name = t.font_name;
      out.align = t.align;
      out.width = t.width;
      out.upright = t.upright;
    } else {
      const double x0 = std::min(out.bbox.x, t.bbox.x), y0 = std::min(out.bbox.y, t.bbox.y);
      const double x1 = std::max(out.bbox.right(), t.bbox.right()),
                   y1 = std::max(out.bbox.bottom(), t.bbox.bottom());
      out.bbox = {x0, y0, x1 - x0, y1 - y0};
      out.text += "\n" + t.text;
    }
    ++out.lines;
    if (t.paragraph) out.paragraph = true;  // 문단 상자 (#248)
    if (t.run >= 0) {                       // 서식 구간 (#239): 같은 run 마크가 이어지면 한 구간
      if (out.runs.empty() || last_run != t.run) {
        engine::TextRunInfo run;
        run.font_name = t.font_name;
        const FontStyle style = style_from_name(t.font_name);
        run.weight = style.weight;
        run.italic = style.italic;
        run.font_size = t.font_size;
        run.color = t.color;
        run.original_font = t.original_font;
        run.font_embedded = true;  // OnPdf 객체의 글꼴은 늘 임베딩이다 (원본 재사용 또는 서브셋)
        run.baseline_origin = t.baseline_origin;
        out.runs.push_back(std::move(run));
      }
      out.runs.back().text += t.text;
      if (!t.box_text.empty()) box_text = t.box_text;
      last_run = t.run;
    }
  }
  if (out.ids.empty()) return std::nullopt;
  if (out.paragraph) {  // 문단 상자: 원문은 상자 원문(강제 줄바꿈만 '\n'), 구간은 그대로
    out.text = box_text;
  } else if (out.runs.size() > 1) {  // 한 줄: 원문은 상자 원문, 줄 수는 1
    out.text = box_text;
    out.lines = 1;
  } else {
    out.runs.clear();
  }
  return out;
}

std::string DocumentView::text_box_id_at(int page, onpdf::Point pt) const {
  const auto* objects = page_objects(page);
  if (objects == nullptr) return {};
  for (auto it = objects->rbegin(); it != objects->rend(); ++it) {  // 뒤에 있는 것이 위에 그려진다
    if (!it->bbox.contains(pt)) continue;
    return it->kind == engine::ObjectKind::kText ? it->text.box : it->id;
  }
  return {};
}

int DocumentView::handle_at(QPointF viewport_pos) const {
  if (!selected_text_ || layout_ == nullptr || selected_object_locked()) return -1;
  const onpdf::Rect& b = selected_text_->bbox;
  if (selected_text_->kind == engine::ObjectKind::kText) {  // 좌우 폭 핸들
    const onpdf::Point sides[2] = {{b.x, b.y + b.h / 2}, {b.right(), b.y + b.h / 2}};
    for (int i = 0; i < 2; ++i) {
      const QPointF c = page_point_to_viewport(selected_text_->page, sides[i]);
      if (std::abs(c.x() - viewport_pos.x()) <= 6.0 && std::abs(c.y() - viewport_pos.y()) <= 6.0)
        return 4 + i;
    }
    return -1;
  }
  const onpdf::Point corners[4] = {
      {b.x, b.y}, {b.right(), b.y}, {b.x, b.bottom()}, {b.right(), b.bottom()}};
  for (int i = 0; i < 4; ++i) {
    const QPointF c = page_point_to_viewport(selected_text_->page, corners[i]);
    if (std::abs(c.x() - viewport_pos.x()) <= 6.0 && std::abs(c.y() - viewport_pos.y()) <= 6.0)
      return i;
  }
  return -1;
}

onpdf::Rect DocumentView::resized_rect(onpdf::Point pt, bool keep_aspect) const {
  const onpdf::Rect& b = selected_text_->bbox;
  if (resize_handle_ >= 4) {  // 텍스트 상자 폭: 반대쪽 고정, 최소 24pt
    constexpr double kMinWidth = 24.0;
    if (resize_handle_ == 5) return {b.x, b.y, std::max(kMinWidth, pt.x - b.x), b.h};
    const double x = std::min(pt.x, b.right() - kMinWidth);
    return {x, b.y, b.right() - x, b.h};
  }
  // 반대 모서리 고정
  const double ax = (resize_handle_ == 0 || resize_handle_ == 2) ? b.right() : b.x;
  const double ay = (resize_handle_ == 0 || resize_handle_ == 1) ? b.bottom() : b.y;
  constexpr double kMin = 8.0;
  double w = std::max(kMin, std::abs(pt.x - ax));
  double h = std::max(kMin, std::abs(pt.y - ay));
  if (keep_aspect && b.w > 0 && b.h > 0) {
    const double scale = std::max(w / b.w, h / b.h);
    w = std::max(kMin, b.w * scale);
    h = std::max(kMin, b.h * scale);
  }
  const double x = (resize_handle_ == 0 || resize_handle_ == 2) ? ax - w : ax;
  const double y = (resize_handle_ == 0 || resize_handle_ == 1) ? ay - h : ay;
  return {x, y, w, h};
}

std::optional<DocumentView::SelectedTextBox> DocumentView::text_box_at(int page,
                                                                       onpdf::Point pt) const {
  const std::string box = text_box_id_at(page, pt);
  return box.empty() ? std::nullopt : text_box_by_id(page, box);
}

void DocumentView::set_annotation_movable(bool movable) {
  if (annotation_movable_ == movable) return;
  annotation_movable_ = movable;
  if (!movable && drag_ == Drag::kMoveAnnotation) cancel_annotation_drag();
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
}

void DocumentView::set_freetext_editable(bool editable) {
  if (freetext_editable_ == editable) return;
  freetext_editable_ = editable;
  if (!editable && drag_ == Drag::kResizeAnnotation) cancel_annotation_drag();
  if (selected_annot_) update_page(selected_annot_->page);  // 핸들을 그리거나 지운다
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
}

bool DocumentView::annotation_resizable() const noexcept {
  if (!selected_annot_ || !selected_annot_->info.editable) return false;
  const engine::AnnotationInfo& info = selected_annot_->info;
  if (!engine::annotation_resizable(info)) return false;
  return info.kind == engine::AnnotationKind::kStamp ? stamp_editable_ : freetext_editable_;
}

void DocumentView::set_stamp_editable(bool editable) {
  if (stamp_editable_ == editable) return;
  stamp_editable_ = editable;
  if (!editable && drag_ == Drag::kResizeAnnotation) cancel_annotation_drag();
  if (selected_annot_) update_page(selected_annot_->page);  // 핸들을 그리거나 지운다
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
}

// ---- 선·화살표 (#391) ----

void DocumentView::set_line_editable(bool editable) {
  if (line_editable_ == editable) return;
  line_editable_ = editable;
  if (!editable && drag_ == Drag::kLineEndpoint) cancel_annotation_drag();
  if (selected_annot_) update_page(selected_annot_->page);  // 핸들을 그리거나 지운다
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
}

bool DocumentView::can_move_annotation(const engine::AnnotationInfo& info) const noexcept {
  return info.editable && engine::annotation_movable(info) && (!info.line || line_editable_);
}

bool DocumentView::line_handles_shown() const noexcept {
  // 지시선·캡션이 있는 선(다른 프로그램)은 우리 빌더가 그리지 않으므로 끝점을 옮길 수 없다
  return selected_annot_ && line_editable_ && selected_annot_->info.editable &&
         selected_annot_->info.line && !selected_annot_->info.line->has_leader &&
         selected_annot_->info.line->points.size() >= 2;
}

int DocumentView::line_handle_at(QPointF viewport_pos) const {
  if (!line_handles_shown() || layout_ == nullptr) return -1;
  const std::vector<onpdf::Point>& points = selected_annot_->info.line->points;
  for (std::size_t i = 0; i < points.size(); ++i) {
    const QPointF c = page_point_to_viewport(selected_annot_->page, points[i]);
    if (std::abs(c.x() - viewport_pos.x()) <= kLineHandlePx &&
        std::abs(c.y() - viewport_pos.y()) <= kLineHandlePx)
      return static_cast<int>(i);
  }
  return -1;
}

bool DocumentView::line_hit(const engine::AnnotationInfo& info, onpdf::Point pt) const {
  if (!info.line || info.line->points.empty() || layout_ == nullptr) return false;
  const double k = layout_->scale() / dpr();  // 포인트 → 논리 px
  const double width = info.border_width > 0.0f ? info.border_width : 1.0;
  const double tolerance = std::max(kLineHandlePx / std::max(k, 1e-6), width / 2.0 + 2.0);
  const std::vector<onpdf::Point>& points = info.line->points;
  if (distance_to_polyline(pt, points) <= tolerance) return true;
  // 끝 모양(머리)은 선분 밖으로 뻗는다: 그 끝점 둘레 머리 길이 안도 선이다
  const double head = edit::line_end_length(width);
  const auto near_end = [&](onpdf::Point end) {
    return std::hypot(pt.x - end.x, pt.y - end.y) <= head;
  };
  if (info.line->start != engine::LineEnding::kNone && near_end(points.front())) return true;
  if (info.line->end != engine::LineEnding::kNone && near_end(points.back())) return true;
  return false;
}

onpdf::Point DocumentView::snapped_line_end() const noexcept {
  return line_snap_ ? snap_to_45(shape_anchor_, shape_corner_) : shape_corner_;
}

int DocumentView::annotation_handle_at(QPointF viewport_pos) const {
  if (!annotation_resizable() || layout_ == nullptr) return -1;
  const onpdf::Rect& b = selected_annot_->info.rect;
  const onpdf::Point corners[4] = {
      {b.x, b.y}, {b.right(), b.y}, {b.x, b.bottom()}, {b.right(), b.bottom()}};
  for (int i = 0; i < 4; ++i) {
    const QPointF c = page_point_to_viewport(selected_annot_->page, corners[i]);
    if (std::abs(c.x() - viewport_pos.x()) <= 6.0 && std::abs(c.y() - viewport_pos.y()) <= 6.0)
      return i;
  }
  return -1;
}

onpdf::Rect DocumentView::resized_annotation_rect(onpdf::Point pt) const {
  // 반대 모서리 고정, 최소 16×16pt, 쪽 안
  constexpr double kMin = 16.0;
  const onpdf::Rect& b = selected_annot_->info.rect;
  const engine::PageSize size = layout_->page_size_pt(selected_annot_->page);
  const bool left = annot_resize_handle_ == 0 || annot_resize_handle_ == 2;
  const bool top = annot_resize_handle_ == 0 || annot_resize_handle_ == 1;
  const double ax = left ? b.right() : b.x;
  const double ay = top ? b.bottom() : b.y;
  pt.x = std::clamp(pt.x, 0.0, size.width);
  pt.y = std::clamp(pt.y, 0.0, size.height);
  double w = std::max(kMin, std::abs(pt.x - ax));
  double h = std::max(kMin, std::abs(pt.y - ay));
  const double room_w = left ? ax : size.width - ax;
  const double room_h = top ? ay : size.height - ay;
  if (selected_annot_->info.kind == engine::AnnotationKind::kStamp && b.w > 0.0 && b.h > 0.0) {
    // 도장 (#392): 비율 고정 — 더 많이 끈 축을 따르고, 최소·쪽 안에서도 비율을 지킨다
    const double aspect = b.h / b.w;
    double scale = std::max(w / b.w, h / b.h);
    scale = std::max(scale, std::max(kMin / b.w, kMin / b.h));
    scale = std::min(scale, std::min(room_w / b.w, room_h / b.h));
    w = b.w * scale;
    h = w * aspect;
    return {left ? ax - w : ax, top ? ay - h : ay, w, h};
  }
  w = std::min(w, room_w);
  h = std::min(h, room_h);
  return {left ? ax - w : ax, top ? ay - h : ay, w, h};
}

void DocumentView::cancel_annotation_drag() {
  if (drag_ == Drag::kMoveAnnotation || drag_ == Drag::kResizeAnnotation ||
      drag_ == Drag::kLineEndpoint)
    drag_ = Drag::kNone;
  annot_resize_handle_ = -1;
  line_handle_ = -1;
  line_drag_points_.clear();
  move_delta_ = {};
  if (selected_annot_) update_page(selected_annot_->page);
}

void DocumentView::reselect_annotation(int page, const std::string& id) {
  if (id.empty() || tool_ != AnnotationTool::kSelect) return;
  if (const auto it = annot_cache_.find(page); it != annot_cache_.end() && it->second) {
    for (const engine::AnnotationInfo& a : *it->second) {
      if (a.id != id || !a.editable) continue;
      selected_annot_ = SelectedAnnotation{page, a};
      update_page(page);
      emit annotation_reselected(a);
      return;
    }
  }
  reselect_page_ = page;  // 목록이 아직 없으면 도착할 때 고른다
  reselect_id_ = id;
}

void DocumentView::set_text_editable(bool editable) {
  if (text_editable_ == editable) return;
  text_editable_ = editable;
  if (!editable && (drag_ == Drag::kMoveText || drag_ == Drag::kResize)) cancel_text_drag();
  if (!editable && drag_ == Drag::kMoveLine) {  // (#465)
    drag_ = Drag::kNone;
    move_delta_ = {};
    viewport()->update();
  }
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
}

void DocumentView::set_original_images_editable(bool editable) {
  if (original_images_editable_ == editable) return;
  original_images_editable_ = editable;
  if (selected_object_original()) update_page(selected_text_->page);  // 핸들
}

bool DocumentView::covers_page(const SelectedObject& object) const {
  if (layout_ == nullptr || object.page < 0 || object.page >= layout_->page_count()) return false;
  const engine::PageSize size = layout_->page_size_pt(object.page);
  const double w = std::min(object.bbox.right(), size.width) - std::max(object.bbox.x, 0.0);
  const double h = std::min(object.bbox.bottom(), size.height) - std::max(object.bbox.y, 0.0);
  return w > 0.0 && h > 0.0 && w * h >= 0.9 * size.width * size.height;
}

// ---- 기존 텍스트 줄 (#65) ----

const std::vector<engine::TextLineInfo>* DocumentView::text_lines(int page) const {
  const auto it = line_cache_.find(page);
  return it == line_cache_.end() ? nullptr : it->second.get();
}

const engine::TextLineInfo* DocumentView::text_line_at(int page, onpdf::Point pt) const {
  const auto* lines = text_lines(page);
  if (lines == nullptr) return nullptr;
  for (auto it = lines->rbegin(); it != lines->rend(); ++it) {
    if (it->bbox.contains(pt)) return &*it;
  }
  return nullptr;
}

bool DocumentView::select_paragraph() {
  if (!selected_line_ || selected_line_->info.paragraph == nullptr ||
      !selected_line_->info.editable)
    return false;
  line_edit_timer_.stop();
  if (!selected_line_->paragraph) {
    selected_line_->paragraph = true;
    update_page(selected_line_->page);
    emit text_line_selected(true, selected_line_->page, selected_line_->info);
  }
  return true;
}

void DocumentView::clear_line_selection() {
  line_edit_timer_.stop();
  if (!selected_line_) return;
  const int page = selected_line_->page;
  selected_line_.reset();
  emit text_line_selected(false, page, engine::TextLineInfo{});
  update_page(page);
}

void DocumentView::request_text_lines() {
  if (!layout_ || !handle_.valid() || dispatcher_ == nullptr) return;
  const std::vector<int> visible = layout_->pages_in(viewport_doc());
  if (visible.empty()) return;
  const int first = std::max(0, visible.front() - 1);
  const int last = std::min(layout_->page_count() - 1, visible.back() + 1);
  const int keep = std::max(kTextKeepPages, last - first + 1);
  const int center = current_page();
  for (auto it = line_requested_.begin(); it != line_requested_.end();) {
    if (it->first < first || it->first > last) {
      it->second.cancel();
      it = line_requested_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = line_cache_.begin(); it != line_cache_.end();) {
    const bool far = std::abs(it->first - center) > keep;
    const bool selected = selected_line_ && selected_line_->page == it->first;
    if (far && !selected) {
      it = line_cache_.erase(it);
    } else {
      ++it;
    }
  }
  for (int page = first; page <= last; ++page) {
    if (line_cache_.contains(page) || line_requested_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<DocumentView> self(this);
    const int generation = doc_generation_;
    engine::TaskHandle handle = handle_.load_text_lines(
        page, engine::Priority::kLow,
        [dispatcher, self, page,
         generation](onpdf::Result<std::vector<engine::TextLineInfo>> result) {  // 워커 스레드
          std::shared_ptr<const std::vector<engine::TextLineInfo>> list;
          const bool cancelled =
              !result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                          result.error().code == onpdf::ErrorCode::kInvalidState);
          if (result)
            list = std::make_shared<const std::vector<engine::TextLineInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, list, cancelled](DocumentView* view) {
            view->on_text_lines(page, generation, list, cancelled);
          });
        });
    line_requested_[page] = std::move(handle);
  }
}

void DocumentView::on_text_lines(int page, int generation,
                                 std::shared_ptr<const std::vector<engine::TextLineInfo>> list,
                                 bool cancelled) {
  if (generation != doc_generation_) return;
  line_requested_.erase(page);
  if (cancelled) return;
  line_cache_[page] = list ? list : std::make_shared<const std::vector<engine::TextLineInfo>>();
  if (selected_line_ && selected_line_->page == page && drag_ != Drag::kMoveLine)
    resync_line_selection();
  update_page(page);
}

void DocumentView::resync_line_selection() {
  if (!selected_line_) return;
  const int page = selected_line_->page;
  const auto* lines = text_lines(page);
  if (lines == nullptr) return;  // 목록이 오면 다시 부른다
  const std::string id =
      selected_line_->paragraph ? selected_line_->info.paragraph->id : selected_line_->info.id;
  for (const engine::TextLineInfo& l : *lines) {
    if (selected_line_->paragraph ? (l.paragraph == nullptr || l.paragraph->id != id) : l.id != id)
      continue;
    selected_line_->info = l;
    update_page(page);
    return;
  }
  clear_line_selection();  // 옆 글과 한 줄이 되는 등 줄이 달라졌다
}

QString DocumentView::selected_line_id() const {
  if (!selected_line_) return {};
  return QString::fromStdString(selected_line_->paragraph && selected_line_->info.paragraph
                                    ? selected_line_->info.paragraph->id
                                    : selected_line_->info.id);
}

onpdf::Rect DocumentView::selected_line_box() const {
  if (!selected_line_) return {};
  return selected_line_->paragraph && selected_line_->info.paragraph
             ? selected_line_->info.paragraph->bbox
             : selected_line_->info.bbox;
}

onpdf::Point DocumentView::clamp_line_delta(onpdf::Point delta) const {
  const engine::PageSize size = layout_->page_size_pt(selected_line_->page);
  const onpdf::Rect b = selected_line_box();
  return {std::clamp(delta.x, std::min(0.0, -b.x), std::max(0.0, size.width - b.right())),
          std::clamp(delta.y, std::min(0.0, -b.y), std::max(0.0, size.height - b.bottom()))};
}

void DocumentView::start_line_drag(int page, QPointF viewport_pos) {
  if (!selected_line_ || !selected_line_->info.movable()) return;
  drag_ = Drag::kMoveLine;
  move_start_pt_ = page_point_on(page, viewport_pos);
  move_delta_ = {};
}

void DocumentView::shift_selected_line(onpdf::Point delta) {
  selected_line_->info.bbox.x += delta.x;
  selected_line_->info.bbox.y += delta.y;
  if (selected_line_->paragraph && selected_line_->info.paragraph) {
    auto moved = std::make_shared<engine::TextParagraphInfo>(*selected_line_->info.paragraph);
    moved->bbox.x += delta.x;
    moved->bbox.y += delta.y;
    selected_line_->info.paragraph = std::move(moved);
  }
  update_page(selected_line_->page);
}

void DocumentView::select_text_box_internal(int page, const SelectedTextBox& box) {
  reselect_text_page_ = -1;  // 늦게 올 재선택 결과가 새 선택을 흔들지 않게 (리뷰 I3)
  reselect_text_box_.clear();
  const int previous_page = selected_text_ ? selected_text_->page : -1;
  selected_text_ = box;
  clear_selection();
  if (previous_page >= 0 && previous_page != page) update_page(previous_page);
  update_page(page);
  emit text_box_selected(true, *selected_text_);
}

void DocumentView::select_annotation_internal(int page, const engine::AnnotationInfo& a) {
  if (selected_text_ || reselect_text_page_ >= 0)
    clear_text_box_selection();  // 주석과 텍스트 상자를 동시에 고르지 않는다 (리뷰 W3)
  clear_line_selection();
  const int previous_page = selected_annot_ ? selected_annot_->page : -1;
  selected_annot_ = SelectedAnnotation{page, a};
  clear_selection();
  if (previous_page >= 0 && previous_page != page) update_page(previous_page);
  update_page(page);
  emit annotation_selected(true, a);  // 부르는 쪽의 사본 — 수신자가 선택을 바꿔도 안전하다
}

void DocumentView::clear_text_box_selection() {
  const bool pending = reselect_text_page_ >= 0;
  reselect_text_page_ = -1;
  reselect_text_box_.clear();
  if (drag_ == Drag::kMoveText) cancel_text_drag();
  if (!selected_text_ && !pending) return;
  const int page = selected_text_ ? selected_text_->page : -1;
  selected_text_.reset();
  emit text_box_selected(false, SelectedTextBox{});
  if (page >= 0) update_page(page);
}

void DocumentView::cancel_text_drag() {
  if (drag_ == Drag::kMoveText || drag_ == Drag::kResize) drag_ = Drag::kNone;
  resize_handle_ = -1;
  const int page = selected_text_ ? selected_text_->page : -1;
  move_delta_ = {};
  if (page >= 0) update_page(page);
}

const engine::AnnotationInfo* DocumentView::annotation_at(int page, onpdf::Point pt) const {
  const auto* list = annotations(page);
  if (list == nullptr) return nullptr;
  for (auto it = list->rbegin(); it != list->rend(); ++it) {  // 뒤에 있는 것이 위에 그려진다
    if (it->flags & (engine::kAnnotFlagHidden | engine::kAnnotFlagNoView))
      continue;  // 화면에 없는 주석은 고를 수 없다
    if (!it->editable) continue;
    // 선(#391)은 /Rect 가 아니라 선분에 닿아야 한다 — 빈 대각선 상자 안을 눌러도 고르지 않는다
    if (it->line ? line_hit(*it, pt) : it->rect.contains(pt)) return &*it;
  }
  return nullptr;
}

double DocumentView::erase_radius_pt() const {
  return std::max(3.0, 8.0 / std::max(zoom_, 1e-6));
}

const engine::AnnotationInfo* DocumentView::erasable_ink_at(int page, onpdf::Point pt) const {
  const auto* list = annotations(page);
  if (list == nullptr) return nullptr;
  const double slack = 4.0 / std::max(zoom_, 1e-6);  // 화면 4px
  for (auto it = list->rbegin(); it != list->rend(); ++it) {
    if (it->flags & (engine::kAnnotFlagHidden | engine::kAnnotFlagNoView)) continue;
    if (!it->editable || it->kind != engine::AnnotationKind::kInk || it->ink.empty()) continue;
    if (edit::ink_hit(it->ink, pt, it->border_width / 2.0 + slack)) return &*it;
  }
  return nullptr;
}

const engine::AnnotationInfo* DocumentView::eraser_target_at(int page, onpdf::Point pt) const {
  const auto* list = annotations(page);
  if (list == nullptr) return nullptr;
  const double slack = 4.0 / std::max(zoom_, 1e-6);
  for (auto it = list->rbegin(); it != list->rend(); ++it) {
    if (it->flags & (engine::kAnnotFlagHidden | engine::kAnnotFlagNoView)) continue;
    if (!it->editable) continue;
    bool hit = false;
    if (it->kind == engine::AnnotationKind::kInk && !it->ink.empty())
      hit = edit::ink_hit(it->ink, pt, it->border_width / 2.0 + slack);
    else
      hit = it->line ? line_hit(*it, pt) : it->rect.contains(pt);
    if (hit) return &*it;
  }
  return nullptr;
}

bool DocumentView::locked_annotation_at(int page, onpdf::Point pt) const {
  const auto* list = annotations(page);
  return list != nullptr && std::any_of(list->begin(), list->end(), [&](const auto& a) {
           return !a.editable && (a.line ? line_hit(a, pt) : a.rect.contains(pt)) &&
                  !(a.flags & (engine::kAnnotFlagHidden | engine::kAnnotFlagNoView));
         });
}

onpdf::Point DocumentView::clamp_to_page(int page, onpdf::Point pt) const {
  const engine::PageSize size = layout_->page_size_pt(page);
  return {std::clamp(pt.x, 0.0, std::max(0.0, size.width)),
          std::clamp(pt.y, 0.0, std::max(0.0, size.height))};
}

void DocumentView::update_page(int page) {
  if (!layout_ || page < 0 || page >= layout_->page_count()) return;
  const double d = dpr();
  const onpdf::Rect r = layout_->page_rect(page);
  viewport()->update(QRectF(horizontal_offset_logical() + r.x / d - horizontalScrollBar()->value(),
                            r.y / d - verticalScrollBar()->value(), r.w / d, r.h / d)
                         .toAlignedRect()
                         .adjusted(-2, -2, 2, 2));
}

void DocumentView::set_tool(AnnotationTool tool) {
  if (tool_ == tool) return;
  tool_ = tool;
  if (tool_ != AnnotationTool::kSelect) {
    clear_annotation_selection();
    clear_text_box_selection();
  }
  clear_line_selection();     // 기존 줄 선택은 텍스트 도구에서만 (#65)
  select_redaction_mark(-1);  // 표시 선택은 리댁션 도구에서만 (#207)
  if (drag_ == Drag::kInk || drag_ == Drag::kErase) {
    drag_ = Drag::kNone;
    ink_points_.clear();
    ink_page_ = -1;
    erase_id_.clear();
  }
  cancel_shape_drag();
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));
  viewport()->update();
  emit tool_changed(tool_);
}

onpdf::Rect DocumentView::shape_rect() const noexcept {
  const double x0 = std::min(shape_anchor_.x, shape_corner_.x),
               y0 = std::min(shape_anchor_.y, shape_corner_.y);
  const double x1 = std::max(shape_anchor_.x, shape_corner_.x),
               y1 = std::max(shape_anchor_.y, shape_corner_.y);
  return {x0, y0, x1 - x0, y1 - y0};
}

void DocumentView::cancel_shape_drag() {
  if (drag_ == Drag::kShape || drag_ == Drag::kLine) drag_ = Drag::kNone;
  shape_page_ = -1;
  line_snap_ = false;
}

// ---------------------------------------------------------------- 리댁션 표시 (#207)

void DocumentView::add_redaction_marks(std::vector<engine::RedactionMark> marks) {
  bool any = false;
  for (engine::RedactionMark& m : marks) {
    if (!layout_ || m.page < 0 || m.page >= layout_->page_count() || m.rect.w <= 0.0 ||
        m.rect.h <= 0.0)
      continue;
    redaction_marks_.push_back(m);
    update_page(m.page);
    any = true;
  }
  if (any) {
    ++marks_generation_;
    emit redaction_marks_changed(static_cast<int>(redaction_marks_.size()));
  }
}

void DocumentView::set_redaction_marks(std::vector<engine::RedactionMark> marks) {
  selected_mark_ = -1;
  if (layout_) {
    for (const auto& m : redaction_marks_) update_page(m.page);
  }
  redaction_marks_.clear();
  ++marks_generation_;
  add_redaction_marks(std::move(marks));
  if (redaction_marks_.empty()) emit redaction_marks_changed(0);
}

void DocumentView::clear_redaction_marks() {
  selected_mark_ = -1;
  if (redaction_marks_.empty()) return;
  std::vector<engine::RedactionMark> old = std::move(redaction_marks_);
  redaction_marks_.clear();
  ++marks_generation_;
  if (layout_) {
    for (const auto& m : old) update_page(m.page);
  }
  emit redaction_marks_changed(0);
}

bool DocumentView::remove_redaction_marks_on(const std::vector<int>& pages) {
  std::vector<engine::RedactionMark> kept;
  bool removed = false;
  for (const engine::RedactionMark& m : redaction_marks_) {
    if (std::find(pages.begin(), pages.end(), m.page) != pages.end()) {
      removed = true;
      if (layout_) update_page(m.page);
    } else {
      kept.push_back(m);
    }
  }
  if (!removed) return false;
  selected_mark_ = -1;
  redaction_marks_ = std::move(kept);
  ++marks_generation_;
  emit redaction_marks_changed(static_cast<int>(redaction_marks_.size()));
  return true;
}

void DocumentView::remove_selected_redaction_mark() {
  if (selected_mark_ < 0 || selected_mark_ >= static_cast<int>(redaction_marks_.size())) return;
  const int page = redaction_marks_[static_cast<std::size_t>(selected_mark_)].page;
  redaction_marks_.erase(redaction_marks_.begin() + selected_mark_);
  selected_mark_ = -1;
  ++marks_generation_;
  update_page(page);
  emit redaction_marks_changed(static_cast<int>(redaction_marks_.size()));
}

int DocumentView::redaction_mark_at(int page, onpdf::Point pt) const {
  for (int i = static_cast<int>(redaction_marks_.size()) - 1; i >= 0; --i) {
    const engine::RedactionMark& m = redaction_marks_[static_cast<std::size_t>(i)];
    if (m.page == page && m.rect.contains(pt)) return i;
  }
  return -1;
}

void DocumentView::select_redaction_mark(int index) {
  if (index == selected_mark_) return;
  const int before = selected_mark_;
  selected_mark_ = index;
  if (before >= 0 && before < static_cast<int>(redaction_marks_.size()))
    update_page(redaction_marks_[static_cast<std::size_t>(before)].page);
  if (index >= 0 && index < static_cast<int>(redaction_marks_.size()))
    update_page(redaction_marks_[static_cast<std::size_t>(index)].page);
}

namespace {

// 리댁션 표시 그리기 규칙 한 곳 (#207, 스냅숏 #395 가 같은 모양을 덧그린다)
void paint_marks(QPainter& painter, const std::vector<engine::RedactionMark>& marks, int page,
                 const QRectF& page_logical, double k, int selected_index) {
  const design::Rgba mark = design::current().colors.redaction_mark;
  for (std::size_t i = 0; i < marks.size(); ++i) {
    const engine::RedactionMark& m = marks[i];
    if (m.page != page) continue;
    const onpdf::Rect& r = m.rect;
    const QRectF box(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k);
    const bool selected = static_cast<int>(i) == selected_index;
    painter.setBrush(design::to_qcolor(mark.with_alpha(selected ? 70 : 40)));
    painter.setPen(QPen(design::to_qcolor(mark), selected ? 3.0 : 1.5));
    painter.drawRect(box);
  }
}

}  // namespace

void DocumentView::paint_redaction_marks(QPainter& painter, int page, const QRectF& page_logical) {
  if (redaction_marks_.empty()) return;
  paint_marks(painter, redaction_marks_, page, page_logical, layout_->scale() / dpr(),
              selected_mark_);
}

void DocumentView::paint_redaction_marks_on(QPainter& painter, int page, const QRectF& page_logical,
                                            double k) const {
  if (redaction_marks_.empty()) return;
  paint_marks(painter, redaction_marks_, page, page_logical, k, -1);
}

MarkupItems DocumentView::selection_markup_items(bool glyph_boxes) const {
  MarkupItems items;
  if (selection_.empty()) return items;
  for (int page : selection_.pages()) {
    const view::PageTextIndex* index = text_index(page);
    if (index == nullptr) continue;
    const view::TextRange range = selection_.range_on(page, index->char_count());
    if (range.empty()) continue;
    std::vector<onpdf::Rect> rects =
        glyph_boxes ? index->selection_rects(range) : index->markup_rects(range);
    if (!rects.empty()) items.emplace_back(page, std::move(rects));
  }
  return items;
}

std::optional<engine::AnnotationInfo> DocumentView::selected_annotation() const {
  if (!selected_annot_) return std::nullopt;
  return selected_annot_->info;
}

void DocumentView::clear_annotation_selection() {
  const bool pending =
      reselect_page_ >= 0;  // 조용히 재선택을 기다리던 중이면 해제 신호는 지금 낸다
  reselect_page_ = -1;
  reselect_id_.clear();
  if (drag_ == Drag::kMoveAnnotation || drag_ == Drag::kResizeAnnotation ||
      drag_ == Drag::kLineEndpoint)
    cancel_annotation_drag();
  if (!selected_annot_ && !pending) return;
  const int page = selected_annot_ ? selected_annot_->page : -1;
  selected_annot_.reset();
  emit annotation_selected(false, engine::AnnotationInfo{});
  if (page >= 0) update_page(page);
}

void DocumentView::paint_annotations(QPainter& painter, int page, const QRectF& page_logical) {
  const double k = layout_->scale() / dpr();  // 포인트 → 논리 px
  if (selected_annot_ && selected_annot_->page == page && selected_annot_->info.line &&
      selected_annot_->info.line->points.size() >= 2) {
    // 선 (#391): 사각형 대신 선분을 따라 그리고 끝점에 핸들
    const std::vector<onpdf::Point>& points = selected_annot_->info.line->points;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(design::selection_pen(true, 2));
    painter.drawPolyline(to_polygon(points, page_logical, k));
    if (drag_ == Drag::kMoveAnnotation) {  // 놓을 자리
      painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
      painter.drawPolyline(to_polygon(points, page_logical, k, move_delta_));
    }
    if (line_handles_shown()) {
      for (const QPointF& c : to_polygon(points, page_logical, k)) design::paint_handle(painter, c);
      painter.setBrush(Qt::NoBrush);
      if (drag_ == Drag::kLineEndpoint && line_drag_points_.size() >= 2) {
        painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
        painter.drawPolyline(to_polygon(line_drag_points_, page_logical, k));
      }
    }
  } else if (selected_annot_ && selected_annot_->page == page) {
    const onpdf::Rect& r = selected_annot_->info.rect;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(design::selection_pen());
    const QRectF box =
        QRectF(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k)
            .adjusted(-2, -2, 2, 2);
    painter.drawRect(box);
    if (drag_ == Drag::kMoveAnnotation) {  // 놓을 자리 (#217)
      painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
      painter.drawRect(box.translated(move_delta_.x * k, move_delta_.y * k));
    }
    if (annotation_resizable()) {  // 텍스트 상자·도장 모서리 핸들 (#390·#392)
      for (const QPointF& c : {box.topLeft(), box.topRight(), box.bottomLeft(), box.bottomRight()})
        design::paint_handle(painter, c);
      painter.setBrush(Qt::NoBrush);
      if (drag_ == Drag::kResizeAnnotation) {
        const onpdf::Rect& p = annot_resize_preview_;
        painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
        painter.drawRect(
            QRectF(page_logical.x() + p.x * k, page_logical.y() + p.y * k, p.w * k, p.h * k));
      }
    }
  }
  if (hovered_annot_ && hovered_annot_->first == page) {  // 지우개가 지울 주석 (#330)
    if (const auto* list = annotations(page)) {
      for (const auto& a : *list) {
        if (a.id != hovered_annot_->second) continue;
        painter.setBrush(Qt::NoBrush);
        painter.setPen(design::selection_pen(true, 1, Qt::DotLine));
        if (a.line && a.line->points.size() >= 2) {  // 선은 선분을 따라 (#391)
          painter.drawPolyline(to_polygon(a.line->points, page_logical, k));
          continue;
        }
        if (a.kind == engine::AnnotationKind::kInk && !a.ink.empty()) {  // 펜은 획을 따라 (#395)
          for (const auto& stroke : a.ink)
            painter.drawPolyline(to_polygon(stroke, page_logical, k));
          continue;
        }
        const onpdf::Rect& r = a.rect;
        painter.drawRect(
            QRectF(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k)
                .adjusted(-2, -2, 2, 2));
      }
    }
  }
  // 문서 위 편집기(#342)가 열린 동안은 그 자리와 겹치는 줄·상자 테두리를 그리지 않는다 — 편집기가
  // 자기 테두리를 그려 두 겹으로 보였다 (#353)
  const bool editing_here =
      inline_editor_ && !inline_editor_->isHidden() && inline_editor_->page() == page;
  const onpdf::Rect editing = editing_here ? inline_editor_->target() : onpdf::Rect{};
  const auto under_editor = [&](const onpdf::Rect& r) {
    return editing_here && r.x < editing.right() && editing.x < r.right() &&
           r.y < editing.bottom() && editing.y < r.bottom();
  };
  // 기존 줄 (#65): hover 는 점선(불가 줄은 회색), 선택은 실선 2px (핸들 없음)
  if (hovered_line_ && hovered_line_->first == page &&
      !(selected_line_ && selected_line_->page == page &&
        selected_line_->info.id == hovered_line_->second)) {
    if (const auto* lines = text_lines(page)) {
      for (const auto& l : *lines) {
        if (l.id != hovered_line_->second) continue;
        const onpdf::Rect& r = l.bbox;
        if (under_editor(r)) continue;
        painter.setBrush(Qt::NoBrush);
        painter.setPen(design::selection_pen(l.editable, 1, Qt::DotLine));
        painter.drawRect(
            QRectF(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k)
                .adjusted(-2, -2, 2, 2));
      }
    }
  }
  if (selected_line_ && selected_line_->page == page && !under_editor(selected_line_box())) {
    const onpdf::Rect r = selected_line_box();
    const QRectF box(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(design::selection_pen(selected_line_->info.editable));
    painter.drawRect(box.adjusted(-2, -2, 2, 2));
    if (drag_ == Drag::kMoveLine) {  // (#465)
      painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
      painter.drawRect(box.translated(move_delta_.x * k, move_delta_.y * k));
    }
  }
  if (selected_text_ && selected_text_->page == page && !under_editor(selected_text_->bbox)) {
    const onpdf::Rect& r = selected_text_->bbox;
    const QRectF box(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(design::selection_pen());
    painter.drawRect(box.adjusted(-2, -2, 2, 2));
    if (drag_ == Drag::kMoveText) {
      painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
      painter.drawRect(box.translated(move_delta_.x * k, move_delta_.y * k));
    }
    {
      // 핸들 (논리 8px): 이미지 = 모서리 4개, 텍스트 상자 = 좌우 2개 (폭)
      const QPointF mid_left(box.left(), box.center().y()),
          mid_right(box.right(), box.center().y());
      const bool image = selected_text_->kind == engine::ObjectKind::kImage;
      const std::vector<QPointF> handles =
          image ? std::vector<QPointF>{box.topLeft(), box.topRight(), box.bottomLeft(),
                                       box.bottomRight()}
                : std::vector<QPointF>{mid_left, mid_right};
      if (!selected_object_locked()) {  // 잠긴 원본 이미지는 핸들 없음 (#57)
        for (const QPointF& c : handles) design::paint_handle(painter, c);
      }
      painter.setBrush(Qt::NoBrush);
      if (drag_ == Drag::kResize) {
        const onpdf::Rect& p = resize_preview_;
        painter.setPen(design::selection_pen(true, 1, Qt::DashLine));
        painter.drawRect(
            QRectF(page_logical.x() + p.x * k, page_logical.y() + p.y * k, p.w * k, p.h * k));
      }
    }
  }
  if (drag_ == Drag::kInk && ink_page_ == page && ink_points_.size() >= 2) {
    QPen pen(design::to_qcolor(design::current().colors.ink_preview), std::max(1.0, 2.0 * k));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    QPolygonF poly;
    for (const onpdf::Point& p : ink_points_)
      poly << QPointF(page_logical.x() + p.x * k, page_logical.y() + p.y * k);
    painter.drawPolyline(poly);
  }
  if (drag_ == Drag::kErase && ink_page_ == page && !ink_points_.empty()) {  // 지우개 띠 (#395)
    const double r = erase_radius_pt() * k;
    QPen pen(design::to_qcolor(design::current().colors.ui_accent.with_alpha(60)),
             std::max(1.0, 2.0 * r));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    QPolygonF poly;
    for (const onpdf::Point& p : ink_points_)
      poly << QPointF(page_logical.x() + p.x * k, page_logical.y() + p.y * k);
    if (poly.size() == 1)
      painter.drawPoint(poly[0]);
    else
      painter.drawPolyline(poly);
  }
  if (drag_ == Drag::kShape && shape_page_ == page) {
    const onpdf::Rect r = shape_rect();
    QPen pen(
        design::to_qcolor(tool_ == AnnotationTool::kRedact ? design::current().colors.redaction_mark
                                                           : design::current().colors.ink_preview),
        std::max(1.0, 2.0 * k), Qt::DashLine);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const QRectF box(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k);
    if (tool_ == AnnotationTool::kCircle)
      painter.drawEllipse(box);
    else
      painter.drawRect(box);
  }
  if (drag_ == Drag::kLine && shape_page_ == page) {  // 긋는 중인 선·화살표 (#391)
    const onpdf::Point a = shape_anchor_, b = snapped_line_end();
    QPen pen(design::to_qcolor(design::current().colors.ink_preview), std::max(1.0, 2.0 * k),
             Qt::DashLine);
    pen.setCapStyle(Qt::RoundCap);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const QPointF pa(page_logical.x() + a.x * k, page_logical.y() + a.y * k);
    const QPointF pb(page_logical.x() + b.x * k, page_logical.y() + b.y * k);
    painter.drawLine(pa, pb);
    if (tool_ == AnnotationTool::kArrow && pa != pb) {  // 열린 화살표 머리 미리보기
      const double head = edit::line_end_length(2.0) * k;
      const double angle = std::atan2(pb.y() - pa.y(), pb.x() - pa.x());
      for (const double side : {std::numbers::pi / 6.0, -std::numbers::pi / 6.0}) {
        const double t = angle + std::numbers::pi + side;
        painter.drawLine(pb, pb + QPointF(head * std::cos(t), head * std::sin(t)));
      }
    }
  }
}

void DocumentView::on_text_index(int page, int generation,
                                 std::shared_ptr<const view::PageTextIndex> index, bool cancelled) {
  if (generation != doc_generation_) return;  // 이전 문서
  text_requested_.erase(page);
  if (cancelled) return;  // 취소된 요청은 다시 보이면 재요청된다
  if (!index)
    index = std::make_shared<const view::PageTextIndex>();  // 추출 실패: 빈 인덱스로 재요청 방지
  text_cache_[page] = std::move(index);
  resolve_pending_drag(page, *text_cache_[page]);
  emit text_index_ready(page);
  if (layout_ && page < layout_->page_count()) {
    const double d = dpr();
    const onpdf::Rect r = layout_->page_rect(page);
    viewport()->update(
        QRectF(horizontal_offset_logical() + r.x / d - horizontalScrollBar()->value(),
               r.y / d - verticalScrollBar()->value(), r.w / d, r.h / d)
            .toAlignedRect());
  }
}

const view::PageTextIndex* DocumentView::text_index(int page) const {
  auto it = text_cache_.find(page);
  return it == text_cache_.end() ? nullptr : it->second.get();
}

// ---------------------------------------------------------------- 좌표

onpdf::Point DocumentView::page_point_on(int page, QPointF viewport_pos) const {
  const double d = dpr();
  const onpdf::Point doc{
      (viewport_pos.x() - horizontal_offset_logical() + horizontalScrollBar()->value()) * d,
      (viewport_pos.y() + verticalScrollBar()->value()) * d};
  return layout_->page_px_to_pt(page, layout_->doc_to_page_px(page, doc));
}

std::optional<std::pair<int, onpdf::Point>> DocumentView::page_point_at(
    QPointF viewport_pos) const {
  if (!layout_ || layout_->page_count() == 0) return std::nullopt;
  const double d = dpr();
  const onpdf::Point doc{
      (viewport_pos.x() - horizontal_offset_logical() + horizontalScrollBar()->value()) * d,
      (viewport_pos.y() + verticalScrollBar()->value()) * d};
  const int page = layout_->page_at(doc);  // 두 쪽 보기면 x 로 왼쪽·오른쪽을 고른다
  if (page < 0) return std::nullopt;
  const onpdf::Point in_page = layout_->doc_to_page_px(page, doc);
  return std::make_pair(page, layout_->page_px_to_pt(page, in_page));
}

std::optional<std::pair<int, onpdf::Point>> DocumentView::reading_position() const {
  if (!layout_ || layout_->page_count() == 0) return std::nullopt;
  // 이동 함수들은 대상을 위 여백(top_margin) 만큼 아래에 둔다 → 그보다 1 논리 px 아래를 본다
  const double probe_y = layout_->top_margin() / dpr() + 1.0;
  auto hit = page_point_at(QPointF(viewport()->width() / 2.0, probe_y));
  if (!hit) return std::nullopt;
  auto& [page, pt] = *hit;
  if (pt.y > layout_->page_size_pt(page).height && page + 1 < layout_->page_count()) {
    page += 1;  // 간격은 위쪽 쪽에 귀속되므로 다음 쪽 맨 위로 본다
    pt = {0.0, 0.0};
  }
  return hit;
}

QPointF DocumentView::page_point_to_viewport(int page, onpdf::Point pt) const {
  if (!layout_) return {};
  const double d = dpr();
  const double s = layout_->scale();
  const onpdf::Point doc = layout_->page_px_to_doc(page, {pt.x * s, pt.y * s});
  return {horizontal_offset_logical() + doc.x / d - horizontalScrollBar()->value(),
          doc.y / d - verticalScrollBar()->value()};
}

view::TextPos DocumentView::position_at(QPointF viewport_pos) const {
  auto hit = page_point_at(viewport_pos);
  if (!hit) return {};
  const auto [page, pt] = *hit;
  const view::PageTextIndex* index = text_index(page);
  if (index == nullptr) return {page, 0};
  return {page, index->nearest_position(pt)};
}

void DocumentView::scroll_to_page_point(int page, onpdf::Point pt) {
  if (!layout_ || layout_->page_count() == 0) return;
  page = std::clamp(page, 0, layout_->page_count() - 1);
  const double d = dpr();
  const double s = layout_->scale();
  const onpdf::Point doc = layout_->page_px_to_doc(page, {pt.x * s, pt.y * s});
  scroll_to_anchored(page, doc.y / d - layout_->top_margin() / d);
}

// ---------------------------------------------------------------- 선택

void DocumentView::set_selection(view::TextPos anchor, view::TextPos focus) {
  const bool before = has_selection();
  const QRegion old_region = selection_region();
  selection_.set(anchor, focus);
  // 바뀐 선택 사각형만 다시 그린다 (긴 문서에서 드래그 중 전체 다시 그리기 방지)
  const QRegion dirty = old_region.united(selection_region());
  if (!dirty.isEmpty()) viewport()->update(dirty);
  if (before != has_selection()) emit selection_changed(has_selection());
}

void DocumentView::clear_selection() {
  pending_anchor_.reset();
  pending_focus_.reset();
  if (selection_.empty()) return;
  const QRegion old_region = selection_region();
  selection_.clear();
  if (!old_region.isEmpty()) viewport()->update(old_region);
  emit selection_changed(false);
}

QRegion DocumentView::selection_region() const {
  QRegion region;
  if (!layout_ || selection_.empty()) return region;
  const double d = dpr();
  const double k = layout_->scale() / d;  // 포인트 → 논리 px
  const double ox = horizontal_offset_logical() - horizontalScrollBar()->value();
  const double oy = -verticalScrollBar()->value();
  for (int page : layout_->pages_in(viewport_doc())) {
    const view::PageTextIndex* index = text_index(page);
    if (index == nullptr) continue;
    const view::TextRange range = selection_.range_on(page, index->char_count());
    if (range.empty()) continue;
    const onpdf::Rect pr = layout_->page_rect(page);
    const double px = ox + pr.x / d;
    const double py = oy + pr.y / d;
    for (const onpdf::Rect& r : index->selection_rects(range)) {
      region += QRectF(px + r.x * k, py + r.y * k, r.w * k, r.h * k)
                    .toAlignedRect()
                    .adjusted(-1, -1, 1, 1);
    }
  }
  return region;
}

view::TextPos DocumentView::drag_position(QPointF viewport_pos,
                                          std::optional<std::pair<int, onpdf::Point>>& pending) {
  auto hit = page_point_at(viewport_pos);
  if (!hit) {
    pending.reset();
    return {};
  }
  const auto [page, pt] = *hit;
  if (const view::PageTextIndex* index = text_index(page)) {
    pending.reset();
    return {page, index->nearest_position(pt)};
  }
  pending = *hit;  // 인덱스가 오면 resolve_pending_drag 가 실제 위치로 바꾼다
  return {page, 0};
}

void DocumentView::resolve_pending_drag(int page, const view::PageTextIndex& index) {
  view::TextPos anchor = selection_.anchor();
  view::TextPos focus = selection_.focus();
  bool changed = false;
  if (pending_anchor_ && pending_anchor_->first == page) {
    anchor = {page, index.nearest_position(pending_anchor_->second)};
    pending_anchor_.reset();
    changed = true;
  }
  if (pending_focus_ && pending_focus_->first == page) {
    focus = {page, index.nearest_position(pending_focus_->second)};
    pending_focus_.reset();
    changed = true;
  }
  if (changed && anchor.page >= 0) set_selection(anchor, focus);
}

void DocumentView::select_all_on_current_page() {
  pending_anchor_.reset();
  pending_focus_.reset();
  const int page = current_page();
  const view::PageTextIndex* index = text_index(page);
  if (page < 0 || index == nullptr || index->empty()) return;
  set_selection({page, 0}, {page, index->char_count()});
}

QString DocumentView::selected_text(bool* truncated) const {
  if (truncated) *truncated = false;
  if (selection_.empty()) return {};
  // 미로드 쪽은 워커에 동기 요청 (복사 시점에만, 상한 있음)
  std::unordered_map<int, std::shared_ptr<const view::PageTextIndex>> loaded;
  int budget = kMaxCopyPages;
  for (int page : selection_.pages()) {
    if (text_index(page) != nullptr) continue;
    if (budget-- <= 0) {
      if (truncated) *truncated = true;
      break;
    }
    auto result = handle_.load_text(page, engine::Priority::kHigh).get();
    if (result) loaded[page] = std::make_shared<const view::PageTextIndex>(std::move(*result));
  }
  const std::string text = selection_.text([&](int page) -> const view::PageTextIndex* {
    if (const auto* cached = text_index(page)) return cached;
    auto it = loaded.find(page);
    return it == loaded.end() ? nullptr : it->second.get();
  });
  return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

void DocumentView::paint_selection(QPainter& painter, int page, const QRectF& page_logical) {
  if (selection_.empty()) return;
  const view::PageTextIndex* index = text_index(page);
  if (index == nullptr) return;
  const view::TextRange range = selection_.range_on(page, index->char_count());
  if (range.empty()) return;
  const double k = layout_->scale() / dpr();  // 포인트 → 논리 px
  painter.setPen(Qt::NoPen);
  painter.setBrush(design::to_qcolor(design::current().colors.selection_fill));
  for (const onpdf::Rect& r : index->selection_rects(range)) {
    painter.drawRect(
        QRectF(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k));
  }
}

// ---------------------------------------------------------------- 검색

void DocumentView::set_search(const view::SearchSession* search) {
  search_ = search;
  viewport()->update();
}

void DocumentView::paint_search(QPainter& painter, int page, const QRectF& page_logical) {
  if (search_ == nullptr || !search_->active()) return;
  const std::vector<view::TextRange>* hits = search_->hits_on(page);
  const std::vector<std::vector<onpdf::Rect>>* rects = search_->rects_on(page);
  if (hits == nullptr || rects == nullptr) return;
  const auto current = search_->current();
  const double k = layout_->scale() / dpr();
  painter.setPen(Qt::NoPen);
  for (std::size_t i = 0; i < hits->size() && i < rects->size(); ++i) {
    const bool is_current = current && current->page == page && current->range == (*hits)[i];
    painter.setBrush(design::to_qcolor(is_current ? design::current().colors.search_current
                                                  : design::current().colors.search_hit));
    for (const onpdf::Rect& r : (*rects)[i]) {
      painter.drawRect(
          QRectF(page_logical.x() + r.x * k, page_logical.y() + r.y * k, r.w * k, r.h * k));
    }
  }
}

void DocumentView::reveal(int page, const std::vector<onpdf::Rect>& rects) {
  if (!layout_ || page < 0 || page >= layout_->page_count()) return;
  if (rects.empty()) {
    go_to_page(page);
    return;
  }
  const onpdf::Rect& r = rects.front();
  const QPointF top_left = page_point_to_viewport(page, {r.x, r.y});
  const QPointF bottom_right = page_point_to_viewport(page, {r.right(), r.bottom()});
  const QRectF target(top_left, bottom_right);
  const QRectF vp = QRectF(viewport()->rect()).adjusted(0, top_inset_, 0, 0);
  if (!vp.contains(target)) {
    if (target.top() < vp.top() || target.bottom() > vp.bottom()) {
      verticalScrollBar()->setValue(
          verticalScrollBar()->value() +
          static_cast<int>(std::lround(target.top() - vp.height() / 3.0)));
    }
    if (target.left() < vp.left() || target.right() > vp.right()) {
      horizontalScrollBar()->setValue(
          horizontalScrollBar()->value() +
          static_cast<int>(std::lround(target.left() - vp.width() / 4.0)));
    }
  }
  viewport()->update();
}

void DocumentView::update_hover(QPointF viewport_pos) {
  QString target;
  Qt::CursorShape cursor = Qt::ArrowCursor;
  std::optional<std::pair<int, std::string>> hover_now;
  std::optional<std::pair<int, std::string>> erase_now;
  if (tool_ == AnnotationTool::kNote || tool_ == AnnotationTool::kPen ||
      tool_ == AnnotationTool::kSquare || tool_ == AnnotationTool::kCircle ||
      tool_ == AnnotationTool::kImage || tool_ == AnnotationTool::kEraser || is_line_tool(tool_) ||
      tool_ == AnnotationTool::kStamp || tool_ == AnnotationTool::kSnapshot) {
    cursor = Qt::CrossCursor;
  }
  if (tool_ == AnnotationTool::kText || tool_ == AnnotationTool::kFreeText ||
      tool_ == AnnotationTool::kTypewriter)
    cursor = Qt::IBeamCursor;
  if (tool_ == AnnotationTool::kRedact) cursor = Qt::CrossCursor;
  QString tooltip;
  if (auto hit = page_point_at(viewport_pos)) {
    const auto [page, pt] = *hit;
    if (tool_ == AnnotationTool::kEraser) {
      // 펜은 획 거리로 (#395 — /Rect 안 빈 곳에서는 고르지 않는다), 그 밖은 /Rect 로 (#330)
      if (const engine::AnnotationInfo* a = eraser_target_at(page, pt)) {
        cursor = Qt::PointingHandCursor;
        erase_now = std::make_pair(page, a->id);
      }
    }
    if (tool_ == AnnotationTool::kRedact) {
      if (redaction_mark_at(page, pt) >= 0) {
        cursor = Qt::PointingHandCursor;
      } else if (const view::PageTextIndex* index = text_index(page);
                 index != nullptr && index->hit_test(pt)) {
        cursor = Qt::IBeamCursor;  // 글자 위 드래그는 줄별 표시
      }
    }
    if (tool_ == AnnotationTool::kSelect) {
      if (const int corner = annotation_handle_at(viewport_pos); corner >= 0) {  // #390
        cursor = (corner == 0 || corner == 3) ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor;
      } else if (line_handle_at(viewport_pos) >= 0) {  // 선 끝점 (#391)
        cursor = Qt::CrossCursor;
      } else if (const engine::AnnotationInfo* a = annotation_at(page, pt)) {
        cursor = annotation_movable_ && can_move_annotation(*a)
                     ? Qt::SizeAllCursor  // 끌어 옮길 수 있다 (#217)
                     : Qt::PointingHandCursor;
        if (a->kind == engine::AnnotationKind::kText && !a->contents.empty())
          tooltip = QString::fromStdString(a->contents);
      } else if (const engine::FormWidgetInfo* widget = widget_at(page, pt)) {
        const bool typing = widget->type == engine::FieldType::kText || widget->editable_combo;
        cursor = widget->read_only ? Qt::ArrowCursor
                 : typing          ? Qt::IBeamCursor
                                   : Qt::PointingHandCursor;
      } else if (const int handle = text_editable_ ? handle_at(viewport_pos) : -1; handle >= 0) {
        cursor = handle >= 4                    ? Qt::SizeHorCursor
                 : (handle == 0 || handle == 3) ? Qt::SizeFDiagCursor
                                                : Qt::SizeBDiagCursor;
      } else if (selected_text_ && selected_text_->page == page &&
                 selected_text_->bbox.contains(pt)) {
        cursor = text_editable_ && !selected_object_locked()
                     ? Qt::SizeAllCursor
                     : Qt::ArrowCursor;  // 선택한 상자 안: 끌어 옮길 수 있다 (권한 있을 때)
      } else if (!text_box_id_at(page, pt).empty()) {  // 커서 판정은 bbox 만 (리뷰 I1)
        cursor = Qt::PointingHandCursor;
      }
    }
    // 기존 줄 (#65)은 텍스트 도구에서만: 선택 도구의 글자 클릭은 글자 선택·링크에 쓴다
    if (tool_ == AnnotationTool::kText && text_editable_) {
      if (const engine::TextLineInfo* line = text_line_at(page, pt)) {
        cursor = line->editable ? Qt::IBeamCursor : Qt::ForbiddenCursor;
        if (selected_line_ && selected_line_->page == page && selected_line_->info.movable() &&
            selected_line_box().contains(pt))
          cursor = Qt::SizeAllCursor;  // 고른 줄은 끌어 옮긴다 (#465)
        hover_now = std::make_pair(page, line->id);
      }
    }
    if (const view::PageTextIndex* index = text_index(page);
        index != nullptr && cursor == Qt::ArrowCursor) {
      if (const view::Link* link = index->link_at(pt)) {
        cursor = Qt::PointingHandCursor;
        target = link->kind == view::LinkKind::kUri ? QString::fromStdString(link->uri)
                                                    : tr("Page %1").arg(link->page + 1);
      } else if (index->hit_test(pt)) {
        cursor = Qt::IBeamCursor;
      }
    }
  }
  if (hover_now != hovered_line_) {  // 점선 상자 갱신
    if (hovered_line_) update_page(hovered_line_->first);
    hovered_line_ = hover_now;
    if (hovered_line_) update_page(hovered_line_->first);
  }
  if (erase_now != hovered_annot_) {
    if (hovered_annot_) update_page(hovered_annot_->first);
    hovered_annot_ = erase_now;
    if (hovered_annot_) update_page(hovered_annot_->first);
  }
  if (space_held_) {  // 끌 준비 (#384): 누르면 대상이 아니라 화면을 잡는다
    cursor = Qt::OpenHandCursor;
    tooltip.clear();
  }
  viewport()->setCursor(cursor);
  if (!tooltip.isEmpty()) {
    QToolTip::showText(viewport()->mapToGlobal(viewport_pos.toPoint()), tooltip, viewport());
  } else if (QToolTip::isVisible()) {
    QToolTip::hideText();
  }
  if (target != hovered_target_) {
    hovered_target_ = target;
    emit link_hovered(target);
  }
}

void DocumentView::autoscroll_step() {
  if (drag_ != Drag::kText) {
    autoscroll_timer_.stop();
    return;
  }
  const QRect vp = viewport()->rect();
  int dy = 0;
  if (last_drag_pos_.y() < vp.top()) dy = static_cast<int>(last_drag_pos_.y() - vp.top());
  if (last_drag_pos_.y() > vp.bottom()) dy = static_cast<int>(last_drag_pos_.y() - vp.bottom());
  if (dy == 0) {
    autoscroll_timer_.stop();
    return;
  }
  verticalScrollBar()->setValue(verticalScrollBar()->value() + std::clamp(dy, -40, 40));
  set_selection(selection_.anchor(), drag_position(last_drag_pos_, pending_focus_));
}

// ---------------------------------------------------------------- 이벤트

void DocumentView::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  update_scrollbars();
  if (mode_ == ZoomMode::kCustom) {
    schedule_update();
  } else {
    resize_timer_.start();  // 맞춤 모드는 배율 재계산을 디바운스. 그 사이 기존 타일을 늘려 그린다
  }
}

void DocumentView::scrollContentsBy(int dx, int dy) {
  QAbstractScrollArea::scrollContentsBy(dx, dy);  // viewport()->update() 포함
  // 사용자 스크롤·배율 변경 등으로 고정한 값에서 벗어나면 이동 고정 쪽을 버리고 중앙 기준으로
  // 돌아간다
  if (nav_anchor_ && nav_anchor_->scroll != verticalScrollBar()->value()) nav_anchor_.reset();
  schedule_update();
  emit_page_if_changed();
}

void DocumentView::wheelEvent(QWheelEvent* event) {
  if (event->modifiers() & Qt::ControlModifier) {
    const double steps = event->angleDelta().y() / 120.0;
    if (steps != 0.0) set_zoom(zoom_ * std::pow(1.1, steps), event->position());
    event->accept();
    return;
  }
  QAbstractScrollArea::wheelEvent(event);
}

bool DocumentView::begin_pan(QMouseEvent* event) {
  const bool wanted =
      event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && space_held_);
  if (!wanted || !layout_ || drag_ != Drag::kNone) return false;
  drag_ = Drag::kPan;
  pan_button_ = event->button();
  pan_last_ = event->position();
  viewport()->setCursor(Qt::ClosedHandCursor);
  return true;
}

void DocumentView::end_pan() {
  if (drag_ != Drag::kPan) return;
  drag_ = Drag::kNone;
  update_hover(viewport()->mapFromGlobal(QCursor::pos()));  // 도구의 커서로 되돌린다
}

void DocumentView::keyReleaseEvent(QKeyEvent* event) {
  // 끄는 중에 스페이스를 먼저 놓아도 단추를 놓을 때까지 이어진다
  if (event->key() == Qt::Key_Space && space_held_) {
    if (!event->isAutoRepeat()) {
      space_held_ = false;
      if (drag_ == Drag::kNone) update_hover(viewport()->mapFromGlobal(QCursor::pos()));
    }
    event->accept();
    return;
  }
  QAbstractScrollArea::keyReleaseEvent(event);
}

void DocumentView::focusOutEvent(QFocusEvent* event) {
  // 다른 창으로 가면 놓는 이벤트가 오지 않는다
  space_held_ = false;
  end_pan();
  QAbstractScrollArea::focusOutEvent(event);
}

void DocumentView::keyPressEvent(QKeyEvent* event) {
  // 스페이스를 누른 채 끌면 화면이 따라온다 (#384). 글자 칸·편집기가 포커스를 가지면 여기로 오지
  // 않는다
  if (event->key() == Qt::Key_Space && layout_ && event->modifiers() == Qt::NoModifier) {
    if (!event->isAutoRepeat() && !space_held_) {
      space_held_ = true;
      if (drag_ == Drag::kNone) update_hover(viewport()->mapFromGlobal(QCursor::pos()));
    }
    event->accept();
    return;
  }
  QScrollBar* v = verticalScrollBar();
  // Enter: 선택한 텍스트 상자의 글 수정 (#390) — 두 번 클릭과 같다
  if (selected_annot_ && freetext_editable_ &&
      selected_annot_->info.kind == engine::AnnotationKind::kFreeText &&
      (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) {
    const engine::AnnotationInfo info = selected_annot_->info;
    emit annotation_edit_requested(selected_annot_->page, info);
    event->accept();
    return;
  }
  // 화살표: 선택한 펜·도형·메모를 1pt(Shift 10pt) 옮긴다 (#217)
  if (selected_annot_ && annotation_nudge_enabled_ && can_move_annotation(selected_annot_->info) &&
      (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
       event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
    const double step = (event->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
    onpdf::Point delta{event->key() == Qt::Key_Left    ? -step
                       : event->key() == Qt::Key_Right ? step
                                                       : 0.0,
                       event->key() == Qt::Key_Up     ? -step
                       : event->key() == Qt::Key_Down ? step
                                                      : 0.0};
    const engine::PageSize size = layout_->page_size_pt(selected_annot_->page);
    onpdf::Rect& b = selected_annot_->info.rect;
    delta.x = std::clamp(delta.x, -b.x, std::max(-b.x, size.width - b.right()));
    delta.y = std::clamp(delta.y, -b.y, std::max(-b.y, size.height - b.bottom()));
    if (delta.x != 0.0 || delta.y != 0.0) {
      // 보이는 선택 테두리를 바로 옮겨 연타가 누적되게 한다 (목록이 새로 오면 실제 값으로 바뀐다)
      b.x += delta.x;
      b.y += delta.y;
      if (selected_annot_->info.line) {  // 선은 선분 자체가 선택 표시다 (#391)
        for (onpdf::Point& p : selected_annot_->info.line->points) {
          p.x += delta.x;
          p.y += delta.y;
        }
      }
      update_page(selected_annot_->page);
      emit annotation_nudge_requested(selected_annot_->page,
                                      QString::fromStdString(selected_annot_->info.id), delta);
    }
    event->accept();
    return;
  }
  // 화살표: 고른 기존 줄·문단을 1pt(Shift 10pt) 옮긴다 (#465)
  if (selected_line_ && nudge_enabled_ && selected_line_->info.movable() &&
      (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
       event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
    line_edit_timer_.stop();
    const double step = (event->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
    const onpdf::Point delta = clamp_line_delta({event->key() == Qt::Key_Left    ? -step
                                                 : event->key() == Qt::Key_Right ? step
                                                                                 : 0.0,
                                                 event->key() == Qt::Key_Up     ? -step
                                                 : event->key() == Qt::Key_Down ? step
                                                                                : 0.0});
    if (delta.x != 0.0 || delta.y != 0.0) {
      shift_selected_line(delta);  // 연타가 누적되게 테두리를 먼저 옮긴다
      emit text_line_nudge_requested(selected_line_->page, selected_line_id(), delta);
    }
    event->accept();
    return;
  }
  // 화살표: 선택한 객체를 1pt(Shift 10pt) 옮긴다 (#49). 선택이 없으면 기존 스크롤
  if (selected_text_ && nudge_enabled_ &&
      (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right ||
       event->key() == Qt::Key_Up || event->key() == Qt::Key_Down)) {
    if (selected_object_locked()) {  // 잠긴 원본 이미지 (#57)
      emit locked_object_edit_attempted();
      event->accept();
      return;
    }
    const double step = (event->modifiers() & Qt::ShiftModifier) ? 10.0 : 1.0;
    onpdf::Point delta{event->key() == Qt::Key_Left    ? -step
                       : event->key() == Qt::Key_Right ? step
                                                       : 0.0,
                       event->key() == Qt::Key_Up     ? -step
                       : event->key() == Qt::Key_Down ? step
                                                      : 0.0};
    const engine::PageSize size = layout_->page_size_pt(selected_text_->page);
    const onpdf::Rect& b = selected_text_->bbox;
    delta.x = std::clamp(delta.x, -b.x, std::max(-b.x, size.width - b.right()));
    delta.y = std::clamp(delta.y, -b.y, std::max(-b.y, size.height - b.bottom()));
    if (delta.x != 0.0 || delta.y != 0.0) {
      // 보이는 선택 테두리를 바로 옮겨 연타가 누적되게 한다 (목록이 새로 오면 실제 값으로 바뀐다)
      selected_text_->bbox.x += delta.x;
      selected_text_->bbox.y += delta.y;
      update_page(selected_text_->page);
      emit object_nudge_requested(selected_text_->page, selected_text_->ids, delta);
    }
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Escape) {
    // 첫 Esc 는 선택·그리던 것을 지우고, 지울 것이 없으면 선택 도구로 돌아간다
    const bool had_something = has_selection() || selected_annot_ || selected_text_ ||
                               selected_line_ || selected_mark_ >= 0 || drag_ == Drag::kInk ||
                               drag_ == Drag::kErase || drag_ == Drag::kShape ||
                               drag_ == Drag::kResizeAnnotation ||
                               drag_ == Drag::kLine || drag_ == Drag::kLineEndpoint;
    if (drag_ == Drag::kResizeAnnotation || drag_ == Drag::kLineEndpoint) cancel_annotation_drag();
    clear_selection();
    clear_annotation_selection();
    clear_text_box_selection();
    clear_line_selection();
    select_redaction_mark(-1);
    if (drag_ == Drag::kInk || drag_ == Drag::kErase) {
      drag_ = Drag::kNone;
      ink_points_.clear();
      erase_id_.clear();
      viewport()->update();
    }
    if (drag_ == Drag::kShape || drag_ == Drag::kLine) {
      cancel_shape_drag();
      viewport()->update();
    }
    if (!had_something && tool_ != AnnotationTool::kSelect) emit select_tool_requested();
    event->accept();
    return;
  }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) &&
      selected_mark_ >= 0) {
    remove_selected_redaction_mark();  // 리댁션 표시 삭제 (#207)
    event->accept();
    return;
  }
  if (selected_line_ && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) {
    line_edit_timer_.stop();
    if (selected_line_->paragraph) {
      emit text_paragraph_edit_requested(selected_line_->page, selected_line_->info);
      event->accept();
      return;
    }
    emit text_line_edit_requested(selected_line_->page, selected_line_->info);
    event->accept();
    return;
  }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && selected_line_) {
    emit text_line_delete_requested(selected_line_->page, selected_line_->info);
    event->accept();
    return;
  }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && selected_annot_) {
    emit annotation_delete_requested(selected_annot_->page,
                                     QString::fromStdString(selected_annot_->info.id));
    event->accept();
    return;
  }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) &&
      selected_object_locked()) {
    emit locked_object_edit_attempted();  // 잠긴 원본 이미지 (#57)
    event->accept();
    return;
  }
  if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && selected_text_) {
    emit text_delete_requested(selected_text_->page, QString::fromStdString(selected_text_->box));
    event->accept();
    return;
  }
  switch (event->key()) {
    case Qt::Key_PageDown:
      v->setValue(v->value() + v->pageStep());
      break;
    case Qt::Key_PageUp:
      v->setValue(v->value() - v->pageStep());
      break;
    case Qt::Key_Home:
      v->setValue(v->minimum());
      break;
    case Qt::Key_End:
      v->setValue(v->maximum());
      break;
    default:
      QAbstractScrollArea::keyPressEvent(event);
      return;
  }
  event->accept();
}

void DocumentView::mousePressEvent(QMouseEvent* event) {
  if (drag_ == Drag::kPan || begin_pan(event)) {  // 화면 끌기 (#384): 도구·선택보다 먼저
    event->accept();
    return;
  }
  if (event->button() != Qt::LeftButton || !layout_) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  // 문서 위 편집기가 덮은 자리 (#342): 편집기 몫이다 — 두 번 클릭의 남은 누름이 포커스를 빼앗아
  // 편집기를 확정하지 않게 (보통은 편집기 위젯이 받지만 뷰포트로 바로 온 이벤트도 같게)
  if (inline_editor_ && !inline_editor_->isHidden() &&
      inline_editor_->geometry().contains(event->position().toPoint())) {
    event->accept();
    return;
  }
  setFocus();
  // 새 클릭은 이전 드래그의 보류 지점을 버린다 (늦게 온 인덱스가 새 선택을 덮어쓰지 않게)
  pending_anchor_.reset();
  pending_focus_.reset();
  press_pos_ = event->position();
  // 연속 클릭 수 (더블/트리플)
  const bool near_last = (event->position() - last_click_pos_).manhattanLength() < 6;
  click_count_ = (click_timer_.isValid() && click_timer_.elapsed() < kMultiClickMs && near_last)
                     ? click_count_ + 1
                     : 1;
  click_timer_.restart();
  last_click_pos_ = event->position();

  pressed_link_.reset();
  // 렌더가 거부된 쪽(#121)에는 주석·텍스트·이미지를 넣지 않는다 (AP 없이 저장되고 보이지도 않는다)
  if (tool_ != AnnotationTool::kSelect) {
    if (auto hit = page_point_at(event->position()); hit && refused_.contains(hit->first)) {
      emit tool_blocked(hit->first);
      return;
    }
  }
  // ---- 주석 도구 ----
  if (tool_ == AnnotationTool::kNote) {
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      emit note_requested(page, clamp_to_page(page, pt));
    }
    return;
  }
  if (tool_ == AnnotationTool::kText) {
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      // 두 번 클릭 자리 = 편집기 커서 (#342 — 수정 요청이 아니면 다음 편집 때 대상 밖이라 버려진다)
      if (click_count_ == 2) edit_click_ = std::make_pair(page, pt);
      // 수정해서 OnPdf 상자가 된 줄 (#141): 텍스트 도구에서도 클릭 = 상자 선택, 두 번 클릭 = 재수정
      if (auto box = text_editable_ ? text_box_at(page, pt) : std::nullopt;
          box && box->kind == engine::ObjectKind::kText) {
        const bool same =
            selected_text_ && selected_text_->page == page && selected_text_->box == box->box;
        if (!same) {
          clear_line_selection();
          select_text_box_internal(page, *box);
        } else if (click_count_ == 2) {
          emit text_edit_requested(page, *selected_text_);
        }
        return;
      }
      // 기존 줄 (#65): 클릭 = 선택, 같은 줄 두 번 클릭 = 수정. 빈 곳 클릭 = 새 텍스트
      // 문단 (#248): 문단에 속한 줄은 세 번 클릭 = 문단 선택(두 번 클릭 수정은 세 번째 클릭을
      // 기다린 뒤), 문단을 고른 상태의 두 번 클릭·Enter = 문단 수정
      if (const engine::TextLineInfo* line = text_editable_ ? text_line_at(page, pt) : nullptr) {
        // 줄 목록을 다시 받으면 포인터가 바뀌므로 id 로 비교한다
        const bool same_paragraph = selected_line_ && selected_line_->paragraph &&
                                    selected_line_->page == page && line->paragraph != nullptr &&
                                    selected_line_->info.paragraph != nullptr &&
                                    selected_line_->info.paragraph->id == line->paragraph->id;
        if (same_paragraph) {
          if (click_count_ == 2) {
            emit text_paragraph_edit_requested(page, selected_line_->info);
          } else if (click_count_ == 1) {
            start_line_drag(page, event->position());
          }
          return;
        }
        const bool same =
            selected_line_ && selected_line_->page == page && selected_line_->info.id == line->id;
        if (same && click_count_ >= 3 && line->paragraph != nullptr) {
          line_edit_timer_.stop();
          select_paragraph();
          return;
        }
        if (same && click_count_ == 2 && line->paragraph != nullptr) {
          line_edit_timer_.start();
          return;
        }
        if (!same) {
          line_edit_timer_.stop();  // 다른 줄을 골랐다 — 앞 줄의 늦춘 수정은 버린다
          const int previous_page = selected_line_ ? selected_line_->page : -1;
          selected_line_ = SelectedLine{page, *line};
          if (previous_page >= 0 && previous_page != page) update_page(previous_page);
          update_page(page);
          emit text_line_selected(true, page, selected_line_->info);
        } else if (click_count_ == 2) {
          emit text_line_edit_requested(page, selected_line_->info);
        } else if (click_count_ == 1) {
          start_line_drag(page, event->position());
        }
        return;
      }
      if (selected_line_) {  // 줄 밖 클릭: 먼저 선택만 푼다
        clear_line_selection();
        return;
      }
      emit text_requested(page, clamp_to_page(page, pt));
    }
    return;
  }
  if (tool_ == AnnotationTool::kImage) {
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      emit image_requested(page, clamp_to_page(page, pt));
    }
    return;
  }
  if (tool_ == AnnotationTool::kEraser) {  // 한 번 누름 = 주석 하나 (#330), 펜 위 끌기 = 자르기 (#395)
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      if (const engine::AnnotationInfo* ink = erasable_ink_at(page, pt)) {
        // 놓을 때 판정: 4pt 미만이면 한 번 누르기(삭제), 넘으면 경로로 자른다
        ink_page_ = page;
        ink_points_ = {clamp_to_page(page, pt)};
        erase_id_ = ink->id;
        drag_ = Drag::kErase;
      } else if (const engine::AnnotationInfo* a = eraser_target_at(page, pt)) {
        emit annotation_erase_requested(page, QString::fromStdString(a->id));
      } else if (widget_at(page, pt) != nullptr || locked_annotation_at(page, pt)) {
        emit erase_refused();
      }
    }
    return;
  }
  if (tool_ == AnnotationTool::kPen) {
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      ink_page_ = page;
      ink_points_ = {clamp_to_page(page, pt)};
      drag_ = Drag::kInk;
    }
    return;
  }
  if (tool_ == AnnotationTool::kSquare || tool_ == AnnotationTool::kCircle ||
      tool_ == AnnotationTool::kFreeText || tool_ == AnnotationTool::kStamp ||
      tool_ == AnnotationTool::kSnapshot) {  // 텍스트 상자(#390)·도장(#392)·스냅숏(#395)도 사각형 끌기
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      shape_page_ = page;
      shape_anchor_ = shape_corner_ = clamp_to_page(page, pt);
      drag_ = Drag::kShape;
    }
    return;
  }
  if (tool_ == AnnotationTool::kTypewriter) {  // 클릭 자리 = 글 왼쪽 위 (#390)
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      const onpdf::Point at = clamp_to_page(page, pt);
      emit freetext_requested(page, onpdf::Rect{at.x, at.y, 0.0, 0.0}, true);
    }
    return;
  }
  if (is_line_tool(tool_)) {  // 선·화살표 긋기 (#391)
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      shape_page_ = page;
      shape_anchor_ = shape_corner_ = clamp_to_page(page, pt);
      line_snap_ = event->modifiers().testFlag(Qt::ShiftModifier);
      drag_ = Drag::kLine;
    }
    return;
  }
  if (tool_ == AnnotationTool::kRedact) {  // #207
    auto hit = page_point_at(event->position());
    if (!hit) {
      select_redaction_mark(-1);
      return;
    }
    const auto [page, pt] = *hit;
    if (const int mark = redaction_mark_at(page, pt); mark >= 0) {
      select_redaction_mark(mark);  // 표시 클릭 = 선택 (Delete 로 지운다)
      clear_selection();
      drag_ = Drag::kNone;
      return;
    }
    select_redaction_mark(-1);
    const view::PageTextIndex* index = text_index(page);
    if (index == nullptr || !index->hit_test(pt)) {
      // 글자 밖: 사각형 드래그 (놓으면 표시)
      clear_selection();
      shape_page_ = page;
      shape_anchor_ = shape_corner_ = clamp_to_page(page, pt);
      drag_ = Drag::kShape;
      return;
    }
    // 글자 위: 아래 글자 선택 경로로 이어진다 (놓으면 줄별 표시)
  }
  if (tool_ == AnnotationTool::kSelect) {
    // 선택한 텍스트 상자의 모서리 핸들 (#390): 주석 판정보다 먼저 (핸들은 상자 밖에 반쯤 걸친다)
    if (const int handle = click_count_ == 1 ? annotation_handle_at(event->position()) : -1;
        handle >= 0) {
      annot_resize_handle_ = handle;
      annot_resize_preview_ = selected_annot_->info.rect;
      drag_ = Drag::kResizeAnnotation;
      return;
    }
    // 선택한 선의 끝점 핸들 (#391): 선분 판정보다 먼저
    if (const int handle = click_count_ == 1 ? line_handle_at(event->position()) : -1;
        handle >= 0) {
      line_handle_ = handle;
      line_drag_points_ = selected_annot_->info.line->points;
      drag_ = Drag::kLineEndpoint;
      return;
    }
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      if (const engine::AnnotationInfo* a = annotation_at(page, pt)) {
        const bool same =
            selected_annot_ && selected_annot_->page == page && selected_annot_->info.id == a->id;
        const engine::AnnotationInfo info = *a;  // 캐시가 바뀌어도 안전하게 복사
        select_annotation_internal(page, info);
        if (same && click_count_ == 2) {
          emit annotation_edit_requested(page, info);
          drag_ = Drag::kNone;
          return;
        }
        // 펜·도형·메모는 누른 채 끌면 옮긴다 (#217). 문턱 전에 놓으면 선택만
        if (click_count_ == 1 && annotation_movable_ &&
            can_move_annotation(info)) {  // 말풍선 상자(#390)·막힌 선(#391)은 안 옮긴다
          move_start_pt_ = pt;
          move_delta_ = {};
          drag_ = Drag::kMoveAnnotation;
          return;
        }
        drag_ = Drag::kNone;
        return;
      }
    }
    if (selected_annot_) clear_annotation_selection();
    if (auto hit = page_point_at(event->position())) {
      const auto [page, pt] = *hit;
      // 폼 칸 (#51): 주석 다음, 쪽 객체보다 먼저. 처리는 수신자(MainWindow)가 종류·권한에 따라
      if (const engine::FormWidgetInfo* widget = widget_at(page, pt)) {
        if (selected_text_ || reselect_text_page_ >= 0) clear_text_box_selection();
        clear_line_selection();
        clear_selection();
        const engine::FormWidgetInfo copy = *widget;  // 수신자가 캐시를 바꿀 수 있다
        drag_ = Drag::kNone;
        emit form_field_clicked(page, copy);
        return;
      }
      // 선택한 상자의 두 번 클릭은 핸들보다 먼저: 폭 핸들이 상자 안쪽 가장자리와 겹친다 (#49)
      if (click_count_ == 2 && selected_text_ && selected_text_->page == page &&
          selected_text_->bbox.contains(pt) && selected_text_->kind == engine::ObjectKind::kText) {
        edit_click_ = std::make_pair(page, pt);
        emit text_edit_requested(page, *selected_text_);
        drag_ = Drag::kNone;
        return;
      }
      // 선택한 객체의 핸들: 이미지 모서리 = 크기, 텍스트 좌우 = 폭 (#49)
      if (const int handle = text_editable_ ? handle_at(event->position()) : -1; handle >= 0) {
        resize_handle_ = handle;
        resize_preview_ = selected_text_->bbox;
        drag_ = Drag::kResize;
        return;
      }
      // 선택된 상자 안을 누르면 이동 드래그, 다른 상자를 누르면 그 상자 선택, 두 번 클릭은 편집
      if (selected_text_ && selected_text_->page == page && selected_text_->bbox.contains(pt)) {
        if (click_count_ == 2) {
          if (selected_text_->kind == engine::ObjectKind::kText)
            emit text_edit_requested(page, *selected_text_);
          drag_ = Drag::kNone;
          return;
        }
        if (!text_editable_) {  // 권한 없음·바쁨: 이동 드래그를 시작하지 않는다 (리뷰 I2)
          drag_ = Drag::kNone;
          return;
        }
        if (selected_object_locked()) {  // 잠긴 원본 이미지: 선택만 (#57)
          emit locked_object_edit_attempted();
          drag_ = Drag::kNone;
          return;
        }
        move_start_pt_ = pt;
        move_delta_ = {};
        drag_ = Drag::kMoveText;
        return;
      }
      if (auto box = text_box_at(page, pt)) {
        clear_line_selection();
        select_text_box_internal(page, *box);
        // 선택되지 않았던 상자의 드래그는 이동이 아니라 글자 선택이다 (#141): 아래 글자 선택 경로로
        // 이어진다 (이미 선택된 상자 안의 드래그만 이동). 두 번 클릭은 글자 선택 뒤에도 편집이 아닌
        // 단어 선택 — 편집은 선택된 상자에서 두 번 클릭
        if (box->kind != engine::ObjectKind::kText) {
          drag_ = Drag::kNone;
          return;
        }
      } else {
        if (selected_text_) clear_text_box_selection();
        clear_line_selection();
        // 보기·주석·편집 탭 (#342·#469): 편집할 수 있는 기존 줄의 두 번 클릭 = 수정 (문단이면
        // 문단). 편집할 수 없는 줄은 아래 낱말 선택 그대로
        if (click_count_ == 2 && double_click_edits_ && text_editable_) {
          if (const engine::TextLineInfo* line = text_line_at(page, pt);
              line != nullptr && line->editable) {
            const engine::TextLineInfo info = *line;  // 수신자가 캐시를 바꿀 수 있다
            clear_selection();
            drag_ = Drag::kNone;
            edit_click_ = std::make_pair(page, pt);
            if (info.paragraph != nullptr)
              emit text_paragraph_edit_requested(page, info);
            else
              emit text_line_edit_requested(page, info);
            return;
          }
        }
      }
    } else {
      if (selected_text_) clear_text_box_selection();
      clear_line_selection();
    }
  }
  if (auto hit = page_point_at(event->position())) {
    const auto [page, pt] = *hit;
    if (const view::PageTextIndex* index = text_index(page)) {
      // 링크는 단일 클릭에서만 활성화 (더블클릭이 두 번 열지 않도록). 마크업 도구에서는 링크를 열지
      // 않는다
      if (const view::Link* link = index->link_at(pt);
          link != nullptr && click_count_ == 1 && tool_ == AnnotationTool::kSelect) {
        pressed_link_ = *link;
        drag_ = Drag::kMaybeLink;
        return;
      }
      if (click_count_ >= 3) {
        // 글자 위면 그 글자의 줄, 아니면 가장 가까운 위치의 줄 (줄 끝은 그 줄에 귀속)
        int ch = index->hit_test(pt).value_or(-1);
        if (ch < 0) {
          const int pos = index->nearest_position(pt);
          ch = std::clamp(pos > 0 ? pos - 1 : 0, 0, std::max(0, index->char_count() - 1));
        }
        const view::TextRange line = index->line_at(ch);
        if (!line.empty()) set_selection({page, line.start}, {page, line.end});
        drag_ = Drag::kNone;
        return;
      }
      if (click_count_ == 2) {
        if (auto ch = index->hit_test(pt)) {
          const view::TextRange word = index->word_at(*ch);
          set_selection({page, word.start}, {page, word.end});
          drag_ = Drag::kNone;
          return;
        }
      }
    }
  }
  pending_focus_.reset();
  const view::TextPos anchor = drag_position(event->position(), pending_anchor_);
  if (anchor.page < 0) {
    clear_selection();
    return;
  }
  drag_ = Drag::kText;
  set_selection(anchor, anchor);  // 빈 선택으로 시작
}

void DocumentView::mouseMoveEvent(QMouseEvent* event) {
  if (drag_ == Drag::kPan) {
    if (!(event->buttons() & pan_button_)) {  // 놓는 이벤트를 놓쳤다
      end_pan();
      return;
    }
    const QPoint delta = (event->position() - pan_last_).toPoint();
    pan_last_ += delta;  // 반올림한 나머지는 다음 이동에 더해진다
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
    return;
  }
  if (drag_ == Drag::kInk || drag_ == Drag::kErase) {
    if (ink_page_ >= 0) {
      // 다른 쪽 위로 나가도 시작한 쪽의 좌표로 투영한 뒤 쪽 안으로 클램프한다 (옆 쪽 좌표를 자르면
      // 가장자리로 튄다)
      const onpdf::Point previous = ink_points_.back();
      const onpdf::Point next =
          clamp_to_page(ink_page_, page_point_on(ink_page_, event->position()));
      const double k = layout_->scale() / dpr();
      // 지우개(#395)는 2px 미만 이동을 버린다 — 경로 점 수가 자르기 비용이다
      if (drag_ == Drag::kErase && std::hypot(next.x - previous.x, next.y - previous.y) * k < 2.0)
        return;
      ink_points_.push_back(next);
      // 방금 추가된 선분 영역만 다시 그린다 (쪽 전체 갱신은 고배율에서 느리다)
      const QPointF a = page_point_to_viewport(ink_page_, previous);
      const QPointF b = page_point_to_viewport(ink_page_, next);
      const double band = drag_ == Drag::kErase ? 2.0 * erase_radius_pt() * k : 2.0 * k;
      const double margin = std::max(6.0, band) + 2.0;
      viewport()->update(
          QRectF(a, b).normalized().adjusted(-margin, -margin, margin, margin).toAlignedRect());
    }
    return;
  }
  if (drag_ == Drag::kResize) {
    if (selected_text_) {
      const int page = selected_text_->page;
      const onpdf::Point pt = clamp_to_page(page, page_point_on(page, event->position()));
      resize_preview_ = resized_rect(pt, !(event->modifiers() & Qt::ShiftModifier));
      update_page(page);
    }
    return;
  }
  if (drag_ == Drag::kResizeAnnotation) {  // #390
    if (selected_annot_) {
      const int page = selected_annot_->page;
      annot_resize_preview_ = resized_annotation_rect(page_point_on(page, event->position()));
      update_page(page);
    }
    return;
  }
  if (drag_ == Drag::kLineEndpoint) {  // #391
    if (selected_annot_ && line_handle_ >= 0 &&
        static_cast<std::size_t>(line_handle_) < line_drag_points_.size()) {
      const int page = selected_annot_->page;
      line_drag_points_[static_cast<std::size_t>(line_handle_)] =
          clamp_to_page(page, page_point_on(page, event->position()));
      update_page(page);
    }
    return;
  }
  if (drag_ == Drag::kLine) {  // #391: 시작한 쪽 좌표로 투영해 쪽 안으로 클램프
    if (shape_page_ >= 0) {
      shape_corner_ = clamp_to_page(shape_page_, page_point_on(shape_page_, event->position()));
      line_snap_ = event->modifiers().testFlag(Qt::ShiftModifier);
      update_page(shape_page_);
    }
    return;
  }
  if (drag_ == Drag::kMoveAnnotation) {
    if (selected_annot_) {
      const int page = selected_annot_->page;
      const onpdf::Point now = page_point_on(page, event->position());
      onpdf::Point delta{now.x - move_start_pt_.x, now.y - move_start_pt_.y};
      // 주석이 쪽 밖으로 나가지 않게 Δ 를 클램프 (텍스트 상자와 같은 규칙)
      const engine::PageSize size = layout_->page_size_pt(page);
      const onpdf::Rect& b = selected_annot_->info.rect;
      delta.x = std::clamp(delta.x, -b.x, std::max(-b.x, size.width - b.right()));
      delta.y = std::clamp(delta.y, -b.y, std::max(-b.y, size.height - b.bottom()));
      move_delta_ = delta;
      update_page(page);
    }
    return;
  }
  if (drag_ == Drag::kMoveLine) {
    if (selected_line_) {
      const onpdf::Point now = page_point_on(selected_line_->page, event->position());
      move_delta_ = clamp_line_delta({now.x - move_start_pt_.x, now.y - move_start_pt_.y});
      update_page(selected_line_->page);
    }
    return;
  }
  if (drag_ == Drag::kMoveText) {
    if (selected_text_) {
      const int page = selected_text_->page;
      onpdf::Point now = page_point_on(page, event->position());
      onpdf::Point delta{now.x - move_start_pt_.x, now.y - move_start_pt_.y};
      // 상자가 쪽 밖으로 나가지 않게 Δ 를 클램프
      const engine::PageSize size = layout_->page_size_pt(page);
      const onpdf::Rect& b = selected_text_->bbox;
      delta.x = std::clamp(delta.x, -b.x, std::max(-b.x, size.width - b.right()));
      delta.y = std::clamp(delta.y, -b.y, std::max(-b.y, size.height - b.bottom()));
      move_delta_ = delta;
      update_page(page);
    }
    return;
  }
  if (drag_ == Drag::kShape) {
    if (shape_page_ >= 0) {
      // 이전·현재 도형 영역만 다시 그린다 (펜과 같은 이유). 시작한 쪽 좌표로 투영해 쪽 안으로
      // 클램프
      const onpdf::Rect before = shape_rect();
      shape_corner_ = clamp_to_page(shape_page_, page_point_on(shape_page_, event->position()));
      const onpdf::Rect after = shape_rect();
      const double margin = std::max(6.0, 2.0 * layout_->scale() / dpr()) + 2.0;
      for (const onpdf::Rect& r : {before, after}) {
        const QPointF a = page_point_to_viewport(shape_page_, {r.x, r.y});
        const QPointF b = page_point_to_viewport(shape_page_, {r.right(), r.bottom()});
        viewport()->update(
            QRectF(a, b).normalized().adjusted(-margin, -margin, margin, margin).toAlignedRect());
      }
    }
    return;
  }
  if (drag_ == Drag::kText) {
    last_drag_pos_ = event->position();
    set_selection(selection_.anchor(), drag_position(event->position(), pending_focus_));
    const QRect vp = viewport()->rect();
    if (!vp.contains(event->position().toPoint())) {
      if (!autoscroll_timer_.isActive()) autoscroll_timer_.start();
    } else {
      autoscroll_timer_.stop();
    }
    return;
  }
  if (drag_ == Drag::kMaybeLink) {
    if ((event->position() - press_pos_).manhattanLength() >= kLinkClickSlop) {
      // 링크 위에서 끌면 텍스트 선택으로 전환
      drag_ = Drag::kText;
      pressed_link_.reset();
      const view::TextPos anchor = drag_position(press_pos_, pending_anchor_);
      set_selection(anchor, drag_position(event->position(), pending_focus_));
    }
    return;
  }
  update_hover(event->position());
}

void DocumentView::mouseReleaseEvent(QMouseEvent* event) {
  if (drag_ == Drag::kPan) {
    if (event->button() == pan_button_) end_pan();
    event->accept();
    return;
  }
  if (event->button() != Qt::LeftButton) {
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }
  autoscroll_timer_.stop();
  if (drag_ == Drag::kErase) {  // 지우개 끌기 (#395)
    drag_ = Drag::kNone;
    const int page = ink_page_;
    std::vector<onpdf::Point> path = std::move(ink_points_);
    const std::string id = std::move(erase_id_);
    ink_points_.clear();
    erase_id_.clear();
    ink_page_ = -1;
    if (page >= 0) update_page(page);
    if (page < 0 || path.empty()) return;
    double travel = 0.0;  // 시작점에서 가장 멀리 간 거리 (쪽 포인트)
    for (const onpdf::Point& p : path)
      travel = std::max(travel, std::hypot(p.x - path[0].x, p.y - path[0].y));
    if (travel < 4.0) {  // 한 번 누르기 = 주석 전체 삭제 (#330 그대로)
      emit annotation_erase_requested(page, QString::fromStdString(id));
      return;
    }
    emit ink_erase_requested(page, QString::fromStdString(id), path, erase_radius_pt());
    return;
  }
  if (drag_ == Drag::kInk) {
    drag_ = Drag::kNone;
    const int page = ink_page_;
    std::vector<onpdf::Point> points = std::move(ink_points_);
    ink_points_.clear();
    ink_page_ = -1;
    if (page >= 0) update_page(page);
    if (page >= 0 && points.size() >= 2) {
      double x0 = points[0].x, y0 = points[0].y, x1 = x0, y1 = y0;
      for (const auto& p : points) {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
      }
      emit ink_requested(page, points, onpdf::Rect{x0 - 2, y0 - 2, x1 - x0 + 4, y1 - y0 + 4});
    }
    return;
  }
  if (drag_ == Drag::kResize) {
    drag_ = Drag::kNone;
    const int handle = std::exchange(resize_handle_, -1);
    if (selected_text_) {
      update_page(selected_text_->page);
      const onpdf::Rect& b = selected_text_->bbox;
      const onpdf::Rect& r = resize_preview_;
      if (std::abs(r.x - b.x) >= 1 || std::abs(r.y - b.y) >= 1 || std::abs(r.w - b.w) >= 1 ||
          std::abs(r.h - b.h) >= 1) {
        const QString key = QString::fromStdString(selected_text_->box);
        if (handle >= 4) {
          emit text_width_requested(selected_text_->page, key, r.x, r.w);
        } else {
          emit object_resize_requested(selected_text_->page, key, b, r);
        }
      }
    }
    return;
  }
  if (drag_ == Drag::kResizeAnnotation) {  // #390
    drag_ = Drag::kNone;
    annot_resize_handle_ = -1;
    if (selected_annot_) {
      update_page(selected_annot_->page);
      const onpdf::Rect& b = selected_annot_->info.rect;
      const onpdf::Rect& r = annot_resize_preview_;
      if (std::abs(r.x - b.x) >= 1 || std::abs(r.y - b.y) >= 1 || std::abs(r.w - b.w) >= 1 ||
          std::abs(r.h - b.h) >= 1) {
        emit annotation_resize_requested(selected_annot_->page,
                                         QString::fromStdString(selected_annot_->info.id), r);
      }
    }
    return;
  }
  if (drag_ == Drag::kLineEndpoint) {  // #391
    drag_ = Drag::kNone;
    const int handle = std::exchange(line_handle_, -1);
    const std::vector<onpdf::Point> points = std::exchange(line_drag_points_, {});
    if (selected_annot_ && selected_annot_->info.line && handle >= 0 &&
        points.size() == selected_annot_->info.line->points.size()) {
      update_page(selected_annot_->page);
      const onpdf::Point before =
          selected_annot_->info.line->points[static_cast<std::size_t>(handle)];
      const onpdf::Point after = points[static_cast<std::size_t>(handle)];
      if (std::hypot(after.x - before.x, after.y - before.y) >= 1.0) {
        emit line_endpoints_requested(selected_annot_->page,
                                      QString::fromStdString(selected_annot_->info.id), points);
      }
    }
    return;
  }
  if (drag_ == Drag::kLine) {  // #391: 4pt 미만은 실수로 누른 클릭
    drag_ = Drag::kNone;
    const int page = shape_page_;
    const onpdf::Point from = shape_anchor_;
    const onpdf::Point to = clamp_to_page(page, snapped_line_end());
    shape_page_ = -1;
    line_snap_ = false;
    if (page >= 0) update_page(page);
    if (page >= 0 && std::hypot(to.x - from.x, to.y - from.y) >= 4.0)
      emit line_requested(page, from, to, tool_ == AnnotationTool::kArrow);
    return;
  }
  if (drag_ == Drag::kMoveAnnotation) {
    drag_ = Drag::kNone;
    const onpdf::Point delta = std::exchange(move_delta_, {});
    if (selected_annot_) {
      update_page(selected_annot_->page);
      if (std::abs(delta.x) >= kMoveThresholdPt || std::abs(delta.y) >= kMoveThresholdPt) {
        emit annotation_move_requested(selected_annot_->page,
                                       QString::fromStdString(selected_annot_->info.id), delta);
      }
    }
    return;
  }
  if (drag_ == Drag::kMoveLine) {  // (#465)
    drag_ = Drag::kNone;
    const onpdf::Point delta = std::exchange(move_delta_, {});
    if (selected_line_) {
      update_page(selected_line_->page);
      if (std::abs(delta.x) >= kMoveThresholdPt || std::abs(delta.y) >= kMoveThresholdPt) {
        shift_selected_line(delta);
        emit text_line_move_requested(selected_line_->page, selected_line_id(), delta);
      }
    }
    return;
  }
  if (drag_ == Drag::kMoveText) {
    drag_ = Drag::kNone;
    const onpdf::Point delta = move_delta_;
    move_delta_ = {};
    if (selected_text_) {
      update_page(selected_text_->page);
      if (std::abs(delta.x) >= kMoveThresholdPt || std::abs(delta.y) >= kMoveThresholdPt) {
        emit text_move_requested(selected_text_->page, selected_text_->ids, delta);
      }
    }
    return;
  }
  if (drag_ == Drag::kShape) {
    drag_ = Drag::kNone;
    const int page = shape_page_;
    const onpdf::Rect rect = shape_rect();
    shape_page_ = -1;
    if (page >= 0) update_page(page);
    // 실수로 누른 클릭(4pt 미만)은 도형을 만들지 않는다
    if (page >= 0 && rect.w >= 4.0 && rect.h >= 4.0 && tool_ == AnnotationTool::kRedact) {
      add_redaction_marks({engine::RedactionMark{page, rect}});  // #207
      return;
    }
    if (tool_ == AnnotationTool::kSnapshot) {  // #395: 4pt 미만은 무시, 도구 유지
      if (page >= 0 && rect.w >= 4.0 && rect.h >= 4.0) emit snapshot_requested(page, rect);
      return;
    }
    if (page >= 0 && tool_ == AnnotationTool::kStamp) {  // #392: 클릭이면 왼쪽 위만 넘긴다
      emit stamp_requested(page, rect.w < 4.0 || rect.h < 4.0
                                     ? onpdf::Rect{shape_anchor_.x, shape_anchor_.y, 0.0, 0.0}
                                     : rect);
      return;
    }
    if (page >= 0 && tool_ == AnnotationTool::kFreeText) {  // #390: 클릭이면 기본 크기 상자
      onpdf::Rect box = rect;
      if (box.w < 4.0 || box.h < 4.0) {
        constexpr double kDefaultW = 160.0, kDefaultH = 40.0;
        const engine::PageSize size = layout_->page_size_pt(page);
        box = {std::clamp(shape_anchor_.x, 0.0, std::max(0.0, size.width - kDefaultW)),
               std::clamp(shape_anchor_.y, 0.0, std::max(0.0, size.height - kDefaultH)),
               std::min(kDefaultW, size.width), std::min(kDefaultH, size.height)};
      }
      emit freetext_requested(page, box, false);
      return;
    }
    if (page >= 0 && rect.w >= 4.0 && rect.h >= 4.0) {
      emit shape_requested(page,
                           tool_ == AnnotationTool::kSquare ? engine::AnnotationKind::kSquare
                                                            : engine::AnnotationKind::kCircle,
                           rect);
    }
    return;
  }
  const bool was_text_drag = drag_ == Drag::kText;
  if (drag_ == Drag::kMaybeLink && pressed_link_) {
    const view::Link link = *pressed_link_;
    pressed_link_.reset();
    drag_ = Drag::kNone;
    emit link_activated(link);
    return;
  }
  drag_ = Drag::kNone;
  update_hover(event->position());
  // 마크업 도구: 드래그를 놓으면 선택 범위가 바로 주석이 된다 (인덱스 없는 쪽은 빠진다)
  if (was_text_drag && tool_ != AnnotationTool::kSelect && !selection_.empty()) {
    MarkupItems items = selection_markup_items(tool_ == AnnotationTool::kRedact);
    // 거부된 쪽(#121)의 범위는 뺀다
    for (auto it = items.begin(); it != items.end();) {
      if (refused_.contains(it->first)) {
        emit tool_blocked(it->first);
        it = items.erase(it);
      } else {
        ++it;
      }
    }
    if (tool_ == AnnotationTool::kRedact) {  // 글자 드래그 → 줄별 표시 (#207)
      std::vector<engine::RedactionMark> marks;
      for (const auto& [page, rects] : items) {
        for (const onpdf::Rect& r : rects) marks.push_back(engine::RedactionMark{page, r});
      }
      clear_selection();
      add_redaction_marks(std::move(marks));
      return;
    }
    if (!items.empty()) {
      const engine::AnnotationKind kind =
          tool_ == AnnotationTool::kHighlight   ? engine::AnnotationKind::kHighlight
          : tool_ == AnnotationTool::kUnderline ? engine::AnnotationKind::kUnderline
                                                : engine::AnnotationKind::kStrikeOut;
      emit markup_requested(kind, items);
    }
  }
}

void DocumentView::mouseDoubleClickEvent(QMouseEvent* event) {
  // Qt 가 두 번째 press 대신 보내는 이벤트. 우리 클릭 카운터로 처리하도록 press 로 넘긴다
  mousePressEvent(event);
}

void DocumentView::leaveEvent(QEvent* event) {
  QAbstractScrollArea::leaveEvent(event);
  if (!hovered_target_.isEmpty()) {
    hovered_target_.clear();
    emit link_hovered({});
  }
}

bool DocumentView::selection_contains(int page, onpdf::Point pt) const {
  if (selection_.empty() || !selection_.contains_page(page)) return false;
  const view::PageTextIndex* index = text_index(page);
  if (index == nullptr) return false;
  const view::TextRange range = selection_.range_on(page, index->char_count());
  for (const onpdf::Rect& r : index->selection_rects(range))
    if (r.contains(pt)) return true;
  return false;
}

bool DocumentView::has_text_at(int page, onpdf::Point pt) const {
  if (text_line_at(page, pt) != nullptr) return true;
  const view::PageTextIndex* index = text_index(page);
  return index != nullptr && index->hit_test(pt).has_value();
}

void DocumentView::select_for_context_menu(QPointF viewport_pos) {
  const auto hit = page_point_at(viewport_pos);
  if (has_selection()) {
    // 선택 안을 누르면 그 글자에 대한 메뉴, 밖이면 선택을 풀고 누른 자리의 대상을 고른다
    if (hit && selection_contains(hit->first, hit->second)) return;
    clear_selection();
  }
  if (hit) {
    const auto [page, pt] = *hit;
    if (const engine::AnnotationInfo* a = annotation_at(page, pt)) {
      const bool already =
          selected_annot_ && selected_annot_->page == page && selected_annot_->info.id == a->id;
      if (!already) {
        const engine::AnnotationInfo info = *a;  // 수신자가 캐시를 바꿀 수 있다
        select_annotation_internal(page, info);
      }
      return;
    }
    if (widget_at(page, pt) != nullptr) return;  // 폼 칸: 선택을 바꾸지 않는다
    if (auto box = text_box_at(page, pt)) {
      clear_annotation_selection();
      clear_line_selection();
      const bool already = selected_text_ && selected_text_->page == page &&
                           selected_text_->kind == box->kind && selected_text_->box == box->box;
      if (!already) select_text_box_internal(page, *box);
      return;
    }
  }
  // 빈 곳: 이전 선택에 작용하는 메뉴가 나오지 않게 푼다 (편집 뒤 재선택을 기다리던 것도)
  clear_annotation_selection();
  clear_text_box_selection();
  clear_line_selection();
}

void DocumentView::contextMenuEvent(QContextMenuEvent* event) {
  event->accept();
  if (!layout_) return;
  if (event->reason() == QContextMenuEvent::Keyboard) {  // 메뉴 키: 지금 선택에 대한 메뉴
    emit context_menu_requested(event->globalPos(), -1, {});
    return;
  }
  const QPointF pos(event->pos());
  if (tool_ == AnnotationTool::kSelect && drag_ == Drag::kNone) select_for_context_menu(pos);
  const auto hit = page_point_at(pos);
  emit context_menu_requested(event->globalPos(), hit ? hit->first : -1,
                              hit ? hit->second : onpdf::Point{});
}

bool DocumentView::viewportEvent(QEvent* event) {
  // 뷰포트를 떠나면(스크롤바 위로 가도) 호버 상태를 지운다 — Leave 는 viewport 에 오고 서브클래스
  // leaveEvent 로 오지 않는다
  if (event->type() == QEvent::Leave && !hovered_target_.isEmpty()) {
    hovered_target_.clear();
    emit link_hovered({});
  }
  if (event->type() == QEvent::Leave && hovered_annot_) {  // 지우개 점선 (#330)
    update_page(hovered_annot_->first);
    hovered_annot_.reset();
  }
  // 네이티브 제스처(트랙패드 핀치)는 viewport 위젯에 오며, QAbstractScrollArea 는 이를
  // 서브클래스 event() 로 넘기지 않으므로 여기서 받는다
  if (event->type() == QEvent::NativeGesture) {
    auto* gesture = static_cast<QNativeGestureEvent*>(event);
    if (gesture->gestureType() == Qt::ZoomNativeGesture) {
      set_zoom(zoom_ * (1.0 + gesture->value()), gesture->position());
      return true;
    }
  }
  return QAbstractScrollArea::viewportEvent(event);
}

bool DocumentView::event(QEvent* event) {
  if (event->type() == QEvent::DevicePixelRatioChange) {
    // 다른 DPR 모니터로 이동: 타일 배율을 새 dpr 로 다시 계산
    relayout();
  }
  return QAbstractScrollArea::event(event);
}

}  // namespace onpdf::app

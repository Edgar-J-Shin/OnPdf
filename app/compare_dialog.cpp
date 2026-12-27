#include "compare_dialog.h"

#include "design/components.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "design/tokens.h"
#include <QCoreApplication>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSlider>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace onpdf::app {

namespace {

constexpr double kMinZoom = 0.1;
constexpr double kMaxZoom = 8.0;
constexpr double kZoomStep = 1.25;
constexpr int kPaneMargin = design::space::kL;  // ComparePane 의 종이 둘레
constexpr double kCropPadPt = 8.0;              // 변경만 보기의 잘라낸 그림 여백
constexpr int kCropHeight = 96;                 // 변경만 보기의 그림 높이 (논리 px)

// 주석 종류 이름은 주석 메뉴와 같은 번역을 쓴다
QString kind_text(engine::AnnotationKind kind) {
  const char* source = "Annotation";
  switch (kind) {
    case engine::AnnotationKind::kHighlight:
      source = "Highlight";
      break;
    case engine::AnnotationKind::kUnderline:
      source = "Underline";
      break;
    case engine::AnnotationKind::kStrikeOut:
      source = "Strikeout";
      break;
    case engine::AnnotationKind::kSquiggly:
      source = "Squiggly";
      break;
    case engine::AnnotationKind::kText:
      source = "Note";
      break;
    case engine::AnnotationKind::kInk:
      source = "Pen";
      break;
    case engine::AnnotationKind::kSquare:
      source = "Rectangle";
      break;
    case engine::AnnotationKind::kCircle:
      source = "Ellipse";
      break;
    case engine::AnnotationKind::kFreeText:
      source = "Text Box";
      break;
    case engine::AnnotationKind::kLine:
      source = "Line";
      break;
    case engine::AnnotationKind::kPolyLine:
      source = "Polyline";
      break;
    case engine::AnnotationKind::kStamp:  // (#392)
      source = "Stamp";
      break;
    case engine::AnnotationKind::kLink:
    case engine::AnnotationKind::kOther:
      break;
  }
  return QCoreApplication::translate("onpdf::app::MainWindow", source);
}

QString item_label(const view::ChangeItem& item) {
  switch (item.kind) {
    case view::ChangeKind::kAnnotationAdded:
      return kind_text(item.annotation);
    case view::ChangeKind::kAnnotationRemoved:
      return CompareDialog::tr("%1 removed").arg(kind_text(item.annotation));
    case view::ChangeKind::kAnnotationChanged:
      return CompareDialog::tr("%1 changed").arg(kind_text(item.annotation));
    case view::ChangeKind::kText:
      return CompareDialog::tr("Text edit");
    case view::ChangeKind::kImage:
      return CompareDialog::tr("Image");
    case view::ChangeKind::kContent:
      break;
  }
  return CompareDialog::tr("Other change");
}

QRectF to_qrect(const Rect& r) { return {r.x, r.y, r.w, r.h}; }

bool page_level(const view::PagePair& pair, const CompareScan::PageResult& result) {
  return pair.change != view::PageChange::kSame || result.size_mismatch;
}

// 쪽 포인트 사각형(여백 포함)을 그림에서 잘라낸다. 그림은 쪽 전체를 scale(px/pt)로 그린 것
QImage crop(const QImage& image, const Rect& rect_pt, double scale) {
  if (image.isNull()) return {};
  const QRect r = QRectF((rect_pt.x - kCropPadPt) * scale, (rect_pt.y - kCropPadPt) * scale,
                         (rect_pt.w + 2 * kCropPadPt) * scale,
                         (rect_pt.h + 2 * kCropPadPt) * scale)
                      .toAlignedRect()
                      .intersected(QRect(QPoint(0, 0), image.size()));
  if (r.isEmpty()) return {};
  QImage part = image.copy(r);
  part.setDevicePixelRatio(1.0);
  return part.scaledToHeight(kCropHeight, Qt::SmoothTransformation);
}

}  // namespace

CompareDialog::CompareDialog(engine::PdfiumWorker& worker, UiDispatcher& dispatcher,
                             QWidget* parent)
    : QDialog(parent),
      before_(worker, dispatcher, this),
      after_(worker, dispatcher, this),
      scan_(dispatcher, this) {
  setObjectName(QStringLiteral("compare_dialog"));
  setWindowTitle(tr("Compare with Original"));
  setAttribute(Qt::WA_DeleteOnClose);
  mode_ = settings_.compare_view();

  auto* root = new QVBoxLayout(this);
  root->setSpacing(design::space::kS);

  // 머리: 원본 · 현재
  auto* head = new QHBoxLayout;
  head->setSpacing(design::space::kL);
  auto make_caption = [this](const QString& text, const char* name) {
    auto* label = new QLabel(text, this);
    label->setObjectName(QLatin1String(name));
    QFont bold = label->font();
    bold.setBold(true);
    label->setFont(bold);
    label->setTextFormat(Qt::PlainText);
    return label;
  };
  before_caption_ = make_caption(tr("Original"), "compare_before_caption");
  after_caption_ = make_caption(tr("Current"), "compare_after_caption");
  head->addWidget(before_caption_, 1);
  head->addWidget(after_caption_, 1);
  root->addLayout(head);

  // 보기 방식 + 겹쳐 보기 불투명도 + 배율
  auto* tools = new QHBoxLayout;
  mode_strip_ = new design::TabStrip(design::TabStrip::Style::kSegment, this);
  mode_strip_->setObjectName(QStringLiteral("compare_mode"));
  mode_strip_->add_tab(tr("Side by Side"), QStringLiteral("compare_mode_side"));
  mode_strip_->add_tab(tr("Overlay"), QStringLiteral("compare_mode_overlay"));
  mode_strip_->add_tab(tr("Changes Only"), QStringLiteral("compare_mode_changes"));
  tools->addWidget(mode_strip_);
  overlay_controls_ = new QWidget(this);
  auto* overlay_row = new QHBoxLayout(overlay_controls_);
  overlay_row->setContentsMargins(0, 0, 0, 0);
  overlay_row->addWidget(new QLabel(tr("Original"), overlay_controls_));
  overlay_slider_ = new QSlider(Qt::Horizontal, overlay_controls_);
  overlay_slider_->setObjectName(QStringLiteral("compare_overlay_slider"));
  overlay_slider_->setRange(0, 100);
  overlay_slider_->setValue(overlay_percent_);
  overlay_slider_->setToolTip(tr("Opacity of the current version"));
  overlay_row->addWidget(overlay_slider_);
  overlay_row->addWidget(new QLabel(tr("Current"), overlay_controls_));
  tools->addWidget(overlay_controls_);
  tools->addStretch(1);
  auto* zoom_out = new QPushButton(QStringLiteral("−"), this);
  auto* zoom_in = new QPushButton(QStringLiteral("+"), this);
  auto* zoom_fit = new QPushButton(tr("Fit Width"), this);
  zoom_out->setObjectName(QStringLiteral("compare_zoom_out"));
  zoom_in->setObjectName(QStringLiteral("compare_zoom_in"));
  zoom_fit->setObjectName(QStringLiteral("compare_zoom_fit"));
  zoom_out->setToolTip(tr("Zoom Out"));
  zoom_in->setToolTip(tr("Zoom In"));
  tools->addWidget(zoom_out);
  tools->addWidget(zoom_in);
  tools->addWidget(zoom_fit);
  root->addLayout(tools);

  // 안내 띠
  auto make_banner = [this, root](const QString& text, const char* name) {
    auto* label = new QLabel(text, this);
    label->setObjectName(QLatin1String(name));
    label->setWordWrap(true);
    design::style_notice_banner(*label);
    label->hide();
    root->addWidget(label);
    return label;
  };
  revert_hint_ = make_banner(
      tr("To go back to the original, use File > Revert to Original."), "compare_revert_hint");
  font_notice_ = make_banner(QString(), "compare_font_notice");
  order_notice_ = make_banner(
      tr("The page order can't be compared, so pages with the same number are shown together."),
      "compare_order_notice");
  stale_bar_ = new QWidget(this);
  stale_bar_->setObjectName(QStringLiteral("compare_stale"));
  auto* stale_row = new QHBoxLayout(stale_bar_);
  stale_row->setContentsMargins(0, 0, 0, 0);
  auto* stale_label = new QLabel(tr("The document has changed since this comparison."), stale_bar_);
  stale_label->setWordWrap(true);
  design::style_notice_banner(*stale_label);
  auto* refresh = new QPushButton(tr("Refresh"), stale_bar_);
  refresh->setObjectName(QStringLiteral("compare_refresh"));
  stale_row->addWidget(stale_label, 1);
  stale_row->addWidget(refresh);
  stale_bar_->hide();
  root->addWidget(stale_bar_);
  connect(refresh, &QPushButton::clicked, this, &CompareDialog::refresh_requested);

  // 보기
  stack_ = new QStackedWidget(this);
  auto make_scroll = [this](ComparePane*& pane, const char* name) {
    auto* scroll = new QScrollArea(this);
    pane = new ComparePane(scroll);
    pane->setObjectName(QLatin1String(name));
    scroll->setWidget(pane);
    scroll->setWidgetResizable(true);
    scroll->setMinimumSize(320, 360);
    connect(pane, &ComparePane::zoom_requested, this, &CompareDialog::zoom_by);
    return scroll;
  };
  auto* side = new QWidget(stack_);
  auto* side_row = new QHBoxLayout(side);
  side_row->setContentsMargins(0, 0, 0, 0);
  side_row->setSpacing(design::space::kS);
  before_scroll_ = make_scroll(before_pane_, "compare_before");
  after_scroll_ = make_scroll(after_pane_, "compare_after");
  side_row->addWidget(before_scroll_);
  side_row->addWidget(after_scroll_);
  stack_->addWidget(side);
  overlay_scroll_ = make_scroll(overlay_pane_, "compare_overlay");
  stack_->addWidget(overlay_scroll_);
  change_list_ = new QListWidget(stack_);
  change_list_->setObjectName(QStringLiteral("compare_change_list"));
  change_list_->setIconSize(QSize(kCropHeight * 4, kCropHeight));
  change_list_->setSpacing(design::space::kXs);
  stack_->addWidget(change_list_);
  root->addWidget(stack_, 1);

  // 두 칸 스크롤을 함께
  auto sync = [this](QScrollBar* from, QScrollBar* to) {
    connect(from, &QScrollBar::valueChanged, this, [this, to](int value) {
      if (syncing_scroll_) return;
      syncing_scroll_ = true;
      to->setValue(value);
      syncing_scroll_ = false;
    });
  };
  sync(before_scroll_->verticalScrollBar(), after_scroll_->verticalScrollBar());
  sync(after_scroll_->verticalScrollBar(), before_scroll_->verticalScrollBar());
  sync(before_scroll_->horizontalScrollBar(), after_scroll_->horizontalScrollBar());
  sync(after_scroll_->horizontalScrollBar(), before_scroll_->horizontalScrollBar());

  summary_ = new QLabel(this);
  summary_->setObjectName(QStringLiteral("compare_summary"));
  summary_->setWordWrap(true);
  summary_->setTextFormat(Qt::PlainText);
  root->addWidget(summary_);

  // 이동: 쪽 | 변경 | 진행
  auto* bar = new QHBoxLayout;
  prev_page_ = new QPushButton(tr("Previous Page"), this);
  next_page_ = new QPushButton(tr("Next Page"), this);
  page_label_ = new QLabel(this);
  prev_change_ = new QPushButton(tr("Previous Change"), this);
  next_change_ = new QPushButton(tr("Next Change"), this);
  change_label_ = new QLabel(this);
  progress_ = new QLabel(this);
  prev_page_->setObjectName(QStringLiteral("compare_prev_page"));
  next_page_->setObjectName(QStringLiteral("compare_next_page"));
  page_label_->setObjectName(QStringLiteral("compare_page_label"));
  prev_change_->setObjectName(QStringLiteral("compare_prev_change"));
  next_change_->setObjectName(QStringLiteral("compare_next_change"));
  change_label_->setObjectName(QStringLiteral("compare_change_label"));
  progress_->setObjectName(QStringLiteral("compare_progress"));
  prev_page_->setToolTip(tr("Previous Page (Page Up)"));
  next_page_->setToolTip(tr("Next Page (Page Down)"));
  prev_change_->setToolTip(tr("Previous Change (P)"));
  next_change_->setToolTip(tr("Next Change (N)"));
  auto* close = new QPushButton(tr("Close"), this);
  bar->addWidget(prev_page_);
  bar->addWidget(page_label_);
  bar->addWidget(next_page_);
  bar->addSpacing(design::space::kL);
  bar->addWidget(prev_change_);
  bar->addWidget(change_label_);
  bar->addWidget(next_change_);
  bar->addSpacing(design::space::kL);
  bar->addWidget(progress_, 1);
  bar->addWidget(close);
  root->addLayout(bar);

  auto step_change = [this](int delta) {
    if (changes_.empty()) return;
    const int count = static_cast<int>(changes_.size());
    int current = current_change();
    if (current < 0) {  // 고른 것이 없으면 지금 쌍 기준
      current = -1;
      for (int i = 0; i < count; ++i) {
        if (changes_[static_cast<std::size_t>(i)].pair >= pair_) {
          current = delta > 0 ? i - 1 : i;
          break;
        }
      }
      if (current == -1 && delta < 0) current = count;
    }
    const int next = current + delta;
    if (next >= 0 && next < count) go_to_change(next);
  };
  connect(prev_page_, &QPushButton::clicked, this, [this] { set_page(pair_ - 1); });
  connect(next_page_, &QPushButton::clicked, this, [this] { set_page(pair_ + 1); });
  connect(prev_change_, &QPushButton::clicked, this, [step_change] { step_change(-1); });
  connect(next_change_, &QPushButton::clicked, this, [step_change] { step_change(1); });
  connect(close, &QPushButton::clicked, this, &QDialog::close);
  auto shortcut = [this](QKeySequence key, auto fn) {
    auto* s = new QShortcut(key, this);
    s->setContext(Qt::WidgetWithChildrenShortcut);
    connect(s, &QShortcut::activated, this, fn);
  };
  shortcut(QKeySequence(Qt::Key_N), [step_change] { step_change(1); });
  shortcut(QKeySequence(Qt::Key_P), [step_change] { step_change(-1); });
  shortcut(QKeySequence(Qt::Key_PageDown), [this] { set_page(pair_ + 1); });
  shortcut(QKeySequence(Qt::Key_PageUp), [this] { set_page(pair_ - 1); });

  connect(mode_strip_, &design::TabStrip::current_changed, this,
          [this](int index) { set_mode(static_cast<CompareView>(index)); });
  connect(overlay_slider_, &QSlider::valueChanged, this, &CompareDialog::set_overlay_opacity);
  connect(zoom_out, &QPushButton::clicked, this, [this] { zoom_by(-1); });
  connect(zoom_in, &QPushButton::clicked, this, [this] { zoom_by(1); });
  connect(zoom_fit, &QPushButton::clicked, this, [this] {
    fit_ = true;
    apply_fit_zoom();
  });
  connect(change_list_, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
    go_to_change(item->data(Qt::UserRole).toInt());
  });
  connect(change_list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
    go_to_change(item->data(Qt::UserRole).toInt());
  });

  render_timer_ = new QTimer(this);
  render_timer_->setSingleShot(true);
  render_timer_->setInterval(80);
  connect(render_timer_, &QTimer::timeout, this, &CompareDialog::render);

  // 열기
  auto on_opened = [this](bool before, int count) {
    (before ? before_count_ : after_count_) = count;
    if (before_count_ >= 0 && after_count_ >= 0) on_both_opened();
  };
  connect(&before_, &DocumentSession::opened, this,
          [on_opened](const QString&, int count) { on_opened(true, count); });
  connect(&after_, &DocumentSession::opened, this,
          [on_opened](const QString&, int count) { on_opened(false, count); });
  auto on_failed = [this](bool before) {
    open_failed_ = true;
    (before ? before_count_ : after_count_) = 0;
    (before ? before_pane_ : after_pane_)->set_message(tr("Could not open this version."));
    if (before_count_ >= 0 && after_count_ >= 0) on_both_opened();
  };
  connect(&before_, &DocumentSession::open_failed, this,
          [on_failed](const QString&, const QString&) { on_failed(true); });
  connect(&before_, &DocumentSession::password_required, this,
          [on_failed](const QString&) { on_failed(true); });
  connect(&after_, &DocumentSession::open_failed, this,
          [on_failed](const QString&, const QString&) { on_failed(false); });
  connect(&after_, &DocumentSession::password_required, this,
          [on_failed](const QString&) { on_failed(false); });

  // 지금 쌍의 보기 그림
  auto pair_page = [this](bool before) {
    if (pair_ < 0 || pair_ >= page_count()) return -2;
    const view::PagePair& p = pairs_[static_cast<std::size_t>(pair_)];
    return before ? p.before : p.after;
  };
  connect(&before_, &DocumentSession::page_rendered, this,
          [this, pair_page](int index, const QImage& image, int) {
            if (index != pair_page(true)) return;
            before_image_ = image;
            before_done_ = true;
            update_view();
          });
  connect(&after_, &DocumentSession::page_rendered, this,
          [this, pair_page](int index, const QImage& image, int) {
            if (index != pair_page(false)) return;
            after_image_ = image;
            after_done_ = true;
            update_view();
          });
  connect(&before_, &DocumentSession::render_failed, this, [this](int, const QString&) {
    before_done_ = true;
    before_pane_->set_message(tr("Could not show this page."));
    update_view();
  });
  connect(&after_, &DocumentSession::render_failed, this, [this](int, const QString&) {
    after_done_ = true;
    after_pane_->set_message(tr("Could not show this page."));
    update_view();
  });

  // 바뀐 곳 찾기
  connect(&scan_, &CompareScan::page_done, this, &CompareDialog::on_page_done);
  connect(&scan_, &CompareScan::progress, this, [this](int done, int total) {
    if (!scan_finished_)
      progress_->setText(tr("Looking for changes %1/%2").arg(done).arg(total));
  });
  connect(&scan_, &CompareScan::finished, this, [this] {
    scan_finished_ = true;
    int changed = 0;
    for (std::size_t i = 0; i < results_.size(); ++i) {
      const auto& r = results_[i];
      if (r && (page_level(pairs_[i], *r) || !r->items.empty())) ++changed;
    }
    progress_->setText(changed == 0 ? tr("No changed pages")
                                    : tr("%n page(s) changed", nullptr, changed));
    update_controls();
  });

  mode_strip_->set_current(static_cast<int>(mode_));
  stack_->setCurrentIndex(static_cast<int>(mode_));
  overlay_controls_->setVisible(mode_ == CompareView::kOverlay);
  resize(980, 760);
  update_controls();
}

CompareDialog::~CompareDialog() {
  scan_.cancel();
  before_.close();
  after_.close();
}

QString CompareDialog::current_file_path() const {
  return QDir(temp_.path()).filePath(QStringLiteral("current.pdf"));
}

void CompareDialog::start(StartInfo info) {
  start_ = std::move(info);
  if (!start_.before_caption.isEmpty()) before_caption_->setText(start_.before_caption);
  if (!start_.after_caption.isEmpty()) after_caption_->setText(start_.after_caption);
  revert_hint_->setVisible(start_.show_revert_hint);
  before_.open(start_.before_path, start_.password);
  after_.open(current_file_path(), start_.password);
}

void CompareDialog::fail(const QString& message) {
  after_pane_->set_message(message);
  before_pane_->set_message(QString());
  before_done_ = after_done_ = true;
  update_controls();
}

void CompareDialog::set_stale() {
  if (stale_) return;
  stale_ = true;
  stale_bar_->show();
}

void CompareDialog::on_both_opened() {
  std::optional<std::vector<int>> origin = start_.origin_of_after;
  if (origin && static_cast<int>(origin->size()) != after_count_) origin.reset();
  if (open_failed_) origin.reset();
  pairs_ = view::match_pages(before_count_, after_count_, origin);
  order_notice_->setVisible(!open_failed_ && !origin);
  results_.assign(pairs_.size(), std::nullopt);
  changes_.clear();
  selected_.reset();
  pair_ = 0;
  for (std::size_t i = 0; i < pairs_.size(); ++i) {
    if (pairs_[i].after == start_.page) {
      pair_ = static_cast<int>(i);
      break;
    }
  }
  if (!open_failed_ && before_.has_document() && after_.has_document()) {
    scan_.start(before_.handle(), after_.handle(), pairs_, pair_);
  } else {
    scan_finished_ = true;
  }
  apply_fit_zoom();
  render();
}

QSizeF CompareDialog::page_size_pt(bool before, int page) const {
  const DocumentSession& session = before ? before_ : after_;
  if (page < 0 || !session.has_document()) return {};
  const auto& sizes = session.info().page_sizes;
  if (page >= static_cast<int>(sizes.size())) return {};
  return {sizes[static_cast<std::size_t>(page)].width, sizes[static_cast<std::size_t>(page)].height};
}

QSizeF CompareDialog::pair_size_pt() const {
  if (pair_ < 0 || pair_ >= page_count()) return {612.0, 792.0};
  const view::PagePair& p = pairs_[static_cast<std::size_t>(pair_)];
  QSizeF size = page_size_pt(false, p.after);
  if (size.isEmpty()) size = page_size_pt(true, p.before);
  return size.isEmpty() ? QSizeF(612.0, 792.0) : size;
}

void CompareDialog::apply_fit_zoom() {
  if (!fit_) return;
  const QScrollArea* area = mode_ == CompareView::kOverlay ? overlay_scroll_ : before_scroll_;
  const int scrollbar = area->verticalScrollBar()->sizeHint().width();
  const double room = area->viewport()->width() - 2.0 * kPaneMargin - scrollbar;
  const double zoom =
      std::clamp(room / std::max(pair_size_pt().width(), 1.0), kMinZoom, kMaxZoom);
  if (std::abs(zoom - zoom_) < 0.01) return;
  zoom_ = zoom;
  if (page_count() > 0) render_timer_->start();
}

void CompareDialog::set_zoom(double px_per_pt) {
  fit_ = false;
  const double zoom = std::clamp(px_per_pt, kMinZoom, kMaxZoom);
  if (zoom == zoom_) return;
  zoom_ = zoom;
  if (page_count() > 0) render_timer_->start();
}

void CompareDialog::zoom_by(int steps) {
  set_zoom(zoom_ * std::pow(kZoomStep, steps));
}

void CompareDialog::resizeEvent(QResizeEvent* event) {
  QDialog::resizeEvent(event);
  apply_fit_zoom();
}

void CompareDialog::set_page(int pair) {
  if (pair < 0 || pair >= page_count() || pair == pair_) return;
  pair_ = pair;
  if (selected_ && selected_->pair != pair_) selected_.reset();
  apply_fit_zoom();
  render();
}

void CompareDialog::render() {
  render_timer_->stop();
  before_image_ = {};
  after_image_ = {};
  before_done_ = after_done_ = false;
  const qreal dpr = devicePixelRatioF();
  const float scale = static_cast<float>(zoom_ * dpr);
  const view::PagePair p =
      pair_ < page_count() ? pairs_[static_cast<std::size_t>(pair_)] : view::PagePair{};
  for (const bool before : {true, false}) {
    DocumentSession& session = before ? before_ : after_;
    ComparePane* pane = before ? before_pane_ : after_pane_;
    const int page = before ? p.before : p.after;
    pane->set_zoom(zoom_);
    if (page >= 0 && session.has_document()) {
      pane->set_page_size_pt(page_size_pt(before, page));
      pane->set_message(tr("Rendering…"));
      session.render_page(page, scale, dpr);
    } else {
      (before ? before_done_ : after_done_) = true;
      pane->set_page_size_pt(pair_size_pt());
      pane->set_images({});
      if (!open_failed_)
        pane->set_message(before ? tr("This page is not in the original.")
                                 : tr("This page is not in the current document."));
    }
  }
  overlay_pane_->set_zoom(zoom_);
  overlay_pane_->set_page_size_pt(pair_size_pt());
  const QString notice = start_.font_notices.value(p.after);
  font_notice_->setText(notice);
  font_notice_->setVisible(!notice.isEmpty());
  update_view();
}

void CompareDialog::update_view() {
  if (!before_image_.isNull()) before_pane_->set_message(QString());
  if (!after_image_.isNull()) after_pane_->set_message(QString());
  before_pane_->set_images(before_image_);
  after_pane_->set_images(after_image_);
  const double opacity = overlay_percent_ / 100.0;
  if (!before_image_.isNull()) {
    overlay_pane_->set_message(QString());
    overlay_pane_->set_images(before_image_, after_image_, opacity);
  } else if (!after_image_.isNull()) {
    overlay_pane_->set_message(QString());
    overlay_pane_->set_images(after_image_);
  } else {
    overlay_pane_->set_images({});
    overlay_pane_->set_message(ready() ? before_pane_->message() : tr("Rendering…"));
  }
  update_boxes();
  update_controls();
  update_change_list();
}

void CompareDialog::set_mode(CompareView mode) {
  if (mode == mode_) return;
  mode_ = mode;
  settings_.set_compare_view(mode);
  mode_strip_->set_current(static_cast<int>(mode));
  stack_->setCurrentIndex(static_cast<int>(mode));
  overlay_controls_->setVisible(mode == CompareView::kOverlay);
  apply_fit_zoom();
  update_change_list();
}

void CompareDialog::set_overlay_opacity(int percent) {
  overlay_percent_ = std::clamp(percent, 0, 100);
  if (overlay_slider_->value() != overlay_percent_) overlay_slider_->setValue(overlay_percent_);
  overlay_pane_->set_over_opacity(overlay_percent_ / 100.0);
}

void CompareDialog::update_boxes() {
  std::vector<ComparePane::Box> before_boxes, after_boxes, overlay_boxes;
  const auto& result = pair_ < static_cast<int>(results_.size())
                           ? results_[static_cast<std::size_t>(pair_)]
                           : std::optional<CompareScan::PageResult>{};
  if (result) {
    for (std::size_t i = 0; i < result->items.size(); ++i) {
      const view::ChangeItem& item = result->items[i];
      const int number = static_cast<int>(i) + 1;
      const bool selected = selected_ && selected_->pair == pair_ &&
                            selected_->item == static_cast<int>(i);
      if (item.before_rect) {
        const ComparePane::Box box{to_qrect(*item.before_rect), true, number, selected};
        before_boxes.push_back(box);
        overlay_boxes.push_back(box);
      }
      if (item.after_rect) {
        const ComparePane::Box box{to_qrect(*item.after_rect), false, number, selected};
        after_boxes.push_back(box);
        overlay_boxes.push_back(box);
      }
    }
  }
  before_pane_->set_boxes(std::move(before_boxes));
  after_pane_->set_boxes(std::move(after_boxes));
  overlay_pane_->set_boxes(std::move(overlay_boxes));
}

void CompareDialog::on_page_done(const CompareScan::PageResult& result) {
  if (result.pair < 0 || result.pair >= static_cast<int>(results_.size())) return;
  results_[static_cast<std::size_t>(result.pair)] = result;
  rebuild_changes();
  if (result.pair == pair_) {
    update_boxes();
    update_change_list();
  }
  update_controls();
}

void CompareDialog::rebuild_changes() {
  changes_.clear();
  for (std::size_t i = 0; i < results_.size(); ++i) {
    const auto& r = results_[i];
    if (!r) continue;
    const int pair = static_cast<int>(i);
    if (page_level(pairs_[i], *r)) changes_.push_back({pair, -1});
    for (std::size_t k = 0; k < r->items.size(); ++k)
      changes_.push_back({pair, static_cast<int>(k)});
  }
}

const view::ChangeItem* CompareDialog::change_item(const ChangeRef& ref) const {
  if (ref.pair < 0 || ref.pair >= static_cast<int>(results_.size()) || ref.item < 0) return nullptr;
  const auto& r = results_[static_cast<std::size_t>(ref.pair)];
  if (!r || ref.item >= static_cast<int>(r->items.size())) return nullptr;
  return &r->items[static_cast<std::size_t>(ref.item)];
}

int CompareDialog::current_change() const noexcept {
  if (!selected_) return -1;
  const auto it = std::find(changes_.begin(), changes_.end(), *selected_);
  return it == changes_.end() ? -1 : static_cast<int>(it - changes_.begin());
}

void CompareDialog::go_to_change(int index) {
  if (index < 0 || index >= static_cast<int>(changes_.size())) return;
  const ChangeRef ref = changes_[static_cast<std::size_t>(index)];
  selected_ = ref;
  if (ref.pair != pair_) {
    pair_ = ref.pair;
    apply_fit_zoom();
    render();
  } else {
    update_boxes();
    update_controls();
    update_change_list();
  }
  scroll_to_current_change();
  const int after_page = pairs_[static_cast<std::size_t>(ref.pair)].after;
  if (after_page >= 0) emit page_selected(after_page);
}

void CompareDialog::scroll_to_current_change() {
  if (!selected_) return;
  const view::ChangeItem* item = change_item(*selected_);
  if (item == nullptr) return;
  auto reveal = [](QScrollArea* area, ComparePane* pane, const std::optional<Rect>& rect) {
    if (!rect) return false;
    const QPointF center = pane->to_widget(to_qrect(*rect)).center();
    area->ensureVisible(static_cast<int>(center.x()), static_cast<int>(center.y()),
                        area->viewport()->width() / 3, area->viewport()->height() / 3);
    return true;
  };
  if (mode_ == CompareView::kOverlay) {
    if (!reveal(overlay_scroll_, overlay_pane_, item->after_rect))
      reveal(overlay_scroll_, overlay_pane_, item->before_rect);
  } else if (!reveal(after_scroll_, after_pane_, item->after_rect)) {
    reveal(before_scroll_, before_pane_, item->before_rect);
  }
}

QString CompareDialog::pair_summary(int pair) const {
  if (pair < 0 || pair >= page_count()) return {};
  const view::PagePair& p = pairs_[static_cast<std::size_t>(pair)];
  switch (p.change) {
    case view::PageChange::kAdded:
      return tr("New page — not in the original");
    case view::PageChange::kRemoved:
      return tr("Original page %1 — removed").arg(p.before + 1);
    case view::PageChange::kMoved:
      return tr("Original page %1 → current page %2").arg(p.before + 1).arg(p.after + 1);
    case view::PageChange::kSame:
      break;
  }
  const auto& r = results_[static_cast<std::size_t>(pair)];
  if (r && r->size_mismatch) return tr("Page size or rotation changed");
  return {};
}

QString CompareDialog::summary_text() const {
  if (pair_ < 0 || pair_ >= page_count()) return {};
  QStringList parts;
  const QString page_part = pair_summary(pair_);
  if (!page_part.isEmpty()) parts << page_part;
  const auto& r = results_[static_cast<std::size_t>(pair_)];
  const view::PagePair& p = pairs_[static_cast<std::size_t>(pair_)];
  if (!r) {
    if (p.before >= 0 && p.after >= 0) parts << tr("Looking for changes on this page…");
  } else if (r->status == CompareScan::Status::kRefused) {
    parts << tr("This page can't be shown, so it was not compared.");
  } else if (r->status == CompareScan::Status::kFailed) {
    parts << tr("Could not compare this page.");
  } else if (!r->items.empty()) {
    // 분류별 개수 (처음 나온 순서)
    std::vector<std::pair<QString, int>> counts;
    for (const view::ChangeItem& item : r->items) {
      const QString label = item_label(item);
      auto it = std::find_if(counts.begin(), counts.end(),
                             [&](const auto& c) { return c.first == label; });
      if (it == counts.end())
        counts.emplace_back(label, 1);
      else
        ++it->second;
    }
    QStringList kinds;
    for (const auto& [label, count] : counts)
      kinds << QStringLiteral("%1 %2").arg(label).arg(count);
    const int n = static_cast<int>(r->items.size());
    parts << tr("%n change(s) on this page: %1", nullptr, n).arg(kinds.join(QStringLiteral(" · ")));
  } else if (page_part.isEmpty()) {
    parts << tr("No changes on this page.");
  }
  return parts.join(QStringLiteral(" · "));
}

void CompareDialog::update_controls() {
  const int count = page_count();
  page_label_->setText(count > 0 ? tr("%1 / %2").arg(pair_ + 1).arg(count) : QString());
  prev_page_->setEnabled(count > 0 && pair_ > 0);
  next_page_->setEnabled(count > 0 && pair_ + 1 < count);
  const int total = static_cast<int>(changes_.size());
  const int current = current_change();
  if (total == 0) {
    change_label_->setText(scan_finished_ ? tr("No changes") : QString());
  } else if (current >= 0) {
    change_label_->setText(tr("Change %1 of %2").arg(current + 1).arg(total));
  } else {
    change_label_->setText(tr("%n change(s)", nullptr, total));
  }
  prev_change_->setEnabled(total > 0 && current != 0);
  next_change_->setEnabled(total > 0 && current + 1 < total);
  summary_->setText(summary_text());
}

void CompareDialog::update_change_list() {
  if (mode_ != CompareView::kChanges) return;
  change_list_->clear();
  if (pair_ < 0 || pair_ >= static_cast<int>(results_.size())) return;
  const double scale = zoom_ * devicePixelRatioF();
  const QString page_part = pair_summary(pair_);
  for (int index = 0; index < static_cast<int>(changes_.size()); ++index) {
    const ChangeRef& ref = changes_[static_cast<std::size_t>(index)];
    if (ref.pair != pair_) continue;
    auto* row = new QListWidgetItem(change_list_);
    row->setData(Qt::UserRole, index);
    const view::ChangeItem* item = change_item(ref);
    if (item == nullptr) {  // 쪽 단위
      row->setText(page_part);
      continue;
    }
    row->setText(tr("%1. %2").arg(ref.item + 1).arg(item_label(*item)));
    // 원본 | 현재 잘라낸 그림을 나란히
    const QImage left = item->before_rect ? crop(before_image_, *item->before_rect, scale) : QImage();
    const QImage right = item->after_rect ? crop(after_image_, *item->after_rect, scale) : QImage();
    if (left.isNull() && right.isNull()) continue;
    const int gap = design::space::kS;
    QImage icon(left.width() + right.width() + (left.isNull() || right.isNull() ? 0 : gap),
                kCropHeight, QImage::Format_ARGB32_Premultiplied);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    const design::Theme& theme = design::current();
    int x = 0;
    auto draw = [&](const QImage& image, design::Rgba color, Qt::PenStyle style) {
      if (image.isNull()) return;
      painter.drawImage(x, 0, image);
      painter.setPen(QPen(design::to_qcolor(color), 2, style));
      painter.drawRect(QRect(x, 0, image.width(), image.height()).adjusted(1, 1, -1, -1));
      x += image.width() + gap;
    };
    draw(left, theme.colors.compare_before, Qt::DashLine);
    draw(right, theme.colors.compare_after, Qt::SolidLine);
    painter.end();
    row->setIcon(QIcon(QPixmap::fromImage(icon)));
  }
  if (change_list_->count() == 0) {
    auto* row = new QListWidgetItem(summary_text(), change_list_);
    row->setFlags(Qt::NoItemFlags);
  }
  const int current = current_change();
  for (int i = 0; i < change_list_->count(); ++i) {
    if (change_list_->item(i)->data(Qt::UserRole).toInt() == current && current >= 0 &&
        (change_list_->item(i)->flags() & Qt::ItemIsEnabled))
      change_list_->setCurrentRow(i);
  }
}

}  // namespace onpdf::app

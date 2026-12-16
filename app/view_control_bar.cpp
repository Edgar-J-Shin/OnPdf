#include "view_control_bar.h"

#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace onpdf::app {

ViewControlBar::ViewControlBar(const ViewControlActions& actions, QWidget* parent)
    : QWidget(parent) {
  setObjectName(QStringLiteral("view_bar"));
  setAccessibleName(tr("View controls"));
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setCursor(Qt::ArrowCursor);  // 문서 보기의 도구 커서를 물려받지 않는다

  add(actions.zoom_out, QStringLiteral("−"));
  zoom_button_ = new design::ShellButton(design::ShellButton::Variant::kDark, QString(), this);
  zoom_button_->setObjectName(QStringLiteral("zoom_level"));
  zoom_button_->setToolTip(tr("Zoom level"));
  zoom_button_->setAccessibleName(tr("Zoom level"));
  zoom_button_->setFocusPolicy(Qt::TabFocus);
  zoom_menu_ = new QMenu(zoom_button_);
  for (const double zoom : presets()) {
    QAction* item = zoom_menu_->addAction(QStringLiteral("%1%").arg(std::lround(zoom * 100.0)));
    connect(item, &QAction::triggered, this, [this, zoom] { emit zoom_requested(zoom); });
  }
  connect(zoom_button_, &QAbstractButton::clicked, this, [this] {
    // 막대가 아래에 있으므로 목록은 버튼 위로 편다
    const QSize size = zoom_menu_->sizeHint();
    zoom_menu_->popup(zoom_button_->mapToGlobal(QPoint(0, -size.height())));
  });
  items_.push_back({zoom_button_, false, 0});
  add(actions.zoom_in, QStringLiteral("+"));

  add(actions.fit_width, tr("Fit width"), true);
  add(actions.one_page, tr("One page"));
  add(actions.two_page, tr("Two pages"));
  add(actions.reading_mode, tr("Reading mode"), true, 1);
  add(actions.dark_paper, tr("Dark paper"), false, 1);
  set_zoom(1.0, false);
}

design::ShellButton* ViewControlBar::add(QAction* action, const QString& label, bool divider_before,
                                         int hide_from) {
  auto* button = new design::ShellButton(design::ShellButton::Variant::kDark, QString(), this);
  button->setFocusPolicy(Qt::TabFocus);
  if (action != nullptr) {
    button->set_action(action, label);
    button->setObjectName(action->objectName() + QStringLiteral("_button"));
  }
  items_.push_back({button, divider_before, hide_from});
  return button;
}

design::ShellButton* ViewControlBar::button_for(const QAction* action) const {
  for (const Item& item : items_)
    if (action != nullptr && item.button->action() == action) return item.button;
  return nullptr;
}

void ViewControlBar::set_zoom(double zoom, bool has_document) {
  zoom_button_->setEnabled(has_document);
  // 글 폭이 바뀌면 LayoutRequest → event() 가 가운데를 지키며 크기를 다시 잡는다
  zoom_button_->setText(has_document ? QStringLiteral("%1%").arg(std::lround(zoom * 100.0))
                                     : QStringLiteral("—"));
}

QString ViewControlBar::zoom_text() const {
  return zoom_button_->text();
}

int ViewControlBar::required_width(int level) const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = 2 * m.float_bar_pad;
  bool first = true;
  for (const Item& item : items_) {
    if (item.min_level != 0 && level >= item.min_level) continue;
    if (!first) w += item.divider_before ? 2 * m.float_bar_divider_gap + 1 : m.float_bar_gap;
    w += item.button->sizeHint().width();
    first = false;
  }
  return w;
}

QSize ViewControlBar::sizeHint() const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int h = 0;
  for (const Item& item : items_) h = std::max(h, item.button->sizeHint().height());
  return {required_width(level_), h + 2 * m.float_bar_pad};
}

void ViewControlBar::set_level(int level) {
  level = std::clamp(level, 0, kMaxLevel);
  if (level_ == level) return;
  level_ = level;
  updateGeometry();
  arrange();
}

void ViewControlBar::arrange() {
  const design::ShellMetrics& m = design::current().shell_metrics;
  dividers_.clear();
  int x = m.float_bar_pad;
  bool first = true;
  for (const Item& item : items_) {
    const bool shown = item.min_level == 0 || level_ < item.min_level;
    item.button->setVisible(shown);
    if (!shown) continue;
    if (!first) {
      if (item.divider_before) {
        dividers_.push_back(x + m.float_bar_divider_gap);
        x += 2 * m.float_bar_divider_gap + 1;
      } else {
        x += m.float_bar_gap;
      }
    }
    const QSize size = item.button->sizeHint();
    item.button->setGeometry(x, (height() - size.height()) / 2, size.width(), size.height());
    x += size.width();
    first = false;
  }
  update();
}

void ViewControlBar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  arrange();
}

// 버튼 글(배율·동작 글)이 바뀌면 LayoutRequest 가 온다 — 크기를 다시 잡는다
bool ViewControlBar::event(QEvent* event) {
  if (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange) {
    updateGeometry();
    if (size() != sizeHint()) {
      const QPoint center = geometry().center();
      resize(sizeHint());
      move(center.x() - width() / 2,
           y());  // 가운데를 지킨다 (MainWindow 가 다음 배치 때 다시 잡는다)
    }
    arrange();
  }
  return QWidget::event(event);
}

void ViewControlBar::mousePressEvent(QMouseEvent* event) {
  event->accept();
}
void ViewControlBar::mouseReleaseEvent(QMouseEvent* event) {
  event->accept();
}
void ViewControlBar::mouseDoubleClickEvent(QMouseEvent* event) {
  event->accept();
}
void ViewControlBar::mouseMoveEvent(QMouseEvent* event) {
  event->accept();
}

void ViewControlBar::paintEvent(QPaintEvent*) {
  const design::Theme& t = design::current();
  const design::ShellMetrics& m = t.shell_metrics;
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Qt::NoPen);
  p.setBrush(design::to_qcolor(t.shell.dark_bar));
  p.drawRoundedRect(QRectF(rect()), m.dark_bar_radius, m.dark_bar_radius);
  for (const int x : dividers_) {
    p.fillRect(QRectF(x, m.float_bar_pad + 2, 1, height() - 2 * m.float_bar_pad - 4),
               design::to_qcolor(t.shell.dark_divider));
  }
}

const QList<double>& ViewControlBar::presets() {
  static const QList<double> kPresets = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 4.0};
  return kPresets;
}

}  // namespace onpdf::app

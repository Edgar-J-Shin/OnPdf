#include "floating_bar.h"

#include "design/components.h"
#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <algorithm>

namespace onpdf::app {

FloatingBar::FloatingBar(Surface surface, QWidget* parent) : QWidget(parent), surface_(surface) {
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setCursor(Qt::ArrowCursor);  // 문서 보기의 도구 커서를 물려받지 않는다
  overflow_ =
      new design::ShellButton(surface == Surface::kDark ? design::ShellButton::Variant::kDark
                                                        : design::ShellButton::Variant::kTool,
                              QString(), this);
  overflow_->setObjectName(QStringLiteral("overflow_button"));
  overflow_->set_glyph(design::Glyph::kMore);
  overflow_->setToolTip(tr("More"));
  overflow_->setAccessibleName(tr("More"));
  overflow_menu_ = new QMenu(overflow_);
  connect(overflow_menu_, &QMenu::aboutToShow, this, [this] {
    overflow_menu_->clear();  // 남의 동작이라 지워지지 않는다
    int group = -1;
    for (const Item& item : items_) {
      if (!item.present || item.overflow == nullptr || shown_at(item, level_)) continue;
      if (group >= 0 && group != item.group) overflow_menu_->addSeparator();
      group = item.group;
      overflow_menu_->addAction(item.overflow);
    }
  });
  connect(overflow_, &QAbstractButton::clicked, this, [this] {
    overflow_menu_->popup(overflow_->mapToGlobal(QPoint(0, overflow_->height())));
  });
  overflow_->hide();
}

void FloatingBar::set_button_focus(Qt::FocusPolicy policy) {
  overflow_->setFocusPolicy(policy);
}

void FloatingBar::add_item(QWidget* widget, int group, int hide_from, QAction* overflow) {
  widget->setParent(this);
  items_.push_back({widget, group, hide_from, overflow, true});
  max_level_ = std::max(max_level_, hide_from);
  updateGeometry();
  arrange();  // 숨어 있는 동안에는 LayoutRequest 가 오지 않는다
}

void FloatingBar::add_overflow_only(QAction* action) {
  items_.push_back({nullptr, items_.isEmpty() ? 0 : items_.back().group + 1, 0, action, true});
  updateGeometry();
  arrange();
}

void FloatingBar::clear_items() {
  for (const Item& item : items_) {
    if (item.widget == nullptr) continue;  // "⋯" 전용 항목
    item.widget->hide();
    item.widget->setObjectName(QString());  // 같은 이름의 새 버튼과 섞이지 않게
    item.widget->deleteLater();             // 누른 버튼의 clicked 안에서 불릴 수 있다
  }
  items_.clear();
  dividers_.clear();
  level_ = max_level_ = 0;
}

void FloatingBar::set_present(QWidget* widget, bool present) {
  for (Item& item : items_) {
    if (item.widget != widget || item.present == present) continue;
    item.present = present;
    updateGeometry();
    arrange();
  }
}

bool FloatingBar::present(const QWidget* widget) const {
  return std::any_of(items_.begin(), items_.end(),
                     [widget](const Item& item) { return item.widget == widget && item.present; });
}

bool FloatingBar::shown_at(const Item& item, int level) const {
  return item.present && item.widget != nullptr && (item.hide_from == 0 || level < item.hide_from);
}

bool FloatingBar::overflow_at(int level) const {
  return std::any_of(items_.begin(), items_.end(), [&](const Item& item) {
    return item.present && item.overflow != nullptr && !shown_at(item, level);
  });
}

int FloatingBar::shadow_extent() const {
  return surface_ == Surface::kLight ? design::current().shell_metrics.tool_strip_shadow : 0;
}

QSize FloatingBar::size_at(int level) const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = 0;
  int h = 0;
  int group = -1;
  for (const Item& item : items_) {
    if (item.widget == nullptr) continue;
    const QSize size = item.widget->sizeHint();
    h = std::max(h, size.height());  // 높이는 항목을 넣고 빼거나 줄여도 그대로
    if (!shown_at(item, level)) continue;
    if (w > 0) w += group != item.group ? 2 * m.float_bar_divider_gap + 1 : m.float_bar_gap;
    group = item.group;
    w += size.width();
  }
  if (overflow_at(level)) w += (w > 0 ? m.float_bar_gap : 0) + overflow_->sizeHint().width();
  const int around = 2 * (m.float_bar_pad + shadow_extent());
  return {w + around, h + around};
}

QSize FloatingBar::sizeHint() const {
  return size_at(level_);
}

void FloatingBar::set_level(int level) {
  level = std::clamp(level, 0, max_level_);
  if (level_ == level) return;
  level_ = level;
  level_changed(level_);
  updateGeometry();
  arrange();
}

bool FloatingBar::fit(int room) {
  for (int level = 0;; ++level) {
    set_level(level);
    const bool fits = sizeHint().width() <= room;
    if (!fits && level < max_level_) continue;
    arrange();
    return fits;
  }
}

void FloatingBar::arrange() {
  const design::ShellMetrics& m = design::current().shell_metrics;
  dividers_.clear();
  int x = m.float_bar_pad + shadow_extent();
  bool first = true;
  int group = -1;
  const auto place = [&](QWidget* widget) {
    const QSize size = widget->sizeHint();
    widget->setGeometry(x, (height() - size.height()) / 2, size.width(), size.height());
    x += size.width();
    first = false;
  };
  for (const Item& item : items_) {
    if (item.widget == nullptr) continue;
    const bool shown = shown_at(item, level_);
    item.widget->setVisible(shown);
    if (!shown) continue;
    if (!first) {
      if (group != item.group) {
        dividers_.push_back(x + m.float_bar_divider_gap);
        x += 2 * m.float_bar_divider_gap + 1;
      } else {
        x += m.float_bar_gap;
      }
    }
    group = item.group;
    place(item.widget);
  }
  const bool more = overflow_at(level_);
  overflow_->setVisible(more);
  if (more) {
    if (!first) x += m.float_bar_gap;
    place(overflow_);
  }
  update();
}

void FloatingBar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  arrange();
}

// 버튼 글(배율·두께 값 등)이 바뀌면 LayoutRequest 가 온다 — 가운데를 지키며 크기를 다시 잡는다
// (MainWindow 가 다음 배치 때 단계까지 다시 맞춘다)
bool FloatingBar::event(QEvent* event) {
  if (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange) {
    updateGeometry();
    if (size() != sizeHint()) {
      const QPoint center = geometry().center();
      resize(sizeHint());
      move(center.x() - width() / 2, y());
    }
    arrange();
  }
  return QWidget::event(event);
}

void FloatingBar::mousePressEvent(QMouseEvent* event) {
  event->accept();
}
void FloatingBar::mouseReleaseEvent(QMouseEvent* event) {
  event->accept();
}
void FloatingBar::mouseDoubleClickEvent(QMouseEvent* event) {
  event->accept();
}
void FloatingBar::mouseMoveEvent(QMouseEvent* event) {
  event->accept();
}

void FloatingBar::paintEvent(QPaintEvent*) {
  const design::Theme& t = design::current();
  const design::ShellMetrics& m = t.shell_metrics;
  const bool dark = surface_ == Surface::kDark;
  const int shadow = shadow_extent();
  const QRectF bar = QRectF(rect()).adjusted(shadow, shadow, -shadow, -shadow);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  if (dark) {
    p.setPen(Qt::NoPen);
    p.setBrush(design::to_qcolor(t.shell.dark_bar));
    p.drawRoundedRect(bar, m.dark_bar_radius, m.dark_bar_radius);
  } else {
    // 번짐 근사: 바깥으로 갈수록 옅은 겹 (고대비는 tab_shadow 알파 0 — 테두리만)
    p.setPen(Qt::NoPen);
    const design::Rgba shade = t.shell.tab_shadow;
    for (int i = shadow; i >= 1; --i) {
      const int alpha = shade.a * (shadow - i + 1) / (shadow * 2);
      p.setBrush(design::to_qcolor(shade.with_alpha(static_cast<std::uint8_t>(alpha))));
      const double grow = i - 1;
      p.drawRoundedRect(bar.adjusted(-grow, -grow, grow, grow).translated(0, 1),
                        m.dark_bar_radius + grow, m.dark_bar_radius + grow);
    }
    p.setPen(QPen(design::to_qcolor(t.shell.line), 1));
    p.setBrush(design::to_qcolor(t.shell.surface));
    p.drawRoundedRect(bar.adjusted(0.5, 0.5, -0.5, -0.5), m.dark_bar_radius, m.dark_bar_radius);
  }
  for (const int x : dividers_) {
    p.fillRect(
        QRectF(x, bar.top() + m.float_bar_pad + 2, 1, bar.height() - 2 * m.float_bar_pad - 4),
        design::to_qcolor(dark ? t.shell.dark_divider : t.shell.line));
  }
}

}  // namespace onpdf::app

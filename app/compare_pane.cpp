#include "compare_pane.h"

#include "design/components.h"
#include "design/theme.h"
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace onpdf::app {

namespace {
constexpr int kMargin = design::space::kL;  // 종이 둘레 캔버스
}  // namespace

ComparePane::ComparePane(QWidget* parent) : QWidget(parent) {
  setAttribute(Qt::WA_OpaquePaintEvent);
  refresh_size();
}

void ComparePane::set_images(QImage base, QImage over, double over_opacity) {
  base_ = std::move(base);
  over_ = std::move(over);
  over_opacity_ = std::clamp(over_opacity, 0.0, 1.0);
  update();
}

void ComparePane::set_over_opacity(double opacity) {
  over_opacity_ = std::clamp(opacity, 0.0, 1.0);
  update();
}

void ComparePane::set_page_size_pt(QSizeF size) {
  if (size.width() <= 0 || size.height() <= 0) return;
  page_pt_ = size;
  refresh_size();
}

void ComparePane::set_zoom(double px_per_pt) {
  if (px_per_pt <= 0 || px_per_pt == zoom_) return;
  zoom_ = px_per_pt;
  refresh_size();
}

void ComparePane::set_boxes(std::vector<Box> boxes) {
  boxes_ = std::move(boxes);
  update();
}

void ComparePane::set_message(const QString& message) {
  message_ = message;
  update();
}

QSize ComparePane::sizeHint() const {
  return QSize(static_cast<int>(std::ceil(page_pt_.width() * zoom_)) + 2 * kMargin,
               static_cast<int>(std::ceil(page_pt_.height() * zoom_)) + 2 * kMargin);
}

void ComparePane::refresh_size() {
  setMinimumSize(sizeHint());
  updateGeometry();
  update();
}

QRectF ComparePane::page_rect() const {
  const QSizeF size(page_pt_.width() * zoom_, page_pt_.height() * zoom_);
  // 스크롤 영역이 위젯을 늘리면 가로 가운데
  const double x = std::max<double>(kMargin, (width() - size.width()) / 2.0);
  return {QPointF(x, kMargin), size};
}

QRectF ComparePane::to_widget(const QRectF& rect_pt) const {
  const QRectF page = page_rect();
  return {page.left() + rect_pt.left() * zoom_, page.top() + rect_pt.top() * zoom_,
          rect_pt.width() * zoom_, rect_pt.height() * zoom_};
}

void ComparePane::paintEvent(QPaintEvent* event) {
  const design::Theme& theme = design::current();
  QPainter painter(this);
  painter.fillRect(event->rect(), design::to_qcolor(theme.colors.canvas));
  const QRectF page = page_rect();
  design::paint_page_surface(painter, page, theme);
  if (!message_.isEmpty() || base_.isNull()) {
    design::paint_page_notice(painter, page, message_, font(), theme);
    return;
  }
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  painter.drawImage(page, base_);
  if (!over_.isNull() && over_opacity_ > 0.0) {
    painter.setOpacity(over_opacity_);
    painter.drawImage(page, over_);
    painter.setOpacity(1.0);
  }

  painter.setRenderHint(QPainter::Antialiasing);
  const QFont badge_font = design::shell_font(theme.shell_type.badge, font());
  const QFontMetricsF metrics(badge_font);
  for (const Box& box : boxes_) {
    const QColor color = design::to_qcolor(box.before_style ? theme.colors.compare_before
                                                            : theme.colors.compare_after);
    const QRectF r = to_widget(box.rect_pt).adjusted(-2, -2, 2, 2);  // 바뀐 글자에 붙지 않게
    if (box.selected) {  // 후광: 같은 색 반투명 굵은 선
      QColor halo = color;
      halo.setAlpha(70);
      painter.setPen(QPen(halo, 8));
      painter.setBrush(Qt::NoBrush);
      painter.drawRect(r);
    }
    QPen pen(color, box.selected ? 3 : 2, box.before_style ? Qt::DashLine : Qt::SolidLine);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(r);
    if (box.number <= 0) continue;
    const QString text = QString::number(box.number);
    const double d = std::max(metrics.height() + 2.0, metrics.horizontalAdvance(text) + 8.0);
    const QRectF badge(r.left() - d / 2.0, r.top() - d / 2.0, d, d);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(badge);
    painter.setPen(design::to_qcolor(theme.colors.on_accent));
    painter.setFont(badge_font);
    painter.drawText(badge, Qt::AlignCenter, text);
  }
}

void ComparePane::wheelEvent(QWheelEvent* event) {
  if (event->modifiers() & Qt::ControlModifier) {  // macOS ⌘ 도 Qt 에서는 Control
    const int steps = event->angleDelta().y() / 120;
    if (steps != 0) emit zoom_requested(steps);
    event->accept();
    return;
  }
  QWidget::wheelEvent(event);
}

}  // namespace onpdf::app

#include "design/components.h"

#include <QEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <algorithm>

namespace onpdf::app::design {

// ---------------------------------------------------------------- 문서 표면

int page_shadow_extent(const Theme& theme) {
  const Elevation& e = theme.elevation.page;
  return e.offset_y + e.blur;
}

void paint_page_surface(QPainter& painter, const QRectF& page, const Theme& theme) {
  const Elevation& e = theme.elevation.page;
  painter.save();
  painter.setPen(Qt::NoPen);
  // 번짐 근사: 바깥으로 갈수록 옅어지는 겹 사각형 (blur 단계, 알파 합 ≈ e.color.a)
  const int steps = std::max(1, e.blur);
  for (int i = steps; i >= 1; --i) {
    const int alpha = e.color.a * (steps - i + 1) / (steps * (steps + 1) / 2);
    painter.setBrush(to_qcolor(e.color.with_alpha(static_cast<std::uint8_t>(alpha))));
    const double grow = i * 0.5;
    painter.drawRect(page.translated(0, e.offset_y).adjusted(-grow, -grow, grow, grow));
  }
  painter.fillRect(page, to_qcolor(theme.colors.page));
  if (theme.scheme == Scheme::kDark) {  // 다크 캔버스는 그림자가 묻히므로 가장자리 선
    painter.setPen(QPen(to_qcolor(theme.colors.page_border), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(page.adjusted(-0.5, -0.5, 0.5, 0.5));
  }
  painter.restore();
}

void paint_page_notice(QPainter& painter, const QRectF& page, const QString& text,
                       const QFont& base, const Theme& theme) {
  painter.save();
  painter.setPen(to_qcolor(theme.colors.page_muted_text));
  painter.setFont(font(TextRole::kBody, base));
  painter.drawText(page.adjusted(space::kXl, space::kXl, -space::kXl, -space::kXl),
                   Qt::AlignCenter | Qt::TextWordWrap, text);
  painter.restore();
}

// ---------------------------------------------------------------- 선택·조작

QPen selection_pen(bool enabled, int width, Qt::PenStyle style, const Theme& theme) {
  const Rgba c = enabled ? theme.colors.accent : theme.colors.disabled_stroke;
  return QPen(to_qcolor(c), width > 0 ? width : theme.metrics.selection_stroke, style);
}

void paint_handle(QPainter& painter, const QPointF& center, const Theme& theme) {
  const double h = theme.metrics.handle;
  painter.save();
  painter.setPen(QPen(to_qcolor(theme.colors.on_accent), 1));
  painter.setBrush(to_qcolor(theme.colors.accent));
  painter.drawRect(QRectF(center.x() - h / 2, center.y() - h / 2, h, h));
  painter.restore();
}

// ---------------------------------------------------------------- 컨트롤

QIcon color_swatch_icon(engine::Color color, const Theme& theme) {
  // 아이콘 칸은 16px. 견본은 플랫폼 크기(Windows 16 / macOS 14)로 가운데에, 2배 해상도로 만든다
  constexpr int kCell = 16;
  constexpr qreal kDpr = 2.0;
  QPixmap pm(static_cast<int>(kCell * kDpr), static_cast<int>(kCell * kDpr));
  pm.setDevicePixelRatio(kDpr);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  const double side = theme.metrics.swatch - 2.0;
  const double off = (kCell - side) / 2.0;
  const QRectF r(off, off, side, side);
  const double radius = std::min(3.0, theme.metrics.control_radius / 2.0);
  p.setPen(QPen(to_qcolor(theme.colors.swatch_border), 1));
  p.setBrush(QColor(color.r, color.g, color.b));
  p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
  return QIcon(pm);
}

void set_field_state(QLineEdit& edit, FieldState state) {
  // stylesheet 는 네이티브 테두리(Fluent 밑줄 강조·macOS 포커스 링)를 없애므로 팔레트만 바꾼다
  if (state == FieldState::kNormal) {
    edit.setPalette(QPalette());
    return;
  }
  const Theme& t = current();
  QPalette pal = edit.palette();
  pal.setColor(QPalette::Base, to_qcolor(t.colors.critical_bg));
  pal.setColor(QPalette::Text, to_qcolor(t.colors.critical_text));
  edit.setPalette(pal);
}

namespace {

void apply_banner_palette(QLabel& label) {
  const Theme& t = current();
  QPalette pal = label.palette();
  pal.setColor(QPalette::Window, to_qcolor(t.colors.caution_bg));
  pal.setColor(QPalette::WindowText, to_qcolor(t.colors.caution_text));
  label.setPalette(pal);
}

// 시스템 모양이 바뀌면(앱 팔레트 교체) 띠 색을 다시 고른다. 라벨 자신의 PaletteChange 는
// setPalette 가 다시 내므로 보지 않는다 (무한 반복 방지)
class BannerRestyler : public QObject {
 public:
  using QObject::QObject;
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::StyleChange)
      apply_banner_palette(*static_cast<QLabel*>(watched));
    return false;
  }
};

}  // namespace

void style_notice_banner(QLabel& label) {
  label.setAutoFillBackground(true);
  label.setContentsMargins(space::kS, space::kXs, space::kS, space::kXs);
  apply_banner_palette(label);
  const QString name = QStringLiteral("design_banner_restyler");
  if (label.findChild<QObject*>(name, Qt::FindDirectChildrenOnly) == nullptr) {
    auto* restyler = new BannerRestyler(&label);
    restyler->setObjectName(name);
    label.installEventFilter(restyler);
  }
}

}  // namespace onpdf::app::design

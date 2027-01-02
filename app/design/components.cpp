#include "design/components.h"

#include <QEvent>
#include <QGuiApplication>
#include <QIconEngine>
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

void paint_page_surface(QPainter& painter, const QRectF& page, const Theme& theme,
                        const Rgba* paper) {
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
  painter.fillRect(page, to_qcolor(paper != nullptr ? *paper : theme.colors.page));
  // 다크 캔버스는 그림자가 묻히므로 가장자리 선. 어두운 종이도 캔버스와 가까워 같이 긋는다
  if (theme.scheme == Scheme::kDark || paper != nullptr) {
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

// ---------------------------------------------------------------- 툴바 글리프

namespace {

// 24 격자 좌표 → rect 가운데 정사각형
QTransform glyph_transform(const QRectF& rect) {
  const double side = std::min(rect.width(), rect.height());
  const double k = side / 24.0;
  QTransform t;
  t.translate(rect.x() + (rect.width() - side) / 2.0, rect.y() + (rect.height() - side) / 2.0);
  t.scale(k, k);
  return t;
}

QPainterPath polygon_path(std::initializer_list<QPointF> points, bool closed) {
  QPainterPath path;
  bool first = true;
  for (const QPointF& pt : points) {
    if (first)
      path.moveTo(pt);
    else
      path.lineTo(pt);
    first = false;
  }
  if (closed) path.closeSubpath();
  return path;
}

}  // namespace

void paint_glyph(QPainter& painter, const QRectF& rect, Glyph glyph, const QColor& color) {
  // 선 굵기 1.75 격자 = 20px 에서 1.46px, 18px 에서 1.31px (Fluent System Icons Regular·SF Symbols
  // Regular 와 비슷한 무게)
  constexpr double kStroke = 1.75;
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setTransform(glyph_transform(rect), true);
  QPen pen(color, kStroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
  painter.setPen(pen);
  painter.setBrush(Qt::NoBrush);
  QColor soft = color;
  soft.setAlphaF(color.alphaF() * 0.4f);
  switch (glyph) {
    case Glyph::kSelect:  // 화살표 포인터
      painter.drawPath(polygon_path(
          {{6, 3.5}, {6, 18.5}, {9.8, 15}, {12.6, 20.5}, {15.2, 19.3}, {12.5, 13.8}, {17.5, 13.8}},
          true));
      break;
    case Glyph::kHighlight: {  // 비스듬한 형광펜 + 아래 반투명 띠
      painter.drawPath(polygon_path({{9, 13}, {16, 4}, {20, 8}, {11, 15}}, true));
      painter.drawPath(polygon_path({{9, 13}, {6.5, 16.5}, {9, 17.5}, {11, 15}}, false));
      painter.setPen(Qt::NoPen);
      painter.setBrush(soft);
      painter.drawRoundedRect(QRectF(3, 19, 18, 2.5), 1, 1);
      break;
    }
    case Glyph::kUnderline: {  // U + 밑줄
      QPainterPath u;
      u.moveTo(7, 4);
      u.lineTo(7, 11);
      u.arcTo(QRectF(7, 6, 10, 10), 180, 180);
      u.lineTo(17, 4);
      painter.drawPath(u);
      painter.drawLine(QPointF(5, 20), QPointF(19, 20));
      break;
    }
    case Glyph::kStrikeOut: {  // S + 가운데 줄
      QPainterPath s;
      s.moveTo(16.5, 6.5);
      s.cubicTo(15.5, 4.2, 8, 3.8, 8, 7.8);
      s.cubicTo(8, 9.6, 9.8, 10.4, 12, 11);
      s.moveTo(14.6, 13.4);
      s.cubicTo(15.6, 14, 16.2, 14.8, 16.2, 16);
      s.cubicTo(16.2, 20.2, 8.6, 20, 7.4, 17.4);
      painter.drawPath(s);
      painter.drawLine(QPointF(4, 12.2), QPointF(20, 12.2));
      break;
    }
    case Glyph::kNote:  // 귀퉁이 접힌 메모지 + 두 줄
      painter.drawPath(polygon_path({{4, 4}, {20, 4}, {20, 14}, {14, 20}, {4, 20}}, true));
      painter.drawPath(polygon_path({{14, 20}, {14, 14}, {20, 14}}, false));
      painter.drawLine(QPointF(8, 9), QPointF(16, 9));
      painter.drawLine(QPointF(8, 13), QPointF(11, 13));
      break;
    case Glyph::kPen:  // 연필
      painter.drawPath(
          polygon_path({{4.5, 19.5}, {5.5, 15}, {16, 4.5}, {19.5, 8}, {9, 18.5}}, true));
      painter.drawLine(QPointF(13.8, 6.7), QPointF(17.3, 10.2));
      break;
    case Glyph::kRectangle:
      painter.drawRoundedRect(QRectF(4, 6, 16, 12), 2, 2);
      break;
    case Glyph::kEllipse:
      painter.drawEllipse(QRectF(3.5, 6, 17, 12));
      break;
    case Glyph::kText:  // T
      painter.drawLine(QPointF(5.5, 5), QPointF(18.5, 5));
      painter.drawLine(QPointF(12, 5), QPointF(12, 19.5));
      painter.drawLine(QPointF(9.5, 19.5), QPointF(14.5, 19.5));
      break;
    case Glyph::kImage:  // 액자 + 해 + 산
      painter.drawRoundedRect(QRectF(3, 5, 18, 14), 2, 2);
      painter.drawEllipse(QPointF(8.5, 9.5), 1.5, 1.5);
      painter.drawPath(
          polygon_path({{3.5, 17}, {9, 12.5}, {13, 15.5}, {16, 13}, {20.5, 16.5}}, false));
      break;
    case Glyph::kRedact: {  // 글줄 세 개, 가운데 줄은 칠한 띠 (지워진 자리)
      painter.drawLine(QPointF(4, 6), QPointF(20, 6));
      painter.drawLine(QPointF(4, 18), QPointF(15, 18));
      painter.save();
      painter.setBrush(color);
      painter.drawRect(QRectF(4, 10, 16, 4));
      painter.restore();
      break;
    }
    case Glyph::kApplyRedaction: {  // 칠한 띠 + 오른쪽 아래 확인 표시
      painter.drawLine(QPointF(4, 6), QPointF(20, 6));
      painter.save();
      painter.setBrush(color);
      painter.drawRect(QRectF(4, 10, 12, 4));
      painter.restore();
      painter.drawPath(polygon_path({{12.5, 17.5}, {15.5, 20.5}, {21, 14.5}}, false));
      break;
    }
    case Glyph::kAdd:  // 더하기
      painter.drawLine(QPointF(12, 5), QPointF(12, 19));
      painter.drawLine(QPointF(5, 12), QPointF(19, 12));
      break;
    case Glyph::kReply:  // 말풍선 + 왼쪽 아래 꼬리, 안에 글줄 둘
      painter.drawPath(
          polygon_path({{4, 5}, {20, 5}, {20, 15}, {10, 15}, {6, 19}, {6, 15}, {4, 15}}, true));
      painter.drawLine(QPointF(8, 9), QPointF(16, 9));
      painter.drawLine(QPointF(8, 12), QPointF(13, 12));
      break;
    case Glyph::kTextBox:  // 사각형 안의 T (#390)
      painter.drawRoundedRect(QRectF(3.5, 5, 17, 14), 2, 2);
      painter.drawLine(QPointF(8.5, 9), QPointF(15.5, 9));
      painter.drawLine(QPointF(12, 9), QPointF(12, 15.5));
      break;
    case Glyph::kTypewriter:  // T + 아래 밑줄 커서 (#390)
      painter.drawLine(QPointF(6.5, 4.5), QPointF(17.5, 4.5));
      painter.drawLine(QPointF(12, 4.5), QPointF(12, 15));
      painter.drawLine(QPointF(9.5, 15), QPointF(14.5, 15));
      painter.drawLine(QPointF(4, 20), QPointF(20, 20));
      break;
    case Glyph::kLine:  // 왼쪽 아래 → 오른쪽 위 대각선 (#391)
      painter.drawLine(QPointF(4.5, 19.5), QPointF(19.5, 4.5));
      break;
    case Glyph::kArrow:  // 대각선 + 오른쪽 위 열린 머리 (#391)
      painter.drawLine(QPointF(4.5, 19.5), QPointF(19.5, 4.5));
      painter.drawPath(polygon_path({{11.5, 4.5}, {19.5, 4.5}, {19.5, 12.5}}, false));
      break;
    case Glyph::kStamp:  // 둥근 사각 테두리 + 가운데 라벨 띠 (#392)
      painter.drawRoundedRect(QRectF(3.5, 6.5, 17, 11), 3, 3);
      painter.drawLine(QPointF(8, 12), QPointF(16, 12));
      break;
    case Glyph::kSnapshot: {  // 안쪽 귀퉁이 넷(kFitPage 꼴) + 점선 사각형 (#395)
      painter.drawPath(polygon_path({{3, 7}, {3, 3}, {7, 3}}, false));
      painter.drawPath(polygon_path({{17, 3}, {21, 3}, {21, 7}}, false));
      painter.drawPath(polygon_path({{21, 17}, {21, 21}, {17, 21}}, false));
      painter.drawPath(polygon_path({{7, 21}, {3, 21}, {3, 17}}, false));
      QPen dotted = pen;
      dotted.setStyle(Qt::DotLine);
      dotted.setCapStyle(Qt::FlatCap);
      painter.setPen(dotted);
      painter.drawRect(QRectF(7.5, 7.5, 9, 9));
      break;
    }
    case Glyph::kZoomOut:  // 돋보기 + 빼기
    case Glyph::kZoomIn:   // 돋보기 + 더하기
      painter.drawEllipse(QRectF(4, 4, 12, 12));
      painter.drawLine(QPointF(14.5, 14.5), QPointF(20, 20));
      painter.drawLine(QPointF(7, 10), QPointF(13, 10));
      if (glyph == Glyph::kZoomIn) painter.drawLine(QPointF(10, 7), QPointF(10, 13));
      break;
    case Glyph::kFitWidth:  // 쪽 + 좌우 화살표
      painter.drawRect(QRectF(7, 4, 10, 16));
      painter.drawLine(QPointF(2, 12), QPointF(22, 12));
      painter.drawPath(polygon_path({{4.5, 9.5}, {2, 12}, {4.5, 14.5}}, false));
      painter.drawPath(polygon_path({{19.5, 9.5}, {22, 12}, {19.5, 14.5}}, false));
      break;
    case Glyph::kFitPage:  // 쪽 + 네 귀퉁이 (안쪽으로 맞춤)
      painter.drawRect(QRectF(8, 7, 8, 10));
      painter.drawPath(polygon_path({{3, 7}, {3, 3}, {7, 3}}, false));
      painter.drawPath(polygon_path({{17, 3}, {21, 3}, {21, 7}}, false));
      painter.drawPath(polygon_path({{21, 17}, {21, 21}, {17, 21}}, false));
      painter.drawPath(polygon_path({{7, 21}, {3, 21}, {3, 17}}, false));
      break;
    case Glyph::kFullScreen:  // 바깥으로 벌어진 네 귀퉁이
      painter.drawPath(polygon_path({{4, 9}, {4, 4}, {9, 4}}, false));
      painter.drawPath(polygon_path({{15, 4}, {20, 4}, {20, 9}}, false));
      painter.drawPath(polygon_path({{20, 15}, {20, 20}, {15, 20}}, false));
      painter.drawPath(polygon_path({{9, 20}, {4, 20}, {4, 15}}, false));
      break;
    case Glyph::kClose:  // × 두 획 (문서 탭 닫기 #483)
      painter.drawLine(QPointF(7, 7), QPointF(17, 17));
      painter.drawLine(QPointF(17, 7), QPointF(7, 17));
      break;
    case Glyph::kMore:  // 가로 점 세 개
      painter.setBrush(color);
      for (const double x : {5.5, 12.0, 18.5}) painter.drawEllipse(QPointF(x, 12), 0.9, 0.9);
      break;
    case Glyph::kEraser:  // 기울인 지우개 + 바닥 선
      painter.drawPath(
          polygon_path({{8.5, 20}, {3.5, 15}, {14, 4.5}, {20.5, 11}, {11.5, 20}}, true));
      painter.drawLine(QPointF(8.5, 10), QPointF(15, 16.5));
      painter.drawLine(QPointF(11.5, 20), QPointF(20.5, 20));
      break;
    case Glyph::kDelete:  // 휴지통
      painter.drawLine(QPointF(4, 7), QPointF(20, 7));
      painter.drawPath(polygon_path({{9.5, 7}, {9.5, 4.5}, {14.5, 4.5}, {14.5, 7}}, false));
      painter.drawPath(polygon_path({{6, 7}, {7, 20}, {17, 20}, {18, 7}}, false));
      painter.drawLine(QPointF(10, 11), QPointF(10, 16));
      painter.drawLine(QPointF(14, 11), QPointF(14, 16));
      break;
    case Glyph::kLineWidth: {  // 굵기가 다른 세 줄
      const double widths[3] = {1.0, 2.0, 3.5};
      const double ys[3] = {6, 12, 18};
      for (int i = 0; i < 3; ++i) {
        pen.setWidthF(widths[i]);
        painter.setPen(pen);
        painter.drawLine(QPointF(4, ys[i]), QPointF(20, ys[i]));
      }
      break;
    }
    case Glyph::kOpacity: {  // 반은 진하게, 반은 옅게 칠한 원
      const QRectF circle(4, 4, 16, 16);
      painter.setPen(Qt::NoPen);
      painter.setBrush(color);
      painter.drawPie(circle, 90 * 16, 180 * 16);
      painter.setBrush(soft);
      painter.drawPie(circle, -90 * 16, 180 * 16);
      painter.setPen(pen);
      painter.setBrush(Qt::NoBrush);
      painter.drawEllipse(circle);
      break;
    }
  }
  painter.restore();
}

namespace {

// 그릴 때 테마를 읽는 아이콘 엔진. QIcon 이 픽스맵을 캐시하지 않으므로 모양이 바뀌면(PaletteChange
// → update) 다음 그리기부터 새 색이다
class GlyphIconEngine final : public QIconEngine {
 public:
  explicit GlyphIconEngine(Glyph glyph) : glyph_(glyph) {}

  void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
    paint_glyph(*painter, rect, glyph_, color_for(mode));
  }
  QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
    return scaledPixmap(size, mode, state, 1.0);
  }
  // Qt 6.8+ 는 논리 크기 + 화면 배율로 부른다 (그 전에는 pixmap 에 장치 픽셀 크기)
  QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state,
                       qreal scale) override {
    const qreal dpr = scale > 0 ? scale : 1.0;
    QPixmap pm(QSize(qRound(size.width() * dpr), qRound(size.height() * dpr)));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    paint(&p, QRect(QPoint(0, 0), size), mode, state);
    return pm;
  }
  QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override { return size; }
  QIconEngine* clone() const override { return new GlyphIconEngine(glyph_); }
  QString key() const override { return QStringLiteral("onpdf_glyph"); }

 private:
  static QColor color_for(QIcon::Mode mode) {
    const Theme& t = current();
    if (mode == QIcon::Disabled) return to_qcolor(t.colors.glyph_disabled);
    if (mode == QIcon::Selected && QGuiApplication::instance() != nullptr)  // 메뉴 강조 줄 위
      return QGuiApplication::palette().color(QPalette::HighlightedText);
    return to_qcolor(t.colors.glyph);
  }

  Glyph glyph_;
};

}  // namespace

QIcon glyph_icon(Glyph glyph) {
  return QIcon(new GlyphIconEngine(glyph));  // QIcon 이 엔진을 소유한다
}

void paint_key_badge(QPainter& painter, const QRectF& rect, const QString& text,
                     const Theme& theme) {
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(QPen(to_qcolor(theme.shell.line), 1));
  painter.setBrush(to_qcolor(theme.shell.surface));
  const double r = theme.shell_metrics.badge_radius;
  painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), r, r);
  painter.setPen(to_qcolor(theme.shell.text_muted));
  painter.drawText(rect, Qt::AlignCenter, text);
  painter.restore();
}

void paint_focus_ring(QPainter& painter, const QRectF& target, double radius, const Theme& theme) {
  const double w = theme.shell_metrics.focus_ring;
  const double grow = theme.shell_metrics.focus_gap + w / 2;
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(QPen(to_qcolor(theme.shell.brand), w));
  painter.setBrush(Qt::NoBrush);
  painter.drawRoundedRect(target.adjusted(-grow, -grow, grow, grow), radius + grow, radius + grow);
  painter.restore();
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

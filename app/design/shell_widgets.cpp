#include "design/shell_widgets.h"

#include "design/platform.h"

#include <QAction>
#include <QEnterEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <algorithm>

namespace onpdf::app::design {

namespace {

// 버튼 바탕·글자색을 결정표대로 칠한다. 글자·아이콘은 호출자가 v.text 로 그린다
void paint_button_background(QPainter& painter, const QRectF& rect, double radius,
                             const ButtonVisual& v, const Theme& theme) {
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(Qt::NoPen);
  if (v.shadow) {  // 0,1,3 그림자 근사: 아래로 1px 밀린 옅은 겹
    painter.setBrush(to_qcolor(theme.shell.tab_shadow));
    painter.drawRoundedRect(rect.translated(0, 1).adjusted(-0.5, -0.5, 0.5, 0.5), radius, radius);
  }
  if (v.has_fill) {
    painter.setBrush(to_qcolor(v.fill));
    painter.drawRoundedRect(rect, radius, radius);
  }
}

int text_width(const QFont& font, const QString& text) {
  return QFontMetrics(font).horizontalAdvance(text);
}

}  // namespace

// ---------------------------------------------------------------- ShellButtonBase

ShellButtonBase::ShellButtonBase(QWidget* parent) : QAbstractButton(parent) {
  setFocusPolicy(Qt::TabFocus);
  setCursor(Qt::ArrowCursor);
}

ButtonState ShellButtonBase::button_state() const {
  return {.hovered = hovered_,
          .pressed = isDown(),
          .checked = isChecked(),
          .focused = hasFocus(),
          .enabled = isEnabled(),
          .busy = busy()};
}

void ShellButtonBase::enterEvent(QEnterEvent* event) {
  hovered_ = true;
  update();
  QAbstractButton::enterEvent(event);
}

void ShellButtonBase::leaveEvent(QEvent* event) {
  hovered_ = false;
  update();
  QAbstractButton::leaveEvent(event);
}

void ShellButtonBase::changeEvent(QEvent* event) {
  if (event->type() == QEvent::EnabledChange) {
    if (!isEnabled()) hovered_ = false;
    update();
  } else if (event->type() == QEvent::FontChange) {
    updateGeometry();
  }
  QAbstractButton::changeEvent(event);
}

// ---------------------------------------------------------------- TabStrip

TabStripItem::TabStripItem(const QString& text, ShellVariant variant, QWidget* parent)
    : ShellButtonBase(parent), variant_(variant) {
  setText(text);
  setCheckable(true);
  setAccessibleName(text);
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize TabStripItem::sizeHint() const {
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  const bool segment = variant_ == ShellVariant::kWorkTab;
  // 폭은 굵은 글꼴 기준 — 고를 때 폭이 흔들리지 않는다
  const QFont bold = shell_font(t.shell_type.tab_selected, font());
  const int pad_x = segment ? m.segment_item_pad_x : m.pill_pad_x;
  const int pad_y = segment ? m.segment_item_pad_y : m.pill_pad_y;
  return {text_width(bold, text()) + 2 * pad_x, QFontMetrics(bold).height() + 2 * pad_y};
}

void TabStripItem::paintEvent(QPaintEvent*) {
  const Theme& t = current();
  const ButtonVisual v = resolve_button(variant_, button_state(), t.shell);
  const double radius = variant_ == ShellVariant::kWorkTab ? t.shell_metrics.segment_item_radius
                                                           : t.shell_metrics.pill_radius;
  QPainter p(this);
  p.setOpacity(v.opacity);
  paint_button_background(p, QRectF(rect()), radius, v, t);
  if (t.high_contrast && isChecked()) {  // 색 대신 테두리로 선택을 보인다
    p.setPen(QPen(to_qcolor(t.shell.text), 2));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), radius, radius);
  }
  QFont f = shell_font(t.shell_type.tab, font());
  f.setWeight(static_cast<QFont::Weight>(v.weight));
  p.setFont(f);
  p.setPen(to_qcolor(v.text));
  p.drawText(rect(), Qt::AlignCenter, text());
  // 포커스 테두리는 항목 안쪽에 (세그먼트 트랙이 바깥을 자른다)
  if (v.has_ring) {
    const double inset = t.shell_metrics.focus_ring + t.shell_metrics.focus_gap;
    paint_focus_ring(p, QRectF(rect()).adjusted(inset, inset, -inset, -inset),
                     std::max(0.0, radius - inset), t);
  }
}

void TabStripItem::keyPressEvent(QKeyEvent* event) {
  auto* strip = qobject_cast<TabStrip*>(parentWidget());
  if (strip != nullptr && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
    const bool forward = (event->key() == Qt::Key_Right) != (layoutDirection() == Qt::RightToLeft);
    strip->step(forward ? 1 : -1);
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    click();
    return;
  }
  ShellButtonBase::keyPressEvent(event);
}

TabStrip::TabStrip(Style style, QWidget* parent) : QWidget(parent), style_(style) {
  const ShellMetrics& m = design::current().shell_metrics;
  row_ = new QHBoxLayout(this);
  if (style_ == Style::kSegment) {
    row_->setContentsMargins(m.segment_track_padding, m.segment_track_padding,
                             m.segment_track_padding, m.segment_track_padding);
    row_->setSpacing(m.segment_gap);
  } else {
    row_->setContentsMargins(0, 0, 0, 0);
    row_->setSpacing(m.pill_gap);
  }
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

int TabStrip::add_tab(const QString& text, const QString& object_name) {
  auto* item = new TabStripItem(
      text, style_ == Style::kSegment ? ShellVariant::kWorkTab : ShellVariant::kPillTab, this);
  item->setObjectName(object_name);
  const int index = static_cast<int>(items_.size());
  items_.append(item);
  row_->addWidget(item);
  connect(item, &QAbstractButton::clicked, this, [this, index] { activate(index); });
  sync_focus_policy();
  return index;
}

void TabStrip::set_current(int index) {
  if (index < -1 || index >= count()) return;
  current_ = index;
  for (int i = 0; i < count(); ++i) items_[i]->setChecked(i == index);
  sync_focus_policy();
}

void TabStrip::set_tab_enabled(int index, bool enabled) {
  if (TabStripItem* it = item(index)) it->setEnabled(enabled);
}

void TabStrip::step(int delta) {
  if (count() == 0 || delta == 0) return;
  int index = current_;
  for (int i = 0; i < count(); ++i) {
    index += delta > 0 ? 1 : -1;
    if (index < 0 || index >= count()) return;  // 끝에서 돌지 않는다
    if (items_[index]->isEnabled()) break;
  }
  if (index == current_ || !items_[index]->isEnabled()) return;
  activate(index);
  // 받는 쪽이 선택을 되돌릴 수 있다 (문서 없음 등) — 실제 선택 항목에 포커스를 둔다
  if (TabStripItem* it = item(current_)) it->setFocus(Qt::TabFocusReason);
}

void TabStrip::activate(int index) {
  if (index == current_) {
    set_current(index);  // nextCheckState 를 막아 두었지만 상태를 다시 맞춘다
    emit reselected(index);
    return;
  }
  set_current(index);
  emit current_changed(index);
}

void TabStrip::sync_focus_policy() {
  // 탭 순서에서는 한 칸: 선택 항목(없으면 첫 항목)만 Tab 으로 닿고 나머지는 화살표로
  const int stop = current_ >= 0 ? current_ : 0;
  for (int i = 0; i < count(); ++i)
    items_[i]->setFocusPolicy(i == stop ? Qt::TabFocus : Qt::NoFocus);
}

void TabStrip::paintEvent(QPaintEvent*) {
  if (style_ != Style::kSegment) return;
  const Theme& t = design::current();
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  const double r = t.shell_metrics.segment_track_radius;
  if (t.high_contrast) {
    p.setPen(QPen(to_qcolor(t.shell.line), 1));
    p.setBrush(to_qcolor(t.shell.track));
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), r, r);
    return;
  }
  p.setPen(Qt::NoPen);
  p.setBrush(to_qcolor(t.shell.track));
  p.drawRoundedRect(QRectF(rect()), r, r);
}

// ---------------------------------------------------------------- ShellButton

ShellButton::ShellButton(Variant variant, const QString& text, QWidget* parent)
    : ShellButtonBase(parent), variant_(variant) {
  setText(text);
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void ShellButton::set_glyph(std::optional<Glyph> glyph) {
  glyph_ = glyph;
  updateGeometry();
  update();
}

void ShellButton::set_busy(bool busy) {
  if (busy_ == busy) return;
  busy_ = busy;
  update();
}

ShellVariant ShellButton::shell_variant() const {
  switch (variant_) {
    case Variant::kPrimary:
      return ShellVariant::kPrimary;
    case Variant::kGhost:
      return ShellVariant::kGhost;
    case Variant::kDark:
      return ShellVariant::kDark;
    case Variant::kTool:
      break;
  }
  return ShellVariant::kTool;
}

QFont ShellButton::label_font() const {
  const Theme& t = current();
  return shell_font(small_ ? t.shell_type.chip : t.shell_type.button, font());
}

void ShellButton::set_action(QAction* action, const QString& text) {
  if (action_ != nullptr) disconnect(action_, nullptr, this, nullptr);
  disconnect(this, &QAbstractButton::clicked, this, nullptr);
  action_ = action;
  action_text_ = text;
  menu_ = nullptr;
  if (action_ == nullptr) return;
  connect(action_, &QAction::changed, this, &ShellButton::sync_action);
  if (action_->menu() != nullptr) {
    set_menu(action_->menu());
  } else {
    connect(this, &QAbstractButton::clicked, this, [this] {
      if (action_ == nullptr || !action_->isEnabled()) return;
      if (action_->isChecked() && off_action_ != nullptr) {
        off_action_->trigger();
      } else {
        action_->trigger();
      }
    });
  }
  sync_action();
}

void ShellButton::set_menu(QMenu* menu) {
  disconnect(this, &QAbstractButton::clicked, this, nullptr);
  menu_ = menu;
  if (menu_ != nullptr) connect(this, &QAbstractButton::clicked, this, &ShellButton::popup_menu);
  updateGeometry();
  update();
}

void ShellButton::popup_menu() {
  if (menu_ == nullptr) return;
  menu_->popup(mapToGlobal(QPoint(0, height() + space::kXs)));  // 자리가 없으면 Qt 가 위로 올린다
}

void ShellButton::set_swatch(std::optional<engine::Color> color) {
  if (swatch_ == color) return;
  swatch_ = color;
  updateGeometry();
  update();
}

void ShellButton::set_icon_only(bool on) {
  if (icon_only_ == on) return;
  icon_only_ = on;
  updateGeometry();
  update();
}

void ShellButton::set_danger(bool on) {
  danger_ = on;
  update();
}

void ShellButton::set_raised(bool on) {
  raised_ = on;
  update();
}

QString ShellButton::label() const {
  return icon_only_ && glyph_ ? QString() : text();
}

void ShellButton::sync_action() {
  if (action_ == nullptr) return;
  QString label = action_text_;
  if (label.isEmpty()) {
    label = action_->text();
    label.remove(QLatin1Char('&'));
    // 한국어 번역의 "(&S)" 꼴 니모닉은 통째로 뺀다
    static const QRegularExpression mnemonic(QStringLiteral("\\s*\\(\\w\\)$"));
    label.remove(mnemonic);
    if (label.endsWith(QStringLiteral("..."))) label.chop(3);
    if (label.endsWith(QChar(0x2026))) label.chop(1);
  }
  if (!(glyph_ && text().isEmpty() && action_text_.isEmpty())) setText(label);
  setAccessibleName(label);
  // 단축키가 있으면 이름 뒤에 (#475), 꺼져 있으면 왜 꺼졌는지도 (#331)
  QString tip = label;
  if (!action_->shortcut().isEmpty())
    tip += QStringLiteral(" \u00b7 ") + shortcut_text(action_->shortcut());
  const QString reason = action_->isEnabled() ? QString() : action_->statusTip();
  setToolTip(reason.isEmpty() ? tip : tip + QLatin1Char('\n') + reason);
  setEnabled(action_->isEnabled());
  setCheckable(action_->isCheckable());
  setChecked(action_->isChecked());
  updateGeometry();
  update();
}

// 동작에 묶인 버튼은 동작의 체크 상태만 따른다 (눌러서 스스로 뒤집지 않는다)
void ShellButton::nextCheckState() {
  if (action_ == nullptr) ShellButtonBase::nextCheckState();
}

void ShellButton::set_key_text(const QString& keys) {
  if (key_text_ == keys) return;
  key_text_ = keys;
  updateGeometry();
  update();
}

void ShellButton::set_small(bool small) {
  if (small_ == small) return;
  small_ = small;
  updateGeometry();
  update();
}

QSize ShellButton::sizeHint() const {
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  const QFont f = label_font();
  const int line = QFontMetrics(f).height();
  const bool dark = variant_ == Variant::kDark;
  const bool tight = dark || variant_ == Variant::kTool;  // 떠 있는 막대의 항목
  const int pad_x = small_ ? m.chip_pad_x : tight ? m.dark_item_pad_x : m.primary_pad_x;
  const int pad_y = small_ ? m.chip_pad_y : tight ? m.dark_item_pad_y : m.primary_pad_y;
  const int arrow = menu_ != nullptr ? space::kXs + m.menu_arrow : 0;
  const QString shown = label();
  if (shown.isEmpty() && swatch_) {  // 색 버튼: 동그라미 + 켜짐 테두리 자리
    const int side = m.tool_swatch + 2 * space::kXs;
    return {side + arrow, std::max(side, line + 2 * pad_y)};
  }
  if (shown.isEmpty() && glyph_) {  // 아이콘만: 정사각형
    const int side = std::max(line, t.metrics.toolbar_icon) + 2 * pad_y;
    return {side + arrow, side};
  }
  if (shown.isEmpty() && menu_ != nullptr) return {m.menu_arrow + 2 * pad_x, line + 2 * pad_y};
  int w = text_width(f, shown) + 2 * pad_x + arrow;
  if (glyph_) w += t.metrics.toolbar_icon + space::kXs;
  if (swatch_) w += m.swatch_dot + space::kXs;
  if (!key_text_.isEmpty()) w += m.chip_gap + text_width(f, key_text_);
  return {w, line + 2 * pad_y};
}

void ShellButton::paintEvent(QPaintEvent*) {
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  const QString shown = label();
  const bool swatch_only = swatch_.has_value() && shown.isEmpty();
  ButtonVisual v = resolve_button(shell_variant(), button_state(), t.shell);
  if (swatch_only && isChecked()) v.has_fill = false;  // 켜짐은 동그라미 둘레 테두리로 보인다
  if (danger_ && variant_ == Variant::kDark && !isChecked()) v.text = t.shell.dark_danger;
  if (raised_ && variant_ == Variant::kDark && !v.has_fill) {
    v.has_fill = true;
    v.fill = t.shell.dark_raised;
  }
  const bool tight = variant_ == Variant::kDark || variant_ == Variant::kTool;
  const double radius = tight ? m.dark_item_radius : m.primary_radius;
  QPainter p(this);
  p.setOpacity(v.opacity);
  // 포커스 테두리가 들어갈 자리를 안쪽에 남기지 않는다 — 테두리는 안쪽으로 그린다
  paint_button_background(p, QRectF(rect()), radius, v, t);
  QRectF content = rect();
  if (menu_ != nullptr) {  // 펼침 화살표: 오른쪽 끝 (글이 없으면 가운데)
    const double a = m.menu_arrow;
    const bool alone = shown.isEmpty() && !glyph_ && !swatch_;
    const double pad = alone ? (width() - a) / 2.0 : space::kXs + 2.0;
    const double left = width() - pad - a;
    const double top = height() / 2.0 - a / 4.0;
    QPainterPath arrow;
    arrow.moveTo(left, top);
    arrow.lineTo(left + a, top);
    arrow.lineTo(left + a / 2, top + a / 2);
    arrow.closeSubpath();
    p.fillPath(arrow, to_qcolor(v.text));
    content.setRight(width() - space::kXs - a);
  }
  if (swatch_) {
    const double d = swatch_only ? m.tool_swatch : m.swatch_dot;
    QRectF dot(0, 0, d, d);
    if (swatch_only) {
      dot.moveCenter(content.center());
    } else {
      const double total = d + space::kXs + text_width(label_font(), shown);
      dot.moveCenter(QPointF(content.center().x() - total / 2 + d / 2, content.center().y()));
      content.setLeft(dot.right() + space::kXs);
      content.setRight(dot.left() + total);
    }
    const bool ringed = swatch_only && isChecked();
    // 다크 막대에서는 글자색 테두리 — 검은색 견본이 막대에 묻히지 않게
    const bool bright_edge = ringed || variant_ == Variant::kDark;
    p.setPen(QPen(to_qcolor(bright_edge ? v.text : t.colors.swatch_border), ringed ? 2 : 1));
    p.setBrush(QColor(swatch_->r, swatch_->g, swatch_->b));
    const double half = ringed ? 1.0 : 0.5;
    p.drawEllipse(dot.adjusted(half, half, -half, -half));
  }
  if (glyph_) {
    const double icon = t.metrics.toolbar_icon;
    QRectF icon_rect(0, 0, icon, icon);
    if (shown.isEmpty()) {
      icon_rect.moveCenter(content.center());
    } else {
      const QFont f = label_font();
      const double total = icon + space::kXs + text_width(f, shown);
      icon_rect.moveCenter(
          QPointF(content.center().x() - total / 2 + icon / 2, content.center().y()));
      content.setLeft(icon_rect.right() + space::kXs);
      content.setRight(icon_rect.left() + total);
    }
    paint_glyph(p, icon_rect, *glyph_, to_qcolor(v.text));
  }
  if (!shown.isEmpty()) {
    QFont f = label_font();
    // 다크 막대·작은 버튼은 보통 굵기 (켜짐 등 상태 굵기는 결정표가 올린다)
    const int base_weight = small_ || variant_ == Variant::kDark ? t.shell_type.chip.weight
                                                                 : t.shell_type.button.weight;
    f.setWeight(static_cast<QFont::Weight>(std::max(v.weight, base_weight)));
    p.setFont(f);
    p.setPen(to_qcolor(v.text));
    if (key_text_.isEmpty()) {
      p.drawText(content, Qt::AlignCenter, shown);
    } else {
      // 글 + 흐린 단축키를 한 덩어리로 가운데에
      const double label_w = text_width(label_font(), shown);
      const double keys_w = text_width(label_font(), key_text_);
      const double total = label_w + m.chip_gap + keys_w;
      QRectF label(content.center().x() - total / 2, content.top(), label_w + 1, content.height());
      p.drawText(label, Qt::AlignVCenter | Qt::AlignLeft, shown);
      QFont keys_font = label_font();
      p.setFont(keys_font);
      p.setOpacity(v.opacity * 0.7);
      p.drawText(
          QRectF(label.left() + label_w + m.chip_gap, content.top(), keys_w + 1, content.height()),
          Qt::AlignVCenter | Qt::AlignLeft, key_text_);
      p.setOpacity(v.opacity);
    }
  }
  if (v.has_ring) {
    const double inset = m.focus_ring + m.focus_gap;
    p.save();
    // 주요 버튼은 바탕이 brand 라 테두리가 묻힌다 → 안쪽 테두리는 글자색으로
    if (variant_ == Variant::kPrimary) {
      p.setRenderHint(QPainter::Antialiasing);
      p.setPen(QPen(to_qcolor(v.text), m.focus_ring));
      p.setBrush(Qt::NoBrush);
      const double half = m.focus_ring / 2.0 + m.focus_gap;
      p.drawRoundedRect(QRectF(rect()).adjusted(half, half, -half, -half),
                        std::max(0.0, radius - half), std::max(0.0, radius - half));
    } else {
      paint_focus_ring(p, QRectF(rect()).adjusted(inset, inset, -inset, -inset),
                       std::max(0.0, radius - inset), t);
    }
    p.restore();
  }
}

bool ShellButton::hitButton(const QPoint& pos) const {
  return !busy_ && ShellButtonBase::hitButton(pos);
}

void ShellButton::keyPressEvent(QKeyEvent* event) {
  if (busy_) {
    event->ignore();
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    click();
    return;
  }
  ShellButtonBase::keyPressEvent(event);
}

// ---------------------------------------------------------------- SearchField

SearchField::SearchField(QWidget* parent) : ShellButtonBase(parent) {
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void SearchField::set_placeholder(const QString& text) {
  setText(text);
  setAccessibleName(text);
  updateGeometry();
  update();
}

void SearchField::set_key_text(const QString& keys) {
  keys_ = keys;
  updateGeometry();
  update();
}

QSize SearchField::badge_size() const {
  if (keys_.isEmpty()) return {0, 0};
  const Theme& t = current();
  const QFont f = shell_font(t.shell_type.badge, font());
  return {text_width(f, keys_) + 2 * t.shell_metrics.badge_pad_x,
          QFontMetrics(f).height() + 2 * t.shell_metrics.badge_pad_y};
}

QSize SearchField::sizeHint() const {
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  const QFont f = shell_font(t.shell_type.field, font());
  const QSize badge = badge_size();
  const int h = std::max(QFontMetrics(f).height(), badge.height()) + 2 * m.field_pad_y;
  return {m.field_pad_l + text_width(f, text()) + m.field_gap + badge.width() + m.field_pad_r, h};
}

QSize SearchField::minimumSizeHint() const {
  // 좁은 창: 안내 글은 말줄임되다 사라지고 배지만 남는다
  const ShellMetrics& m = current().shell_metrics;
  return {m.field_pad_l + badge_size().width() + m.field_pad_r, sizeHint().height()};
}

void SearchField::paintEvent(QPaintEvent*) {
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  const ButtonState st = button_state();
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  p.setPen(QPen(to_qcolor(t.shell.line), 1));
  p.setBrush(to_qcolor(st.pressed   ? t.shell.tab_pressed
                       : st.hovered ? t.shell.tab_hover
                                    : t.shell.track));
  p.drawRoundedRect(box, m.field_radius, m.field_radius);
  const QSize badge = badge_size();
  QRectF badge_rect(width() - m.field_pad_r - badge.width(), (height() - badge.height()) / 2.0,
                    badge.width(), badge.height());
  const QFont f = shell_font(t.shell_type.field, font());
  p.setFont(f);
  p.setPen(to_qcolor(t.shell.text_muted));
  const QRectF text_rect(m.field_pad_l, 0, badge_rect.left() - space::kS - m.field_pad_l, height());
  p.drawText(
      text_rect, Qt::AlignVCenter | Qt::AlignLeft,
      QFontMetrics(f).elidedText(text(), Qt::ElideRight, static_cast<int>(text_rect.width())));
  if (!keys_.isEmpty()) {
    p.setFont(shell_font(t.shell_type.badge, font()));
    paint_key_badge(p, badge_rect, keys_, t);
  }
  if (st.focused) {
    const double inset = m.focus_ring + m.focus_gap;
    paint_focus_ring(p, QRectF(rect()).adjusted(inset, inset, -inset, -inset),
                     std::max(0.0, m.field_radius - inset), t);
  }
}

// ---------------------------------------------------------------- StatusChip

StatusChip::StatusChip(QWidget* parent) : QWidget(parent) {
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void StatusChip::set(const QString& text, Tone tone) {
  if (text_ == text && tone_ == tone) return;
  text_ = text;
  tone_ = tone;
  setAccessibleName(text);
  setToolTip(compact_ ? text_ : QString());
  updateGeometry();
  update();
}

void StatusChip::set_compact(bool compact) {
  if (compact_ == compact) return;
  compact_ = compact;
  setToolTip(compact_ ? text_ : QString());
  updateGeometry();
  update();
}

int StatusChip::width_for(bool compact) const {
  if (text_.isEmpty()) return 0;
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  if (compact && tone_ != Tone::kNeutral) return 2 * m.chip_pad_x + m.chip_dot;
  const int dot = tone_ == Tone::kNeutral ? 0 : m.chip_dot + m.chip_gap;
  return 2 * m.chip_pad_x + dot + text_width(shell_font(t.shell_type.chip, font()), text_);
}

QSize StatusChip::sizeHint() const {
  const Theme& t = current();
  const QFont f = shell_font(t.shell_type.chip, font());
  return {width_for(compact_), QFontMetrics(f).height() + 2 * t.shell_metrics.chip_pad_y};
}

void StatusChip::paintEvent(QPaintEvent*) {
  if (text_.isEmpty()) return;
  const Theme& t = current();
  const ShellMetrics& m = t.shell_metrics;
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  double x = m.chip_pad_x;
  Rgba text_color = t.shell.text_muted;
  if (tone_ != Tone::kNeutral) {
    const bool warn = tone_ == Tone::kWarn;
    text_color = warn ? t.shell.warn_text : t.shell.good_text;
    p.setPen(Qt::NoPen);
    p.setBrush(to_qcolor(warn ? t.shell.warn_mark : t.shell.good_mark));
    p.drawEllipse(QRectF(x, (height() - m.chip_dot) / 2.0, m.chip_dot, m.chip_dot));
    x += m.chip_dot + m.chip_gap;
    if (compact_) return;
  }
  p.setFont(shell_font(t.shell_type.chip, font()));
  p.setPen(to_qcolor(text_color));
  p.drawText(QRectF(x, 0, width() - x, height()), Qt::AlignVCenter | Qt::AlignLeft, text_);
}

}  // namespace onpdf::app::design

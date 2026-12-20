#include "selection_toolbar.h"

#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QStyle>
#include <algorithm>

namespace onpdf::app {

namespace {
constexpr int kFadeMs = 120;  // 시안: 120ms 동안 서서히
}

SelectionToolbar::SelectionToolbar(QWidget* viewport) : FloatingBar(Surface::kDark, viewport) {
  setObjectName(QStringLiteral("selection_toolbar"));
  setAccessibleName(tr("Selection tools"));
  setFocusPolicy(Qt::NoFocus);
  set_button_focus(Qt::NoFocus);
  opacity_ = new QGraphicsOpacityEffect(this);
  opacity_->setEnabled(false);  // 나타나는 동안만 켠다 (평소에는 바로 그린다)
  setGraphicsEffect(opacity_);
  fade_ = new QPropertyAnimation(opacity_, "opacity", this);
  fade_->setDuration(kFadeMs);
  fade_->setStartValue(0.0);
  fade_->setEndValue(1.0);
  connect(fade_, &QPropertyAnimation::finished, this, [this] { opacity_->setEnabled(false); });
  hide();
}

void SelectionToolbar::set_buttons(const QList<SelectionButton>& buttons) {
  if (buttons == buttons_) return;
  buttons_ = buttons;
  widgets_.clear();
  clear_items();
  for (const SelectionButton& b : buttons_) {
    auto* button = new design::ShellButton(design::ShellButton::Variant::kDark, QString(), this);
    button->setFocusPolicy(Qt::NoFocus);  // 누른 뒤에도 문서 보기가 키를 받는다
    button->set_action(b.action, b.text);
    button->set_swatch(b.swatch);
    button->set_danger(b.entry.item == SelectionItem::kDelete);
    button->set_raised(b.entry.item == SelectionItem::kTextSize);
    if (!b.action->objectName().isEmpty())
      button->setObjectName(b.action->objectName() + QStringLiteral("_floating"));
    widgets_.push_back(button);
    add_item(button, b.entry.group, b.entry.hide_from, b.action);
  }
}

design::ShellButton* SelectionToolbar::button_for(const QAction* action) const {
  for (design::ShellButton* button : widgets_)
    if (action != nullptr && button->action() == action) return button;
  return nullptr;
}

void SelectionToolbar::show_near(const QRect& anchor, int top_limit) {
  QWidget* host = parentWidget();
  const QRect visible_area = host == nullptr ? QRect() : host->rect().adjusted(0, top_limit, 0, 0);
  if (buttons_.isEmpty() || !anchor.intersects(visible_area) ||
      !fit(host->width() - 2 * design::space::kS)) {
    hide();
    return;
  }
  const QSize size = sizeHint();
  constexpr int kGap = design::space::kS;
  int x = anchor.center().x() - size.width() / 2;
  int y = anchor.top() - kGap - size.height();
  if (y < top_limit) y = anchor.bottom() + kGap;  // 위에 자리가 없다
  x = std::clamp(x, 0, std::max(0, host->width() - size.width()));
  y = std::clamp(y, top_limit, std::max(top_limit, host->height() - size.height()));
  setGeometry(QRect(QPoint(x, y), size));
  const bool appearing = isHidden();
  // 시스템이 애니메이션을 줄이면(0) 바로 보인다
  if (appearing && style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, this) > 0) {
    opacity_->setOpacity(0.0);
    opacity_->setEnabled(true);
    fade_->start();
  }
  show();
  raise();
}

}  // namespace onpdf::app

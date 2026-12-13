#include "selection_toolbar.h"

#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QHBoxLayout>
#include <QMenu>
#include <QToolButton>
#include <algorithm>

namespace onpdf::app {

SelectionToolbar::SelectionToolbar(QWidget* viewport) : QFrame(viewport) {
  setObjectName(QStringLiteral("selection_toolbar"));
  setFrameShape(QFrame::StyledPanel);
  setFrameShadow(QFrame::Raised);
  setAutoFillBackground(true);  // 쪽 그림 위에 뜨므로 창 배경으로 칠한다
  setFocusPolicy(Qt::NoFocus);
  layout_ = new QHBoxLayout(this);
  layout_->setContentsMargins(design::space::kXs, design::space::kXs, design::space::kXs,
                              design::space::kXs);
  layout_->setSpacing(design::space::kXs);
  hide();
}

void SelectionToolbar::set_actions(const QList<QAction*>& actions) {
  if (actions == actions_) return;
  actions_ = actions;
  while (QLayoutItem* item = layout_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  const int icon = design::current().metrics.toolbar_icon;
  for (QAction* action : actions_) {
    auto* button = new QToolButton(this);
    button->setDefaultAction(action);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);  // 누른 뒤에도 문서 보기가 키를 받는다
    button->setIconSize(QSize(icon, icon));
    button->setToolButtonStyle(action->icon().isNull() ? Qt::ToolButtonTextOnly
                                                       : Qt::ToolButtonIconOnly);
    if (action->menu() != nullptr) button->setPopupMode(QToolButton::InstantPopup);
    if (!action->objectName().isEmpty())
      button->setObjectName(action->objectName() + QStringLiteral("_floating"));
    layout_->addWidget(button);
  }
  adjustSize();
}

void SelectionToolbar::show_near(const QRect& anchor) {
  QWidget* host = parentWidget();
  if (host == nullptr || actions_.isEmpty() || !anchor.intersects(host->rect())) {
    hide();
    return;
  }
  adjustSize();
  const QSize size = sizeHint();
  constexpr int kGap = design::space::kS;
  int x = anchor.center().x() - size.width() / 2;
  int y = anchor.top() - kGap - size.height();
  if (y < 0) y = anchor.bottom() + kGap;  // 위에 자리가 없다
  x = std::clamp(x, 0, std::max(0, host->width() - size.width()));
  y = std::clamp(y, 0, std::max(0, host->height() - size.height()));
  setGeometry(QRect(QPoint(x, y), size));
  show();
  raise();
}

}  // namespace onpdf::app

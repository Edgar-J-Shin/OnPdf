#include "view_control_bar.h"

#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QHBoxLayout>
#include <QMenu>
#include <QToolButton>
#include <cmath>

namespace onpdf::app {

ViewControlBar::ViewControlBar(const ViewControlActions& actions, QWidget* parent)
    : QWidget(parent) {
  setObjectName(QStringLiteral("view_control_bar"));
  auto* row = new QHBoxLayout(this);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(design::space::kXs);

  row->addWidget(add_action_button(actions.zoom_out));
  zoom_button_ = new QToolButton(this);
  zoom_button_->setObjectName(QStringLiteral("zoom_level"));
  zoom_button_->setAutoRaise(true);
  zoom_button_->setPopupMode(QToolButton::InstantPopup);
  zoom_button_->setToolTip(tr("Zoom level"));
  auto* menu = new QMenu(zoom_button_);
  for (const double zoom : presets()) {
    QAction* item = menu->addAction(QStringLiteral("%1%").arg(std::lround(zoom * 100.0)));
    connect(item, &QAction::triggered, this, [this, zoom] { emit zoom_requested(zoom); });
  }
  zoom_button_->setMenu(menu);
  row->addWidget(zoom_button_);
  row->addWidget(add_action_button(actions.zoom_in));
  row->addSpacing(design::space::kS);
  row->addWidget(add_action_button(actions.fit_width));
  row->addWidget(add_action_button(actions.fit_page));
  row->addSpacing(design::space::kS);
  row->addWidget(add_action_button(actions.full_screen));
  set_zoom(1.0, false);
}

QToolButton* ViewControlBar::add_action_button(QAction* action) {
  auto* button = new QToolButton(this);
  const int icon = design::current().metrics.toolbar_icon;
  button->setIconSize(QSize(icon, icon));
  button->setAutoRaise(true);
  button->setToolButtonStyle(Qt::ToolButtonIconOnly);
  if (action != nullptr) {
    button->setDefaultAction(action);
    button->setObjectName(action->objectName() + QStringLiteral("_button"));
  }
  return button;
}

void ViewControlBar::set_zoom(double zoom, bool has_document) {
  zoom_button_->setEnabled(has_document);
  zoom_button_->setText(has_document ? QStringLiteral("%1%").arg(std::lround(zoom * 100.0))
                                     : QStringLiteral("—"));
}

QString ViewControlBar::zoom_text() const {
  return zoom_button_->text();
}

const QList<double>& ViewControlBar::presets() {
  static const QList<double> kPresets = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 4.0};
  return kPresets;
}

}  // namespace onpdf::app

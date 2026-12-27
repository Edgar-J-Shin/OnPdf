#include "view_control_bar.h"

#include <QAction>
#include <QMenu>
#include <cmath>

namespace onpdf::app {

ViewControlBar::ViewControlBar(const ViewControlActions& actions, QWidget* parent)
    : FloatingBar(Surface::kDark, parent) {
  setObjectName(QStringLiteral("view_bar"));
  setAccessibleName(tr("View controls"));

  add(actions.zoom_out, QStringLiteral("−"), 0);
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
  add_item(zoom_button_, 0);
  add(actions.zoom_in, QStringLiteral("+"), 0);

  add(actions.fit_width, tr("Fit width"), 1);
  add(actions.one_page, tr("One page"), 1);
  add(actions.two_page, tr("Two pages"), 1);
  add(actions.snapshot, tr("Copy as image"), 1, 1);
  add(actions.reading_mode, tr("Reading mode"), 2, 1);
  add(actions.dark_paper, tr("Dark paper"), 2, 1);
  set_zoom(1.0, false);
}

design::ShellButton* ViewControlBar::add(QAction* action, const QString& label, int group,
                                         int hide_from) {
  auto* button = new design::ShellButton(design::ShellButton::Variant::kDark, QString(), this);
  button->setFocusPolicy(Qt::TabFocus);
  if (action != nullptr) {
    button->set_action(action, label);
    button->setObjectName(action->objectName() + QStringLiteral("_button"));
  }
  buttons_.push_back(button);
  add_item(button, group, hide_from);
  return button;
}

design::ShellButton* ViewControlBar::button_for(const QAction* action) const {
  for (design::ShellButton* button : buttons_)
    if (action != nullptr && button->action() == action) return button;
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

const QList<double>& ViewControlBar::presets() {
  static const QList<double> kPresets = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 4.0};
  return kPresets;
}

}  // namespace onpdf::app

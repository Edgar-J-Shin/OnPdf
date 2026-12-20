#include "page_toolbar.h"

#include <QAction>

namespace onpdf::app {

PageToolbar::PageToolbar(QWidget* parent) : FloatingBar(Surface::kDark, parent) {
  setObjectName(QStringLiteral("page_toolbar"));
}

void PageToolbar::set_actions(const PageToolbarActions& a) {
  buttons_.clear();
  clear_items();
  struct Entry {
    QAction* action;
    QString text;
    int group;
    int hide_from;  // 좁을 때 이 단계부터 "⋯" 로
  };
  const Entry entries[] = {
      {a.rotate_left, tr("Rotate Left"), 0, 0},
      {a.rotate_right, tr("Rotate Right"), 0, 0},
      {a.duplicate, tr("Duplicate"), 0, 2},
      {a.extract, tr("Extract to New File"), 1, 1},
      {a.insert_blank, tr("Insert Blank Page"), 1, 1},
      {a.remove, tr("Delete"), 2, 0},
  };
  for (const Entry& e : entries) {
    if (e.action == nullptr) continue;
    auto* button = new design::ShellButton(design::ShellButton::Variant::kDark, QString(), this);
    button->set_action(e.action, e.text);
    button->set_danger(e.action == a.remove);
    if (!e.action->objectName().isEmpty())
      button->setObjectName(e.action->objectName() + QStringLiteral("_page_button"));
    buttons_.push_back(button);
    add_item(button, e.group, e.hide_from, e.action);
  }
  if (a.insert_file != nullptr) add_overflow_only(a.insert_file);
}

design::ShellButton* PageToolbar::button_for(const QAction* action) const {
  for (design::ShellButton* button : buttons_)
    if (action != nullptr && button->action() == action) return button;
  return nullptr;
}

}  // namespace onpdf::app

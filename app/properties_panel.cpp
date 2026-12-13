#include "properties_panel.h"

#include "annotation_panel.h"
#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QFormLayout>
#include <QLabel>
#include <QMenu>
#include <QToolButton>
#include <QVBoxLayout>

namespace onpdf::app {

QString format_pdf_date(const std::string& pdf_date) {
  QString s = QString::fromStdString(pdf_date);
  if (s.startsWith(QLatin1String("D:"))) s = s.mid(2);
  if (s.size() < 12) return QString::fromStdString(pdf_date);
  for (int i = 0; i < 12; ++i)
    if (!s.at(i).isDigit()) return QString::fromStdString(pdf_date);
  return QStringLiteral("%1-%2-%3 %4:%5")
      .arg(s.mid(0, 4), s.mid(4, 2), s.mid(6, 2), s.mid(8, 2), s.mid(10, 2));
}

PropertiesPanel::PropertiesPanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("properties_panel"));
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(design::space::kM, design::space::kM, design::space::kM,
                             design::space::kM);
  column->setSpacing(design::space::kM);
  auto* title = new QLabel(tr("Properties"), this);
  title->setFont(design::font(design::TextRole::kSubtitle, title->font()));
  column->addWidget(title);

  placeholder_ = new QLabel(tr("Select an annotation to see its properties."), this);
  placeholder_->setObjectName(QStringLiteral("properties_placeholder"));
  placeholder_->setWordWrap(true);
  placeholder_->setEnabled(false);  // 흐린 안내
  column->addWidget(placeholder_);

  details_ = new QWidget(this);
  auto* form = new QFormLayout(details_);
  form->setContentsMargins(0, 0, 0, 0);
  form->setSpacing(design::space::kS);
  kind_ = new QLabel(details_);
  kind_->setObjectName(QStringLiteral("properties_kind"));
  kind_->setFont(design::font(design::TextRole::kBodyStrong, kind_->font()));
  page_ = new QLabel(details_);
  author_ = new QLabel(details_);
  modified_ = new QLabel(details_);
  contents_ = new QLabel(details_);
  contents_->setObjectName(QStringLiteral("properties_contents"));
  contents_->setWordWrap(true);
  contents_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  for (QLabel* label : {author_, modified_})
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  form->addRow(kind_);
  form->addRow(page_);
  form->addRow(tr("Author"), author_);
  form->addRow(tr("Modified"), modified_);
  form->addRow(tr("Contents"), contents_);
  column->addWidget(details_);

  buttons_ = new QVBoxLayout();
  buttons_->setSpacing(design::space::kXs);
  column->addLayout(buttons_);
  column->addStretch(1);
  setMinimumWidth(180);
  clear();
}

void PropertiesPanel::set_actions(const QList<QAction*>& actions) {
  actions_ = actions;
  while (QLayoutItem* item = buttons_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  for (QAction* action : actions_) {
    auto* button = new QToolButton(this);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setAutoRaise(true);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (action->menu() != nullptr) button->setPopupMode(QToolButton::InstantPopup);
    if (!action->objectName().isEmpty())
      button->setObjectName(action->objectName() + QStringLiteral("_properties"));
    buttons_->addWidget(button);
  }
  for (int i = 0; i < buttons_->count(); ++i)
    if (QWidget* w = buttons_->itemAt(i)->widget()) w->setVisible(!details_->isHidden());
}

void PropertiesPanel::show_annotation(int page, const engine::AnnotationInfo& info) {
  kind_->setText(annotation_kind_text(info.kind));
  page_->setText(tr("Page %1").arg(page + 1));
  const auto or_dash = [](const QString& s) { return s.isEmpty() ? QStringLiteral("—") : s; };
  author_->setText(or_dash(QString::fromStdString(info.author)));
  modified_->setText(or_dash(format_pdf_date(info.modified)));
  contents_->setText(or_dash(QString::fromStdString(info.contents)));
  placeholder_->hide();
  details_->show();
  for (int i = 0; i < buttons_->count(); ++i)
    if (QWidget* w = buttons_->itemAt(i)->widget()) w->show();
}

void PropertiesPanel::clear() {
  details_->hide();
  placeholder_->show();
  for (int i = 0; i < buttons_->count(); ++i)
    if (QWidget* w = buttons_->itemAt(i)->widget()) w->hide();
}

}  // namespace onpdf::app

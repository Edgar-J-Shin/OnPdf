#include "right_panel.h"

#include "annotation_cards.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "properties_panel.h"
#include <QStackedWidget>
#include <QVBoxLayout>

namespace onpdf::app {

RightPanel::RightPanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("right_panel"));
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  stack_ = new QStackedWidget(this);
  cards_ = new AnnotationCards(stack_);
  properties_ = new PropertiesPanel(stack_);
  stack_->addWidget(cards_);
  stack_->addWidget(properties_);
  column->addWidget(stack_);
  const int width = design::current().shell_metrics.right_panel_width;
  setMinimumWidth(200);
  setMaximumWidth(400);
  resize(width, height());
}

bool RightPanel::show_for(WorkTab tab) {
  if (tab == WorkTab::kAnnotate) {
    stack_->setCurrentWidget(cards_);
    return true;
  }
  if (tab == WorkTab::kEdit) {
    stack_->setCurrentWidget(properties_);
    return true;
  }
  return false;
}

}  // namespace onpdf::app

#include "side_panel.h"

#include "design/theme.h"
#include <QPainter>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace onpdf::app {

SidePanel::SidePanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("sidebar"));
  const design::ShellMetrics& m = design::current().shell_metrics;
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, m.panel_tab_pad, 1, 0);  // 오른쪽 1px = 구분선 자리
  column->setSpacing(m.panel_tab_pad);
  tabs_ = new design::TabStrip(design::TabStrip::Style::kPill, this);
  tabs_->setObjectName(QStringLiteral("panel_tabs"));
  tabs_->setAccessibleName(tr("Panel tabs"));
  stack_ = new QStackedWidget(this);
  column->addWidget(tabs_, 0, Qt::AlignHCenter);
  column->addWidget(stack_, 1);
  connect(tabs_, &design::TabStrip::current_changed, this, [this](int index) {
    stack_->setCurrentIndex(index);
    emit currentChanged(index);
  });
  connect(tabs_, &design::TabStrip::reselected, this, [this](int) { emit collapse_requested(); });
}

int SidePanel::add_panel(QWidget* panel, const QString& title, const QString& object_name) {
  const int index = stack_->addWidget(panel);
  tabs_->add_tab(title, object_name);
  if (index == 0) tabs_->set_current(0);
  return index;
}

int SidePanel::count() const {
  return stack_->count();
}

int SidePanel::currentIndex() const {
  return stack_->currentIndex();
}

QWidget* SidePanel::currentWidget() const {
  return stack_->currentWidget();
}

QWidget* SidePanel::widget(int index) const {
  return stack_->widget(index);
}

int SidePanel::indexOf(const QWidget* panel) const {
  return stack_->indexOf(panel);
}

void SidePanel::setCurrentIndex(int index) {
  if (index < 0 || index >= stack_->count() || index == stack_->currentIndex()) return;
  tabs_->set_current(index);
  stack_->setCurrentIndex(index);
  emit currentChanged(index);
}

void SidePanel::setCurrentWidget(QWidget* panel) {
  setCurrentIndex(stack_->indexOf(panel));
}

void SidePanel::paintEvent(QPaintEvent*) {
  const design::Theme& t = design::current();
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(t.shell.surface));
  p.fillRect(QRect(width() - 1, 0, 1, height()), design::to_qcolor(t.shell.line));
}

}  // namespace onpdf::app

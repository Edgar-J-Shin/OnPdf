#pragma once

// 왼쪽 패널 (#326, Figma 시안): 알약 탭(썸네일·목차·주석·검색) + 쌓은 패널. QTabWidget 대신 셸
// 위젯으로 직접 그린다. 고른 탭을 다시 누르면 collapse_requested — 접기는 MainWindow 가 사이드바
// 동작(F4) 하나로 한다. 메서드 이름 일부는 예전 QTabWidget 과 같게 둔다(호출부·테스트 유지).

#include "design/shell_widgets.h"
#include <QWidget>

class QStackedWidget;

namespace onpdf::app {

class SidePanel : public QWidget {
  Q_OBJECT
 public:
  explicit SidePanel(QWidget* parent = nullptr);

  // 패널을 끝에 더한다. object_name 은 알약 탭 버튼의 objectName
  int add_panel(QWidget* panel, const QString& title, const QString& object_name);
  [[nodiscard]] int count() const;
  [[nodiscard]] int currentIndex() const;
  [[nodiscard]] QWidget* currentWidget() const;
  [[nodiscard]] QWidget* widget(int index) const;
  [[nodiscard]] int indexOf(const QWidget* panel) const;
  void setCurrentIndex(int index);
  void setCurrentWidget(QWidget* panel);
  [[nodiscard]] design::TabStrip* tabs() const noexcept { return tabs_; }

 signals:
  void currentChanged(int index);
  void collapse_requested();  // 고른 탭을 다시 눌렀다

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  design::TabStrip* tabs_ = nullptr;
  QStackedWidget* stack_ = nullptr;
};

}  // namespace onpdf::app

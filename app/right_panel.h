#pragma once

// 오른쪽 자리 (#334, #323 5단계): 작업 탭에 따라 주석 탭 = 주석 카드(AnnotationCards), 편집 탭 =
// 대상별 속성(PropertiesPanel). 보기·페이지 탭에는 오른쪽 자리가 없다 (Figma view.png·pages.png).
// 보이기·숨기기는 MainWindow 가 탭별 기억(right_visible_)으로 정한다.

#include "top_bar.h"
#include <QWidget>

class QStackedWidget;

namespace onpdf::app {

class AnnotationCards;
class PropertiesPanel;

class RightPanel : public QWidget {
  Q_OBJECT
 public:
  explicit RightPanel(QWidget* parent = nullptr);

  // 그 탭의 내용을 앞으로. 오른쪽 자리가 없는 탭이면 false
  bool show_for(WorkTab tab);
  [[nodiscard]] static bool has_content(WorkTab tab) noexcept {
    return tab == WorkTab::kAnnotate || tab == WorkTab::kEdit;
  }

  [[nodiscard]] AnnotationCards* cards() const noexcept { return cards_; }
  [[nodiscard]] PropertiesPanel* properties() const noexcept { return properties_; }

 private:
  QStackedWidget* stack_ = nullptr;
  AnnotationCards* cards_ = nullptr;
  PropertiesPanel* properties_ = nullptr;
};

}  // namespace onpdf::app

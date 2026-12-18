#pragma once

// 페이지 탭의 다크 쪽 툴바 (#336, #323 6단계). 쪽 정리 화면 머리 줄 오른쪽에 놓인다 — 문서 보기
// 위에 뜨는 막대가 아니라 레이아웃 안 위젯. 버튼은 MainWindow 의 쪽 동작(QAction)을 따른다.
// 묶음: [왼쪽 회전·오른쪽 회전·복제] │ [새 파일로 추출·빈 쪽 삽입] │ [삭제], 파일에서 삽입은 "⋯" 안

#include "floating_bar.h"

namespace onpdf::app {

struct PageToolbarActions {
  QAction* rotate_left = nullptr;
  QAction* rotate_right = nullptr;
  QAction* duplicate = nullptr;
  QAction* extract = nullptr;
  QAction* insert_blank = nullptr;
  QAction* insert_file = nullptr;  // "⋯" 전용
  QAction* remove = nullptr;
};

class PageToolbar final : public FloatingBar {
  Q_OBJECT
 public:
  explicit PageToolbar(QWidget* parent = nullptr);
  void set_actions(const PageToolbarActions& actions);
  // 그 동작의 버튼 (없으면 nullptr) — 테스트·접근성
  [[nodiscard]] design::ShellButton* button_for(const QAction* action) const;

 private:
  QList<design::ShellButton*> buttons_;
};

}  // namespace onpdf::app

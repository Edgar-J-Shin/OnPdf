#pragma once

// 선택 옆 다크 막대 (UX 계획 4단계, #330 에서 시안 모양으로). 글자·텍스트·이미지·주석을 고르면 그
// 위(자리가 없으면 아래)에 뜬다. 버튼은 메뉴의 QAction 을 그대로 쓰므로 활성·체크가 메뉴와 같고,
// 포커스를 받지 않아 누른 뒤에도 문서 보기가 키를 받는다. 무엇을 보일지는 selection_layout 표.

#include "floating_bar.h"
#include "selection_layout.h"
#include <QList>
#include <optional>

class QAction;
class QGraphicsOpacityEffect;
class QPropertyAnimation;

namespace onpdf::app {

struct SelectionButton {
  SelectionEntry entry;
  QAction* action = nullptr;  // 하위 메뉴가 있으면 펼침 목록
  QString text;
  std::optional<engine::Color> swatch;  // 색 항목: 지금 값
  friend bool operator==(const SelectionButton&, const SelectionButton&) = default;
};

class SelectionToolbar : public FloatingBar {
  Q_OBJECT
 public:
  explicit SelectionToolbar(QWidget* viewport);

  // 버튼을 이 목록으로 바꾼다 (같은 목록이면 그대로)
  void set_buttons(const QList<SelectionButton>& buttons);
  [[nodiscard]] const QList<SelectionButton>& buttons() const noexcept { return buttons_; }
  [[nodiscard]] design::ShellButton* button_for(const QAction* action) const;
  // anchor(viewport 좌표) 위 가운데에 띄운다. top_limit 은 위쪽 도구 줄이 가리는 높이 — 위에
  // 자리가 없으면 아래, viewport 안으로 맞춘다. anchor 가 보이지 않으면 숨긴다
  void show_near(const QRect& anchor, int top_limit = 0);

 private:
  QList<SelectionButton> buttons_;
  QList<design::ShellButton*> widgets_;
  QGraphicsOpacityEffect* opacity_ = nullptr;
  QPropertyAnimation* fade_ = nullptr;
};

}  // namespace onpdf::app

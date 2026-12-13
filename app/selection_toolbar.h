#pragma once

// 선택 옆 도구 막대 (UX 개선 계획 4단계, 결정 5: 네이티브 모양). 글자나 주석을 고르면 그 위(자리가
// 없으면 아래)에 작은 버튼 묶음이 뜬다. 별도 창이 아니라 문서 보기 viewport 의 자식이라 포커스를
// 빼앗지 않고 플랫폼마다 같은 방식으로 움직인다. 버튼은 메뉴의 QAction 을 그대로 쓴다(활성·체크가
// 메뉴와 같다).

#include <QFrame>
#include <QList>

class QAction;
class QHBoxLayout;

namespace onpdf::app {

class SelectionToolbar : public QFrame {
  Q_OBJECT
 public:
  explicit SelectionToolbar(QWidget* viewport);

  // 버튼을 이 동작들로 바꾼다 (같은 목록이면 그대로)
  void set_actions(const QList<QAction*>& actions);
  [[nodiscard]] const QList<QAction*>& actions_shown() const noexcept { return actions_; }
  // anchor(viewport 좌표) 위 가운데에 띄운다. 위에 자리가 없으면 아래, viewport 안으로 맞춘다.
  // anchor 가 viewport 밖이면 숨긴다
  void show_near(const QRect& anchor);

 private:
  QHBoxLayout* layout_ = nullptr;
  QList<QAction*> actions_;
};

}  // namespace onpdf::app

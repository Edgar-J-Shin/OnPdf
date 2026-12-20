#pragma once

// 문서 보기 위에 떠 있는 막대의 공용 바탕 (#330). 보기 조절 막대·선택 막대(다크)와 탭별 도구
// 줄(라이트)이 같이 쓴다 — 배치, 묶음 사이 구분선, 둥근 바탕, 좁을 때 줄이기, 누름 삼키기.
// 문서 보기 viewport 의 자식이라 별도 창이 아니고, 자리는 MainWindow 가 잡는다.
//
// 쪽 정리 화면의 쪽 툴바(#336)는 레이아웃 안에 놓인다 (자리는 PageOrganizer).
//
// 좁을 때: 단계(level)를 하나씩 올리며 hide_from ≤ level 인 항목을 뺀다. 빠진 항목에 overflow
// 동작이 있으면 끝에 "⋯" 버튼이 생기고 그 메뉴에서 쓸 수 있다.

#include "design/shell_widgets.h"
#include <QList>
#include <QPointer>
#include <QWidget>

class QAction;
class QMenu;

namespace onpdf::app {

class FloatingBar : public QWidget {
  Q_OBJECT
 public:
  enum class Surface { kDark, kLight };

  [[nodiscard]] int level() const noexcept { return level_; }
  [[nodiscard]] int max_level() const noexcept { return max_level_; }
  void set_level(int level);
  // room(px) 안에 들어가는 가장 낮은 단계로 맞춘다. 끝까지 줄여도 넘치면 false
  bool fit(int room);
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }
  // 그림자가 들어갈 둘레 (라이트만). 보이는 막대는 rect 에서 이만큼 안쪽이다
  [[nodiscard]] int shadow_extent() const;
  [[nodiscard]] design::ShellButton* overflow_button() const noexcept { return overflow_; }
  [[nodiscard]] QMenu* overflow_menu() const noexcept { return overflow_menu_; }

 protected:
  FloatingBar(Surface surface, QWidget* parent);

  // 항목을 끝에 더한다. group 이 앞 항목과 다르면 구분선. hide_from 0 = 늘 보임
  void add_item(QWidget* widget, int group, int hide_from = 0, QAction* overflow = nullptr);
  // 버튼 없이 "⋯" 메뉴에만 있는 동작 (#336). 있으면 "⋯" 가 단계 0 에서도 보인다
  void add_overflow_only(QAction* action);
  void clear_items();  // 위젯까지 지운다
  // 지금 막대에 넣을지 (탭·도구에 따라). 빠진 항목은 "⋯" 에도 나오지 않는다
  void set_present(QWidget* widget, bool present);
  [[nodiscard]] bool present(const QWidget* widget) const;
  [[nodiscard]] QSize size_at(int level) const;   // 항목의 지금 크기로 잰 값
  void set_button_focus(Qt::FocusPolicy policy);  // "⋯" 버튼
  virtual void level_changed(int /*level*/) {}    // 항목 모양을 바꿀 기회 (이름 → 아이콘)

  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  bool event(QEvent* event) override;
  // 막대 여백·구분선을 누른 것이 아래 문서로 넘어가지 않게 삼킨다 (휠은 넘긴다 — 스크롤)
  void mousePressEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;

 private:
  struct Item {
    QWidget* widget = nullptr;
    int group = 0;
    int hide_from = 0;
    QPointer<QAction> overflow;
    bool present = true;
  };
  [[nodiscard]] bool shown_at(const Item& item, int level) const;
  [[nodiscard]] bool overflow_at(int level) const;
  void arrange();

  Surface surface_;
  QList<Item> items_;
  QList<int> dividers_;  // 구분선 x (그리기용)
  design::ShellButton* overflow_ = nullptr;
  QMenu* overflow_menu_ = nullptr;
  int level_ = 0;
  int max_level_ = 0;
};

}  // namespace onpdf::app

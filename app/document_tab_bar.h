#pragma once

// 문서 탭 막대 (#481 2단계 #483): 상단 바의 파일 이름 자리에 열린 문서마다 탭 하나.
// 탭 = 파일 이름(가운데 줄임) · 수정 점 · 닫기 ×. 좁으면 탭이 줄어들고(96px 까지), 그래도 모자라면
// 뒤쪽 탭을 "⋯ N" 메뉴로 넘긴다 (지금 탭은 늘 보인다). [+] = 파일 열기.
// 보이는 탭은 끌어 순서를 바꾸고(move_requested — 막대는 놓을 때까지 자리만 비켜 준다), 오른쪽
// 클릭은 context_menu_requested (#486).
// 신호만 내고 MainWindow 를 모른다. 색은 작업 탭과 같은 resolve_button 결정표(kWorkTab)

#include <QList>
#include <QString>
#include <QWidget>

class QMenu;
class QPoint;

namespace onpdf::app {

namespace design {
class ShellButton;
}

struct DocumentTabItem {
  QString title;    // 파일 이름
  QString tooltip;  // 전체 경로
  bool modified = false;
};

class DocumentTabButton;

class DocumentTabBar : public QWidget {
  Q_OBJECT
 public:
  static constexpr int kMinTabWidth = 96;
  static constexpr int kMaxTabWidth = 220;

  explicit DocumentTabBar(QWidget* parent = nullptr);

  // 통째로 다시 만든다 (탭 수가 적다). current = 지금 탭의 index (-1 = 없음)
  void set_tabs(const QList<DocumentTabItem>& items, int current);
  [[nodiscard]] int count() const noexcept { return static_cast<int>(items_.size()); }
  [[nodiscard]] int current() const noexcept { return current_; }
  [[nodiscard]] QString current_title() const;
  // 넘쳐 메뉴로 간 탭 수 (테스트)
  [[nodiscard]] int overflow_count() const noexcept { return static_cast<int>(hidden_.size()); }
  [[nodiscard]] bool dragging() const noexcept { return drag_index_ >= 0; }

  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 signals:
  void current_requested(int index);
  void close_requested(int index);
  void new_requested();
  // 끌어 놓았다 (#486): from 탭을 to 탭 자리로 — from < to 면 to 뒤에, 아니면 앞에
  void move_requested(int from, int to);
  void context_menu_requested(int index, const QPoint& global_pos);

 protected:
  void resizeEvent(QResizeEvent* event) override;
  bool event(QEvent* event) override;

 private:
  friend class DocumentTabButton;
  // 끌기 (#486). 버튼이 부른다: 문턱을 넘으면 begin, 움직이면 drag_to(막대 x), 놓으면 end
  [[nodiscard]] bool can_drag() const noexcept { return visible_.size() >= 2; }
  void begin_drag(int index, int grab_x);
  void drag_to(int bar_x);
  void end_drag();
  void cancel_drag();  // 옮기지 않고 끝낸다
  // 끄는 동안의 보이는 순서: 끄는 탭을 drop_slot_ 자리로 옮긴 visible_
  [[nodiscard]] QList<int> drag_order() const;

  void arrange();
  void show_more_menu();
  [[nodiscard]] int natural_width(int index) const;

  QList<DocumentTabItem> items_;
  QList<DocumentTabButton*> buttons_;  // items_ 와 같은 순서
  QList<int> hidden_;                  // 메뉴로 넘긴 탭 index
  QList<int> visible_;                 // 막대에 보이는 탭 index (오름차순)
  int current_ = -1;
  int drag_index_ = -1;  // 끄는 탭 (-1 = 끌지 않는다)
  int drag_grab_x_ = 0;  // 버튼 안에서 잡은 x
  int drag_x_ = 0;       // 끄는 버튼의 왼쪽 x
  int drop_slot_ = 0;    // 보이는 순서에서 놓을 자리
  design::ShellButton* more_ = nullptr;
  design::ShellButton* add_ = nullptr;
  QMenu* more_menu_ = nullptr;
  bool arranging_ = false;
};

}  // namespace onpdf::app

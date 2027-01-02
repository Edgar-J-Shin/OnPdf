#pragma once

// 문서 탭 막대 (#481 2단계 #483): 상단 바의 파일 이름 자리에 열린 문서마다 탭 하나.
// 탭 = 파일 이름(가운데 줄임) · 수정 점 · 닫기 ×. 좁으면 탭이 줄어들고(96px 까지), 그래도 모자라면
// 뒤쪽 탭을 "⋯ N" 메뉴로 넘긴다 (지금 탭은 늘 보인다). [+] = 파일 열기.
// 신호만 내고 MainWindow 를 모른다. 색은 작업 탭과 같은 resolve_button 결정표(kWorkTab)

#include <QList>
#include <QString>
#include <QWidget>

class QMenu;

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

  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 signals:
  void current_requested(int index);
  void close_requested(int index);
  void new_requested();

 protected:
  void resizeEvent(QResizeEvent* event) override;
  bool event(QEvent* event) override;

 private:
  void arrange();
  void show_more_menu();
  [[nodiscard]] int natural_width(int index) const;

  QList<DocumentTabItem> items_;
  QList<DocumentTabButton*> buttons_;  // items_ 와 같은 순서
  QList<int> hidden_;                  // 메뉴로 넘긴 탭 index
  int current_ = -1;
  design::ShellButton* more_ = nullptr;
  design::ShellButton* add_ = nullptr;
  QMenu* more_menu_ = nullptr;
  bool arranging_ = false;
};

}  // namespace onpdf::app

#pragma once

// 보기 플로팅 바 (#326, Figma 시안 보기 탭): 문서 아래 가운데에 뜨는 다크 막대 —
// 축소 · 배율(누르면 배율 목록) · 확대 │ 너비 맞춤 · 한 쪽 · 두 쪽 │ 읽기 모드 · 어두운 종이.
// 문서 보기 viewport 의 자식이라 포커스를 빼앗지 않는다(자리 잡기는 MainWindow). 버튼은 보기
// 메뉴의 QAction 을 그대로 따라가므로(ShellButton::set_action) 활성·체크가 메뉴와 늘 같다.
// 좁으면 required_width 로 단계적으로 줄인다: 0 = 전부, 1 = 읽기 모드·어두운 종이 숨김.

#include "design/shell_widgets.h"
#include <QList>
#include <QWidget>

class QAction;
class QMenu;

namespace onpdf::app {

struct ViewControlActions {
  QAction* zoom_out = nullptr;
  QAction* zoom_in = nullptr;
  QAction* fit_width = nullptr;
  QAction* one_page = nullptr;
  QAction* two_page = nullptr;
  QAction* reading_mode = nullptr;
  QAction* dark_paper = nullptr;
};

class ViewControlBar : public QWidget {
  Q_OBJECT
 public:
  explicit ViewControlBar(const ViewControlActions& actions, QWidget* parent = nullptr);

  // 배율 표시 ("125%"). has_document 가 거짓이면 배율 버튼을 끄고 "—" 를 보인다
  void set_zoom(double zoom, bool has_document);
  [[nodiscard]] QString zoom_text() const;
  [[nodiscard]] design::ShellButton* zoom_button() const noexcept { return zoom_button_; }
  [[nodiscard]] QMenu* zoom_menu() const noexcept { return zoom_menu_; }
  // 동작에 묶인 버튼 (없으면 nullptr)
  [[nodiscard]] design::ShellButton* button_for(const QAction* action) const;

  // level 0 = 전부, 1 = 읽기 모드·어두운 종이 숨김
  static constexpr int kMaxLevel = 1;
  [[nodiscard]] int required_width(int level) const;
  void set_level(int level);
  [[nodiscard]] int level() const noexcept { return level_; }
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

  // 배율 목록 (1.0 = 100%)
  [[nodiscard]] static const QList<double>& presets();

 signals:
  void zoom_requested(double zoom);

 protected:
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
    design::ShellButton* button = nullptr;
    bool divider_before = false;  // 이 항목 앞에 구분선
    int min_level = 0;            // 이 단계 이상이면 숨긴다 (0 = 늘 보임)
  };
  design::ShellButton* add(QAction* action, const QString& label, bool divider_before = false,
                           int hide_from = 0);
  void arrange();

  QList<Item> items_;
  QList<int> dividers_;  // 구분선 x (그리기용)
  design::ShellButton* zoom_button_ = nullptr;
  QMenu* zoom_menu_ = nullptr;
  int level_ = 0;
};

}  // namespace onpdf::app

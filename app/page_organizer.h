#pragma once

// 페이지 탭 화면 (#336, #323 6단계 — 시안 26:138). 쪽 정리 격자(#311)를 탭 화면으로 감싼다:
// 머리 줄(제목 "쪽 정리" + 선택 안내 | 다크 쪽 툴바), 격자, 아래 가운데 힌트 줄. 바탕은 문서 보기와
// 같은 캔버스 색. 동작은 MainWindow 가 툴바에 넣고, 격자는 기존 ThumbnailPanel(격자 모드)이다

#include <QLabel>
#include <QWidget>

namespace onpdf::app {

class PageToolbar;
class ThumbnailPanel;

class PageOrganizer final : public QWidget {
  Q_OBJECT
 public:
  explicit PageOrganizer(QWidget* parent = nullptr);

  [[nodiscard]] ThumbnailPanel* grid() const noexcept { return grid_; }
  [[nodiscard]] PageToolbar* toolbar() const noexcept { return toolbar_; }
  void set_selection_count(int selected);
  [[nodiscard]] QString hint_text() const;
  [[nodiscard]] QWidget* tips() const noexcept { return tips_; }

 signals:
  void escape_pressed();  // 격자에서 Esc — 마지막 문서 탭으로

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;
  void changeEvent(QEvent* event) override;

 private:
  void restyle();
  void fit_toolbar();

  QLabel* title_ = nullptr;
  QLabel* hint_ = nullptr;
  PageToolbar* toolbar_ = nullptr;
  ThumbnailPanel* grid_ = nullptr;
  QLabel* tips_ = nullptr;
};

}  // namespace onpdf::app

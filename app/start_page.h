#pragma once

// 시작 화면 (UX 개선 계획 2단계, docs/ux-improvement-plan.md, Figma 8:320). 문서가 없을 때 문서
// 보기 자리에 보인다: 열기·합치기 버튼, 최근 문서 목록(이름 + 폴더), 끌어 놓기 안내. 끌어 놓기
// 자체는 창(MainWindow::dropEvent)이 받는다. 네이티브 위젯만 쓴다 (stylesheet 없음).

#include <QStringList>
#include <QWidget>

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;

namespace onpdf::app {

class StartPage : public QWidget {
  Q_OBJECT

 public:
  explicit StartPage(QWidget* parent = nullptr);

  // 최근 문서 (가장 최근이 앞). 비면 "최근 문서 없음" 을 보인다
  void set_recent(const QStringList& paths);
  void set_merge_enabled(bool enabled);

  [[nodiscard]] QListWidget* recent_list() const noexcept { return recent_list_; }
  [[nodiscard]] QPushButton* open_button() const noexcept { return open_button_; }
  [[nodiscard]] QPushButton* merge_button() const noexcept { return merge_button_; }
  [[nodiscard]] QLabel* empty_label() const noexcept { return empty_label_; }

 signals:
  void open_requested();
  void merge_requested();
  void recent_requested(const QString& path);

 private:
  void activate(QListWidgetItem* item);

  QPushButton* open_button_ = nullptr;
  QPushButton* merge_button_ = nullptr;
  QListWidget* recent_list_ = nullptr;
  QLabel* empty_label_ = nullptr;
};

}  // namespace onpdf::app

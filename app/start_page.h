#pragma once

// 시작 화면 (#297 → #338, Figma 8:320). 문서가 없을 때 문서 보기 자리에 보인다:
//   ┌ 점선 드롭 영역: "PDF 를 끌어 놓으세요" · 안내 · [파일 열기  Ctrl O] [새 PDF] [여러 PDF
//   합치기] ┐ 최근 문서 ……………………………………………… [목록으로 보기] [카드][카드][카드]…   (첫 쪽 썸네일 ·
//   이름 · 시각 · 쪽 수, 고정은 핀)
// 데이터·설정을 모른다 — set_documents 로 받고 신호만 낸다. 썸네일은 MainWindow 가 문서를 열어
// 둔 동안 만든 캐시(recent_thumbs)라 이 화면은 파일을 열지 않는다.

#include "recent_documents.h"
#include "settings.h"
#include <QWidget>
#include <vector>

class QLabel;
class QListView;
class QMenu;

namespace onpdf::app {

namespace design {
class ShellButton;
}

class StartPage : public QWidget {
  Q_OBJECT

 public:
  explicit StartPage(QWidget* parent = nullptr);

  // 최근 문서 (고정 먼저, 그다음 최근). 비면 "최근 문서 없음" 을 보인다
  void set_documents(std::vector<RecentDocument> documents);
  void set_view_mode(StartView view);
  [[nodiscard]] StartView view_mode() const noexcept { return view_; }
  void set_merge_enabled(bool enabled);

  [[nodiscard]] QListView* recent_view() const noexcept { return recent_view_; }
  [[nodiscard]] RecentModel* model() const noexcept { return model_; }
  [[nodiscard]] design::ShellButton* open_button() const noexcept { return open_button_; }
  [[nodiscard]] design::ShellButton* new_button() const noexcept { return new_button_; }
  [[nodiscard]] design::ShellButton* merge_button() const noexcept { return merge_button_; }
  [[nodiscard]] design::ShellButton* view_toggle() const noexcept { return view_toggle_; }
  [[nodiscard]] QLabel* empty_label() const noexcept { return empty_label_; }
  [[nodiscard]] QWidget* drop_zone() const noexcept;
  [[nodiscard]] bool drop_highlighted() const;
  // 오른쪽 클릭 메뉴를 채운다 (테스트가 열지 않고 본다). path 가 빈 값이면 빈 메뉴
  void populate_menu(QMenu& menu, const QString& path);

 signals:
  void open_requested();
  void new_requested();
  void merge_requested();
  void recent_requested(const QString& path);
  void pdf_dropped(const QString& path);
  void images_dropped(const QStringList& paths);  // 전부 이미지 → 새 PDF (#351)
  void drop_rejected();
  void reveal_requested(const QString& path);
  void remove_requested(const QString& path);
  void pin_requested(const QString& path, bool pinned);
  void view_mode_changed(onpdf::app::StartView view);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void changeEvent(QEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dragMoveEvent(QDragMoveEvent* event) override;
  void dragLeaveEvent(QDragLeaveEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  class DropZone;
  void activate(const QModelIndex& index);
  void show_menu(const QPoint& pos);
  void apply_view_mode();
  void restyle();
  [[nodiscard]] QString path_at(const QModelIndex& index) const;

  DropZone* drop_zone_ = nullptr;
  QLabel* title_ = nullptr;
  QLabel* hint_ = nullptr;
  QLabel* recent_title_ = nullptr;
  design::ShellButton* open_button_ = nullptr;
  design::ShellButton* new_button_ = nullptr;
  design::ShellButton* merge_button_ = nullptr;
  design::ShellButton* view_toggle_ = nullptr;
  QListView* recent_view_ = nullptr;
  RecentModel* model_ = nullptr;
  RecentDelegate* delegate_ = nullptr;
  QLabel* empty_label_ = nullptr;
  StartView view_ = StartView::kCards;
};

}  // namespace onpdf::app

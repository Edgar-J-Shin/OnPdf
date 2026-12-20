#pragma once

// 전후 비교 (#317, 다듬기 #344): 원본(백업 또는 디스크 파일)과 지금 문서(편집 내용을 임시 파일로
// 저장한 것)를 쪽 대응(view::match_pages) 쌍마다 보여 준다. 나란히·겹쳐·변경만 세 보기, 두 칸의
// 스크롤·배율은 함께, 바뀐 곳은 배경 찾기(CompareScan)가 쌍마다 구해 상자·번호·요약으로 보인다.
// 세션 두 개로 렌더해 본문 보기의 렌더와 겹치지 않는다. 모달이 아니다

#include "compare_pane.h"
#include "compare_scan.h"
#include "document_session.h"
#include "settings.h"
#include <QDialog>
#include <QHash>
#include <QImage>
#include <QString>
#include <QTemporaryDir>
#include <optional>
#include <vector>

class QLabel;
class QListWidget;
class QPushButton;
class QScrollArea;
class QSlider;
class QStackedWidget;
class QTimer;
class QWidget;

namespace onpdf::app {

namespace design {
class TabStrip;
}
class UiDispatcher;

class CompareDialog : public QDialog {
  Q_OBJECT
 public:
  struct StartInfo {
    QString before_path;
    QString before_caption;  // 원본 머리 ("원본 · 백업 …")
    QString after_caption;   // 현재 머리 (저장 상태 문구)
    QString password;
    // 지금 쪽 i 의 원본 쪽 번호(모르면 −1). 없으면 쪽 대응 불가 → 같은 번호끼리 + 안내
    std::optional<std::vector<int>> origin_of_after;
    bool show_revert_hint = false;  // 원본이 백업일 때 되돌리기 안내
    int page = 0;                   // 지금 문서의 쪽 (처음 보일 쌍)
    QHash<int, QString> font_notices;  // 지금 쪽 번호 → 글꼴 대체 안내 글
  };
  // 문서 순서 변경 목록의 한 항목: 쌍 + 그 쌍 결과의 항목 번호(−1 = 쪽 단위 변경)
  struct ChangeRef {
    int pair = -1;
    int item = -1;
    friend bool operator==(const ChangeRef&, const ChangeRef&) = default;
  };

  CompareDialog(engine::PdfiumWorker& worker, UiDispatcher& dispatcher, QWidget* parent = nullptr);
  ~CompareDialog() override;

  // 지금 문서를 쓸 임시 파일 경로 (대화상자가 닫히면 지워진다)
  [[nodiscard]] QString current_file_path() const;
  // current_file_path() 에 저장을 마친 뒤 부른다
  void start(StartInfo info);
  // 임시 저장이 실패했을 때
  void fail(const QString& message);
  // 메인 문서가 바뀌었다 — 결과는 두고 새로 고침 안내
  void set_stale();
  [[nodiscard]] bool stale() const noexcept { return stale_; }

  // 쌍 기준 (원본·현재 한 쌍 = 한 "쪽")
  void set_page(int pair);
  [[nodiscard]] int page() const noexcept { return pair_; }
  [[nodiscard]] int page_count() const noexcept { return static_cast<int>(pairs_.size()); }
  [[nodiscard]] const std::vector<view::PagePair>& pairs() const noexcept { return pairs_; }
  [[nodiscard]] bool ready() const noexcept { return before_done_ && after_done_; }
  [[nodiscard]] int before_page_count() const noexcept { return before_count_; }
  [[nodiscard]] int after_page_count() const noexcept { return after_count_; }
  [[nodiscard]] const QImage& before_image() const noexcept { return before_image_; }
  [[nodiscard]] const QImage& after_image() const noexcept { return after_image_; }

  [[nodiscard]] CompareView mode() const noexcept { return mode_; }
  void set_mode(CompareView mode);
  void set_overlay_opacity(int percent);
  [[nodiscard]] double zoom() const noexcept { return zoom_; }
  void set_zoom(double px_per_pt);  // 맞춤을 끈다
  void zoom_by(int steps);

  // 바뀐 곳 (문서 순서)
  [[nodiscard]] bool scan_finished() const noexcept { return scan_finished_; }
  [[nodiscard]] const std::vector<ChangeRef>& changes() const noexcept { return changes_; }
  [[nodiscard]] const view::ChangeItem* change_item(const ChangeRef& ref) const;
  [[nodiscard]] int current_change() const noexcept;  // −1 = 고르지 않음
  void go_to_change(int index);
  [[nodiscard]] QString summary_text() const;

  [[nodiscard]] ComparePane* pane_before() const noexcept { return before_pane_; }
  [[nodiscard]] ComparePane* pane_after() const noexcept { return after_pane_; }
  [[nodiscard]] ComparePane* pane_overlay() const noexcept { return overlay_pane_; }

 signals:
  void page_selected(int after_page);  // 변경을 골랐다 — 메인 창이 그 쪽으로
  void refresh_requested();

 protected:
  void resizeEvent(QResizeEvent* event) override;

 private:
  void on_both_opened();
  void render();
  void update_view();
  void update_boxes();
  void update_controls();
  void update_change_list();
  void rebuild_changes();
  void on_page_done(const CompareScan::PageResult& result);
  void apply_fit_zoom();
  void scroll_to_current_change();
  [[nodiscard]] QSizeF page_size_pt(bool before, int page) const;
  [[nodiscard]] QSizeF pair_size_pt() const;
  [[nodiscard]] QString pair_summary(int pair) const;

  DocumentSession before_;
  DocumentSession after_;
  CompareScan scan_;  // 세션보다 뒤 — 먼저 소멸해 세션 핸들을 쓰지 않는다
  QTemporaryDir temp_;
  Settings settings_;
  StartInfo start_;

  QLabel* before_caption_ = nullptr;
  QLabel* after_caption_ = nullptr;
  design::TabStrip* mode_strip_ = nullptr;
  QSlider* overlay_slider_ = nullptr;
  QWidget* overlay_controls_ = nullptr;
  QLabel* revert_hint_ = nullptr;
  QLabel* font_notice_ = nullptr;
  QLabel* order_notice_ = nullptr;
  QWidget* stale_bar_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  QScrollArea* before_scroll_ = nullptr;
  QScrollArea* after_scroll_ = nullptr;
  QScrollArea* overlay_scroll_ = nullptr;
  ComparePane* before_pane_ = nullptr;
  ComparePane* after_pane_ = nullptr;
  ComparePane* overlay_pane_ = nullptr;
  QListWidget* change_list_ = nullptr;
  QLabel* summary_ = nullptr;
  QLabel* page_label_ = nullptr;
  QLabel* change_label_ = nullptr;
  QLabel* progress_ = nullptr;
  QPushButton* prev_page_ = nullptr;
  QPushButton* next_page_ = nullptr;
  QPushButton* prev_change_ = nullptr;
  QPushButton* next_change_ = nullptr;
  QTimer* render_timer_ = nullptr;  // 배율·창 크기 변경을 모아 다시 그린다

  CompareView mode_ = CompareView::kSide;
  std::vector<view::PagePair> pairs_;
  std::vector<std::optional<CompareScan::PageResult>> results_;  // 쌍마다
  std::vector<ChangeRef> changes_;
  std::optional<ChangeRef> selected_;
  int pair_ = 0;
  int before_count_ = -1;  // -1: 아직 열지 않음
  int after_count_ = -1;
  bool before_done_ = false;
  bool after_done_ = false;
  bool open_failed_ = false;
  bool scan_finished_ = false;
  bool stale_ = false;
  bool fit_ = true;  // 창 폭 맞춤
  bool syncing_scroll_ = false;
  double zoom_ = 1.0;  // 논리 픽셀 / 포인트
  int overlay_percent_ = 50;
  QImage before_image_;
  QImage after_image_;
};

}  // namespace onpdf::app

#pragma once

// 왼쪽 패널의 검색 탭 (#326 — 예전 문서 위 검색 막대). 상태를 갖지 않는 위젯: 입력·옵션을 시그널로
// 내보내고, 결과 표시는 set_status·set_results 로 받는다. 입력은 300ms 디바운스 후 query_changed.
// Enter 다음, Shift+Enter 이전, Esc 닫기. 아래 목록은 결과마다 "N쪽" + 문맥(일치 부분 굵게),
// 누르면 result_activated.

#include "onpdf/core/view/search.h"

#include <QString>
#include <QTimer>
#include <QWidget>
#include <cstddef>

class QLabel;
class QLineEdit;
class QPushButton;
class QListView;
class QToolButton;

namespace onpdf::app {

class SearchResultsModel;

class SearchPanel : public QWidget {
  Q_OBJECT
 public:
  explicit SearchPanel(QWidget* parent = nullptr);

  // 입력창 포커스·전체 선택 (패널을 보이게 하는 것은 MainWindow). initial 이 비어 있지 않으면
  // 입력창을 그 값으로
  void open_with(const QString& initial);
  void set_status(std::size_t ordinal, std::size_t total, bool searching, bool truncated,
                  bool no_text);
  [[nodiscard]] QString query() const;
  [[nodiscard]] view::SearchOptions options() const;
  [[nodiscard]] QLineEdit* line_edit() const noexcept { return edit_; }
  [[nodiscard]] QString status_text() const;
  // 결과 목록을 세션에서 다시 읽는다. 세션은 비소유 — 세션을 없애기 전에 nullptr 로 부른다
  void set_results(const view::SearchSession* session);
  // 현재 결과 행을 고르고 보이게 한다 (page < 0 이면 선택 해제)
  void set_current(int page, std::size_t index_on_page);
  [[nodiscard]] QListView* results_view() const noexcept { return results_; }
  [[nodiscard]] int result_count() const;
  // row 번째 결과의 (쪽, 쪽 안 순번, 문맥 글). 없으면 page = -1
  struct Row {
    int page = -1;
    std::size_t index = 0;
    QString text;
  };
  [[nodiscard]] Row result_row(int row) const;

  // 바꾸기 줄 (#467): 기본은 접혀 있다
  void show_replace(bool shown);
  [[nodiscard]] bool replace_shown() const;
  [[nodiscard]] QString replacement() const;
  [[nodiscard]] QLineEdit* replace_edit() const noexcept { return replace_edit_; }
  // one·all: 단추를 쓸 수 있는가. running 이면 "모두 바꾸기" 자리가 [중단]
  void set_replace_state(bool one, bool all, bool running);

  static constexpr int kDebounceMs = 300;

 signals:
  void query_changed(const QString& query, onpdf::view::SearchOptions options);
  void next_requested();
  void previous_requested();
  void closed();
  void replace_requested();
  void replace_all_requested();
  void stop_requested();
  void result_activated(int page, std::size_t index_on_page);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void emit_query();
  void set_no_match(bool no_match);
  void close_bar();

  QLineEdit* edit_ = nullptr;
  QLabel* status_ = nullptr;
  QToolButton* prev_ = nullptr;
  QToolButton* next_ = nullptr;
  QToolButton* case_ = nullptr;
  QToolButton* word_ = nullptr;
  QToolButton* close_ = nullptr;
  QToolButton* replace_toggle_ = nullptr;
  QWidget* replace_row_ = nullptr;
  QLineEdit* replace_edit_ = nullptr;
  QPushButton* replace_one_ = nullptr;
  QPushButton* replace_all_ = nullptr;
  bool replace_running_ = false;
  QListView* results_ = nullptr;
  SearchResultsModel* model_ = nullptr;
  QTimer debounce_;
};

}  // namespace onpdf::app

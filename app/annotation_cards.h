#pragma once

// 주석 탭 오른쪽 카드 목록 (#334, Figma annotate.png): "주석 N개" + 필터 칩(전체·형광펜·메모·
// 내 주석) + 카드(색 점 · 종류 · 쪽 / 덮은 글 또는 내용 / 작성자 · 상대 시각 · 답글 N). 데이터는
// AnnotationIndex (왼쪽 주석 트리와 공유). 카드는 보이는 것만 그리는 QListView + delegate 라
// 주석이 수천 개여도 위젯을 만들지 않는다. 고른 주석의 버튼 줄(색·불투명도·굵기·메모 편집·삭제)은
// 목록 아래에 고정한다.
//
// 답글·검토 상태 (#389): 카드 한 장 = 스레드(뿌리 주석). 고른 스레드만 아래에 답글 행을 펼치고
// (들여쓰기 · 작성자 · 시각 · 내용), 머리 오른쪽에 최근 검토 상태 배지를 단다. 목록 아래 작성칸
// (검토 상태 콤보 · 답글 입력 · [답글])은 고른 카드가 있을 때만 보인다. 답글 행 오른쪽 클릭 =
// "답글 수정…"·"답글 삭제". 카드는 신호만 내고 Command 는 MainWindow 가 만든다.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/geometry.h"

#include <QList>
#include <QString>
#include <QWidget>

class QAction;
class QComboBox;
class QLabel;
class QListView;
class QModelIndex;
class QPlainTextEdit;
class QPoint;
class QPushButton;
class QVBoxLayout;

namespace onpdf::app {

class AnnotationIndex;
class AnnotationCardModel;
namespace design {
class TabStrip;
}

class AnnotationCards : public QWidget {
  Q_OBJECT
 public:
  enum class Filter { kAll, kHighlight, kNote, kMine };
  enum class RowKind { kRoot, kReply };

  explicit AnnotationCards(QWidget* parent = nullptr);

  void set_index(AnnotationIndex* index);  // 소유하지 않는다
  void set_author(const QString& author);  // "내 주석" 의 기준 (비면 그 칩을 끈다)
  void set_actions(const QList<QAction*>& actions);
  // 문서에서 고른 주석 (없으면 page < 0). 답글 id 를 받으면 그 스레드의 뿌리를 고른 것으로 본다
  void set_selected(int page, const QString& id);
  // 답글 달기·검토 상태를 켜고 끈다 (권한·서명·qpdf·바쁨). 이유는 작성칸 툴팁
  void set_reply_enabled(bool enabled, const QString& reason);
  // 그 주석을 고르고 답글 입력칸에 포커스 ("답글…" 동작)
  void focus_composer(int page, const QString& id);

  void set_filter(Filter filter);
  [[nodiscard]] Filter filter() const noexcept { return filter_; }
  [[nodiscard]] int shown_count() const;      // 지금 필터로 보이는 카드(스레드) 수
  [[nodiscard]] int reply_row_count() const;  // 펼쳐진 답글 행 수 (고른 스레드)
  [[nodiscard]] QListView* list() const noexcept { return list_; }
  [[nodiscard]] QString title_text() const;
  [[nodiscard]] QWidget* composer() const noexcept { return reply_box_; }
  [[nodiscard]] QComboBox* review_state_combo() const noexcept { return review_state_; }
  [[nodiscard]] QPlainTextEdit* reply_edit() const noexcept { return reply_edit_; }
  [[nodiscard]] QPushButton* reply_button() const noexcept { return reply_send_; }
  // 행의 종류·상태 배지 글·답글 수 (테스트·접근성)
  [[nodiscard]] RowKind row_kind(int row) const;
  [[nodiscard]] QString row_state_text(int row) const;
  [[nodiscard]] int row_reply_count(int row) const;

 signals:
  void annotation_activated(int page, const QString& id, const onpdf::Rect& rect);
  void reply_requested(int page, const QString& parent_id, const QString& text);
  void review_state_requested(int page, const QString& parent_id, onpdf::engine::ReviewState state);
  void reply_edit_requested(int page, const QString& reply_id);
  void reply_delete_requested(int page, const QString& reply_id);

 protected:
  void showEvent(QShowEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void rebuild();
  void activate(const QModelIndex& index);
  void show_row_menu(const QPoint& at);
  void send_reply();
  void update_composer();

  AnnotationIndex* index_ = nullptr;
  AnnotationCardModel* model_ = nullptr;
  QLabel* title_ = nullptr;
  QLabel* empty_ = nullptr;
  design::TabStrip* filters_ = nullptr;
  QListView* list_ = nullptr;
  QWidget* reply_box_ = nullptr;
  QComboBox* review_state_ = nullptr;
  QPlainTextEdit* reply_edit_ = nullptr;
  QPushButton* reply_send_ = nullptr;
  QWidget* buttons_box_ = nullptr;
  QVBoxLayout* buttons_ = nullptr;
  Filter filter_ = Filter::kAll;
  QString author_;
  int selected_page_ = -1;
  QString selected_id_;  // 뿌리 id
  bool reply_enabled_ = false;
  QString reply_block_reason_;
  bool syncing_state_ = false;
};

// 검토 상태의 번역문 ("승인"·"거절"·"취소"·"완료", 없음은 "상태 없음")
[[nodiscard]] QString review_state_text(onpdf::engine::ReviewState state);

}  // namespace onpdf::app

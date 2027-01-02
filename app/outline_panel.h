#pragma once

#include "onpdf/core/view/outline.h"
#include "onpdf/core/view/text_index.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <memory>
#include <optional>
#include <vector>

class QLabel;
class QModelIndex;
class QStackedWidget;
class QStandardItem;
class QToolButton;
class QTreeView;

namespace onpdf::app {

// 목차 트리의 보기 상태 (#483): 탭을 바꿀 때 남겼다가 그 탭으로 돌아오면 항목 id 로 되살린다
struct OutlineViewState {
  QSet<QString> expanded;
  QStringList selected;
  int scroll = 0;
  bool valid = false;  // 거짓 = 문서가 정한 처음 펼침
};

class OutlineModel;

// 문서 목차 트리. 목차 스냅샷(shared_ptr<const Outline>)을 받아 표시한다 (PDFium 접근 없음).
// 편집(#256)은 요청 신호만 낸다 — 모델은 행을 옮기거나 제목을 바꾸지 않고, 편집 결과는 다음
// 스냅샷으로 온다 (썸네일 끌어 놓기와 같은 방식)
class OutlinePanel : public QWidget {
  Q_OBJECT
 public:
  explicit OutlinePanel(QWidget* parent = nullptr);
  ~OutlinePanel() override;

  // nullptr·빈 목차 → 빈 안내. 손상(순환·깊이·개수 제한) 시 안내 문구를 함께 보인다.
  // keep_view_state 면(같은 문서의 편집 뒤) 펼침·선택·스크롤을 항목 id 로 되살린다
  void set_outline(std::shared_ptr<const view::Outline> outline, bool keep_view_state = false);
  // restore 가 valid 면 그 펼침·선택·스크롤로 (다른 탭에서 돌아올 때)
  void set_outline(std::shared_ptr<const view::Outline> outline, const OutlineViewState& restore);
  [[nodiscard]] OutlineViewState view_state() const;  // 지금 트리의 펼침·선택·스크롤
  [[nodiscard]] const view::Outline* outline() const noexcept { return outline_.get(); }
  // 편집 가능 여부 (권한·바쁨·문서 상태까지 반영한 값). 끄면 버튼·끌기·F2 를 막고 reason 을 툴팁에
  void set_editable(bool editable, const QString& reason = {});
  [[nodiscard]] bool editable() const noexcept { return editable_; }
  // 다음 set_outline 뒤 이 id 를 고르고(edit 면 이름 편집기를 연다)
  void select_after_reload(const QString& id, bool edit);
  // 고른 항목의 id (문서 순서, 함께 고른 조상의 하위는 뺀다)
  [[nodiscard]] QStringList selected_ids() const;
  // 문서 위치(쪽, 쪽 포인트 y) 에 해당하는 항목을 강조한다. 사용자가 트리를 조작 중이면 스크롤하지
  // 않는다.
  void highlight_for(int page, double y_pt);
  // 테스트용
  [[nodiscard]] int row_count() const noexcept;  // 전체 항목 수
  [[nodiscard]] int highlighted_item() const noexcept {
    return highlighted_;
  }  // Outline::items 인덱스, 없으면 -1
  void activate_item(int item_index);         // 클릭과 같은 동작
  void select_items(const QStringList& ids);  // 테스트·메뉴용: 이 항목들을 고른다
  // 편집 메뉴 "책갈피 추가": 고른 항목의 다음 형제(없으면 최상위 끝)로 add_requested
  void add_at_selection() { request_add(false); }
  [[nodiscard]] QTreeView* tree() const noexcept { return tree_; }
  [[nodiscard]] QModelIndex index_of(const QString& id) const;
  // 끌어 놓기와 같은 요청 (테스트용): parent 아래 row 자리(-1 = 항목 위에 놓기 = 끝)
  bool drop_ids(const QStringList& ids, const QModelIndex& parent, int row);

 signals:
  void item_activated(const onpdf::view::Link& target);
  // 편집 요청 (#256)
  void add_requested(const QString& parent_id, int index);
  void remove_requested(const QStringList& ids);
  void rename_requested(const QString& id, const QString& title);
  void move_requested(const QStringList& ids, const QString& parent_id, int index);
  void retarget_requested(const QString& id);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  friend class OutlineModel;
  void on_index_activated(const QModelIndex& index);
  void select_item(int item_index, bool scroll);
  void request_add(bool as_child);
  void show_context_menu(const QPoint& pos);
  void on_item_changed(QStandardItem* item);
  void update_empty_text();
  [[nodiscard]] QString id_at(const QModelIndex& index) const;

  std::shared_ptr<const view::Outline> outline_;
  std::vector<QStandardItem*> rows_;  // Outline::items 인덱스 → 모델 항목 (모델 소유)
  int highlighted_ = -1;
  bool editable_ = false;
  bool rebuilding_ = false;  // 모델을 다시 채우거나 이름을 되돌리는 중 (itemChanged 무시)
  QString block_reason_;
  std::optional<std::pair<QString, bool>> pending_select_;  // (id, 이름 편집)
  QStackedWidget* stack_ = nullptr;
  QTreeView* tree_ = nullptr;
  OutlineModel* model_ = nullptr;
  QLabel* empty_label_ = nullptr;
  QLabel* notice_label_ = nullptr;
  QToolButton* add_button_ = nullptr;
  QToolButton* remove_button_ = nullptr;
};

}  // namespace onpdf::app

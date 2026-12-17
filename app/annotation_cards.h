#pragma once

// 주석 탭 오른쪽 카드 목록 (#334, Figma annotate.png): "주석 N개" + 필터 칩(전체·형광펜·메모·
// 내 주석) + 카드(색 점 · 종류 · 쪽 / 덮은 글 또는 내용 / 작성자 · 상대 시각). 데이터는
// AnnotationIndex (왼쪽 주석 트리와 공유). 카드는 보이는 것만 그리는 QListView + delegate 라
// 주석이 수천 개여도 위젯을 만들지 않는다. 고른 주석의 버튼 줄(색·불투명도·굵기·메모 편집·삭제)은
// 목록 아래에 고정한다.

#include "onpdf/core/geometry.h"

#include <QList>
#include <QString>
#include <QWidget>

class QAction;
class QLabel;
class QListView;
class QModelIndex;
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

  explicit AnnotationCards(QWidget* parent = nullptr);

  void set_index(AnnotationIndex* index);  // 소유하지 않는다
  void set_author(const QString& author);  // "내 주석" 의 기준 (비면 그 칩을 끈다)
  void set_actions(const QList<QAction*>& actions);
  // 문서에서 고른 주석 (없으면 page < 0)
  void set_selected(int page, const QString& id);

  void set_filter(Filter filter);
  [[nodiscard]] Filter filter() const noexcept { return filter_; }
  [[nodiscard]] int shown_count() const;  // 지금 필터로 보이는 카드 수
  [[nodiscard]] QListView* list() const noexcept { return list_; }
  [[nodiscard]] QString title_text() const;

 signals:
  void annotation_activated(int page, const QString& id, const onpdf::Rect& rect);

 protected:
  void showEvent(QShowEvent* event) override;

 private:
  void rebuild();
  void activate(const QModelIndex& index);

  AnnotationIndex* index_ = nullptr;
  AnnotationCardModel* model_ = nullptr;
  QLabel* title_ = nullptr;
  QLabel* empty_ = nullptr;
  design::TabStrip* filters_ = nullptr;
  QListView* list_ = nullptr;
  QWidget* buttons_box_ = nullptr;
  QVBoxLayout* buttons_ = nullptr;
  Filter filter_ = Filter::kAll;
  QString author_;
  int selected_page_ = -1;
  QString selected_id_;
};

}  // namespace onpdf::app

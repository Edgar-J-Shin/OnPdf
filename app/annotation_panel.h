#pragma once

// 주석 목록 사이드바 탭 (UX 개선 계획 3단계, Figma "주석 목록"). 문서의 주석을 쪽별로 묶어 보이고,
// 항목을 누르면 그 쪽으로 가서 주석을 고른다. 목록은 탭이 보일 때만 읽는다(큰 문서에서 쓸데없는
// 워커 작업을 만들지 않게). 데이터는 AnnotationIndex (#334).

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/geometry.h"

#include <QWidget>

class QLabel;
class QTreeWidget;
class QTreeWidgetItem;

namespace onpdf::app {

// 주석 종류의 이름 (주석 메뉴와 같은 번역). 속성 패널도 쓴다
[[nodiscard]] QString annotation_kind_text(engine::AnnotationKind kind);
// 선 끝 모양 이름 (#391, MainWindow 번역 문맥 — 메뉴·속성 패널 공용)
[[nodiscard]] QString line_ending_text(engine::LineEnding ending);

class AnnotationIndex;

class AnnotationPanel : public QWidget {
  Q_OBJECT
 public:
  explicit AnnotationPanel(QWidget* parent = nullptr);

  // 데이터는 AnnotationIndex (#334 — 주석 카드와 같이 쓴다). 소유하지 않는다
  void set_index(AnnotationIndex* index);
  // 사이드바에서 이 탭이 앞으로 왔다 (창이 아직 안 보여 showEvent 가 없을 때도 읽게)
  void tab_shown();

  // 테스트용
  [[nodiscard]] QTreeWidget* tree() const noexcept { return tree_; }
  [[nodiscard]] int annotation_count() const noexcept;
  [[nodiscard]] bool loading() const noexcept;
  [[nodiscard]] QLabel* summary_label() const noexcept { return summary_; }

 signals:
  // 항목을 눌렀다 (주석 id 와 쪽 포인트 사각형)
  void annotation_activated(int page, const QString& id, const onpdf::Rect& rect);

 protected:
  void showEvent(QShowEvent* event) override;

 private:
  void rebuild();
  void activate(QTreeWidgetItem* item);

  AnnotationIndex* index_ = nullptr;
  QTreeWidget* tree_ = nullptr;
  QLabel* summary_ = nullptr;
};

}  // namespace onpdf::app

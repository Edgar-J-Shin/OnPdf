#pragma once

// 주석 목록 사이드바 탭 (UX 개선 계획 3단계, Figma "주석 목록"). 문서의 주석을 쪽별로 묶어 보이고,
// 항목을 누르면 그 쪽으로 가서 주석을 고른다. 목록은 탭이 보일 때만 읽는다(큰 문서에서 쓸데없는
// 워커 작업을 만들지 않게). 쪽마다 load_annotations 를 kLow 로, 동시에 몇 개만 요청한다.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/document_handle.h"

#include <QWidget>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <vector>

class QLabel;
class QTreeWidget;
class QTreeWidgetItem;

namespace onpdf::app {

class UiDispatcher;

// 주석 종류의 이름 (주석 메뉴와 같은 번역). 속성 패널도 쓴다
[[nodiscard]] QString annotation_kind_text(engine::AnnotationKind kind);

class AnnotationPanel : public QWidget {
  Q_OBJECT
 public:
  explicit AnnotationPanel(QWidget* parent = nullptr);
  ~AnnotationPanel() override;

  void set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher);
  void clear_document();
  // 내용이 바뀐 쪽만 다시 읽는다
  void invalidate_pages(const std::vector<int>& pages);
  // 쪽 수·순서가 바뀌었다: 전부 다시 읽는다
  void reset_pages();
  // 사이드바에서 이 탭이 앞으로 왔다 (창이 아직 안 보여 showEvent 가 없을 때도 읽게)
  void tab_shown() { request_more(); }

  // 테스트용
  [[nodiscard]] QTreeWidget* tree() const noexcept { return tree_; }
  [[nodiscard]] int annotation_count() const noexcept;
  [[nodiscard]] bool loading() const noexcept { return !queue_.empty() || !in_flight_.empty(); }
  [[nodiscard]] QLabel* summary_label() const noexcept { return summary_; }

 signals:
  // 항목을 눌렀다 (주석 id 와 쪽 포인트 사각형)
  void annotation_activated(int page, const QString& id, const onpdf::Rect& rect);

 protected:
  void showEvent(QShowEvent* event) override;

 private:
  using List = std::shared_ptr<const std::vector<engine::AnnotationInfo>>;
  void cancel_all();
  void request_more();
  void on_loaded(int page, int generation, std::uint64_t serial, List list);
  void rebuild();
  void activate(QTreeWidgetItem* item);

  engine::DocumentHandle handle_;
  UiDispatcher* dispatcher_ = nullptr;
  int generation_ = 0;
  int page_count_ = 0;
  std::set<int> stale_;  // 아직(다시) 읽어야 할 쪽. 보일 때 queue_ 로 옮긴다
  std::deque<int> queue_;
  struct Request {
    std::uint64_t serial = 0;
    engine::TaskHandle handle;
  };
  std::map<int, Request> in_flight_;
  std::uint64_t serial_ = 0;
  std::map<int, std::vector<engine::AnnotationInfo>> lists_;  // 목록에 보일 주석만 (쪽 → 주석)
  QTreeWidget* tree_ = nullptr;
  QLabel* summary_ = nullptr;
};

}  // namespace onpdf::app

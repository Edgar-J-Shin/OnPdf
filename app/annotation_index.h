#pragma once

// 문서 전체 주석 목록 (#334): 왼쪽 주석 트리(AnnotationPanel)와 주석 탭 오른쪽 카드
// (AnnotationCards)가 같은 데이터를 쓴다 — 워커 작업을 두 번 만들지 않게 여기서 한 번 읽는다.
// 쪽마다 load_annotations 를 kLow 로, 동시에 몇 개만, 보는 쪽(viewer)이 하나라도 화면에 있을 때만
// 요청한다. 마크업 주석이 덮은 글(marked_text)도 같이 읽는다.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/document_handle.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QWidget>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <vector>

namespace onpdf::app {

class UiDispatcher;

// 목록에 보일 주석인가 (링크·폼 칸·팝업·숨긴 주석은 사람이 단 주석이 아니다; 답글은 숨겨도 보인다)
[[nodiscard]] bool annotation_listed(const engine::AnnotationInfo& a);

class AnnotationIndex : public QObject {
  Q_OBJECT
 public:
  explicit AnnotationIndex(QObject* parent = nullptr);
  ~AnnotationIndex() override;

  void set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher);
  void clear_document();
  void invalidate_pages(const std::vector<int>& pages);  // 내용이 바뀐 쪽만 다시 읽는다
  void reset_pages();                                    // 쪽 수·순서가 바뀌었다

  // 이 위젯이 (창 안에서) 보이면 읽는다. 보는 쪽이 보이게 되면 request() 를 부른다
  void add_viewer(QWidget* viewer);     // 이미 있으면 넣지 않는다
  void remove_viewer(QWidget* viewer);  // 탭을 바꿔 그 위젯이 다른 색인을 본다 (#483)
  void request();

  [[nodiscard]] bool has_document() const noexcept { return handle_.valid(); }
  [[nodiscard]] const std::map<int, std::vector<engine::AnnotationInfo>>& lists() const noexcept {
    return lists_;
  }
  [[nodiscard]] int count() const noexcept;
  [[nodiscard]] bool loading() const noexcept { return !queue_.empty() || !in_flight_.empty(); }

 signals:
  void changed();  // 목록·읽는 중 상태가 바뀌었다

 private:
  using List = std::shared_ptr<const std::vector<engine::AnnotationInfo>>;
  [[nodiscard]] bool wanted() const;
  void cancel_all();
  void on_loaded(int page, int generation, std::uint64_t serial, List list);

  engine::DocumentHandle handle_;
  UiDispatcher* dispatcher_ = nullptr;
  QList<QPointer<QWidget>> viewers_;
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
};

}  // namespace onpdf::app

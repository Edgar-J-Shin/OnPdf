#pragma once

// 전후 비교의 배경 찾기 (#344): 쪽 쌍마다 원본·현재를 찾기 배율로 그려(워커 kLow) 차이 영역을
// 구하고(메인, view::diff_regions), 주석·쪽 객체를 받아 변경에 이름을 붙인다(view::classify_changes).
// 지금 쌍부터 돌며(검색과 같은 순서) 동시에 두 쌍까지. 비트맵은 차이를 구한 뒤 버린다

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/view/compare.h"
#include <QObject>
#include <QPointer>
#include <map>
#include <optional>
#include <vector>

namespace onpdf::app {

class UiDispatcher;

class CompareScan : public QObject {
  Q_OBJECT
 public:
  enum class Status { kDone, kRefused, kFailed };
  struct PageResult {
    int pair = -1;
    Status status = Status::kDone;
    bool size_mismatch = false;  // 두 쪽 크기가 다르다 (회전·크기 변경)
    std::vector<view::ChangeItem> items;
  };

  CompareScan(UiDispatcher& dispatcher, QObject* parent = nullptr);
  ~CompareScan() override;

  // 쌍 목록을 first 부터 순환하며 훑는다. 이전 찾기는 취소된다
  void start(engine::DocumentHandle before, engine::DocumentHandle after,
             std::vector<view::PagePair> pairs, int first);
  void cancel();
  [[nodiscard]] bool running() const noexcept { return running_; }
  [[nodiscard]] int done() const noexcept { return done_; }
  [[nodiscard]] int total() const noexcept { return static_cast<int>(pairs_.size()); }

 signals:
  void page_done(const onpdf::app::CompareScan::PageResult& result);
  void progress(int done, int total);
  void finished();

 private:
  struct Job {
    int pair = -1;
    float scale = 1.0f;
    std::optional<Bitmap> before_bitmap, after_bitmap;
    bool render_failed = false;
    bool refused = false;
    std::vector<Rect> regions;
    bool size_mismatch = false;
    std::optional<std::vector<engine::AnnotationInfo>> before_annots, after_annots;
    std::optional<std::vector<engine::PageObjectInfo>> objects;
    bool need_objects = false;
    bool query_failed = false;  // 주석 조회 실패 — 거짓 생김·지움을 만들지 않게 그 쌍은 실패 (리뷰 W2)
    std::vector<engine::TaskHandle> tasks;
  };

  void pump();
  void begin(int pair);
  void on_rendered(int pair, bool before, Result<Bitmap> bitmap);
  void after_render(Job& job);
  void maybe_finish(int pair);
  void complete(int pair, PageResult result);

  UiDispatcher& dispatcher_;
  engine::DocumentHandle before_;
  engine::DocumentHandle after_;
  std::vector<view::PagePair> pairs_;
  std::vector<int> order_;  // 훑을 쌍 순서
  std::size_t next_ = 0;
  std::map<int, Job> jobs_;  // 진행 중
  int done_ = 0;
  bool running_ = false;
  unsigned generation_ = 0;  // 취소한 찾기의 늦은 결과를 버린다
  static constexpr int kInFlight = 2;
};

}  // namespace onpdf::app

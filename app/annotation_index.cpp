#include "annotation_index.h"

#include "ui_dispatcher.h"

namespace onpdf::app {

namespace {
constexpr int kMaxInFlight = 4;
}  // namespace

bool annotation_listed(const engine::AnnotationInfo& a) {
  // 답글(#389)은 Hidden 이어도 스레드에 보인다 — 다른 프로그램이 답글을 숨김으로 만들기도 한다
  return a.kind != engine::AnnotationKind::kLink && a.kind != engine::AnnotationKind::kOther &&
         ((a.flags & engine::kAnnotFlagHidden) == 0 || !a.in_reply_to.empty());
}

AnnotationIndex::AnnotationIndex(QObject* parent) : QObject(parent) {}

AnnotationIndex::~AnnotationIndex() {
  cancel_all();
}

void AnnotationIndex::set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher) {
  cancel_all();
  handle_ = handle;
  dispatcher_ = &dispatcher;
  ++generation_;
  lists_.clear();
  page_count_ = handle_.valid() ? handle_.info().page_count : 0;
  stale_.clear();
  for (int p = 0; p < page_count_; ++p) stale_.insert(p);
  request();
  emit changed();
}

void AnnotationIndex::clear_document() {
  cancel_all();
  handle_ = {};
  ++generation_;
  page_count_ = 0;
  stale_.clear();
  lists_.clear();
  emit changed();
}

void AnnotationIndex::invalidate_pages(const std::vector<int>& pages) {
  if (!handle_.valid()) return;
  for (const int p : pages) {
    if (p < 0 || p >= page_count_) continue;
    if (const auto it = in_flight_.find(p); it != in_flight_.end()) {
      it->second.handle.cancel();
      in_flight_.erase(it);
    }
    stale_.insert(p);
  }
  request();
}

void AnnotationIndex::reset_pages() {
  if (!handle_.valid()) return;
  set_document(handle_, *dispatcher_);
}

void AnnotationIndex::add_viewer(QWidget* viewer) {
  for (const QPointer<QWidget>& v : viewers_)
    if (v == viewer) return;
  viewers_.append(QPointer<QWidget>(viewer));
}

void AnnotationIndex::remove_viewer(QWidget* viewer) {
  viewers_.removeIf([viewer](const QPointer<QWidget>& v) { return v == nullptr || v == viewer; });
}

int AnnotationIndex::count() const noexcept {
  int n = 0;
  for (const auto& [page, list] : lists_) n += static_cast<int>(list.size());
  return n;
}

bool AnnotationIndex::wanted() const {
  if (!handle_.valid() || dispatcher_ == nullptr) return false;
  // 창이 아직 화면에 안 나왔어도(isVisible 이 거짓) 창 안에서 보일 자리면 읽는다
  for (const QPointer<QWidget>& v : viewers_)
    if (v != nullptr && v->window() != nullptr && v->isVisibleTo(v->window())) return true;
  return false;
}

void AnnotationIndex::cancel_all() {
  for (auto& [page, task] : in_flight_) task.handle.cancel();
  in_flight_.clear();
  queue_.clear();
}

void AnnotationIndex::request() {
  if (!wanted()) return;
  // 쪽 순서대로 읽는다 (앞쪽 주석이 먼저 보이게)
  for (const int p : stale_) queue_.push_back(p);
  stale_.clear();
  bool started = false;
  while (static_cast<int>(in_flight_.size()) < kMaxInFlight && !queue_.empty()) {
    const int page = queue_.front();
    queue_.pop_front();
    if (in_flight_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<AnnotationIndex> self(this);
    const int generation = generation_;
    const std::uint64_t serial = ++serial_;
    in_flight_[page].serial = serial;
    in_flight_[page].handle = handle_.load_annotations(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page, generation,
         serial](onpdf::Result<std::vector<engine::AnnotationInfo>> result) {
          List list;
          if (result)
            list = std::make_shared<const std::vector<engine::AnnotationInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, serial, list](AnnotationIndex* index) {
            index->on_loaded(page, generation, serial, list);
          });
        },
        /*with_text=*/true);
    started = true;
  }
  if (started) emit changed();  // "읽는 중"
}

void AnnotationIndex::on_loaded(int page, int generation, std::uint64_t serial, List list) {
  if (generation != generation_) return;
  // 다시 읽기를 요청한 뒤 도착한 옛 결과(취소 포함)는 버린다
  const auto it = in_flight_.find(page);
  if (it == in_flight_.end() || it->second.serial != serial) return;
  in_flight_.erase(it);
  if (list != nullptr) {
    std::vector<engine::AnnotationInfo> kept;
    for (const engine::AnnotationInfo& a : *list)
      if (annotation_listed(a)) kept.push_back(a);
    if (kept.empty())
      lists_.erase(page);
    else
      lists_[page] = std::move(kept);
  }
  request();
  emit changed();
}

}  // namespace onpdf::app

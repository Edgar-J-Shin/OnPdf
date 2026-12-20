#include "compare_scan.h"

#include "ui_dispatcher.h"
#include <algorithm>
#include <memory>

namespace onpdf::app {

namespace {

engine::PageSize size_of(const engine::DocumentHandle& handle, int page) {
  const auto& sizes = handle.info().page_sizes;
  if (page < 0 || page >= static_cast<int>(sizes.size())) return {612.0, 792.0};
  return sizes[static_cast<std::size_t>(page)];
}

}  // namespace

CompareScan::CompareScan(UiDispatcher& dispatcher, QObject* parent)
    : QObject(parent), dispatcher_(dispatcher) {}

CompareScan::~CompareScan() {
  cancel();
}

void CompareScan::start(engine::DocumentHandle before, engine::DocumentHandle after,
                        std::vector<view::PagePair> pairs, int first) {
  cancel();
  before_ = std::move(before);
  after_ = std::move(after);
  pairs_ = std::move(pairs);
  order_.clear();
  const int n = static_cast<int>(pairs_.size());
  first = n > 0 ? std::clamp(first, 0, n - 1) : 0;
  for (int i = 0; i < n; ++i) order_.push_back((first + i) % n);
  next_ = 0;
  done_ = 0;
  running_ = n > 0;
  emit progress(0, n);
  if (!running_) {
    emit finished();
    return;
  }
  pump();
}

void CompareScan::cancel() {
  ++generation_;
  for (auto& [pair, job] : jobs_)
    for (auto& task : job.tasks) task.cancel();
  jobs_.clear();
  running_ = false;
}

void CompareScan::pump() {
  while (running_ && static_cast<int>(jobs_.size()) < kInFlight && next_ < order_.size())
    begin(order_[next_++]);
}

void CompareScan::begin(int pair_index) {
  const view::PagePair pair = pairs_[static_cast<std::size_t>(pair_index)];
  if (pair.before < 0 || pair.after < 0) {  // 새 쪽·지운 쪽: 쪽 단위 변경 (그릴 것 없음)
    complete(pair_index, PageResult{pair_index, Status::kDone, false, {}});
    return;
  }
  Job& job = jobs_[pair_index];
  job.pair = pair_index;
  const engine::PageSize a = size_of(before_, pair.before);
  const engine::PageSize b = size_of(after_, pair.after);
  job.scale = view::scan_scale_for({std::max(a.width, b.width), std::max(a.height, b.height)});
  engine::RenderOptions options;
  options.scale = job.scale;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<CompareScan> self(this);
  const unsigned generation = generation_;
  for (const bool before : {true, false}) {
    const engine::DocumentHandle& handle = before ? before_ : after_;
    const int page = before ? pair.before : pair.after;
    job.tasks.push_back(handle.render_page(
        page, options, engine::Priority::kLow,
        [dispatcher, self, generation, pair_index, before](Result<Bitmap> result) {  // 워커
          auto shared = std::make_shared<Result<Bitmap>>(std::move(result));
          dispatcher->post_to(self, [generation, pair_index, before, shared](CompareScan* scan) {
            if (generation != scan->generation_) return;
            scan->on_rendered(pair_index, before, std::move(*shared));
          });
        }));
  }
}

void CompareScan::on_rendered(int pair, bool before, Result<Bitmap> bitmap) {
  const auto it = jobs_.find(pair);
  if (it == jobs_.end()) return;
  Job& job = it->second;
  if (!bitmap) {
    if (bitmap.error().code == ErrorCode::kRenderRefused) job.refused = true;
    job.render_failed = true;
    (before ? job.before_bitmap : job.after_bitmap) = Bitmap{};
  } else {
    (before ? job.before_bitmap : job.after_bitmap) = std::move(*bitmap);
  }
  if (job.before_bitmap && job.after_bitmap) after_render(job);
}

void CompareScan::after_render(Job& job) {
  const int pair_index = job.pair;
  if (job.render_failed) {
    complete(pair_index,
             PageResult{pair_index, job.refused ? Status::kRefused : Status::kFailed, false, {}});
    return;
  }
  const view::DiffResult diff = view::diff_regions(*job.before_bitmap, *job.after_bitmap);
  job.before_bitmap.reset();  // 그림은 여기까지
  job.after_bitmap.reset();
  job.size_mismatch = diff.size_mismatch;
  job.regions = view::to_page_rects(diff.regions, job.scale);
  job.need_objects = !job.regions.empty();
  const view::PagePair pair = pairs_[static_cast<std::size_t>(pair_index)];
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<CompareScan> self(this);
  const unsigned generation = generation_;
  // 주석은 늘 본다 (그림 변화 없는 메모 내용 변경)
  for (const bool before : {true, false}) {
    const engine::DocumentHandle& handle = before ? before_ : after_;
    job.tasks.push_back(handle.load_annotations(
        before ? pair.before : pair.after, engine::Priority::kLow,
        [dispatcher, self, generation, pair_index,
         before](Result<std::vector<engine::AnnotationInfo>> result) {
          auto shared =
              std::make_shared<Result<std::vector<engine::AnnotationInfo>>>(std::move(result));
          dispatcher->post_to(self, [generation, pair_index, before, shared](CompareScan* scan) {
            if (generation != scan->generation_) return;
            const auto it = scan->jobs_.find(pair_index);
            if (it == scan->jobs_.end()) return;
            if (!*shared) it->second.query_failed = true;
            auto list = *shared ? std::move(**shared) : std::vector<engine::AnnotationInfo>{};
            (before ? it->second.before_annots : it->second.after_annots) = std::move(list);
            scan->maybe_finish(pair_index);
          });
        }));
  }
  if (job.need_objects) {
    job.tasks.push_back(after_.load_page_objects(
        pair.after, engine::Priority::kLow,
        [dispatcher, self, generation, pair_index](Result<std::vector<engine::PageObjectInfo>> r) {
          auto shared = std::make_shared<Result<std::vector<engine::PageObjectInfo>>>(std::move(r));
          dispatcher->post_to(self, [generation, pair_index, shared](CompareScan* scan) {
            if (generation != scan->generation_) return;
            const auto it = scan->jobs_.find(pair_index);
            if (it == scan->jobs_.end()) return;
            it->second.objects =
                *shared ? std::move(**shared) : std::vector<engine::PageObjectInfo>{};
            scan->maybe_finish(pair_index);
          });
        }));
  }
}

void CompareScan::maybe_finish(int pair_index) {
  const auto it = jobs_.find(pair_index);
  if (it == jobs_.end()) return;
  Job& job = it->second;
  if (!job.before_annots || !job.after_annots || (job.need_objects && !job.objects)) return;
  if (job.query_failed) {
    complete(pair_index, PageResult{pair_index, Status::kFailed, job.size_mismatch, {}});
    return;
  }
  PageResult result{pair_index, Status::kDone, job.size_mismatch, {}};
  if (!job.size_mismatch) {
    result.items = view::classify_changes(job.regions, *job.before_annots, *job.after_annots,
                                          job.objects.value_or(std::vector<engine::PageObjectInfo>{}));
  }
  complete(pair_index, std::move(result));
}

void CompareScan::complete(int pair_index, PageResult result) {
  jobs_.erase(pair_index);
  ++done_;
  emit page_done(result);
  emit progress(done_, total());
  if (done_ >= total()) {
    running_ = false;
    emit finished();
    return;
  }
  // 신호 안에서 다음 쌍을 시작하면 재진입이 깊어진다 — 다음 턴에
  QPointer<CompareScan> self(this);
  const unsigned generation = generation_;
  dispatcher_.post_to(self, [generation](CompareScan* scan) {
    if (generation == scan->generation_) scan->pump();
  });
}

}  // namespace onpdf::app

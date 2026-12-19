#include "image_batch_import.h"

#include "ui_dispatcher.h"
#include <QPointer>
#include <memory>
#include <utility>
#include <variant>

namespace onpdf::app {
namespace {

std::int64_t decoded_bytes(const engine::ImageSource& source) {
  if (const auto* pixels = std::get_if<engine::ImagePixels>(&source))
    return static_cast<std::int64_t>(pixels->bgra.size());
  return static_cast<std::int64_t>(std::get<engine::JpegBytes>(source).bytes.size());
}

}  // namespace

ImageBatchImport::ImageBatchImport(UiDispatcher& dispatcher, QObject* parent)
    : QObject(parent), dispatcher_(dispatcher) {}

ImageBatchImport::~ImageBatchImport() {
  cancel();  // jthread 소멸이 join 한다 — 다음 파일 앞에서 멈춘다 (이전 작업들도)
}

bool ImageBatchImport::start(const QStringList& paths, std::vector<bool> force_pixels) {
  if (active_ || paths.isEmpty()) return false;
  // 이전 작업 스레드는 기다리지 않는다: 취소했으면 지금 파일(큰 PNG 는 1~2초)을 끝내고 스스로
  // 멈춘다. 메인에서 join 하면 그동안 화면이 멈춘다 — 소멸자에서만 기다린다
  if (thread_.joinable()) retired_.push_back(Worker{std::move(thread_), done_});
  std::erase_if(retired_, [](Worker& w) {
    if (!w.done->load()) return false;
    w.thread.join();  // 함수가 끝났다 — 스레드 종료만 남아 바로 돌아온다
    return true;
  });
  force_pixels.resize(static_cast<std::size_t>(paths.size()), false);
  active_ = true;
  stop_ = std::make_shared<std::atomic<bool>>(false);
  done_ = std::make_shared<std::atomic<bool>>(false);
  const int generation = ++generation_;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<ImageBatchImport> self(this);
  thread_ = std::jthread([paths, force_pixels = std::move(force_pixels), stop = stop_,
                          exited = done_, dispatcher, self, generation] {
    struct MarkDone {  // 어느 return 으로 나가든 표시한다
      std::atomic<bool>& flag;
      ~MarkDone() { flag.store(true); }
    } mark{*exited};
    auto outcome = std::make_shared<Outcome>(std::vector<ImportedImage>{});
    std::int64_t total_bytes = 0;
    const int total = static_cast<int>(paths.size());
    for (int i = 0; i < total; ++i) {
      if (stop->load()) return;  // 취소: 결과를 넘기지 않는다
      const QString& path = paths[i];
      auto imported = import_image_file(path, force_pixels[static_cast<std::size_t>(i)]);
      if (!imported) {
        *outcome = std::unexpected(Failure{path, imported.error()});
        break;
      }
      total_bytes += decoded_bytes(imported->spec.source);
      if (total_bytes > kMaxBatchBytes) {
        *outcome = std::unexpected(
            Failure{path, Error{ErrorCode::kInvalidArgument, "images too large in total"}});
        break;
      }
      outcome->value().push_back(std::move(*imported));
      const int done = i + 1;
      dispatcher->post_to(self, [generation, done, total](ImageBatchImport* job) {
        if (generation == job->generation_) emit job->progress(done, total);
      });
    }
    if (stop->load()) return;
    // 작업 스레드: 메인으로 넘기기만
    dispatcher->post_to(self, [outcome, generation](ImageBatchImport* job) {
      if (generation != job->generation_) return;
      job->outcome_ = std::move(*outcome);
      job->active_ = false;
      emit job->finished();
    });
  });
  return true;
}

void ImageBatchImport::cancel() noexcept {
  if (stop_) stop_->store(true);
  ++generation_;  // 이미 보낸 진행·결과도 버린다
  active_ = false;
}

ImageBatchImport::Outcome ImageBatchImport::take_outcome() {
  Outcome out = std::move(outcome_);
  outcome_ = std::unexpected(Failure{{}, Error{ErrorCode::kInvalidState, "not run"}});
  return out;
}

}  // namespace onpdf::app

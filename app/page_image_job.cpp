#include "page_image_job.h"

#include "ui_dispatcher.h"
#include <QImageWriter>
#include <QPointer>
#include <QSaveFile>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <memory>
#include <stop_token>
#include <utility>

namespace onpdf::app {

namespace {

constexpr int kJpegQuality = 90;
// Qt 는 PNG 의 "품질" 을 zlib 수준으로 바꾼다: 68 → 3. 기본(6)보다 두 배 넘게 빠르고, 선이 빽빽한
// A1 300dpi 도면에서는 파일도 작았다
constexpr int kPngQuality = 68;
// 띠 하나의 넓이. 렌더 자식의 한 건 예산(20초)과 화면 타일이 기다리는 시간을 함께 줄인다. A4 300dpi
// 는 한 번에 그린다
constexpr double kBandPixels = 16e6;

// 워커에 띠 하나를 부탁하고 기다린다. 취소하면 줄 선 렌더도 거둔다
Result<Bitmap> render_band(const engine::DocumentHandle& handle, int page, float scale,
                           const onpdf::Rect& region, const std::stop_token& stop) {
  auto promise = std::make_shared<std::promise<Result<Bitmap>>>();
  std::future<Result<Bitmap>> future = promise->get_future();
  engine::RenderOptions options;
  options.scale = scale;
  engine::TaskHandle task = handle.render_region(
      page, options, region, engine::Priority::kLow,
      [promise](Result<Bitmap> result) { promise->set_value(std::move(result)); });
  promise.reset();  // 콜백이 불리지 않고 버려지면 future 가 끝나게
  while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
    if (stop.stop_requested()) {
      task.cancel();
      return make_error(ErrorCode::kCancelled, "cancelled");
    }
  }
  try {
    return future.get();
  } catch (const std::future_error&) {
    return make_error(ErrorCode::kCancelled, "render was dropped");
  }
}

Result<QImage> render_page_image(const engine::DocumentHandle& handle, int page,
                                 const PageImageSize& size, const std::stop_token& stop) {
  QImage image(size.width, size.height, QImage::Format_RGB32);
  if (image.isNull()) return make_error(ErrorCode::kRenderFailed, "not enough memory");
  const int band = std::max(1, static_cast<int>(kBandPixels / size.width));
  for (int top = 0; top < size.height; top += band) {
    const int rows = std::min(band, size.height - top);
    const onpdf::Rect region{0.0, static_cast<double>(top), static_cast<double>(size.width),
                             static_cast<double>(rows)};
    auto bitmap = render_band(handle, page, size.scale, region, stop);
    // 렌더 자식이 죽거나 멈춰 결과를 잃었다 (#137): 재시작 뒤 한 번 다시
    if (!bitmap && bitmap.error().code == ErrorCode::kRenderProcessLost)
      bitmap = render_band(handle, page, size.scale, region, stop);
    if (!bitmap) return std::unexpected(bitmap.error());
    if (bitmap->width != size.width || bitmap->height != rows)
      return make_error(ErrorCode::kRenderFailed, "unexpected bitmap size");
    for (int y = 0; y < rows; ++y)
      std::memcpy(image.scanLine(top + y), bitmap->row(y),
                  static_cast<std::size_t>(size.width) * 4);
  }
  return image;
}

}  // namespace

PageImageSize page_image_size(engine::PageSize page, int dpi) {
  const double w = std::max(1.0, page.width);
  const double h = std::max(1.0, page.height);
  const double wanted = dpi / 72.0;
  const double scale = std::min({wanted, std::sqrt(kMaxPageImagePixels / (w * h)),
                                 kMaxPageImageSide / w, kMaxPageImageSide / h});
  PageImageSize out;
  out.scale = static_cast<float>(scale);
  out.width = std::max(1, static_cast<int>(std::lround(w * scale)));
  out.height = std::max(1, static_cast<int>(std::lround(h * scale)));
  out.reduced = scale < wanted;
  return out;
}

QString page_image_suffix(PageImageFormat format) {
  return format == PageImageFormat::kJpeg ? QStringLiteral("jpg") : QStringLiteral("png");
}

QString page_image_name(const QString& stem, int page, int page_count, PageImageFormat format) {
  const auto digits = static_cast<int>(QString::number(page_count).size());
  return stem + QStringLiteral("-p") +
         QStringLiteral("%1").arg(page + 1, digits, 10, QLatin1Char('0')) + QLatin1Char('.') +
         page_image_suffix(format);
}

Result<void> write_page_image(QImage image, PageImageFormat format, double dpi,
                              const QString& path) {
  const int per_meter = static_cast<int>(std::lround(dpi / 0.0254));
  image.setDotsPerMeterX(per_meter);
  image.setDotsPerMeterY(per_meter);
  QSaveFile file(path);
  file.setDirectWriteFallback(true);  // 샌드박스에서 고른 파일 하나 (write_image_file 과 같다)
  if (!file.open(QIODevice::WriteOnly))
    return make_error(ErrorCode::kIoError, file.errorString().toStdString());
  QImageWriter writer(&file, format == PageImageFormat::kJpeg ? "jpeg" : "png");
  writer.setQuality(format == PageImageFormat::kJpeg ? kJpegQuality : kPngQuality);
  if (!writer.write(image)) {
    const QString reason =
        file.error() != QFileDevice::NoError ? file.errorString() : writer.errorString();
    file.cancelWriting();
    return make_error(ErrorCode::kIoError, reason.toStdString());
  }
  if (!file.commit()) return make_error(ErrorCode::kIoError, file.errorString().toStdString());
  return {};
}

PageImageJob::PageImageJob(engine::DocumentHandle handle, UiDispatcher& dispatcher,
                           std::vector<Item> items, PageImageOptions options, QObject* parent)
    : QObject(parent),
      handle_(std::move(handle)),
      dispatcher_(dispatcher),
      items_(std::move(items)),
      options_(options) {}

PageImageJob::~PageImageJob() {
  thread_.request_stop();  // jthread 소멸이 join 한다. 늦은 신호는 QPointer 가 버린다
}

void PageImageJob::start() {
  if (active_ || thread_.joinable()) return;
  active_ = true;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<PageImageJob> self(this);
  // 스레드는 자기 몫의 사본만 본다
  thread_ = std::jthread([dispatcher, self, handle = handle_, items = items_,
                          options = options_](const std::stop_token& stop) {
    auto report = std::make_shared<Report>();
    int done = 0;
    for (const Item& item : items) {
      if (stop.stop_requested()) {
        report->cancelled = true;
        break;
      }
      const PageImageSize size = page_image_size(item.size, options.dpi);
      auto image = render_page_image(handle, item.page, size, stop);
      if (!image) {
        const ErrorCode code = image.error().code;
        if (code == ErrorCode::kCancelled || code == ErrorCode::kInvalidState) {
          report->cancelled = true;  // 취소했거나 문서가 닫혔다
          break;
        }
        report->failed.push_back(item.page);
      } else {
        if (auto written =
                write_page_image(std::move(*image), options.format, size.scale * 72.0, item.path);
            !written) {
          report->write_error = QString::fromStdString(written.error().message);
          break;
        }
        report->written << item.path;
        if (size.reduced) report->reduced.push_back(item.page);
      }
      ++done;
      dispatcher->post_to(self,
                          [done](PageImageJob* job) { emit job->progress(done, job->total()); });
    }
    dispatcher->post_to(self, [report](PageImageJob* job) {
      job->report_ = std::move(*report);
      job->active_ = false;
      emit job->finished();
    });
  });
}

}  // namespace onpdf::app

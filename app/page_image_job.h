#pragma once

// 쪽을 PNG·JPEG 파일로 내보내기 (#385). 렌더는 워커(렌더 자식)에 띠 단위로 부탁하고, 압축과 파일
// 쓰기는 전용 스레드에서 한다 — 큰 도면도 화면이 멈추지 않고, 화면 타일이 띠 사이에 끼어든다.
// 편집 중인 문서 그대로(저장하지 않은 편집·주석 포함) 그린다

#include "onpdf/core/engine/document_handle.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <thread>
#include <vector>

namespace onpdf::app {

class UiDispatcher;

enum class PageImageFormat { kPng, kJpeg };

struct PageImageOptions {
  PageImageFormat format = PageImageFormat::kPng;
  int dpi = 150;
  bool operator==(const PageImageOptions&) const = default;
};

inline constexpr int kPageImageDpis[] = {72, 96, 150, 200, 300, 600};
// 한 장의 상한 (BGRA 400MB). 넘는 쪽은 해상도를 낮춘다. JPEG 은 한 변 65,535px 이 형식의 한계다
inline constexpr double kMaxPageImagePixels = 100e6;
inline constexpr double kMaxPageImageSide = 65000.0;

struct PageImageSize {
  int width = 0;
  int height = 0;
  float scale = 1.0F;    // 72dpi = 1
  bool reduced = false;  // 상한 때문에 고른 해상도보다 낮다
};
[[nodiscard]] PageImageSize page_image_size(engine::PageSize page, int dpi);
[[nodiscard]] QString page_image_suffix(PageImageFormat format);  // "png" | "jpg"
// "문서-p007.png": 자릿수는 전체 쪽 수에 맞춘다. page 는 0 기준
[[nodiscard]] QString page_image_name(const QString& stem, int page, int page_count,
                                      PageImageFormat format);
// 파일에 해상도(pHYs·JFIF)도 적는다. 실패하면 있던 파일은 그대로다 (폴더에 쓸 수 있을 때)
[[nodiscard]] Result<void> write_page_image(QImage image, PageImageFormat format, double dpi,
                                            const QString& path);

class PageImageJob : public QObject {
  Q_OBJECT
 public:
  struct Item {
    int page = 0;  // 0 기준
    engine::PageSize size;
    QString path;
  };
  struct Report {
    QStringList written;
    std::vector<int> failed;   // 그릴 수 없던 쪽 (0 기준)
    std::vector<int> reduced;  // 해상도를 낮춘 쪽
    QString write_error;  // 비어 있지 않으면 파일을 쓰지 못해 거기서 멈췄다
    bool cancelled = false;
  };

  PageImageJob(engine::DocumentHandle handle, UiDispatcher& dispatcher, std::vector<Item> items,
               PageImageOptions options, QObject* parent = nullptr);
  ~PageImageJob() override;  // 신호 없이 취소하고 쓰던 파일이 끝나기를 기다린다

  void start();
  void cancel() { thread_.request_stop(); }
  [[nodiscard]] bool active() const noexcept { return active_; }
  [[nodiscard]] int total() const noexcept { return static_cast<int>(items_.size()); }
  [[nodiscard]] const Report& report() const noexcept { return report_; }  // finished 뒤에 유효

 signals:
  void progress(int done, int total);
  void finished();

 private:
  engine::DocumentHandle handle_;
  UiDispatcher& dispatcher_;
  std::vector<Item> items_;
  PageImageOptions options_;
  Report report_;
  bool active_ = false;
  std::jthread thread_;
};

}  // namespace onpdf::app

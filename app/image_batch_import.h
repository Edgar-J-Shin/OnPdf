#pragma once

// 이미지 파일 여러 개를 디코딩한다 (#349 — 이미지를 새 쪽으로). PDFium 워커도 메인 스레드도 아닌
// 전용 스레드에서 import_image_file 을 차례로 부르고, 진행과 결과를 메인으로 넘긴다. 하나라도
// 실패하면 거기서 멈춘다(전부 아니면 없음). 한 번에 하나만 돈다

#include "image_import.h"
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <thread>
#include <vector>

namespace onpdf::app {

class UiDispatcher;

class ImageBatchImport : public QObject {
  Q_OBJECT
 public:
  // 디코딩한 결과 총량 상한 (BGRA 바이트 + JPEG 바이트) — 넘으면 kInvalidArgument
  static constexpr std::int64_t kMaxBatchBytes = std::int64_t{1} << 30;

  struct Failure {
    QString path;  // 실패한 파일 (총량 초과면 그 파일)
    Error error;
  };
  using Outcome = std::expected<std::vector<ImportedImage>, Failure>;

  explicit ImageBatchImport(UiDispatcher& dispatcher, QObject* parent = nullptr);
  ~ImageBatchImport() override;  // 진행 중이면 멈추라 하고 기다린다 (파일 하나 디코딩 시간)

  // force_pixels[i] 면 그 파일이 JPEG 이어도 픽셀로 디코딩한다 (PDFium 이 넣지 못한 JPEG 재시도).
  // 비어 있으면 모두 false. 이미 돌고 있으면 false
  bool start(const QStringList& paths, std::vector<bool> force_pixels = {});
  // 결과를 버린다 (스레드는 다음 파일 앞에서 멈춘다). finished 는 오지 않는다
  void cancel() noexcept;
  [[nodiscard]] bool active() const noexcept { return active_; }
  // finished 뒤에 한 번: 결과를 꺼낸다 (Result 는 신호 인자로 쓸 수 없다 — StructureJob 과 같음)
  [[nodiscard]] Outcome take_outcome();

 signals:
  void progress(int done, int total);  // 파일 하나를 끝낼 때마다
  void finished();

 private:
  UiDispatcher& dispatcher_;
  struct Worker {
    std::jthread thread;
    std::shared_ptr<std::atomic<bool>> done;  // 스레드 함수가 끝났다 (join 이 즉시 돌아온다)
  };
  // 이전 작업: 끝난 것은 다음 start 가 join 하고, 취소돼 아직 도는 것은 소멸 때 기다린다
  std::vector<Worker> retired_;
  std::jthread thread_;
  std::shared_ptr<std::atomic<bool>> done_;
  std::shared_ptr<std::atomic<bool>> stop_;  // 지금 작업의 멈춤 표시 (스레드와 공유)
  bool active_ = false;
  int generation_ = 0;
  Outcome outcome_ = std::unexpected(Failure{{}, Error{ErrorCode::kInvalidState, "not run"}});
};

}  // namespace onpdf::app

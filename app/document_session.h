#pragma once

// 문서 하나의 비동기 수명을 관리한다. 위젯을 모른다.
// 모든 메서드와 시그널은 메인 스레드에서만 쓴다. 워커 콜백은 UiDispatcher 를 거쳐 돌아온다.

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/render_process.h"

#include "ui_dispatcher.h"
#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <memory>
#include <vector>

namespace onpdf::app {

class DocumentSession : public QObject {
  Q_OBJECT
 public:
  DocumentSession(engine::PdfiumWorker& worker, UiDispatcher& dispatcher,
                  QObject* parent = nullptr);
  ~DocumentSession() override;

  // 열기를 워커에 맡긴다. 이전 열기 요청의 결과는 무시된다. 성공하면 기존 문서를 닫고 교체한다.
  // 입력한 암호는 SASLprep 결과 → NFC 원문 순으로 시도한다 (password_candidates, #204)
  void open(const QString& path, const QString& password = {});
  // file 의 내용을 path 의 문서로 연다 (#379 복구): 신호와 path() 는 모두 path 다. 암호 없는 문서만
  void open_copy(const QString& file, const QString& path);
  // page_index 를 scale(포인트당 픽셀) 로 렌더한다. 대기 중인 이전 렌더는 취소된다.
  void render_page(int page_index, float scale, qreal device_pixel_ratio);
  void close();
  // 다른 이름으로 저장한 뒤: 열린 문서는 그대로, 경로만 바꾼다
  void set_path(const QString& path) { path_ = path; }
  // 보안을 바꿔 저장한 뒤 (#181): 디스크 파일을 다시 읽을 암호 (메모리 안 문서는 원래 암호 그대로)
  void set_password(const QString& password) { password_ = password; }
  // 렌더 자식 프로세스 (#137): 있으면 열기 성공 때 핸들에 붙여 타일·썸네일·인쇄 렌더가 그쪽으로
  // 간다. nullptr 이면 워커 렌더. 이벤트는 메인 스레드 신호로
  void set_render_process(std::shared_ptr<engine::RenderProcess> process);
  [[nodiscard]] const std::shared_ptr<engine::RenderProcess>& render_process() const noexcept {
    return render_process_;
  }
  // 오래 안 본 탭 (#485): 이벤트를 끊고 쥔 자식과 핸들에 붙은 자식을 떼어 돌려준다(없으면 빈 목록 —
  // 둘은 보통 같고, 다시 열기 직전에 새 자식을 준비했으면 다르다). 이후 렌더는 워커. 받은 쪽이 지운다
  // (engine::RenderProcessReaper — 소멸은 막힐 수 있다)
  [[nodiscard]] std::vector<std::shared_ptr<engine::RenderProcess>> release_render_process();
  // 탭으로 돌아왔다 (#485): 새 자식을 쥐고(이벤트 연결) 열린 문서에 다시 붙인다 — 편집한 문서는
  // 지금 바이트로 연다. 문서가 없으면 다음 열기가 붙인다
  void reattach_render_process(std::shared_ptr<engine::RenderProcess> process);

  [[nodiscard]] bool has_document() const noexcept { return handle_.valid(); }
  [[nodiscard]] const engine::DocumentHandle& handle() const noexcept { return handle_; }
  [[nodiscard]] const engine::DocumentInfo& info() const { return handle_.info(); }
  [[nodiscard]] QString path() const { return path_; }
  [[nodiscard]] QString password() const {
    return password_;
  }  // 열 때 쓴 암호 (분할 등 디스크 파일을 다시 읽는 작업용)

 signals:
  void opened(const QString& path, int page_count);
  void password_required(const QString& path);
  void open_failed(const QString& path, const QString& message);
  void page_rendered(int page_index, const QImage& image, int elapsed_ms);
  void render_failed(int page_index, const QString& message);
  void render_process_restarted(int page, const QString& reason);  // (#137) 자식 재시작
  void render_process_unavailable(const QString& reason);  // (#137) 띄울 수 없음 → 워커 폴백

 private:
  // candidates[index] 로 연다. 암호가 틀리고 다음 후보가 있으면 그것으로 다시, 없으면
  // password_required
  // 읽는 파일은 file, 알리는 경로는 path (보통 같다)
  void try_open(const QString& file, const QString& path, const QStringList& candidates, int index);
  // 다시 열기가 실패해 지금 문서가 남았다: 열기 전에 바꾼 자식을 그 문서에 붙인다 (#485 리뷰 W1)
  void resume_render_process();

  engine::PdfiumWorker& worker_;
  UiDispatcher& dispatcher_;
  engine::DocumentHandle handle_;
  QString path_;
  QString password_;
  std::uint64_t open_generation_ = 0;
  std::uint64_t render_generation_ = 0;
  engine::TaskHandle pending_open_;
  engine::TaskHandle pending_render_;
  std::shared_ptr<engine::RenderProcess> render_process_;
};

}  // namespace onpdf::app

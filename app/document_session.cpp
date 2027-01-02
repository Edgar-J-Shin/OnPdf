#include "document_session.h"

#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/platform/path.h"

#include "password_prep.h"
#include "qt_image.h"
#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <utility>

namespace onpdf::app {

namespace {

QString error_text(const onpdf::Error& e) {
  // core 메시지가 이미 코드 설명으로 시작하면("file not found: ...") 접두어를 겹치지 않는다
  const std::string code = onpdf::to_string(e.code);
  if (e.message.starts_with(code)) return QString::fromStdString(e.message);
  return QString::fromStdString(code + ": " + e.message);
}

}  // namespace

DocumentSession::DocumentSession(engine::PdfiumWorker& worker, UiDispatcher& dispatcher,
                                 QObject* parent)
    : QObject(parent), worker_(worker), dispatcher_(dispatcher) {}

DocumentSession::~DocumentSession() {
  pending_open_.cancel();
  pending_render_.cancel();
  handle_.close();
}

void DocumentSession::open(const QString& path, const QString& password) {
  try_open(path, path, password_candidates(password), 0);
}

void DocumentSession::open_copy(const QString& file, const QString& path) {
  try_open(file, path, password_candidates({}), 0);
}

void DocumentSession::try_open(const QString& file, const QString& path,
                               const QStringList& candidates, int index) {
  const QString password = candidates.at(index);
  pending_open_.cancel();
  const std::uint64_t gen = ++open_generation_;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<DocumentSession> self(this);

  pending_open_ = engine::DocumentHandle::open(
      worker_, onpdf::path_from_utf8(file.toUtf8().toStdString()), password.toStdString(),
      engine::Priority::kHigh,
      // 워커 스레드: 결과를 메인 스레드로 넘기기만 한다.
      [dispatcher, self, gen, file, path, password, candidates,
       index](onpdf::Result<engine::DocumentHandle> result) {
        auto shared = std::make_shared<onpdf::Result<engine::DocumentHandle>>(std::move(result));
        dispatcher->post_to(
            self, [gen, file, path, password, candidates, index, shared](DocumentSession* s) {
              if (gen != s->open_generation_) return;  // 늦게 도착한 이전 요청
              onpdf::Result<engine::DocumentHandle>& r = *shared;
              if (r) {
                // 이전 문서의 렌더가 실행 중이었다면 그 결과는 세대 불일치로 버려진다
                s->pending_render_.cancel();
                ++s->render_generation_;
                s->handle_.close();
                s->handle_ = std::move(*r);
                s->path_ = path;
                s->password_ = password;
                if (s->render_process_) {  // 렌더는 자식 프로세스로 (#137)
                  s->handle_.attach_render_process(
                      s->render_process_, onpdf::path_from_utf8(file.toUtf8().toStdString()),
                      password.toStdString());
                }
                emit s->opened(path, s->handle_.info().page_count);
                return;
              }
              switch (r.error().code) {
                case onpdf::ErrorCode::kPasswordRequired:
                  if (index + 1 < candidates.size()) {  // 다음 후보(원문)로 한 번 더 (#204)
                    s->try_open(file, path, candidates, index + 1);
                    break;
                  }
                  s->resume_render_process();
                  emit s->password_required(path);
                  break;
                case onpdf::ErrorCode::kCancelled:
                  break;
                default:
                  s->resume_render_process();
                  emit s->open_failed(path, error_text(r.error()));
                  break;
              }
            });
      });
}

void DocumentSession::resume_render_process() {
  // 이미 붙어 있으면(자식을 바꾸지 않은 다시 열기) 핸들이 그대로 둔다
  if (handle_.valid() && render_process_) handle_.reattach_render_process(render_process_);
}

void DocumentSession::render_page(int page_index, float scale, qreal device_pixel_ratio) {
  if (!handle_.valid() || !(scale > 0.0f)) return;
  pending_render_.cancel();
  const std::uint64_t gen = ++render_generation_;
  const auto started = std::chrono::steady_clock::now();
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<DocumentSession> self(this);

  engine::RenderOptions options;
  options.scale = scale;
  pending_render_ = handle_.render_page(
      page_index, options, engine::Priority::kHigh,
      // 워커 스레드
      [dispatcher, self, gen, page_index, device_pixel_ratio,
       started](onpdf::Result<onpdf::Bitmap> result) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        auto shared = std::make_shared<onpdf::Result<onpdf::Bitmap>>(std::move(result));
        dispatcher->post_to(
            self, [gen, page_index, device_pixel_ratio, elapsed, shared](DocumentSession* s) {
              if (gen != s->render_generation_) return;  // 취소되었거나 더 새 요청이 있음
              onpdf::Result<onpdf::Bitmap>& r = *shared;
              if (!r) {
                if (r.error().code != onpdf::ErrorCode::kCancelled) {
                  emit s->render_failed(page_index, error_text(r.error()));
                }
                return;
              }
              emit s->page_rendered(page_index, to_qimage(std::move(*r), device_pixel_ratio),
                                    static_cast<int>(elapsed.count()));
            });
      });
}

void DocumentSession::close() {
  pending_open_.cancel();
  pending_render_.cancel();
  ++open_generation_;
  ++render_generation_;
  handle_.close();
  handle_ = engine::DocumentHandle{};
  path_.clear();
  password_.clear();
}

std::vector<std::shared_ptr<engine::RenderProcess>> DocumentSession::release_render_process() {
  std::vector<std::shared_ptr<engine::RenderProcess>> released;
  for (auto process : {std::exchange(render_process_, nullptr),
                       handle_.valid() ? handle_.detach_render_process() : nullptr}) {
    if (!process || std::ranges::find(released, process) != released.end()) continue;
    // 콜백을 먼저 끊어 지울 때(도는 요청 kill)의 재시작 이벤트가 안내로 나가지 않게 한다
    process->set_on_event(nullptr);
    released.push_back(std::move(process));
  }
  return released;
}

void DocumentSession::reattach_render_process(std::shared_ptr<engine::RenderProcess> process) {
  set_render_process(process);
  if (process && handle_.valid()) handle_.reattach_render_process(std::move(process));
}

void DocumentSession::set_render_process(std::shared_ptr<engine::RenderProcess> process) {
  render_process_ = std::move(process);
  if (!render_process_) return;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<DocumentSession> self(this);
  // 클라이언트 스레드에서 온다 → 메인으로
  render_process_->set_on_event([dispatcher, self](const engine::RenderProcess::Event& event) {
    const engine::RenderProcess::Event copy = event;
    dispatcher->post_to(self, [copy](DocumentSession* s) {
      const QString reason = QString::fromStdString(copy.reason);
      switch (copy.kind) {
        case engine::RenderProcess::Event::Kind::kRestarted:
          emit s->render_process_restarted(copy.page, reason);
          break;
        case engine::RenderProcess::Event::Kind::kRefused:
          break;  // 쪽 거부는 타일 결과(kRenderRefused)로 뷰에 전달된다
        case engine::RenderProcess::Event::Kind::kSpawnFailed:
          emit s->render_process_unavailable(reason);
          break;
      }
    });
  });
}

}  // namespace onpdf::app

#include "onpdf/core/engine/document_handle.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/render_process.h"

#include "pdfium_worker_impl.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <exception>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>

namespace onpdf::engine {

struct DocumentHandle::State {
  std::weak_ptr<PdfiumWorkerImpl> worker;  // 워커가 먼저 소멸하면 lock 이 실패한다
  DocumentId id = 0;
  DocumentInfo info;
  std::atomic<bool> closed{false};
  // 렌더 자식 프로세스 (#137). 메인(렌더 호출·붙이기·떼기)과 워커(재동기화·다시 붙이기)가 함께
  // 보므로 render_mutex 아래서만 읽고 쓴다 (#485). 다른 곳은 render_process() 사본을 쓴다
  mutable std::mutex render_mutex;
  std::shared_ptr<RenderProcess> render;
  std::uint64_t render_epoch = 0;  // 붙이고 뗄 때마다 +1 — 늦은 재동기화가 다른 자식에 가지 않게
  std::filesystem::path render_path;  // attach 때의 파일·암호 (다시 붙일 때 경로로 열기)
  std::string render_password;
  std::atomic<bool> render_fallback{false};
  // 연 뒤 메모리 문서가 디스크 파일과 달라졌다(내용 편집·보안 저장) — 다시 붙일 때 바이트로 (#485)
  std::atomic<bool> bytes_dirty{false};

  std::shared_ptr<RenderProcess> render_process(std::uint64_t* epoch = nullptr) const {
    std::lock_guard lock(render_mutex);
    if (epoch) *epoch = render_epoch;
    return render;
  }
  // 붙인 자식이 그대로일 때만 (그 사이 떼거나 다시 붙였으면 nullptr)
  std::shared_ptr<RenderProcess> render_process_at(std::uint64_t epoch) const {
    std::lock_guard lock(render_mutex);
    return render_epoch == epoch ? render : nullptr;
  }
  // 자식으로 그릴 수 있나. 자식을 쓸 수 없게 됐으면 워커 렌더로 고정한다
  bool usable(const std::shared_ptr<RenderProcess>& process) noexcept {
    if (!process || closed.load(std::memory_order_relaxed)) return false;
    if (render_fallback.load()) return false;
    if (process->unavailable()) {
      render_fallback.store(true);
      return false;
    }
    return true;
  }

  // 워커에 해제를 맡긴다.
  //  - 워커가 멈췄으면 post 가 cancelled=true 로 inline 호출하고, 워커 쪽 documents 는 이미
  //  비워졌다.
  //  - 워커가 소멸했으면 lock 이 실패하므로 아무것도 하지 않는다.
  void request_close() noexcept {
    if (closed.exchange(true)) return;
    if (auto process = render_process()) process->close();  // 자식의 문서도 닫는다 (큐에만)
    std::shared_ptr<PdfiumWorkerImpl> w = worker.lock();
    if (!w) return;
    const DocumentId doc_id = id;
    try {
      w->post(
          [w, doc_id](bool cancelled) {
            if (!cancelled && w->is_worker_thread()) w->unregister_document(doc_id);
          },
          Priority::kHigh, TaskKind::kOther, -1);
    } catch (...) {
      // 할당 실패 등. 워커 종료 시 documents.clear() 가 어차피 해제한다.
    }
  }
};

// DocumentHandle / PdfiumWorker 의 private 멤버에 접근하는 구현 전용 헬퍼.
struct DocumentHandleAccess {
  using State = DocumentHandle::State;

  static std::shared_ptr<PdfiumWorkerImpl> impl_of(PdfiumWorker& worker) { return worker.impl_; }

  template <class T, class Fn>
  static TaskHandle post_document_task(const DocumentHandle& handle, Priority priority,
                                       TaskKind kind, int page, Fn fn,
                                       std::function<void(Result<T>)> on_done);
  template <class T>
  static std::future<Result<T>> to_future(
      std::function<TaskHandle(std::function<void(Result<T>)>)> start);

  // 워커 스레드에서 실행: 문서를 열고 등록한 뒤 핸들을 만든다. 예외는 submit 이 잡는다.
  template <class Opener>
  static Result<DocumentHandle> open_on_worker(const std::shared_ptr<PdfiumWorkerImpl>& impl,
                                               Opener& opener) {
    Result<PdfiumDocument> doc = opener();
    if (!doc) return std::unexpected(doc.error());

    DocumentInfo info;
    info.page_count = doc->page_count();
    info.page_sizes.reserve(static_cast<std::size_t>(std::max(0, info.page_count)));
    for (int i = 0; i < info.page_count; ++i) {
      auto size = doc->page_size(i);
      if (!size) return std::unexpected(size.error());
      info.page_sizes.push_back(*size);
    }
    // 인쇄 정보는 부가 정보: 실패해도 열기는 성공시키고 기본값(인쇄 허용)을 쓴다
    if (auto print = doc->print_preferences()) info.print = std::move(*print);
    info.permissions = doc->edit_permissions();
    info.signature_count = doc->signature_count();
    info.form_type = doc->form_type();
    info.hazards = doc->render_hazards();   // 열 때 한 번 검사 (#121)
    info.security = doc->security_info();   // (#181) 문서 보안 대화상자·권한 암호 안내
    info.qpdf_health = doc->qpdf_health();  // (#281) 서명 판정의 같은 파싱 — 복구 저장 안내
    info.qpdf_warnings = doc->qpdf_warnings();
    info.metadata = doc->metadata();        // (#334) 부가 정보: 실패한 값은 비어 있다
    info.reply_block = doc->reply_block();  // (#389) 서명·qpdf 판정은 이미 캐시 — 추가 비용 없음

    std::shared_ptr<State> state(new State(), [](State* s) {
      s->request_close();
      delete s;
    });
    state->worker = impl;
    state->info = std::move(info);
    state->id = impl->register_document(std::make_unique<PdfiumDocument>(std::move(*doc)));
    return DocumentHandle(std::move(state));
  }

  // 열기 작업을 워커에 넣고 on_done 을 정확히 한 번 호출한다 (취소·예외 포함).
  template <class Opener>
  static TaskHandle open_with_callback(PdfiumWorker& worker, Opener opener, Priority priority,
                                       DocumentHandle::OpenCallback on_done) {
    assert(on_done && "open 콜백은 비어 있을 수 없다");
    std::shared_ptr<PdfiumWorkerImpl> impl = impl_of(worker);
    return impl->post(
        [impl, opener = std::move(opener), on_done = std::move(on_done)](bool cancelled) mutable {
          Result<DocumentHandle> result = make_error(ErrorCode::kUnknown, "unreachable");
          try {
            if (cancelled) {
              result = make_error(ErrorCode::kCancelled, "open cancelled");
            } else {
              result = open_on_worker(impl, opener);
            }
          } catch (const std::exception& e) {
            result = make_error(ErrorCode::kUnknown, std::string("open threw: ") + e.what());
          } catch (...) {
            result = make_error(ErrorCode::kUnknown, "open threw unknown exception");
          }
          on_done(std::move(result));  // 정확히 한 번
        },
        priority, TaskKind::kOpen, -1);
  }

  template <class Opener>
  static std::future<Result<DocumentHandle>> open_async(PdfiumWorker& worker, Opener opener,
                                                        Priority priority) {
    auto promise = std::make_shared<std::promise<Result<DocumentHandle>>>();
    auto future = promise->get_future();
    open_with_callback(worker, std::move(opener), priority,
                       [promise](Result<DocumentHandle> r) { promise->set_value(std::move(r)); });
    return future;
  }
};

TaskHandle DocumentHandle::open(PdfiumWorker& worker, std::filesystem::path path,
                                std::string password, Priority priority, OpenCallback on_done) {
  return DocumentHandleAccess::open_with_callback(
      worker,
      [path = std::move(path), password = std::move(password)]() {
        return PdfiumDocument::open(path, password);
      },
      priority, std::move(on_done));
}

TaskHandle DocumentHandle::open_from_memory(PdfiumWorker& worker, std::vector<std::uint8_t> data,
                                            std::string password, Priority priority,
                                            OpenCallback on_done) {
  return DocumentHandleAccess::open_with_callback(
      worker,
      [data = std::move(data), password = std::move(password)]() mutable {
        return PdfiumDocument::open_from_memory(std::move(data), password);
      },
      priority, std::move(on_done));
}

std::future<Result<DocumentHandle>> DocumentHandle::open(PdfiumWorker& worker,
                                                         std::filesystem::path path,
                                                         std::string password, Priority priority) {
  return DocumentHandleAccess::open_async(
      worker,
      [path = std::move(path), password = std::move(password)]() {
        return PdfiumDocument::open(path, password);
      },
      priority);
}

std::future<Result<DocumentHandle>> DocumentHandle::open_from_memory(PdfiumWorker& worker,
                                                                     std::vector<std::uint8_t> data,
                                                                     std::string password,
                                                                     Priority priority) {
  return DocumentHandleAccess::open_async(
      worker,
      [data = std::move(data), password = std::move(password)]() mutable {
        return PdfiumDocument::open_from_memory(std::move(data), password);
      },
      priority);
}

bool DocumentHandle::valid() const noexcept {
  return state_ && !state_->closed.load(std::memory_order_relaxed);
}

DocumentId DocumentHandle::id() const noexcept {
  return state_ ? state_->id : 0;
}

const DocumentInfo& DocumentHandle::info() const {
  static const DocumentInfo kEmpty;
  return state_ ? state_->info : kEmpty;
}

// 문서 작업을 워커에 넣고 콜백을 정확히 한 번 부른다. fn(doc) 는 워커 스레드에서 실행된다.
template <class T, class Fn>
TaskHandle DocumentHandleAccess::post_document_task(const DocumentHandle& handle, Priority priority,
                                                    TaskKind kind, int page, Fn fn,
                                                    std::function<void(Result<T>)> on_done) {
  assert(on_done && "콜백은 비어 있을 수 없다");
  const std::shared_ptr<DocumentHandle::State>& state_ref = handle.state_;
  if (!state_ref) {
    on_done(make_error(ErrorCode::kInvalidState, "empty document handle"));
    return TaskHandle{};
  }
  std::shared_ptr<PdfiumWorkerImpl> impl = state_ref->worker.lock();
  if (!impl) {
    on_done(make_error(ErrorCode::kInvalidState, "worker destroyed"));
    return TaskHandle{};
  }
  std::shared_ptr<DocumentHandle::State> state = state_ref;
  return impl->post(
      [impl, state, fn = std::move(fn), on_done = std::move(on_done)](bool cancelled) mutable {
        Result<T> result = make_error(ErrorCode::kUnknown, "unreachable");
        try {
          if (cancelled) {
            result = make_error(ErrorCode::kCancelled, "task cancelled");
          } else if (state->closed.load(std::memory_order_relaxed)) {
            result = make_error(ErrorCode::kInvalidState, "document closed");
          } else if (PdfiumDocument* doc = impl->find_document(state->id); doc == nullptr) {
            result = make_error(ErrorCode::kInvalidState, "document not registered");
          } else {
            doc->allow_read_page();  // 앞 작업은 끝났다 (#471)
            result = fn(*doc);
          }
        } catch (const std::exception& e) {
          result = make_error(ErrorCode::kUnknown, std::string("task threw: ") + e.what());
        } catch (...) {
          result = make_error(ErrorCode::kUnknown, "task threw unknown exception");
        }
        on_done(std::move(result));  // 정확히 한 번
      },
      priority, kind, page, state->id);  // 멈춤 감시가 문서를 안다 (#484)
}

template <class T>
std::future<Result<T>> DocumentHandleAccess::to_future(
    std::function<TaskHandle(std::function<void(Result<T>)>)> start) {
  auto promise = std::make_shared<std::promise<Result<T>>>();
  auto future = promise->get_future();
  start([promise](Result<T> r) { promise->set_value(std::move(r)); });
  return future;
}

TaskHandle DocumentHandle::render_page(int page_index, const RenderOptions& options,
                                       Priority priority,
                                       std::function<void(Result<Bitmap>)> on_done) const {
  RenderOptions opts = options;
  opts.hide_replies = true;  // 앱은 Acrobat 처럼 답글을 쪽에 그리지 않는다 (#417)
  if (auto process = state_ ? state_->render_process() : nullptr; state_ && state_->usable(process))
    return process->render_page(page_index, opts, priority, std::move(on_done));
  return DocumentHandleAccess::post_document_task<Bitmap>(
      *this, priority, TaskKind::kRender, page_index,
      [page_index, opts](PdfiumDocument& doc) { return doc.render_page(page_index, opts); },
      std::move(on_done));
}

std::future<Result<Bitmap>> DocumentHandle::render_page(int page_index,
                                                        const RenderOptions& options,
                                                        Priority priority) const {
  return DocumentHandleAccess::to_future<Bitmap>([=, this](std::function<void(Result<Bitmap>)> cb) {
    return render_page(page_index, options, priority, std::move(cb));
  });
}

TaskHandle DocumentHandle::render_region(int page_index, const RenderOptions& options,
                                         const Rect& region_px, Priority priority,
                                         std::function<void(Result<Bitmap>)> on_done) const {
  RenderOptions opts = options;
  opts.hide_replies = true;  // 앱은 Acrobat 처럼 답글을 쪽에 그리지 않는다 (#417)
  if (auto process = state_ ? state_->render_process() : nullptr; state_ && state_->usable(process))
    return process->render_region(page_index, opts, region_px, priority, std::move(on_done));
  return DocumentHandleAccess::post_document_task<Bitmap>(
      *this, priority, TaskKind::kRender, page_index,
      [page_index, opts, region_px](PdfiumDocument& doc) {
        return doc.render_region(page_index, opts, region_px);
      },
      std::move(on_done));
}

std::future<Result<Bitmap>> DocumentHandle::render_region(int page_index,
                                                          const RenderOptions& options,
                                                          const Rect& region_px,
                                                          Priority priority) const {
  return DocumentHandleAccess::to_future<Bitmap>([=, this](std::function<void(Result<Bitmap>)> cb) {
    return render_region(page_index, options, region_px, priority, std::move(cb));
  });
}

TaskHandle DocumentHandle::load_annotations(
    int page_index, Priority priority,
    std::function<void(Result<std::vector<AnnotationInfo>>)> on_done, bool with_text) const {
  return DocumentHandleAccess::post_document_task<std::vector<AnnotationInfo>>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index, with_text](PdfiumDocument& doc) {
        return doc.annotations(page_index, with_text);
      },
      std::move(on_done));
}

std::future<Result<std::vector<AnnotationInfo>>> DocumentHandle::load_annotations(
    int page_index, Priority priority, bool with_text) const {
  return DocumentHandleAccess::to_future<std::vector<AnnotationInfo>>(
      [=, this](std::function<void(Result<std::vector<AnnotationInfo>>)> cb) {
        return load_annotations(page_index, priority, std::move(cb), with_text);
      });
}

TaskHandle DocumentHandle::load_page_decorations(
    Priority priority, std::function<void(Result<PageDecorationsInfo>)> on_done,
    int preferred_page) const {
  return DocumentHandleAccess::post_document_task<PageDecorationsInfo>(
      *this, priority, TaskKind::kQuery, -1,
      [preferred_page](PdfiumDocument& doc) -> Result<PageDecorationsInfo> {
        PageDecorationsInfo info;
        // 원하는 쪽 묶음의 설정이 먼저 (#268), 없으면 앞쪽부터 첫 설정에서 멈춘다 (#264)
        // 한 쪽의 설정은 마지막 것 — 가장 최근 적용 (이미지 유지(#268)로 남은 객체는 앞에 있다)
        const auto newest = [](const std::vector<DecorationObjectInfo>& objects) {
          for (auto it = objects.rbegin(); it != objects.rend(); ++it)
            if (!it->config.empty()) return it->config;
          return std::string();
        };
        if (preferred_page >= 0 && preferred_page < doc.page_count()) {
          auto objects = doc.page_decorations(preferred_page);
          if (!objects) return std::unexpected(objects.error());
          if (std::string config = newest(*objects); !config.empty()) {
            info.config = std::move(config);
            info.pages = 1;
            return info;
          }
        }
        for (int page = 0; page < doc.page_count(); ++page) {
          auto objects = doc.page_decorations(page);
          if (!objects) return std::unexpected(objects.error());
          if (objects->empty()) continue;
          ++info.pages;
          if (std::string config = newest(*objects); !config.empty()) {
            info.config = std::move(config);
            return info;  // 설정을 찾았다 — 나머지 쪽은 훑지 않는다 (#264)
          }
        }
        return info;
      },
      std::move(on_done));
}

std::future<Result<PageDecorationsInfo>> DocumentHandle::load_page_decorations(
    Priority priority, int preferred_page) const {
  return DocumentHandleAccess::to_future<PageDecorationsInfo>(
      [=, this](std::function<void(Result<PageDecorationsInfo>)> cb) {
        return load_page_decorations(priority, std::move(cb), preferred_page);
      });
}

TaskHandle DocumentHandle::load_text_objects(
    int page_index, Priority priority,
    std::function<void(Result<std::vector<TextObjectInfo>>)> on_done) const {
  return DocumentHandleAccess::post_document_task<std::vector<TextObjectInfo>>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.text_objects(page_index); },
      std::move(on_done));
}

std::future<Result<std::vector<TextObjectInfo>>> DocumentHandle::load_text_objects(
    int page_index, Priority priority) const {
  return DocumentHandleAccess::to_future<std::vector<TextObjectInfo>>(
      [=, this](std::function<void(Result<std::vector<TextObjectInfo>>)> cb) {
        return load_text_objects(page_index, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::load_text_lines(
    int page_index, Priority priority,
    std::function<void(Result<std::vector<TextLineInfo>>)> on_done) const {
  return DocumentHandleAccess::post_document_task<std::vector<TextLineInfo>>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.text_lines(page_index); }, std::move(on_done));
}

std::future<Result<std::vector<TextLineInfo>>> DocumentHandle::load_text_lines(
    int page_index, Priority priority) const {
  return DocumentHandleAccess::to_future<std::vector<TextLineInfo>>(
      [=, this](std::function<void(Result<std::vector<TextLineInfo>>)> cb) {
        return load_text_lines(page_index, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::warm_page_edit(int page_index, Priority priority) const {
  return DocumentHandleAccess::post_document_task<void>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.warm_page_edit(page_index); },
      [](Result<void>) {});
}

TaskHandle DocumentHandle::load_glyph_tables(
    int page_index, std::string id, std::vector<std::string> run_chars, Priority priority,
    std::function<void(Result<GlyphTables>)> on_done) const {
  return DocumentHandleAccess::post_document_task<GlyphTables>(
      *this, priority, TaskKind::kQuery, page_index,
      [page_index, id = std::move(id),
       run_chars = std::move(run_chars)](PdfiumDocument& doc) -> Result<GlyphTables> {
        return doc.run_glyph_tables(page_index, id, run_chars);  // 쪽 분석 한 번
      },
      std::move(on_done));
}

TaskHandle DocumentHandle::load_text_paragraph(
    int page_index, std::string id, Priority priority,
    std::function<void(Result<TextParagraphInfo>)> on_done) const {
  return DocumentHandleAccess::post_document_task<TextParagraphInfo>(
      *this, priority, TaskKind::kQuery, page_index,
      [page_index, id = std::move(id)](PdfiumDocument& doc) {
        return doc.text_paragraph(page_index, id);
      },
      std::move(on_done));
}

TaskHandle DocumentHandle::load_page_ids(
    Priority priority, std::function<void(Result<std::vector<std::uint64_t>>)> on_done) const {
  return DocumentHandleAccess::post_document_task<std::vector<std::uint64_t>>(
      *this, priority, TaskKind::kQuery, -1,
      [](PdfiumDocument& doc) -> Result<std::vector<std::uint64_t>> { return doc.page_ids(); },
      std::move(on_done));
}

TaskHandle DocumentHandle::load_page_objects(
    int page_index, Priority priority,
    std::function<void(Result<std::vector<PageObjectInfo>>)> on_done) const {
  return DocumentHandleAccess::post_document_task<std::vector<PageObjectInfo>>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.page_objects(page_index); },
      std::move(on_done));
}

TaskHandle DocumentHandle::load_form_widgets(
    int page_index, Priority priority,
    std::function<void(Result<std::vector<FormWidgetInfo>>)> on_done) const {
  return DocumentHandleAccess::post_document_task<std::vector<FormWidgetInfo>>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.form_widgets(page_index); },
      std::move(on_done));
}

TaskHandle DocumentHandle::load_text(
    int page_index, Priority priority,
    std::function<void(Result<view::PageTextIndex>)> on_done) const {
  return DocumentHandleAccess::post_document_task<view::PageTextIndex>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index](PdfiumDocument& doc) { return doc.load_text(page_index); }, std::move(on_done));
}

std::future<Result<view::PageTextIndex>> DocumentHandle::load_text(int page_index,
                                                                   Priority priority) const {
  return DocumentHandleAccess::to_future<view::PageTextIndex>(
      [=, this](std::function<void(Result<view::PageTextIndex>)> cb) {
        return load_text(page_index, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::search_page(
    int page_index, std::string query, view::SearchOptions options, Priority priority,
    std::function<void(Result<view::PageSearchResult>)> on_done) const {
  return DocumentHandleAccess::post_document_task<view::PageSearchResult>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index, query = std::move(query), options](PdfiumDocument& doc) {
        return doc.search_page(page_index, query, options);
      },
      std::move(on_done));
}

std::future<Result<view::PageSearchResult>> DocumentHandle::search_page(int page_index,
                                                                        std::string query,
                                                                        view::SearchOptions options,
                                                                        Priority priority) const {
  return DocumentHandleAccess::to_future<view::PageSearchResult>(
      [=, this](std::function<void(Result<view::PageSearchResult>)> cb) {
        return search_page(page_index, query, options, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::load_outline(Priority priority,
                                        std::function<void(Result<view::Outline>)> on_done) const {
  return DocumentHandleAccess::post_document_task<view::Outline>(
      *this, priority, TaskKind::kQuery, -1, [](PdfiumDocument& doc) { return doc.load_outline(); },
      std::move(on_done));
}

std::future<Result<view::Outline>> DocumentHandle::load_outline(Priority priority) const {
  return DocumentHandleAccess::to_future<view::Outline>(
      [=, this](std::function<void(Result<view::Outline>)> cb) {
        return load_outline(priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::resolve_location(int page_index, Point user_pt, Priority priority,
                                            std::function<void(Result<Point>)> on_done) const {
  return DocumentHandleAccess::post_document_task<Point>(
      *this, priority, TaskKind::kQuery, -1,
      [page_index, user_pt](PdfiumDocument& doc) {
        return doc.resolve_location(page_index, user_pt);
      },
      std::move(on_done));
}

std::future<Result<Point>> DocumentHandle::resolve_location(int page_index, Point user_pt,
                                                            Priority priority) const {
  return DocumentHandleAccess::to_future<Point>([=, this](std::function<void(Result<Point>)> cb) {
    return resolve_location(page_index, user_pt, priority, std::move(cb));
  });
}

TaskHandle DocumentHandle::preview_redaction(
    std::vector<RedactionMark> marks, RedactionOptions options, Priority priority,
    std::function<void(Result<RedactionPreview>)> on_done) const {
  return DocumentHandleAccess::post_document_task<RedactionPreview>(
      *this, priority, TaskKind::kQuery, -1,
      [marks = std::move(marks), options](PdfiumDocument& doc) {
        return doc.preview_redaction(marks, options);
      },
      std::move(on_done));
}

std::future<Result<RedactionPreview>> DocumentHandle::preview_redaction(
    std::vector<RedactionMark> marks, RedactionOptions options, Priority priority) const {
  return DocumentHandleAccess::to_future<RedactionPreview>(
      [marks = std::move(marks), options, priority,
       this](std::function<void(Result<RedactionPreview>)> cb) {
        return preview_redaction(marks, options, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::extract_image(int page_index, std::string id, Priority priority,
                                         std::function<void(Result<ImageSource>)> on_done) const {
  return DocumentHandleAccess::post_document_task<ImageSource>(
      *this, priority, TaskKind::kQuery, page_index,
      [page_index, id = std::move(id)](PdfiumDocument& doc) {
        return doc.extract_image(page_index, id);
      },
      std::move(on_done));
}

std::future<Result<ImageSource>> DocumentHandle::extract_image(int page_index, std::string id,
                                                               Priority priority) const {
  return DocumentHandleAccess::to_future<ImageSource>(
      [page_index, id = std::move(id), priority,
       this](std::function<void(Result<ImageSource>)> cb) {
        return extract_image(page_index, id, priority, std::move(cb));
      });
}

TaskHandle DocumentHandle::modify(std::function<Result<ChangeSet>(EditableDocument&)> edit,
                                  std::function<void(Result<ChangeSet>)> on_done) const {
  return DocumentHandleAccess::post_document_task<ChangeSet>(
      *this, Priority::kHigh, TaskKind::kModify, -1,
      [edit = std::move(edit)](PdfiumDocument& doc) { return edit(doc); }, std::move(on_done));
}

std::future<Result<ChangeSet>> DocumentHandle::modify(
    std::function<Result<ChangeSet>(EditableDocument&)> edit) const {
  return DocumentHandleAccess::to_future<ChangeSet>(
      [edit = std::move(edit), this](std::function<void(Result<ChangeSet>)> cb) {
        return modify(edit, std::move(cb));
      });
}

TaskHandle DocumentHandle::save(std::filesystem::path target, SaveOptions options,
                                std::function<void(Result<SaveResult>)> on_done) const {
  if (info().signature_count > 0) options.incremental = true;  // 서명 보존
  std::weak_ptr<State> weak = state_;
  return DocumentHandleAccess::post_document_task<SaveResult>(
      *this, Priority::kNormal, TaskKind::kSave, -1,
      [target = std::move(target), options = std::move(options), weak](PdfiumDocument& doc) {
        auto saved = save_document_safely(doc, target, options);
        // 보안을 바꿔 저장했다 (#181): 디스크 파일은 이제 새 암호다. 렌더 자식이 아직 경로 기반이면
        // 재시작 때 디스크를 원래 암호로 열다 실패하므로 지금 바이트(원래 암호화, 같은 내용)를
        // 넘긴다. 떼어 둔 자식을 다시 붙일 때도 경로로 열지 않는다 (#485)
        if (saved && saved->security_changed) {
          if (auto state = weak.lock()) {
            state->bytes_dirty.store(true);
            if (auto process = state->render_process(); state->usable(process)) {
              const std::uint64_t generation = process->begin_resync();
              auto bytes = doc.render_snapshot();  // 그리기용 — 저장 전처리 없음 (#221)
              if (!bytes) state->render_fallback.store(true);  // 워커 렌더로
              process->replace(generation,
                               bytes ? std::move(*bytes) : std::vector<std::uint8_t>{});
            }
          }
        }
        return saved;
      },
      std::move(on_done));
}

std::future<Result<SaveResult>> DocumentHandle::save(std::filesystem::path target,
                                                     SaveOptions options) const {
  return DocumentHandleAccess::to_future<SaveResult>(
      [target = std::move(target), options = std::move(options),
       this](std::function<void(Result<SaveResult>)> cb) {
        return save(target, options, std::move(cb));
      });
}

void DocumentHandle::apply_change(const ChangeSet& change) {
  if (!state_) return;
  DocumentInfo& info = state_->info;
  if (change.structural) {  // 쪽 수·순서가 바뀌었다: 전체를 새 값으로
    info.page_sizes = change.all_sizes;
    info.page_count = static_cast<int>(change.all_sizes.size());
  } else {
    for (const auto& [page, size] : change.new_sizes) {
      if (page >= 0 && static_cast<std::size_t>(page) < info.page_sizes.size()) {
        info.page_sizes[static_cast<std::size_t>(page)] = size;
      }
    }
  }
  // 목차만 바뀐 편집(#256)은 메모리 문서의 바이트를 바꾸지 않는다 — 자식에 다시 보낼 것이 없다
  if (change.outline_changed && !change.structural && change.pages.empty() &&
      change.new_sizes.empty())
    return;
  // 자식을 떼어 둔 동안의 편집도 다시 붙일 때 바이트로 열게 한다 (#485)
  state_->bytes_dirty.store(true);
  // 렌더 자식 재동기화 (#137): 세대를 먼저 올려 이후 타일 요청을 보류시키고, 워커가 현재 바이트를
  // 만들면 자식에 넘긴다. 바이트를 못 만들면 워커 렌더로 돌아간다
  std::uint64_t epoch = 0;
  const auto process = state_->render_process(&epoch);
  if (!state_->usable(process)) return;
  const std::uint64_t generation = process->begin_resync();
  std::weak_ptr<State> weak = state_;
  DocumentHandleAccess::post_document_task<std::vector<std::uint8_t>>(
      *this, Priority::kHigh, TaskKind::kQuery, -1,
      // 그리기용 직렬화: 저장 전처리(모든 쪽을 여는 AP 확인)를 하지 않는다 (#221)
      [](PdfiumDocument& doc) { return doc.render_snapshot(); },
      std::function<void(Result<std::vector<std::uint8_t>>)>(
          [weak, generation, epoch](Result<std::vector<std::uint8_t>> bytes) {
            auto state = weak.lock();
            if (!state) return;
            // 그 사이 뗀 자식이면 건드리지 않는다 (지우는 중이다). 다시 붙인 자식은 그때의 바이트로
            // 열었다
            const auto current = state->render_process_at(epoch);
            if (!current) return;
            if (bytes) {
              current->replace(generation, std::move(*bytes));
            } else {
              state->render_fallback.store(true);
              current->replace(generation, {});  // 보류를 풀기만 (이후 요청은 워커로)
            }
          }));
}

void DocumentHandle::attach_render_process(std::shared_ptr<RenderProcess> process,
                                           std::filesystem::path path, std::string password) {
  if (!state_ || !process) return;
  {
    std::lock_guard lock(state_->render_mutex);
    state_->render = process;
    ++state_->render_epoch;
    state_->render_path = path;
    state_->render_password = password;
  }
  state_->bytes_dirty.store(false);
  state_->render_fallback.store(process->unavailable());
  process->open(std::move(path), std::move(password));
}

bool DocumentHandle::uses_render_process() const noexcept {
  return state_ && state_->usable(state_->render_process());
}

std::shared_ptr<RenderProcess> DocumentHandle::detach_render_process() {
  if (!state_) return nullptr;
  std::lock_guard lock(state_->render_mutex);
  ++state_->render_epoch;
  return std::exchange(state_->render, nullptr);
}

void DocumentHandle::reattach_render_process(std::shared_ptr<RenderProcess> process) {
  if (!state_ || !process || state_->closed.load(std::memory_order_relaxed)) return;
  std::uint64_t epoch = 0;
  {
    std::lock_guard lock(state_->render_mutex);
    if (state_->render) return;  // 이미 붙어 있다
    epoch = ++state_->render_epoch;
  }
  std::weak_ptr<State> weak = state_;
  DocumentHandleAccess::post_document_task<bool>(
      *this, Priority::kHigh, TaskKind::kQuery, -1,
      // 바이트를 고르고 붙이는 일을 한 워커 작업에서 한다: 이 작업 전에 워커에서 끝난 편집은
      // 바이트에 들고, 뒤의 편집은 apply_change 가 붙은 자식을 보고 재동기화한다
      [weak, process, epoch](PdfiumDocument& doc) -> Result<bool> {
        auto state = weak.lock();
        if (!state) return false;
        std::filesystem::path path;
        std::string password;
        {
          std::lock_guard lock(state->render_mutex);
          if (state->render_epoch != epoch) return false;  // 그 사이 뗐다
          path = state->render_path;
          password = state->render_password;
        }
        std::error_code ec;
        bool by_path =
            !state->bytes_dirty.load() && !path.empty() && std::filesystem::exists(path, ec);
        std::optional<std::vector<std::uint8_t>> bytes;
        for (;;) {
          if (!by_path && !bytes) {
            auto snapshot = doc.render_snapshot();  // 그리기용 — 저장 전처리 없음 (#221)
            if (!snapshot) return false;            // 워커 렌더 그대로
            bytes = std::move(*snapshot);
          }
          std::lock_guard lock(state->render_mutex);
          if (state->render_epoch != epoch || state->render) return false;
          // 워커에서 끝난 편집의 apply_change 가 그 사이 메인에서 돌았으면(붙이기 전이라 재동기화를
          // 건너뛰었다) 파일은 옛 내용이다 — 바이트로 다시. 붙인 뒤의 apply_change 는 재동기화한다
          if (by_path && state->bytes_dirty.load()) {
            by_path = false;
            continue;
          }
          if (bytes)
            process->open_from_memory(std::move(*bytes), doc.password());
          else
            process->open(std::move(path), std::move(password));
          state->render = process;
          state->render_fallback.store(process->unavailable());
          return true;
        }
      },
      std::function<void(Result<bool>)>([](Result<bool>) {}));
}

void DocumentHandle::close() noexcept {
  if (state_) state_->request_close();
}

}  // namespace onpdf::engine

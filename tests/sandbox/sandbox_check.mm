// 샌드박스 통합 점검 (#360 — 스파이크 #359 의 시험 앱을 제품 경로 점검으로 옮겼다).
// App Sandbox 권한으로 서명한 이 번들을 문서와 함께 `open` 으로 띄우면(Finder 열기와 같은 권한)
// 제품 코드로 제자리 저장·여러 대상 저장·북마크 생성·렌더 자식 렌더를 해 보고, 문서 없이 다시
// 띄우면 저장한 북마크로 다시 열어 읽기·저장·렌더 자식 렌더를 해 본다.
//
// 결과는 컨테이너 홈의 sandbox_check.log 에 줄마다 "OK   이름 — 설명" / "FAIL …" / "INFO …" 로
// 쓰고, 마지막 줄은 "== done required-failures=N". 실행·서명은 tests/sandbox/run_sandbox_check.sh
//
// 필수(REQUIRED) 항목만 실패로 센다. 렌더 자식은 앱 그룹(Info.plist OnPdfAppGroup)이 있을 때만
// 필수다 — 없으면 공유 메모리를 못 만들어 제품은 워커 렌더로 폴백한다. 사용자 글꼴은 보고만 한다.

#import <Cocoa/Cocoa.h>

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/render_child.h"
#include "onpdf/core/engine/render_process.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/platform/file_access.h"
#include "onpdf/core/platform/font_dirs.h"
#include "onpdf/core/platform/ipc.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using namespace onpdf;

namespace {

int g_required_failures = 0;

fs::path home() {
  return fs::path([NSHomeDirectory() UTF8String]);
}

std::ofstream& log_file() {
  static std::ofstream out(home() / "sandbox_check.log", std::ios::app);
  return out;
}

void log(const std::string& line) {
  log_file() << line << "\n";
  log_file().flush();
}

enum class Kind { kRequired, kReport };

void result(Kind kind, const std::string& name, bool ok, const std::string& detail = {}) {
  if (!ok && kind == Kind::kRequired) ++g_required_failures;
  const char* tag = ok ? "OK   " : (kind == Kind::kRequired ? "FAIL " : "INFO ");
  log(std::string(tag) + name + (detail.empty() ? "" : " — " + detail));
}

std::string slurp(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void save_in_place(const fs::path& doc, const char* label) {
  engine::PdfiumLibrary library(engine::PdfiumLibrary::Options{});
  auto opened = engine::PdfiumDocument::open(doc);
  result(Kind::kRequired, std::string(label) + ": open", opened.has_value(),
         opened ? "" : opened.error().message);
  if (!opened) return;
  if (!opened->set_page_rotation(0, 1)) {
    result(Kind::kRequired, std::string(label) + ": edit", false);
    return;
  }
  auto saved = engine::save_document_safely(*opened, doc, engine::SaveOptions{});
  result(Kind::kRequired, std::string(label) + ": save_document_safely in place", saved.has_value(),
         saved ? std::to_string(saved->bytes) + " bytes" : saved.error().message);
  // 문서 폴더를 훑지 않는다 — 문서·데스크탑 폴더면 개인정보 보호 확인 창이 떠 멈춘다. 임시 파일은
  // 교체용 임시 폴더(컨테이너 쪽)에 만들어지므로 문서 폴더에는 애초에 생기지 않는다
}

// 렌더 자식으로 첫 쪽을 그린다 (자기 자신을 --render-child 로)
void render_with_child(const fs::path& doc, const char* label) {
  const Kind kind = platform::app_group_id().empty() ? Kind::kReport : Kind::kRequired;
  engine::RenderProcess::Options options;
  options.exe = [[NSBundle mainBundle].executablePath UTF8String];
  options.max_spawn_failures = 1;
  engine::RenderProcess process(options);
  process.open(doc, "");
  auto done = std::make_shared<std::promise<Result<Bitmap>>>();
  auto future = done->get_future();
  engine::RenderOptions render;
  render.scale = 0.5f;
  (void)process.render_page(0, render, engine::Priority::kHigh,
                            [done](Result<Bitmap> r) { done->set_value(std::move(r)); });
  if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
    result(kind, std::string(label) + ": render child", false, "timeout");
    return;
  }
  auto bitmap = future.get();
  result(kind, std::string(label) + ": render child", bitmap.has_value(),
         bitmap ? std::to_string(bitmap->width) + "x" + std::to_string(bitmap->height)
                : bitmap.error().message + (process.unavailable() ? " (unavailable)" : ""));
}

void check_document(const fs::path& doc) {
  log("== document " + doc.string());
  const std::string before = slurp(doc);
  result(Kind::kRequired, "read granted document", !before.empty());
  save_in_place(doc, "granted");
  result(Kind::kRequired, "document changed by the save", slurp(doc) != before);
  auto check = engine::QpdfTools::check(doc);
  result(Kind::kRequired, "QpdfTools::check after save", check.has_value(),
         check ? "" : check.error().message);
  render_with_child(doc, "granted");

  auto bookmark = platform::create_bookmark(doc);
  result(Kind::kRequired, "create bookmark", bookmark.has_value(),
         bookmark ? std::to_string(bookmark->size()) + " bytes" : bookmark.error().message);
  if (bookmark) {
    std::ofstream(home() / "bookmark.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(bookmark->data()),
               static_cast<std::streamsize>(bookmark->size()));
  }
}

void check_relaunch() {
  log("== relaunch without a document");
  const std::string data = slurp(home() / "bookmark.bin");
  result(Kind::kRequired, "bookmark present", !data.empty());
  if (data.empty()) return;
  auto access = platform::open_bookmark(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
  result(Kind::kRequired, "open_bookmark", access.has_value(),
         access ? access->path().string() + (access->stale() ? " (stale)" : "")
                : access.error().message);
  if (!access) return;
  result(Kind::kRequired, "read via bookmark", !slurp(access->path()).empty());
  save_in_place(access->path(), "bookmark");
  // 설계 #360 결정 4: 북마크로 연 문서를 렌더 자식이 경로로 읽는가
  render_with_child(access->path(), "bookmark");
}

void check_environment() {
  log("== environment");
  log("INFO sandboxed = " + std::string(platform::is_sandboxed() ? "yes" : "no"));
  log("INFO app group = " + platform::app_group_id());
  log("INFO home = " + home().string());
  int user_files = 0;
  int readable = 0;
  for (const auto& dir : platform::system_font_dirs()) {
    if (!dir.file) continue;
    ++user_files;
    if (!slurp(dir.path).empty()) ++readable;
  }
  result(Kind::kReport, "user font files readable", user_files == readable,
         std::to_string(readable) + "/" + std::to_string(user_files));
  const std::string name = platform::SharedMemory::unique_name();
  auto shm = platform::SharedMemory::create(name, 4096);
  result(Kind::kReport, "shared memory " + name, shm.has_value(),
         shm ? "" : shm.error().message);
}

void finish() {
  log("== done required-failures=" + std::to_string(g_required_failures));
  [NSApp terminate:nil];
}

}  // namespace

@interface CheckDelegate : NSObject <NSApplicationDelegate>
@property BOOL gotDocument;
@end

@implementation CheckDelegate
- (void)application:(NSApplication*)app openURLs:(NSArray<NSURL*>*)urls {
  self.gotDocument = YES;
  for (NSURL* url in urls) check_document(fs::path(url.fileSystemRepresentation));
  finish();
}
- (void)applicationDidFinishLaunching:(NSNotification*)note {
  // 문서 열기 이벤트는 이 뒤에 온다 — 잠시 기다렸다가 없으면 다시 열기 점검
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
    if (self.gotDocument) return;
    check_relaunch();
    finish();
  });
}
@end

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--render-child") == 0)
    return engine::run_render_child(argc, argv);
  log("==== sandbox check start");
  check_environment();
  @autoreleasepool {
    NSApplication* app = [NSApplication sharedApplication];
    CheckDelegate* delegate = [CheckDelegate new];
    app.delegate = delegate;
    [app run];
  }
  return 0;
}

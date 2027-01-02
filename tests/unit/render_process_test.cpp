// 렌더 자식 프로세스 (#137): 프로토콜 직렬화, IPC 기본, RenderProcess 클라이언트(픽셀
// 동일·우선순위· 취소·세대 보류·크래시 재시작·2회 거부·시간 초과·큰 요청·실행 파일 없음). 자식 실행
// 파일은 이 테스트 바이너리 자신이다(main 이 --render-child 면 run_render_child 로 분기).
// PdfiumLibrary 는 쓰지 않는다 (자식 프로세스가 각자 만든다) — 기준 픽셀은 별도 자식(또는
// in-process 비교용 전용 자식)으로 얻는다.

#include "onpdf/core/engine/render_process.h"

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/render_child.h"
#include "onpdf/core/engine/render_protocol.h"
#include "onpdf/core/platform/ipc.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <gtest/gtest.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <cerrno>
#include <csignal>
#endif

namespace onpdf::engine {
namespace {

using namespace std::chrono_literals;
namespace proto = render_protocol;
using onpdf::test::testdata;

std::filesystem::path self_exe;  // main 이 채운다

// ---------------------------------------------------------------- 프로토콜

TEST(RenderProtocol, RoundTripsEveryMessage) {
  std::vector<std::uint8_t> buffer;
  const proto::WriteFn write = [&buffer](const void* p, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    buffer.insert(buffer.end(), b, b + n);
    return true;
  };
  std::size_t pos = 0;
  const proto::ReadFn read = [&buffer, &pos](void* out, std::size_t n) {
    if (buffer.size() - pos < n) return false;
    std::memcpy(out, buffer.data() + pos, n);
    pos += n;
    return true;
  };
  proto::Render render;
  render.generation = 7;
  render.page = 3;
  render.scale = 1.5f;
  render.rotation = 90;
  render.flags = proto::kFlagAnnotations | proto::kFlagPrinting | proto::kFlagDarkPaper;
  render.dark_background = 0xFF1E1E1Cu;  // #479
  render.dark_text = 0xFFECEBE6u;
  render.has_region = true;
  render.x = 512;
  render.y = -3;
  render.w = 512;
  render.h = 100;
  render.shm_name = "onpdf-r-1-2";
  render.shm_bytes = 1 << 20;
  const std::vector<proto::Frame> frames = {
      {1, proto::Open{false, "/tmp/한글 파일명.pdf", "pw"}},
      {2, proto::Replace{9, "onpdf-r-1-3", 12345}},
      {3, render},
      {4, proto::Close{}},
      {5, proto::Ping{}},
      {6, proto::Ok{}},
      {7, proto::Rendered{512, 100, 2048, 123456}},
      {8, proto::Error{static_cast<std::int32_t>(ErrorCode::kRenderRefused), "page 2: bomb"}},
  };
  for (const auto& f : frames) ASSERT_TRUE(proto::write_frame(write, f));
  for (const auto& expected : frames) {
    auto got = proto::read_frame(read);
    ASSERT_TRUE(got.has_value()) << got.error().message;
    EXPECT_EQ(got->request_id, expected.request_id);
    EXPECT_EQ(proto::kind_of(got->message), proto::kind_of(expected.message));
    EXPECT_EQ(proto::encode_payload(got->message), proto::encode_payload(expected.message));
  }
  EXPECT_FALSE(proto::read_frame(read).has_value());  // 닫힘
  // 버전 불일치·손상
  proto::Header bad;
  bad.version = 99;
  bad.kind = 5;
  buffer.assign(reinterpret_cast<const std::uint8_t*>(&bad),
                reinterpret_cast<const std::uint8_t*>(&bad) + sizeof bad);
  pos = 0;
  auto r = proto::read_frame(read);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, ErrorCode::kUnsupported);
  bad.version = proto::kVersion;
  bad.magic = 1;
  buffer.assign(reinterpret_cast<const std::uint8_t*>(&bad),
                reinterpret_cast<const std::uint8_t*>(&bad) + sizeof bad);
  pos = 0;
  EXPECT_EQ(proto::read_frame(read).error().code, ErrorCode::kInvalidFormat);
}

// ---------------------------------------------------------------- IPC

TEST(Ipc, PipeAndSharedMemory) {
  auto pair = platform::Pipe::create();
  ASSERT_TRUE(pair.has_value());
  EXPECT_EQ(pair->read.wait_readable(20ms), platform::Pipe::Wait::kTimeout);
  const char hello[] = "hello";
  ASSERT_TRUE(pair->write.write_all(hello, sizeof hello));
  EXPECT_EQ(pair->read.wait_readable(1000ms), platform::Pipe::Wait::kReadable);
  char got[sizeof hello] = {};
  ASSERT_TRUE(pair->read.read_exact(got, sizeof got));
  EXPECT_STREQ(got, "hello");
  pair->write.close();
  EXPECT_FALSE(pair->read.read_exact(got, 1));  // EOF

  const std::string name = platform::SharedMemory::unique_name();
  auto owner = platform::SharedMemory::create(name, 4096);
  ASSERT_TRUE(owner.has_value()) << owner.error().message;
  std::memcpy(owner->data(), "shared", 7);
  auto other = platform::SharedMemory::open(name, 4096);
  ASSERT_TRUE(other.has_value()) << other.error().message;
  EXPECT_STREQ(static_cast<const char*>(other->data()), "shared");
  other->reset();
  owner->reset();
  EXPECT_FALSE(platform::SharedMemory::open(name, 4096).has_value());  // 지워졌다
}

// ---------------------------------------------------------------- 클라이언트

Result<Bitmap> render_sync(RenderProcess& rp, int page, const RenderOptions& options,
                           std::optional<Rect> region, Priority priority = Priority::kNormal) {
  std::promise<Result<Bitmap>> promise;
  auto future = promise.get_future();
  auto cb = [&promise](Result<Bitmap> r) { promise.set_value(std::move(r)); };
  if (region) {
    rp.render_region(page, options, *region, priority, cb);
  } else {
    rp.render_page(page, options, priority, cb);
  }
  if (future.wait_for(60s) != std::future_status::ready) {
    return make_error(ErrorCode::kUnknown, "test timeout");
  }
  return future.get();
}

RenderProcess::Options options_for(std::chrono::milliseconds timeout = 20000ms) {
  RenderProcess::Options o;
  o.exe = self_exe;
  o.use_system_fonts = false;
  o.timeout = timeout;
  return o;
}

class RenderProcessTest : public ::testing::Test {
 protected:
  void SetUp() override { onpdf::test::unset_env("ONPDF_RENDER_CHILD_FAULT"); }
  void TearDown() override { onpdf::test::unset_env("ONPDF_RENDER_CHILD_FAULT"); }
  std::vector<RenderProcess::Event> events(RenderProcess& rp) {
    std::lock_guard lock(mutex_);
    (void)rp;
    return events_;
  }
  void capture(RenderProcess& rp) {
    rp.set_on_event([this](const RenderProcess::Event& e) {
      std::lock_guard lock(mutex_);
      events_.push_back(e);
    });
  }
  std::mutex mutex_;
  std::vector<RenderProcess::Event> events_;
};

TEST_F(RenderProcessTest, RendersSamePixelsAsAnotherChild) {
  // 두 자식이 같은 타일을 그리면 같다 (결정성) — 기준 PNG 와의 비교는 렌더 회귀 테스트가 한다
  RenderProcess a(options_for());
  RenderProcess b(options_for());
  a.open(testdata("korean-embedded.pdf"), "");
  b.open(testdata("korean-embedded.pdf"), "");
  RenderOptions opts;
  opts.scale = 2.0f;
  const Rect tile{0, 0, 512, 512};
  auto ra = render_sync(a, 0, opts, tile);
  auto rb = render_sync(b, 0, opts, tile);
  ASSERT_TRUE(ra.has_value()) << ra.error().message;
  ASSERT_TRUE(rb.has_value()) << rb.error().message;
  EXPECT_EQ(ra->width, 512);
  EXPECT_EQ(ra->height, 512);
  EXPECT_EQ(ra->pixels, rb->pixels);
  // 쪽 전체
  auto page = render_sync(a, 0, RenderOptions{}, std::nullopt);
  ASSERT_TRUE(page.has_value()) << page.error().message;
  EXPECT_GT(page->width, 100);
  EXPECT_EQ(a.stats().rendered, 2u);
  EXPECT_EQ(a.stats().restarts, 0);
}

TEST_F(RenderProcessTest, HonoursPriorityAndCancel) {
  RenderProcess rp(options_for());
  rp.open(testdata("large-1000.pdf"), "");
  // 먼저 큐를 채워 두고(자식이 Open 을 처리하는 동안) 순서를 본다
  std::mutex m;
  std::vector<int> order;
  std::promise<void> done;
  int remaining = 3;
  auto cb_for = [&](int tag) {
    return [&, tag](Result<Bitmap>) {
      std::lock_guard lock(m);
      order.push_back(tag);
      if (--remaining == 0) done.set_value();
    };
  };
  RenderOptions opts;
  opts.scale = 0.5f;
  TaskHandle low = rp.render_page(1, opts, Priority::kLow, cb_for(1));
  TaskHandle cancelled = rp.render_page(2, opts, Priority::kLow, [&](Result<Bitmap> r) {
    std::lock_guard lock(m);
    EXPECT_FALSE(r.has_value());
    if (!r) EXPECT_EQ(r.error().code, ErrorCode::kCancelled);
    order.push_back(-2);
    if (--remaining == 0) done.set_value();
  });
  cancelled.cancel();
  rp.render_page(3, opts, Priority::kHigh, cb_for(3));
  remaining = 3;
  ASSERT_EQ(done.get_future().wait_for(60s), std::future_status::ready);
  // High(3) 가 Low(1) 보다 먼저, 취소(−2)는 렌더 없이 통지
  ASSERT_EQ(order.size(), 3u);
  const auto pos = [&](int tag) {
    return std::find(order.begin(), order.end(), tag) - order.begin();
  };
  EXPECT_LT(pos(3), pos(1));
  EXPECT_TRUE(std::find(order.begin(), order.end(), -2) != order.end());
}

TEST_F(RenderProcessTest, ReplaceGenerationGatesRenders) {
  RenderProcess rp(options_for());
  rp.open(testdata("simple.pdf"), "");
  RenderOptions opts;
  opts.scale = 1.0f;
  auto before = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(before.has_value());
  // 다른 문서 바이트로 교체 — 세대를 올린 뒤 낸 렌더는 교체 뒤에 처리된다
  const std::uint64_t gen = rp.begin_resync();
  std::promise<Result<Bitmap>> promise;
  auto future = promise.get_future();
  rp.render_page(0, opts, Priority::kHigh,
                 [&promise](Result<Bitmap> r) { promise.set_value(std::move(r)); });
  EXPECT_EQ(future.wait_for(300ms), std::future_status::timeout);  // 보류 중
  const auto bytes = onpdf::test::read_bytes(testdata("korean-embedded.pdf"));
  rp.replace(gen, bytes);
  ASSERT_EQ(future.wait_for(60s), std::future_status::ready);
  auto after = future.get();
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_NE(after->pixels, before->pixels);  // 새 문서의 내용
}

// 교체한 문서(편집본)는 클라이언트가 공유 메모리 세그먼트로만 들고 있다가 재시작 때 같은 이름으로
// 다시 올린다 — 바이트 사본 없음 (#153)
TEST_F(RenderProcessTest, ReplacedDocumentSurvivesRestart) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "crash:1");
  RenderProcess rp(options_for());
  rp.open(testdata("simple.pdf"), "");
  RenderOptions opts;
  opts.scale = 0.5f;
  auto original = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(original.has_value()) << original.error().message;
  const std::uint64_t gen = rp.begin_resync();
  rp.replace(gen, onpdf::test::read_bytes(testdata("large-1000.pdf")));
  auto replaced = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(replaced.has_value()) << replaced.error().message;
  EXPECT_NE(replaced->pixels, original->pixels);
  auto lost = render_sync(rp, 1, opts, std::nullopt);  // 2쪽에서 죽는다
  ASSERT_FALSE(lost.has_value());
  EXPECT_EQ(lost.error().code, ErrorCode::kRenderProcessLost);
  auto again = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->pixels, replaced->pixels) << "재시작 뒤에도 교체본이 그려진다";
  EXPECT_EQ(rp.stats().restarts, 1);
}

// 경로로 연 문서에 바이트를 넘긴 뒤 디스크 파일이 다른 암호로 바뀌어도(보안을 바꿔 같은 경로에
// 저장, #181) 재시작은 디스크를 다시 열지 않고 바이트로 되살린다
TEST_F(RenderProcessTest, RestartDoesNotReopenChangedDiskFile) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "crash:1");
  onpdf::test::ScopedTempDir dir;
  const auto path = dir / "doc.pdf";
  std::filesystem::copy_file(testdata("large-1000.pdf"), path);
  RenderProcess rp(options_for());
  rp.open(path, "");
  RenderOptions opts;
  opts.scale = 0.5f;
  auto before = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  const std::uint64_t gen = rp.begin_resync();
  rp.replace(gen, onpdf::test::read_bytes(path));
  // 디스크 파일을 암호 문서로 바꾼다 (원래 암호 "" 로는 열리지 않는다)
  std::filesystem::copy_file(testdata("encrypted-aes256.pdf"), path,
                             std::filesystem::copy_options::overwrite_existing);
  auto lost = render_sync(rp, 1, opts, std::nullopt);  // 2쪽에서 죽는다 → 재시작
  ASSERT_FALSE(lost.has_value());
  auto again = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->pixels, before->pixels) << "바이트로 되살렸다";
  EXPECT_EQ(rp.stats().restarts, 1);
}

TEST_F(RenderProcessTest, MemoryDocumentSurvivesRestart) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "crash:1");
  RenderProcess rp(options_for());
  rp.open_from_memory(onpdf::test::read_bytes(testdata("simple.pdf")), "");
  RenderOptions opts;
  opts.scale = 0.5f;
  auto first = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(first.has_value()) << first.error().message;
  auto lost = render_sync(rp, 1, opts, std::nullopt);
  ASSERT_FALSE(lost.has_value());
  EXPECT_EQ(lost.error().code, ErrorCode::kRenderProcessLost);
  auto again = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->pixels, first->pixels);
  EXPECT_EQ(rp.stats().restarts, 1);
}

TEST_F(RenderProcessTest, CrashRestartsAndRefusesAfterTwoFailures) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "crash:1");  // 2쪽(인덱스 1)에서 죽는다
  RenderProcess rp(options_for());
  capture(rp);
  rp.open(testdata("simple.pdf"), "");
  RenderOptions opts;
  auto ok = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(ok.has_value()) << ok.error().message;
  auto first = render_sync(rp, 1, opts, std::nullopt);
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code, ErrorCode::kRenderProcessLost);
  // 재시작 뒤 다른 쪽은 그려진다
  auto again = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->pixels, ok->pixels);
  auto second = render_sync(rp, 1, opts, std::nullopt);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, ErrorCode::kRenderRefused);
  auto third = render_sync(rp, 1, opts, std::nullopt);  // 더는 자식에 보내지 않는다
  ASSERT_FALSE(third.has_value());
  EXPECT_EQ(third.error().code, ErrorCode::kRenderRefused);
  const auto stats = rp.stats();
  EXPECT_EQ(stats.restarts, 2);
  EXPECT_FALSE(stats.unavailable);
  const auto ev = events(rp);
  EXPECT_GE(ev.size(), 3u);  // restarted, restarted, refused
  EXPECT_TRUE(std::any_of(ev.begin(), ev.end(), [](const RenderProcess::Event& e) {
    return e.kind == RenderProcess::Event::Kind::kRefused && e.page == 1;
  }));
}

TEST_F(RenderProcessTest, HangIsKilledAfterTimeout) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "hang:0");
  RenderProcess rp(options_for(700ms));
  capture(rp);
  rp.open(testdata("simple.pdf"), "");
  const auto t0 = std::chrono::steady_clock::now();
  auto r = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  const auto elapsed = std::chrono::steady_clock::now() - t0;
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, ErrorCode::kRenderProcessLost);
  EXPECT_NE(r.error().message.find("timeout"), std::string::npos);
  EXPECT_LT(elapsed, 10s);
  // 재시작 뒤 1쪽은 또 멈추지만 다른 쪽은 그려진다 (장애 주입은 0쪽만)
  auto other = render_sync(rp, 1, RenderOptions{}, std::nullopt);
  ASSERT_TRUE(other.has_value()) << other.error().message;
  EXPECT_EQ(rp.stats().restarts, 1);
}

TEST_F(RenderProcessTest, LargeRequestGrowsSharedMemory) {
  RenderProcess rp(options_for());
  rp.open(testdata("simple.pdf"), "");
  RenderOptions opts;
  opts.scale = 4.0f;  // 612×792pt → 2448×3168 px ≈ 31MB
  opts.printing = true;
  auto r = render_sync(rp, 0, opts, std::nullopt);
  ASSERT_TRUE(r.has_value()) << r.error().message;
  EXPECT_EQ(r->width, 2448);
  EXPECT_EQ(r->height, 3168);
  // 이어서 작은 타일도 정상
  auto tile = render_sync(rp, 0, RenderOptions{}, Rect{0, 0, 64, 64});
  ASSERT_TRUE(tile.has_value());
  EXPECT_EQ(tile->width, 64);
}

TEST_F(RenderProcessTest, MissingExecutableBecomesUnavailable) {
  RenderProcess::Options o = options_for();
  o.exe = self_exe.parent_path() / "does-not-exist-onpdf";
  o.max_spawn_failures = 2;
  RenderProcess rp(o);
  capture(rp);
  rp.open(testdata("simple.pdf"), "");
  auto r = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, ErrorCode::kRenderProcessLost);
  auto r2 = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  ASSERT_FALSE(r2.has_value());
  EXPECT_TRUE(rp.unavailable());
  const auto ev = events(rp);
  EXPECT_TRUE(std::any_of(ev.begin(), ev.end(), [](const RenderProcess::Event& e) {
    return e.kind == RenderProcess::Event::Kind::kSpawnFailed;
  }));
}

// 답글 숨기기(#417)가 프로토콜 플래그로 자식에 건너간다. 자식 문서는 렌더 전용이라 한 번 숨긴
// 답글은 그 뒤 숨기지 않는 요청에도 그려지지 않는다(영구 Hidden — 앱은 늘 숨기므로 섞이지 않는다)
TEST_F(RenderProcessTest, HidesRepliesWhenAsked) {
  RenderProcess rp(options_for());
  rp.open(testdata("annotation-reply-icons.pdf"), "");
  auto shown = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  ASSERT_TRUE(shown.has_value()) << shown.error().message;
  EXPECT_EQ(onpdf::test::count_pixels_near(*shown, 153, 71, 227), 400);  // 보라 아이콘(겹침)
  RenderOptions hide;
  hide.hide_replies = true;
  auto hidden = render_sync(rp, 0, hide, std::nullopt);
  ASSERT_TRUE(hidden.has_value()) << hidden.error().message;
  EXPECT_EQ(onpdf::test::count_pixels_near(*hidden, 153, 71, 227), 0);
  EXPECT_EQ(onpdf::test::count_pixels_near(*hidden, 255, 128, 0), 800);  // 메모·묶음 멤버는 그대로
  auto tile = render_sync(rp, 0, hide, Rect{0, 0, 256, 256});
  ASSERT_TRUE(tile.has_value()) << tile.error().message;
  EXPECT_EQ(onpdf::test::count_pixels_near(*tile, 153, 71, 227), 0);
  auto again = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(onpdf::test::count_pixels_near(*again, 153, 71, 227), 0);
}

// 어두운 종이(#479)가 색과 함께 자식에 건너간다. 자식은 쪽 핸들을 보관하므로 두 번째 렌더의 그림
// 사각형은 캐시에서 온다 — 결과가 같아야 한다. 워커 렌더와의 일치는 렌더 회귀
// ChildProcessMatchesReferences 가 본다
TEST_F(RenderProcessTest, DarkPaperReachesChild) {
  RenderProcess rp(options_for());
  rp.open(testdata("dark-paper.pdf"), "");
  RenderOptions dark;
  dark.dark_paper = DarkPaper{0xFF102030u, 0xFFF0E0D0u};
  auto child = render_sync(rp, 0, dark, Rect{0, 0, 400, 400});
  ASSERT_TRUE(child.has_value()) << child.error().message;
  auto again = render_sync(rp, 0, dark, Rect{0, 0, 400, 400});
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->pixels, child->pixels);
  EXPECT_GT(onpdf::test::count_pixels_near(*child, 0x10, 0x20, 0x30, 2), 10000);  // 바탕
  EXPECT_EQ(onpdf::test::count_pixels_near(*child, 255, 255, 255, 0), 0);  // 그림 밖 흰색 없음
  auto plain = render_sync(rp, 0, RenderOptions{}, Rect{0, 0, 400, 400});
  ASSERT_TRUE(plain.has_value()) << plain.error().message;
  EXPECT_NE(plain->pixels, child->pixels);
}

TEST_F(RenderProcessTest, HazardPagesAreRefusedByChildToo) {
  RenderProcess rp(options_for());
  rp.open(testdata("pattern-bomb.pdf"), "");
  auto safe = render_sync(rp, 0, RenderOptions{}, std::nullopt);
  ASSERT_TRUE(safe.has_value()) << safe.error().message;
  auto bomb = render_sync(rp, 1, RenderOptions{}, std::nullopt);
  ASSERT_FALSE(bomb.has_value());
  EXPECT_EQ(bomb.error().code, ErrorCode::kRenderRefused);
  EXPECT_EQ(rp.stats().restarts, 0);  // 사전 검사가 막아 자식은 죽지 않는다
}

// ---------------------------------------------------------------- 자식 잔여 (QA B-5, #173)

// 부모(앱)가 죽으면 렌더 자식도 끝난다 — 파이프 EOF 또는 getppid 감시(#145). 이 테스트 바이너리를
// 중간 부모(--orphan-parent)로 띄우고, 그것이 렌더 자식을 낳아 pid 를 파일에 적으면 중간 부모를
// 죽여 손자가 사라지는지 본다. Windows 는 Job(KILL_ON_JOB_CLOSE) 이 커널에서 보장하고, 테스트가
// 중간 부모를 자기 Job 에 넣어 죽이면 손자도 같은 Job 으로 죽어 판정이 무의미하다 — POSIX 만
// ---------------------------------------------------------------- 핸들에서 떼고 다시 붙이기 (#485)

class RenderProcessHandleTest : public RenderProcessTest {
 protected:
  RenderProcessHandleTest() : worker_(worker_options()) {}
  static PdfiumWorker::Options worker_options() {
    PdfiumWorker::Options o;
    o.use_system_fonts = false;  // 자식(options_for)과 같은 글꼴 설정
    return o;
  }
  DocumentHandle open_with_child(const std::filesystem::path& path,
                                 const std::shared_ptr<RenderProcess>& process) {
    auto f = DocumentHandle::open(worker_, path);
    if (f.wait_for(30s) != std::future_status::ready) {
      ADD_FAILURE() << "open timed out";
      return {};
    }
    auto handle = f.get();
    if (!handle) {
      ADD_FAILURE() << handle.error().message;
      return {};
    }
    handle->attach_render_process(process, path, "");
    return *handle;
  }
  static Result<Bitmap> render(const DocumentHandle& handle, int page, float scale = 0.5f) {
    RenderOptions opts;
    opts.scale = scale;
    auto f = handle.render_page(page, opts, Priority::kNormal);
    if (f.wait_for(60s) != std::future_status::ready)
      return make_error(ErrorCode::kUnknown, "test timeout");
    return f.get();
  }
  // 워커 작업이 다 끝날 때까지 (다시 붙이기는 워커 작업이다)
  void drain_worker() {
    auto f = worker_.submit([] { return true; });
    ASSERT_EQ(f.wait_for(30s), std::future_status::ready);
  }
  PdfiumWorker worker_;
};

TEST_F(RenderProcessHandleTest, DetachedHandleRendersOnWorker) {
  auto process = std::make_shared<RenderProcess>(options_for());
  DocumentHandle handle = open_with_child(testdata("simple.pdf"), process);
  ASSERT_TRUE(handle.uses_render_process());
  auto by_child = render(handle, 0);
  ASSERT_TRUE(by_child.has_value()) << by_child.error().message;
  EXPECT_EQ(process->stats().rendered, 1u);

  EXPECT_EQ(handle.detach_render_process(), process);
  EXPECT_FALSE(handle.uses_render_process());
  EXPECT_EQ(handle.detach_render_process(), nullptr);  // 두 번째는 없다
  auto by_worker = render(handle, 0);
  ASSERT_TRUE(by_worker.has_value()) << by_worker.error().message;
  EXPECT_EQ(process->stats().rendered, 1u);  // 뗀 자식은 그리지 않았다
  EXPECT_EQ(by_worker->pixels, by_child->pixels);
}

TEST_F(RenderProcessHandleTest, ReattachOpensFileWhenUnedited) {
  auto first = std::make_shared<RenderProcess>(options_for());
  DocumentHandle handle = open_with_child(testdata("korean-embedded.pdf"), first);
  auto before = render(handle, 0);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(handle.detach_render_process(), nullptr);

  auto second = std::make_shared<RenderProcess>(options_for());
  handle.reattach_render_process(second);
  drain_worker();
  ASSERT_TRUE(handle.uses_render_process());
  auto after = render(handle, 0);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_EQ(second->stats().rendered, 1u);
  EXPECT_EQ(after->pixels, before->pixels);
}

TEST_F(RenderProcessHandleTest, ReattachUsesCurrentBytesAfterEdit) {
  auto first = std::make_shared<RenderProcess>(options_for());
  DocumentHandle handle = open_with_child(testdata("simple.pdf"), first);
  auto upright = render(handle, 0);
  ASSERT_TRUE(upright.has_value()) << upright.error().message;
  ASSERT_NE(handle.detach_render_process(), nullptr);

  // 떼어 둔 동안 쪽을 돌린다 — 디스크 파일은 그대로다
  auto changed = handle.modify([](EditableDocument& d) -> Result<ChangeSet> {
    if (auto r = d.set_page_rotation(0, 1); !r) return std::unexpected(r.error());
    ChangeSet change;
    change.pages = {0};
    change.new_sizes.emplace_back(0, *d.page_size(0));
    return change;
  });
  ASSERT_EQ(changed.wait_for(30s), std::future_status::ready);
  auto change = changed.get();
  ASSERT_TRUE(change.has_value()) << change.error().message;
  handle.apply_change(*change);

  auto second = std::make_shared<RenderProcess>(options_for());
  handle.reattach_render_process(second);
  drain_worker();
  ASSERT_TRUE(handle.uses_render_process());
  auto rotated = render(handle, 0);
  ASSERT_TRUE(rotated.has_value()) << rotated.error().message;
  EXPECT_EQ(second->stats().rendered, 1u);
  EXPECT_EQ(rotated->width, upright->height);  // 파일이 아니라 지금 내용으로 열었다
  EXPECT_EQ(rotated->height, upright->width);
  ASSERT_NE(handle.detach_render_process(), nullptr);
  auto by_worker = render(handle, 0);
  ASSERT_TRUE(by_worker.has_value()) << by_worker.error().message;
  EXPECT_EQ(by_worker->pixels, rotated->pixels);
}

TEST_F(RenderProcessHandleTest, ReattachSkippedWhenDetachedAgain) {
  auto first = std::make_shared<RenderProcess>(options_for());
  DocumentHandle handle = open_with_child(testdata("simple.pdf"), first);
  ASSERT_NE(handle.detach_render_process(), nullptr);
  // 워커를 잡아 둔 채 다시 붙이고 곧바로 뗀다 — 워커 작업은 붙이지 않아야 한다
  std::promise<void> release;
  std::promise<void> started;
  auto blocker = worker_.submit([gate = release.get_future().share(), &started] {
    started.set_value();
    gate.wait();
    return true;
  });
  started.get_future().wait();
  auto second = std::make_shared<RenderProcess>(options_for());
  handle.reattach_render_process(second);
  EXPECT_EQ(handle.detach_render_process(), nullptr);  // 아직 붙지 않았다
  release.set_value();
  ASSERT_EQ(blocker.wait_for(30s), std::future_status::ready);
  drain_worker();
  EXPECT_FALSE(handle.uses_render_process());
  EXPECT_EQ(second->stats().rendered, 0u);
}

TEST_F(RenderProcessTest, ReaperReleasesWithoutBlocking) {
  onpdf::test::set_env("ONPDF_RENDER_CHILD_FAULT", "hang:0");
  RenderProcessReaper reaper;
  auto process = std::make_shared<RenderProcess>(options_for(30000ms));
  process->open(testdata("simple.pdf"), "");
  std::promise<Result<Bitmap>> done;
  auto result = done.get_future();
  process->render_page(0, RenderOptions{}, Priority::kNormal,
                       [&done](Result<Bitmap> r) { done.set_value(std::move(r)); });
  // 자식이 0쪽에서 멈췄다 — 도는 요청이 있는 프로세스를 놓는다
  std::this_thread::sleep_for(300ms);
  const auto t0 = std::chrono::steady_clock::now();
  reaper.release(std::move(process));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, 50ms);
  ASSERT_EQ(result.wait_for(15s), std::future_status::ready);
  EXPECT_FALSE(result.get().has_value());
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (reaper.pending() > 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(20ms);
  EXPECT_EQ(reaper.pending(), 0u);
}

TEST_F(RenderProcessTest, ReaperWaitsForOtherOwners) {
  RenderProcessReaper reaper;
  auto process = std::make_shared<RenderProcess>(options_for());
  std::shared_ptr<RenderProcess> other = process;  // 다른 스레드의 사본 대신
  reaper.release(std::move(process));
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(reaper.pending(), 1u);  // 사본이 남아 있어 기다린다
  other.reset();
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (reaper.pending() > 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(20ms);
  EXPECT_EQ(reaper.pending(), 0u);
}

TEST(RenderChild, ExitsWhenParentIsKilled) {
#ifdef _WIN32
  GTEST_SKIP() << "Windows: job object KILL_ON_JOB_CLOSE (kernel)";
#else
  onpdf::test::ScopedTempDir dir;
  const auto pidfile = dir / "child.pid";
  auto dummy = platform::Pipe::create();
  ASSERT_TRUE(dummy);
  platform::ChildProcess::Spawn spawn;
  spawn.exe = self_exe;
  spawn.child_read = dummy->read.native();
  spawn.child_write = dummy->write.native();
  (void)platform::ChildProcess::child_handle_strings(spawn);
  spawn.args = {"--orphan-parent", pidfile.string()};
  auto parent = platform::ChildProcess::spawn(spawn);
  ASSERT_TRUE(parent) << parent.error().message;
  long long child = 0;
  for (int i = 0; i < 100 && child == 0; ++i) {
    std::ifstream in(pidfile);
    if (!(in >> child)) child = 0;
    if (child == 0) std::this_thread::sleep_for(50ms);
  }
  ASSERT_GT(child, 0) << "intermediate parent did not start a render child";
  ASSERT_EQ(::kill(static_cast<pid_t>(child), 0), 0) << "render child is running";
  parent->kill();  // SIGKILL — 정리 코드 없이 사라진 앱
  (void)parent->wait(5000ms);
  bool gone = false;
  for (int i = 0; i < 40 && !gone; ++i) {  // 2초
    gone = ::kill(static_cast<pid_t>(child), 0) != 0 && errno == ESRCH;
    if (!gone) std::this_thread::sleep_for(50ms);
  }
  if (!gone) ::kill(static_cast<pid_t>(child), SIGKILL);  // 테스트 뒤에 남기지 않는다
  EXPECT_TRUE(gone) << "render child " << child << " outlived its parent";
#endif
}

}  // namespace
}  // namespace onpdf::engine

// 테스트 보조: 렌더 자식을 하나 낳고 pid 를 파일에 적은 뒤 (죽을 때까지) 기다린다 — 앱 부모 흉내
int run_orphan_parent(const char* pidfile) {
  using namespace onpdf;
  auto to_child = platform::Pipe::create();
  auto from_child = platform::Pipe::create();
  if (!to_child || !from_child) return 2;
  platform::ChildProcess::Spawn spawn;
  spawn.exe = onpdf::engine::self_exe;
  spawn.child_read = to_child->read.native();
  spawn.child_write = from_child->write.native();
  const auto [in_str, out_str] = platform::ChildProcess::child_handle_strings(spawn);
  spawn.args = {"--render-child", in_str, out_str};
  auto child = platform::ChildProcess::spawn(spawn);
  if (!child) return 3;
  to_child->read.close();
  from_child->write.close();
  {
    std::ofstream out(std::string(pidfile) + ".tmp");
    out << child->pid() << "\n";
  }
  std::filesystem::rename(std::string(pidfile) + ".tmp", pidfile);
  std::this_thread::sleep_for(std::chrono::seconds(60));
  return 0;
}

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "--render-child") == 0) {
    return onpdf::engine::run_render_child(argc, argv);
  }
  if (argc >= 3 && std::strcmp(argv[1], "--orphan-parent") == 0) {
    onpdf::engine::self_exe = std::filesystem::absolute(argv[0]);
    return run_orphan_parent(argv[2]);
  }
  onpdf::engine::self_exe = std::filesystem::absolute(argv[0]);
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// 문서 탭 4단계 (#485): 안 보는 탭은 쪽 미리보기 타일만 남기고 요청하지 않는다, 렌더 자식은
// 최근에 본 탭만 쥐고(한도는 훅으로 낮춘다) 돌아오면 다시 붙인다 — 편집한 문서는 지금 내용으로,
// 탭 상한을 넘는 열기는 안내 한 번으로 거절하고 남은 여는 대기열을 비운다. 자식은 테스트 바이너리
// 자신(test_main 분기)

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/render_process.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_session.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "main_window.h"
#include "settings.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QMessageBox>
#include <QScrollBar>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>
#include <memory>
#include <string>

namespace onpdf::app {
namespace {

using namespace std::chrono_literals;
using onpdf::test::find_dialog;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString q(const std::filesystem::path& path) {
  return QString::fromStdString(onpdf::path_to_utf8(path));
}

class TabResourcesTest : public ::testing::Test {
 protected:
  TabResourcesTest() : worker_(options()) {
    Settings().set_render_process(true);  // 기본 켬(#147)이지만 기본값과 무관하게 명시한다
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->resize(1000, 800);
    window_->show();
  }
  ~TabResourcesTest() override {
    if (QWidget* box = find_dialog("tab_limit_notice")) box->close();
    window_.reset();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  MainWindow& w() { return *window_; }
  DocumentView* view() { return window_->document_view(); }
  DocumentTabBar* tabs() const { return window_->top_bar()->document_tabs(); }
  QAction* action(const char* name) const {
    return window_->findChild<QAction*>(QString::fromLatin1(name));
  }
  std::filesystem::path copy(const char* name, const std::string& as) {
    const auto target = dir_ / as.c_str();
    std::filesystem::copy_file(testdata(name), target);
    return target;
  }
  bool shows(const std::filesystem::path& path) const {
    return window_->windowTitle().contains(q(path.filename())) &&
           window_->document_view()->has_document();
  }
  bool open_path(const std::filesystem::path& path) {
    window_->open_file(q(path));
    return spin_until([&] { return shows(path); });
  }
  // 보이는 타일이 다 왔다 (배율 타일이 적어도 하나 — 미리보기만이 아니다)
  bool full_tiles(DocumentView* v) {
    return spin_until([&] {
      if (v->pending_visible_tiles() != 0) return false;
      const auto keys = v->cache_keys();
      return std::any_of(keys.begin(), keys.end(),
                         [&](const view::TileKey& k) { return !v->is_preview_key(k); });
    });
  }
  bool only_previews(DocumentView* v) {
    const auto keys = v->cache_keys();
    return std::all_of(keys.begin(), keys.end(),
                       [&](const view::TileKey& k) { return v->is_preview_key(k); });
  }
  // 지금 탭의 자식이 붙었다 (다시 붙이기는 워커 작업이다)
  bool child_attached() {
    return spin_until([&] {
      return w().render_process() != nullptr && w().session().handle().uses_render_process();
    });
  }
  bool idle() const { return !window_->edit_controller()->busy() && !window_->saving(); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

TEST_F(TabResourcesTest, BackgroundTabKeepsOnlyPreviewTiles) {
  const auto a = copy("korean-embedded.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  DocumentView* a_view = view();
  a_view->set_zoom(2.0);
  ASSERT_TRUE(full_tiles(a_view));
  ASSERT_GT(a_view->cache_stats().count, 1u);

  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  EXPECT_FALSE(a_view->is_active());
  EXPECT_TRUE(view()->is_active());
  EXPECT_GT(a_view->cache_stats().count, 0u);  // 미리보기는 남는다 — 돌아오면 바로 보인다
  EXPECT_TRUE(only_previews(a_view));
  EXPECT_EQ(a_view->scheduler_stats().requested, 0);  // 새 스케줄러 — 걸린 요청이 없다

  // 돌아오면 같은 배율의 타일을 다시 받는다
  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  EXPECT_TRUE(a_view->is_active());
  EXPECT_DOUBLE_EQ(a_view->zoom(), 2.0);
  EXPECT_TRUE(full_tiles(a_view));
}

TEST_F(TabResourcesTest, HiddenViewRequestsNothing) {
  ASSERT_TRUE(open_path(copy("simple.pdf", "a.pdf")));
  DocumentView* a_view = view();
  ASSERT_TRUE(full_tiles(a_view));
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  const auto keys = a_view->cache_keys();
  // 안 보는 뷰를 굴려도(자식 위젯의 크기 변화·설정 반영 같은 일) 요청하지 않는다
  a_view->verticalScrollBar()->setValue(a_view->verticalScrollBar()->maximum());
  a_view->set_zoom(1.5);
  onpdf::test::pump_events(100);
  EXPECT_EQ(a_view->scheduler_stats().requested, 0);
  EXPECT_EQ(a_view->cache_keys().size(), keys.size());
}

TEST_F(TabResourcesTest, OnlyRecentTabsKeepRenderChildren) {
  w().set_render_process_limit_for_testing(2);
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(child_attached());
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  EXPECT_EQ(w().live_render_processes(), 2);
  ASSERT_TRUE(open_path(copy("simple.pdf", "c.pdf")));
  EXPECT_EQ(w().live_render_processes(), 2);  // 가장 오래 안 본 a 의 자식을 뗐다

  // a 로 돌아오면 새 자식이 붙고, 이번에는 b 가 떨어진다
  action("prev_tab")->trigger();
  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  ASSERT_TRUE(child_attached());
  EXPECT_EQ(w().live_render_processes(), 2);
  view()->set_zoom(1.7);  // 붙은 뒤의 요청은 자식이 그린다
  ASSERT_TRUE(full_tiles(view()));
  EXPECT_GT(w().render_process()->stats().rendered, 0u);
  EXPECT_EQ(w().render_process()->stats().restarts, 0);
}

TEST_F(TabResourcesTest, EditedTabReattachesWithEdits) {
  w().set_render_process_limit_for_testing(1);
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  const engine::PageSize upright = w().session().info().page_sizes.at(0);
  w().rotate_current_page(1);
  ASSERT_TRUE(spin_until([&] { return idle() && w().isWindowModified(); }));
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));  // a 의 자식을 뗀다
  EXPECT_EQ(w().live_render_processes(), 1);

  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  ASSERT_TRUE(child_attached());
  // 자식이 디스크 파일(돌리기 전)이 아니라 지금 내용(돌린 쪽)을 연다
  const auto before = w().render_process()->stats().rendered;
  engine::RenderOptions opts;
  opts.scale = 0.5f;
  auto future = w().session().handle().render_page(0, opts, engine::Priority::kHigh);
  ASSERT_EQ(future.wait_for(30s), std::future_status::ready);
  auto bitmap = future.get();
  ASSERT_TRUE(bitmap.has_value()) << bitmap.error().message;
  EXPECT_EQ(w().render_process()->stats().rendered, before + 1);
  EXPECT_NEAR(bitmap->width, upright.height * 0.5, 1.0);
  EXPECT_NEAR(bitmap->height, upright.width * 0.5, 1.0);
}

TEST_F(TabResourcesTest, RenderSettingOffDoesNotReattach) {
  w().set_render_process_limit_for_testing(1);
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  w().settings().set_render_process(false);
  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  EXPECT_EQ(w().render_process(), nullptr);  // 워커 렌더
  view()->set_zoom(1.6);
  EXPECT_TRUE(full_tiles(view()));
}

TEST_F(TabResourcesTest, TabLimitRefusesNewTab) {
  w().set_tab_limit_for_testing(2);
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("simple.pdf", "b.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(b));
  w().open_file(q(copy("simple.pdf", "c.pdf")));
  ASSERT_TRUE(spin_until([] { return find_dialog("tab_limit_notice") != nullptr; }));
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_TRUE(shows(b));  // 보던 탭 그대로
  find_dialog("tab_limit_notice")->close();
  // 이미 연 파일은 그 탭으로 간다 (새 탭이 아니다)
  EXPECT_TRUE(open_path(a));
  EXPECT_EQ(tabs()->count(), 2);
}

TEST_F(TabResourcesTest, QueueStopsAtTabLimit) {
  w().set_tab_limit_for_testing(2);
  w().open_files({q(copy("simple.pdf", "a.pdf")), q(copy("simple.pdf", "b.pdf")),
                  q(copy("simple.pdf", "c.pdf")), q(copy("simple.pdf", "d.pdf"))});
  ASSERT_TRUE(spin_until([] { return find_dialog("tab_limit_notice") != nullptr; }));
  auto* box = qobject_cast<QMessageBox*>(find_dialog("tab_limit_notice"));
  ASSERT_NE(box, nullptr);
  EXPECT_TRUE(box->informativeText().contains(QStringLiteral("2")))
      << box->informativeText().toStdString();
  EXPECT_EQ(tabs()->count(), 2);
  box->close();
  onpdf::test::pump_events(100);
  // 대기열이 멈추지 않았다: 다음 열기도 바로 같은 안내로 끝난다
  w().open_file(q(copy("simple.pdf", "e.pdf")));
  EXPECT_TRUE(spin_until([] { return find_dialog("tab_limit_notice") != nullptr; }));
  EXPECT_EQ(tabs()->count(), 2);
}

// 같은 탭 다시 열기(되돌리기)는 옛 자식을 떼고 새 자식을 쥔 채 연다 — 열기가 실패해 지금 문서가 남으면
// 그 문서에 새 자식을 붙인다. 떼인 채 워커로만 그리면 안 된다 (리뷰 W1)
TEST_F(TabResourcesTest, FailedReopenAttachesNewRenderChild) {
  DocumentSession session(worker_, dispatcher_);
  const auto make = [] {
    engine::RenderProcess::Options o;
    o.exe = onpdf::path_from_utf8(QCoreApplication::applicationFilePath().toStdString());
    o.use_system_fonts = false;
    return std::make_shared<engine::RenderProcess>(std::move(o));
  };
  int opened = 0;
  int failed = 0;
  QObject::connect(&session, &DocumentSession::opened, [&] { ++opened; });
  QObject::connect(&session, &DocumentSession::open_failed, [&] { ++failed; });
  session.set_render_process(make());
  session.open(q(copy("simple.pdf", "a.pdf")));
  ASSERT_TRUE(spin_until([&] { return opened == 1; }));
  ASSERT_TRUE(session.handle().uses_render_process());
  engine::RenderProcessReaper reaper;
  for (auto& process : session.release_render_process()) reaper.release(process);
  EXPECT_FALSE(session.handle().uses_render_process());
  session.set_render_process(make());
  session.open(q(dir_ / "missing.pdf"));
  ASSERT_TRUE(spin_until([&] { return failed == 1; }));
  EXPECT_TRUE(session.has_document()) << "실패한 열기는 지금 문서를 남긴다";
  EXPECT_TRUE(spin_until([&] { return session.handle().uses_render_process(); }));
  engine::RenderOptions options;
  options.scale = 0.5f;
  auto bitmap = session.handle().render_page(0, options).get();
  ASSERT_TRUE(bitmap) << bitmap.error().message;
  for (auto& process : session.release_render_process()) reaper.release(process);
}

}  // namespace
}  // namespace onpdf::app

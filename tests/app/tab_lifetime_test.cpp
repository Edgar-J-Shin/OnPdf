// 문서 탭 3단계 (#484): 탭마다 세션 표식·멈춘 작업의 탭 이름. (다음 커밋: 여는 대기열·충돌 안내
// 목록·복구 목록·종료 질문)

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "crash_report.h"
#include "dialog_helpers.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "main_window.h"
#include "settings.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QFileInfo>
#include <QMessageBox>
#include <QTimer>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <latch>
#include <memory>
#include <string>

namespace onpdf::app {
namespace {

using namespace std::chrono_literals;
using onpdf::test::find_any_dialog;
using onpdf::test::find_dialog;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString q(const std::filesystem::path& path) {
  return QString::fromStdString(onpdf::path_to_utf8(path));
}

// 메시지 상자의 role 단추를 누른다
void click_role(QWidget* w, QMessageBox::ButtonRole role) {
  auto* box = qobject_cast<QMessageBox*>(w);
  if (box == nullptr) return;
  for (QAbstractButton* button : box->buttons()) {
    if (box->buttonRole(button) != role) continue;
    button->click();
    return;
  }
}

// 이름 없는 다음 모달(열기 실패 경고)을 확인으로 닫는다
void accept_next_dialog() {
  auto* poll = new QTimer();
  poll->setInterval(10);
  QObject::connect(poll, &QTimer::timeout, poll, [poll] {
    auto* box = qobject_cast<QMessageBox*>(find_any_dialog());
    if (box == nullptr) return;
    poll->stop();
    poll->deleteLater();
    box->accept();
  });
  poll->start();
}

// 표식 목록에서 그 파일의 칸
std::optional<SessionMarker> marker_of(const std::filesystem::path& path) {
  for (const SessionMarker& m : Settings().session_markers())
    if (m.path == marker_path(q(path))) return m;
  return std::nullopt;
}

class TabLifetimeTest : public ::testing::Test {
 protected:
  TabLifetimeTest() : worker_(options()) {
    Settings().clear_session_marker();
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->resize(1200, 900);
    window_->show();
  }
  ~TabLifetimeTest() override {
    window_.reset();
    Settings().clear_session_marker();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  MainWindow& w() { return *window_; }
  DocumentTabBar* tabs() const { return window_->top_bar()->document_tabs(); }
  QAction* action(const char* name) const {
    return window_->findChild<QAction*>(QString::fromLatin1(name));
  }
  std::filesystem::path copy(const char* name, const std::string& as = {}) {
    const std::string file = as.empty() ? std::string(name) : as;
    const auto target = dir_ / file.c_str();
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

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

// 4. 탭마다 표식 한 칸: 닫은 탭·열지 못한 파일의 칸만 지우고, 정상 종료는 전부 지운다
TEST_F(TabLifetimeTest, EachTabHasItsMarker) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("bookmarks.pdf", "b 한글.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(b));
  ASSERT_TRUE(spin_until([&] {
    const auto ma = marker_of(a);
    const auto mb = marker_of(b);
    return ma && mb && ma->stage == QStringLiteral("viewing") &&
           mb->stage == QStringLiteral("viewing");
  }));
  EXPECT_EQ(Settings().session_markers().size(), 2);
  // 열지 못한 파일: 그 칸만 지우고 다른 탭 칸은 남는다
  const auto bad = dir_ / "bad.pdf";
  std::ofstream(bad) << "not a pdf";
  accept_next_dialog();
  w().open_file(q(bad));
  ASSERT_TRUE(spin_until([&] {
    return !marker_of(bad) && Settings().session_markers().size() == 2 && !find_any_dialog();
  }));
  EXPECT_EQ(tabs()->count(), 2);
  // b 탭 닫기 → a 칸만
  ASSERT_TRUE(shows(b));
  action("close_tab")->trigger();
  ASSERT_TRUE(spin_until([&] { return shows(a); }));
  EXPECT_TRUE(marker_of(a).has_value());
  EXPECT_FALSE(marker_of(b).has_value());
  // 정상 종료
  w().close();
  ASSERT_TRUE(spin_until([&] { return !w().isVisible(); }));
  EXPECT_TRUE(Settings().session_markers().isEmpty());
}

// 5. 마지막 동작은 지금 탭의 칸에 적힌다
TEST_F(TabLifetimeTest, LastActionFollowsCurrentTab) {
  const auto a = copy("bookmarks.pdf", "a.pdf");
  const auto b = copy("mixed-sizes.pdf", "b.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(b));
  w().document_view()->go_to_page(4);
  ASSERT_TRUE(spin_until([&] {
    const auto mb = marker_of(b);
    return mb && mb->last_action == QStringLiteral("render p.5");
  }));
  EXPECT_NE(marker_of(a)->last_action, QStringLiteral("render p.5"));
  // a 탭으로 가서 같은 쪽으로 — a 칸만 바뀐다 (같은 동작이어도 칸이 다르면 적는다)
  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  w().document_view()->go_to_page(4);
  ASSERT_TRUE(spin_until([&] {
    const auto ma = marker_of(a);
    return ma && ma->last_action == QStringLiteral("render p.5");
  }));
  w().document_view()->go_to_page(6);
  ASSERT_TRUE(
      spin_until([&] { return marker_of(a)->last_action == QStringLiteral("render p.7"); }));
  EXPECT_EQ(marker_of(b)->last_action, QStringLiteral("render p.5"));
}

// 8. 멈춘 작업이 다른 탭 문서의 것이면 그 파일 이름으로 묻고, 강제 종료 표식도 그 칸에
TEST_F(TabLifetimeTest, StallNamesTheTabsFile) {
  std::vector<int> exit_codes;
  w().set_stall_threshold(200ms);
  w().set_force_exit_hook([&](int code) { exit_codes.push_back(code); });
  const auto a = copy("simple.pdf", "front.pdf");
  const auto b = copy("bookmarks.pdf", "background.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(b));
  const engine::DocumentId b_id = w().session().handle().id();
  action("prev_tab")->trigger();
  ASSERT_TRUE(shows(a));
  auto entered = std::make_shared<std::latch>(1);
  auto release = std::make_shared<std::latch>(1);
  worker_.post(
      [entered, release](bool) {
        entered->count_down();
        release->wait();
      },
      engine::Priority::kNormal, engine::TaskKind::kRender, 3, b_id);
  entered->wait();
  ASSERT_TRUE(spin_until([] { return find_dialog("worker_stalled") != nullptr; }, 5000));
  auto* box = qobject_cast<QMessageBox*>(find_dialog("worker_stalled"));
  ASSERT_NE(box, nullptr);
  EXPECT_TRUE(box->text().contains(QStringLiteral("background.pdf"))) << box->text().toStdString();
  EXPECT_FALSE(box->text().contains(QStringLiteral("front.pdf")));
  click_role(box, QMessageBox::DestructiveRole);  // 강제 종료 (훅)
  EXPECT_EQ(exit_codes, std::vector<int>{3});
  EXPECT_EQ(marker_of(b)->stage, QStringLiteral("forced-quit"));
  EXPECT_EQ(marker_of(b)->last_action, QStringLiteral("render p.4"));
  EXPECT_EQ(marker_of(a)->stage, QStringLiteral("viewing"));
  release->count_down();
  ASSERT_TRUE(spin_until([&] { return !w().worker_stalled(); }));
}

}  // namespace
}  // namespace onpdf::app

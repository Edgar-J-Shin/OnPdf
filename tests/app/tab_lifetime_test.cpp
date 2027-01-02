// 문서 탭 3단계 (#484): 종료 질문(수정된 탭 여럿)·탭마다 세션 표식·멈춘 작업의 탭 이름·여는
// 대기열·충돌 안내 목록·복구 목록. 원래 경로로 저장할 수 있는 테스트는 임시 폴더 사본을 연다.

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "crash_report.h"
#include "dialog_helpers.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "main_window.h"
#include "recovery_store.h"
#include "settings.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QDir>
#include <QListWidget>
#include <QPushButton>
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
using onpdf::test::when_dialog;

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
    reset();
    make_window();
  }
  ~TabLifetimeTest() override {
    window_.reset();
    reset();
  }
  static void reset() {
    Settings().clear_session_marker();
    QDir(recovery::root()).removeRecursively();
  }
  // 지금 창을 닫지 않고 없앤다 = 비정상 종료. 표식·복구 파일이 남는다
  MainWindow& make_window() {
    window_.reset();
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->set_recovery_delay(1ms);
    window_->resize(1200, 900);
    window_->show();
    return *window_;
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
  bool idle() const { return !window_->edit_controller()->busy() && !window_->saving(); }
  // 수정한 두 탭 (a 다음 b — b 가 지금 탭)
  bool open_two_modified(const std::filesystem::path& a, const std::filesystem::path& b) {
    for (const auto& path : {a, b}) {
      if (!open_path(path)) return false;
      window_->rotate_current_page(1);
      if (!spin_until([&] { return idle() && window_->isWindowModified(); })) return false;
    }
    return true;
  }
  // 막대의 탭 이름 (왼쪽부터)
  QStringList tab_titles() {
    while (tabs()->current() > 0) action("prev_tab")->trigger();
    QStringList titles;
    for (int i = 0; i < tabs()->count(); ++i) {
      titles.append(tabs()->current_title());
      action("next_tab")->trigger();
    }
    return titles;
  }
  static int written_recoveries() {
    int n = 0;
    for (const QFileInfo& dir :
         QDir(recovery::root()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      if (QFileInfo::exists(QDir(dir.absoluteFilePath()).filePath(QStringLiteral("info.ini")))) ++n;
    }
    return n;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

void click_named(QWidget* box, const char* name) {
  box->findChild<QAbstractButton*>(QString::fromLatin1(name))->click();
}

// 1. 수정된 탭이 둘이면 먼저 한 번에 묻고, [하나씩 확인] 이면 지금 탭부터 저장 질문
TEST_F(TabLifetimeTest, QuitWithTwoModifiedTabsReviewsEach) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("simple.pdf", "b.pdf");
  ASSERT_TRUE(open_two_modified(a, b));
  QString listed;
  when_dialog("unsaved_documents", [&](QWidget* box) {
    listed = qobject_cast<QMessageBox*>(box)->text() + QLatin1Char('\n') +
             qobject_cast<QMessageBox*>(box)->informativeText();
    click_named(box, "unsaved_review");
  });
  QStringList asked;
  when_dialog("save_changes_question", [&](QWidget* first) {
    asked << tabs()->current_title();
    click_role(first, QMessageBox::DestructiveRole);  // 저장 안 함
    when_dialog("save_changes_question", [&](QWidget* second) {
      asked << tabs()->current_title();
      click_role(second, QMessageBox::DestructiveRole);
    });
  });
  w().close();
  ASSERT_TRUE(spin_until([&] { return !w().isVisible(); }));
  EXPECT_EQ(asked, (QStringList{QStringLiteral("b.pdf"), QStringLiteral("a.pdf")}));
  EXPECT_TRUE(listed.contains(QStringLiteral("a.pdf")) && listed.contains(QStringLiteral("b.pdf")))
      << listed.toStdString();
  EXPECT_TRUE(listed.contains(QStringLiteral("2"))) << "개수";
}

// 2. [모두 저장 안 함]: 더 묻지 않고 닫는다. 파일은 그대로, 복구 파일도 지운다
TEST_F(TabLifetimeTest, QuitDiscardAllKeepsFiles) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("mixed-sizes.pdf", "b.pdf");
  const auto a_bytes = onpdf::test::read_bytes(a);
  const auto b_bytes = onpdf::test::read_bytes(b);
  ASSERT_TRUE(open_two_modified(a, b));
  ASSERT_TRUE(spin_until([] { return written_recoveries() == 2; }));
  when_dialog("unsaved_documents", [](QWidget* box) { click_named(box, "unsaved_discard_all"); });
  bool asked = false;
  QTimer watch;  // 이 테스트 안에서만 — when_dialog 는 뜨지 않으면 다음 테스트까지 남는다
  QObject::connect(&watch, &QTimer::timeout, [&] {
    if (QWidget* box = find_dialog("save_changes_question")) {
      asked = true;
      click_role(box, QMessageBox::RejectRole);
    }
  });
  watch.start(10);
  w().close();
  ASSERT_TRUE(spin_until([&] { return !w().isVisible(); }));
  EXPECT_FALSE(asked);
  EXPECT_EQ(onpdf::test::read_bytes(a), a_bytes);
  EXPECT_EQ(onpdf::test::read_bytes(b), b_bytes);
  EXPECT_EQ(written_recoveries(), 0);
  EXPECT_TRUE(Settings().session_markers().isEmpty());
}

// 3. [취소]: 창·탭·수정 표시 그대로
TEST_F(TabLifetimeTest, QuitCancelKeepsWindow) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("simple.pdf", "b.pdf");
  ASSERT_TRUE(open_two_modified(a, b));
  bool shown = false;
  when_dialog("unsaved_documents", [&](QWidget* box) {
    shown = true;
    click_named(box, "unsaved_cancel");
  });
  w().close();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  onpdf::test::pump_events(100);
  EXPECT_TRUE(w().isVisible());
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_TRUE(w().isWindowModified());
  EXPECT_EQ(find_dialog("save_changes_question"), nullptr);
}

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

// 6. 지난 실행의 표식이 둘 이상이면 같은 안내 상자에 목록. [모두 다시 열기] 는 차례로 연다
TEST_F(TabLifetimeTest, CrashNoticeListsDocuments) {
  const auto a = copy("simple.pdf", "first.pdf");
  const auto b = copy("bookmarks.pdf", "두번째.pdf");
  {
    Settings s;
    for (const auto& path : {a, b}) {
      SessionMarker m;
      m.path = marker_path(q(path));
      m.stage = QStringLiteral("viewing");
      m.last_action = QStringLiteral("render p.2");
      m.version = QStringLiteral("0.23.2");
      s.set_session_marker(m);
    }
  }
  QString text;
  QString reopen_label;
  when_dialog("crash_notice", [&](QWidget* d) {
    auto* box = qobject_cast<QMessageBox*>(d);
    text = box->text();
    auto* reopen = box->findChild<QPushButton*>(QStringLiteral("crash_notice_open"));
    reopen_label = reopen->text();
    reopen->click();
  });
  EXPECT_FALSE(w().maybe_show_crash_notice(q(b))) << "목록의 파일은 안내가 연다";
  EXPECT_TRUE(text.contains(QStringLiteral("first.pdf"))) << text.toStdString();
  EXPECT_TRUE(text.contains(QStringLiteral("두번째.pdf"))) << text.toStdString();
  EXPECT_EQ(reopen_label, QStringLiteral("모두 다시 열기"));
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 2 && !w().session().path().isEmpty(); }));
  ASSERT_TRUE(spin_until([&] { return Settings().session_markers().size() == 2; }));
  EXPECT_EQ(tab_titles(), (QStringList{QStringLiteral("first.pdf"), QStringLiteral("두번째.pdf")}));

  // 목록에 없는 명령줄 파일은 연다. 없는 파일만 남았으면 다시 열기 단추가 없다
  w().close();
  ASSERT_TRUE(spin_until([&] { return !w().isVisible(); }));
  make_window();
  {
    Settings s;
    for (const char* name : {"gone-1.pdf", "gone-2.pdf"}) {
      SessionMarker m;
      m.path = marker_path(q(dir_ / name));
      m.stage = QStringLiteral("opening");
      s.set_session_marker(m);
    }
  }
  bool had_reopen = true;
  when_dialog("crash_notice", [&](QWidget* d) {
    had_reopen = d->findChild<QPushButton*>(QStringLiteral("crash_notice_open")) != nullptr;
    d->findChild<QPushButton*>(QStringLiteral("crash_notice_leave"))->click();
  });
  EXPECT_TRUE(w().maybe_show_crash_notice(q(a)));
  EXPECT_FALSE(had_reopen);
  EXPECT_TRUE(Settings().session_markers().isEmpty()) << "안내는 한 번만";
}

// 7. 복구 파일이 둘 이상이면 체크 목록: 고른 것만 되살리거나 버리고 나머지는 남는다
TEST_F(TabLifetimeTest, RecoveryListRestoresChosen) {
  Settings().set_crash_notice(false);  // 표식 안내는 상태 표시줄로만
  const auto a = copy("simple.pdf", "keep.pdf");
  const auto b = copy("mixed-sizes.pdf", "later.pdf");
  ASSERT_TRUE(open_path(a));
  w().rotate_current_page(1);
  ASSERT_TRUE(spin_until([&] { return idle() && w().isWindowModified(); }));
  ASSERT_TRUE(open_path(b));
  w().rotate_current_page(1);
  ASSERT_TRUE(spin_until([&] { return idle() && w().isWindowModified(); }));
  ASSERT_TRUE(spin_until([] { return written_recoveries() == 2; }));

  make_window();  // 비정상 종료
  ASSERT_EQ(recovery::pending().size(), 2u);
  int rows = 0;
  when_dialog("recovery_list", [&](QWidget* d) {
    auto* list = d->findChild<QListWidget*>(QStringLiteral("recovery_items"));
    rows = list->count();
    for (int i = 0; i < list->count(); ++i) {
      if (list->item(i)->text().contains(QStringLiteral("later.pdf")))
        list->item(i)->setCheckState(Qt::Unchecked);
    }
    d->findChild<QPushButton*>(QStringLiteral("recovery_restore"))->click();
  });
  EXPECT_TRUE(w().maybe_show_crash_notice(QString()) == false);
  EXPECT_EQ(rows, 2);
  ASSERT_TRUE(spin_until([&] { return shows(a) && idle(); }));
  EXPECT_TRUE(w().isWindowModified()) << "되살린 편집";
  EXPECT_EQ(tabs()->count(), 1);
  const std::vector<recovery::Entry> left = recovery::pending();  // 되살린 것은 이 창이 쥔다
  ASSERT_EQ(left.size(), 1u);
  EXPECT_EQ(QFileInfo(left.front().original).fileName(), QStringLiteral("later.pdf"));

  // [버리기] 는 고른 것만
  make_window();
  ASSERT_EQ(recovery::pending().size(), 2u);
  when_dialog("recovery_list", [&](QWidget* d) {
    auto* list = d->findChild<QListWidget*>(QStringLiteral("recovery_items"));
    for (int i = 0; i < list->count(); ++i) {
      if (list->item(i)->text().contains(QStringLiteral("keep.pdf")))
        list->item(i)->setCheckState(Qt::Unchecked);
    }
    d->findChild<QPushButton*>(QStringLiteral("recovery_discard"))->click();
  });
  EXPECT_TRUE(w().maybe_show_crash_notice(QString()));
  EXPECT_EQ(tabs()->count(), 0) << "막대는 문서 있는 탭만 — 시작 화면 그대로";
  EXPECT_FALSE(w().document_view()->has_document());
  ASSERT_EQ(recovery::pending().size(), 1u);
  EXPECT_EQ(QFileInfo(recovery::pending().front().original).fileName(), QStringLiteral("keep.pdf"));
}

// 9. 차례로 여는 대기열: 도는 동안의 다른 열기도 뒤에 붙고, 모두 그 순서로 탭이 된다
TEST_F(TabLifetimeTest, OpenQueueKeepsOrder) {
  const auto a = copy("simple.pdf", "q1.pdf");
  const auto b = copy("bookmarks.pdf", "q2.pdf");
  const auto c = copy("mixed-sizes.pdf", "q3.pdf");
  const auto d = copy("simple.pdf", "q4.pdf");
  w().open_files({q(a), q(b), q(c)});
  w().open_file(q(d));  // 사용자가 도중에 — 앞의 열기를 버리지 않는다
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 4 && shows(d); }));
  EXPECT_EQ(tab_titles(), (QStringList{QStringLiteral("q1.pdf"), QStringLiteral("q2.pdf"),
                                       QStringLiteral("q3.pdf"), QStringLiteral("q4.pdf")}));
  // 같은 파일이 섞여도 그 탭으로 가고 다음으로 넘어간다
  const auto e = copy("simple.pdf", "q5.pdf");
  w().open_files({q(b), q(e)});
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 5 && shows(e); }));
}

}  // namespace
}  // namespace onpdf::app

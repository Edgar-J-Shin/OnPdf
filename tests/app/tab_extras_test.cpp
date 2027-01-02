// 문서 탭 5단계 (#486): 순서 바꾸기·탭 메뉴(여러 탭 닫기·경로 복사)·설정 "새 탭으로 열기" 끔의
// 바꿔 열기·닫은 탭 다시 열기. 막대 끌기 자체는 top_bar_test 의 DocumentTabBarLayout

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "crash_report.h"
#include "design/platform.h"
#include "dialog_helpers.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "main_window.h"
#include "recent_documents.h"
#include "settings.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QMenu>
#include <QMessageBox>
#include <QTimer>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>

namespace onpdf::app {
namespace {

using onpdf::test::find_dialog;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

QString q(const std::filesystem::path& path) {
  return QString::fromStdString(onpdf::path_to_utf8(path));
}

void click_role(QWidget* w, QMessageBox::ButtonRole role) {
  auto* box = qobject_cast<QMessageBox*>(w);
  if (box == nullptr) return;
  for (QAbstractButton* button : box->buttons()) {
    if (box->buttonRole(button) != role) continue;
    button->click();
    return;
  }
}

void click_named(QWidget* box, const char* name) {
  box->findChild<QAbstractButton*>(QString::fromLatin1(name))->click();
}

std::optional<SessionMarker> marker_of(const std::filesystem::path& path) {
  for (const SessionMarker& m : Settings().session_markers())
    if (m.path == marker_path(q(path))) return m;
  return std::nullopt;
}

class TabExtrasTest : public ::testing::Test {
 protected:
  TabExtrasTest() : worker_(options()) {
    Settings().clear_session_marker();
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->resize(1200, 900);
    window_->show();
  }
  ~TabExtrasTest() override {
    for (const char* name : {"tab_limit_notice", "document_tab_menu"})
      if (QWidget* w = find_dialog(name)) w->close();
    if (auto* menu = window_->findChild<QMenu*>(QStringLiteral("document_tab_menu"))) menu->close();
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
  bool idle() const { return !window_->edit_controller()->busy() && !window_->saving(); }
  bool modify() {
    window_->rotate_current_page(1);
    return spin_until([&] { return idle() && window_->isWindowModified(); });
  }
  // 막대의 탭 이름 (왼쪽부터) — 지금 탭을 바꾸지 않는다
  QStringList titles() const {
    QStringList out;
    for (int i = 0; i < tabs()->count(); ++i) {
      auto* tab = tabs()->findChild<QAbstractButton*>(QStringLiteral("document_tab_%1").arg(i));
      out.append(tab != nullptr ? tab->text() : QString());
    }
    return out;
  }
  // index 번째 탭의 메뉴를 열고 name 동작을 돌려준다 (메뉴는 연 채로)
  QAction* tab_menu_action(int index, const char* name) {
    emit tabs()->context_menu_requested(index, QPoint(10, 10));
    auto* menu = window_->findChild<QMenu*>(QStringLiteral("document_tab_menu"));
    if (menu == nullptr) return nullptr;
    for (QAction* a : menu->actions())
      if (a->objectName() == QLatin1String(name)) return a;
    return nullptr;
  }
  void close_tab_menu() {
    for (QMenu* menu : window_->findChildren<QMenu*>(QStringLiteral("document_tab_menu")))
      menu->close();
    onpdf::test::pump_events(20);
  }
  bool open_three(const std::filesystem::path& a, const std::filesystem::path& b,
                  const std::filesystem::path& c) {
    return open_path(a) && open_path(b) && open_path(c);
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

// 1. 순서를 바꿔도 지금 탭·다음 탭은 새 순서를 따른다
TEST_F(TabExtrasTest, MovingATabKeepsTheCurrentTab) {
  ASSERT_TRUE(open_three(copy("simple.pdf", "a.pdf"), copy("simple.pdf", "b.pdf"),
                         copy("simple.pdf", "c.pdf")));
  EXPECT_EQ(titles(), (QStringList{"a.pdf", "b.pdf", "c.pdf"}));
  emit tabs()->move_requested(2, 0);
  EXPECT_EQ(titles(), (QStringList{"c.pdf", "a.pdf", "b.pdf"}));
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("c.pdf"));
  EXPECT_EQ(tabs()->current(), 0);
  emit tabs()->move_requested(0, 2);  // 오른쪽으로 = 그 탭 뒤
  EXPECT_EQ(titles(), (QStringList{"a.pdf", "b.pdf", "c.pdf"}));
  emit tabs()->move_requested(0, 1);
  EXPECT_EQ(titles(), (QStringList{"b.pdf", "a.pdf", "c.pdf"}));
  action("next_tab")->trigger();  // c 다음은 처음으로
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("b.pdf"));
}

// 2. 탭 메뉴의 동작과 켜짐
TEST_F(TabExtrasTest, TabMenuOffersCommands) {
  ASSERT_TRUE(open_three(copy("simple.pdf", "a.pdf"), copy("simple.pdf", "b.pdf"),
                         copy("simple.pdf", "c.pdf")));
  for (const char* name : {"tab_menu_close", "tab_menu_close_others", "tab_menu_close_right",
                           "tab_menu_reveal", "tab_menu_copy_path"}) {
    QAction* a = tab_menu_action(1, name);
    ASSERT_NE(a, nullptr) << name;
    EXPECT_TRUE(a->isEnabled()) << name;
    close_tab_menu();
  }
  QAction* reopen = tab_menu_action(1, "tab_menu_reopen_closed");
  ASSERT_NE(reopen, nullptr);
  EXPECT_FALSE(reopen->isEnabled()) << "닫은 탭이 없다";
  close_tab_menu();
  QAction* right = tab_menu_action(2, "tab_menu_close_right");
  ASSERT_NE(right, nullptr);
  EXPECT_FALSE(right->isEnabled()) << "마지막 탭";
  close_tab_menu();
  EXPECT_FALSE(reveal_in_file_manager_text().isEmpty());
}

// 3. 다른 탭 닫기: 누른 탭만 남고 지금 탭이 된다. 수정이 없으면 묻지 않는다
TEST_F(TabExtrasTest, CloseOthersKeepsTheClickedTab) {
  ASSERT_TRUE(open_three(copy("simple.pdf", "a.pdf"), copy("simple.pdf", "b.pdf"),
                         copy("simple.pdf", "c.pdf")));
  QAction* others = tab_menu_action(1, "tab_menu_close_others");
  ASSERT_NE(others, nullptr);
  others->trigger();
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 1; }));
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("b.pdf"));
  EXPECT_EQ(find_dialog("save_changes_question"), nullptr);
  EXPECT_EQ(w().closed_tab_count(), 2);
}

// 4. 수정된 탭이 둘이면 먼저 한 번에: 취소면 그대로, 모두 저장 안 함이면 더 묻지 않는다
TEST_F(TabExtrasTest, CloseOthersAsksOnceForSeveralModified) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("simple.pdf", "b.pdf");
  ASSERT_TRUE(open_path(a) && modify());
  ASSERT_TRUE(open_path(b) && modify());
  ASSERT_TRUE(open_path(copy("simple.pdf", "c.pdf")));
  when_dialog("unsaved_documents", [](QWidget* box) { click_named(box, "unsaved_cancel"); });
  tab_menu_action(2, "tab_menu_close_others")->trigger();
  onpdf::test::pump_events(200);
  EXPECT_EQ(tabs()->count(), 3);
  bool asked = false;
  QTimer watch;
  QObject::connect(&watch, &QTimer::timeout, [&] {
    if (QWidget* box = find_dialog("save_changes_question")) {
      asked = true;
      click_role(box, QMessageBox::RejectRole);
    }
  });
  watch.start(10);
  when_dialog("unsaved_documents", [](QWidget* box) { click_named(box, "unsaved_discard_all"); });
  tab_menu_action(2, "tab_menu_close_others")->trigger();
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 1; }));
  EXPECT_FALSE(asked);
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("c.pdf"));
}

// 5. 오른쪽 탭 닫기: 저장 질문을 취소하면 거기서 멈춘다
TEST_F(TabExtrasTest, CloseRightStopsWhenSaveIsCancelled) {
  ASSERT_TRUE(open_path(copy("simple.pdf", "a.pdf")));
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")) && modify());
  ASSERT_TRUE(open_path(copy("simple.pdf", "c.pdf")));
  bool asked = false;
  when_dialog("save_changes_question", [&](QWidget* box) {
    asked = true;
    EXPECT_EQ(tabs()->current_title(), QStringLiteral("b.pdf")) << "묻는 탭이 보인다";
    click_role(box, QMessageBox::RejectRole);
  });
  tab_menu_action(0, "tab_menu_close_right")->trigger();
  ASSERT_TRUE(spin_until([&] { return asked; }));
  onpdf::test::pump_events(200);
  EXPECT_EQ(titles(), (QStringList{"a.pdf", "b.pdf", "c.pdf"}));
  // 수정이 없는 오른쪽 탭은 건너가지 않고 닫는다
  emit tabs()->move_requested(1, 2);  // a c b
  action("prev_tab")->trigger();
  action("prev_tab")->trigger();
  ASSERT_EQ(tabs()->current_title(), QStringLiteral("a.pdf"));
  when_dialog("save_changes_question", [](QWidget* box) {
    click_role(box, QMessageBox::DestructiveRole);  // 저장 안 함
  });
  tab_menu_action(0, "tab_menu_close_right")->trigger();
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 1; }));
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("a.pdf"));
}

// 6. 경로 복사는 그 파일의 플랫폼 경로
TEST_F(TabExtrasTest, CopyPathPutsNativePathOnClipboard) {
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a) && open_path(copy("simple.pdf", "b.pdf")));
  QApplication::clipboard()->clear();
  tab_menu_action(0, "tab_menu_copy_path")->trigger();
  EXPECT_EQ(QApplication::clipboard()->text(), QDir::toNativeSeparators(q(a)));
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("b.pdf")) << "지금 탭은 그대로";
}

// 7. 닫은 탭 다시 열기: 읽던 쪽으로, 나중에 닫은 것부터, 없는 파일은 건너뛴다
TEST_F(TabExtrasTest, ReopenClosedTabRestoresFileAndPage) {
  const auto m = copy("mixed-sizes.pdf", "m.pdf");
  ASSERT_TRUE(open_path(m));
  EXPECT_FALSE(w().reopen_closed_tab_action()->isEnabled());
  w().document_view()->go_to_page(4);
  ASSERT_TRUE(spin_until([&] { return w().document_view()->current_page() == 4; }));
  w().close_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !w().document_view()->has_document(); }));
  EXPECT_EQ(w().closed_tab_count(), 1);
  EXPECT_TRUE(w().reopen_closed_tab_action()->isEnabled());
  EXPECT_EQ(w().reopen_closed_tab_action()->shortcut(),
            design::shortcut(design::Shortcut::kReopenClosedTab));
  w().reopen_closed_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shows(m); }));
  EXPECT_TRUE(spin_until([&] { return w().document_view()->current_page() == 4; }));
  EXPECT_EQ(w().closed_tab_count(), 0);
  EXPECT_FALSE(w().reopen_closed_tab_action()->isEnabled());

  // 나중에 닫은 것부터
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  w().close_tab_action()->trigger();  // a
  ASSERT_TRUE(spin_until([&] { return shows(m); }));
  w().close_tab_action()->trigger();  // m
  ASSERT_TRUE(spin_until([&] { return !w().document_view()->has_document(); }));
  EXPECT_EQ(w().closed_tab_count(), 2);
  w().reopen_closed_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shows(m); }));
  // 지운 파일은 건너뛴다: a 가 남았지만 지우면 안내만
  std::filesystem::remove(a);
  w().reopen_closed_tab_action()->trigger();
  onpdf::test::pump_events(100);
  EXPECT_EQ(w().closed_tab_count(), 0);
  EXPECT_EQ(tabs()->count(), 1);

  // 상한 10
  for (int i = 0; i < MainWindow::kMaxClosedTabs + 1; ++i) {
    const auto p = copy("simple.pdf", "x" + std::to_string(i) + ".pdf");
    ASSERT_TRUE(open_path(p));
    w().close_tab_action()->trigger();
    ASSERT_TRUE(spin_until([&] { return shows(m); }));
  }
  EXPECT_EQ(w().closed_tab_count(), MainWindow::kMaxClosedTabs);
}

// 8. 설정 끔: 저장을 물은 뒤 지금 탭에서 바꿔 연다. 취소면 그대로
TEST_F(TabExtrasTest, SettingOffReplacesTheCurrentTab) {
  w().settings().set_open_in_new_tab(false);
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("mixed-sizes.pdf", "b.pdf");
  ASSERT_TRUE(open_path(a) && modify());
  bool asked = false;
  when_dialog("save_changes_question", [&](QWidget* box) {
    asked = true;
    click_role(box, QMessageBox::RejectRole);  // 취소
  });
  w().open_file(q(b));
  ASSERT_TRUE(spin_until([&] { return asked; }));
  onpdf::test::pump_events(200);
  EXPECT_TRUE(shows(a));
  EXPECT_TRUE(w().isWindowModified());
  when_dialog("save_changes_question", [](QWidget* box) {
    click_role(box, QMessageBox::DestructiveRole);  // 저장 안 함
  });
  w().open_file(q(b));
  ASSERT_TRUE(spin_until([&] { return shows(b); }));
  EXPECT_EQ(tabs()->count(), 1);
  EXPECT_FALSE(w().isWindowModified());
  EXPECT_FALSE(marker_of(a).has_value()) << "옛 문서의 표식 칸";
  EXPECT_TRUE(marker_of(b).has_value());
  EXPECT_EQ(w().closed_tab_count(), 1) << "바꿔 연 문서도 다시 열 수 있다";
  // 닫은 탭 다시 열기는 설정과 무관하게 새 탭
  w().reopen_closed_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shows(a); }));
  EXPECT_EQ(tabs()->count(), 2);
}

// 9. 설정 끔이어도 여러 파일은 탭마다
TEST_F(TabExtrasTest, SettingOffStillOpensSeveralFilesInTabs) {
  w().settings().set_open_in_new_tab(false);
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("simple.pdf", "b.pdf");
  w().open_files({q(a), q(b)});
  ASSERT_TRUE(spin_until([&] { return tabs()->count() == 2 && shows(b); }));
}

// 10. 탭 상한이면 다시 열지 않고 목록에 남긴다
TEST_F(TabExtrasTest, ReopenAtTabLimitKeepsTheEntry) {
  w().set_tab_limit_for_testing(1);
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  w().close_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !w().document_view()->has_document(); }));
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  w().reopen_closed_tab_action()->trigger();
  EXPECT_TRUE(spin_until([] { return find_dialog("tab_limit_notice") != nullptr; }));
  EXPECT_EQ(w().closed_tab_count(), 1);
  EXPECT_EQ(tabs()->count(), 1);
}

// 11. 리뷰 C1: 수정은 없어도 리댁션 표시가 남은 안 보는 탭은 닫기 전에 묻는다 (#207)
TEST_F(TabExtrasTest, CloseOthersAsksAboutPendingRedactionMarks) {
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  w().document_view()->add_redaction_marks({{0, {100, 100, 80, 40}}});
  ASSERT_EQ(w().document_view()->redaction_marks().size(), 1u);
  ASSERT_FALSE(w().isWindowModified());
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));  // a 는 안 보는 탭
  bool asked = false;
  onpdf::test::answer_message_box("redaction_pending", QMessageBox::RejectRole, &asked);
  QAction* others = tab_menu_action(1, "tab_menu_close_others");
  ASSERT_NE(others, nullptr);
  others->trigger();
  ASSERT_TRUE(spin_until([&] { return asked; }));
  onpdf::test::pump_events(50);
  EXPECT_EQ(tabs()->count(), 2) << "취소하면 닫지 않는다";
  EXPECT_TRUE(shows(a)) << "묻는 탭이 보인다";
  EXPECT_EQ(w().document_view()->redaction_marks().size(), 1u);
  close_tab_menu();
}

}  // namespace
}  // namespace onpdf::app

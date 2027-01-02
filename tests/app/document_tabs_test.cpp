// 문서 탭 2단계 (#483): 새 탭 열기·같은 파일 전환·탭마다 보기와 실행 취소·탭 닫기와 저장 질문·
// 숨은 탭의 늦은 결과·창 닫기·넘침 메뉴. 원래 경로로 저장하는 테스트는 임시 폴더 사본을 연다.

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "annotation_index.h"
#include "design/platform.h"
#include "design/shell_widgets.h"
#include "dialog_helpers.h"
#include "document_tab_bar.h"
#include "document_view.h"
#include "file_open_filter.h"
#include "main_window.h"
#include "outline_panel.h"
#include "print_job.h"
#include "start_page.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDropEvent>
#include <QFileOpenEvent>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPageSize>
#include <QPrinter>
#include <QTimer>
#include <QUrl>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>

namespace onpdf::app {
namespace {

using onpdf::test::answer_message_box;
using onpdf::test::find_dialog;
using onpdf::test::pump_events;
using onpdf::test::read_bytes;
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

class DocumentTabsTest : public ::testing::Test {
 protected:
  DocumentTabsTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentTabBar* tabs() const { return window_.top_bar()->document_tabs(); }
  QAction* action(const char* name) const {
    return window_.findChild<QAction*>(QString::fromLatin1(name));
  }
  std::filesystem::path copy(const char* name, const std::string& as = {}) {
    const std::string file = as.empty() ? std::string(name) : as;
    const auto target = dir_ / file.c_str();
    std::filesystem::copy_file(testdata(name), target);
    return target;
  }
  bool shows(const std::filesystem::path& path) const {
    return window_.windowTitle().contains(q(path.filename())) &&
           window_.document_view()->has_document();
  }
  bool open_path(const std::filesystem::path& path) {
    window_.open_file(q(path));
    return spin_until([&] { return shows(path); });
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool rotate() {
    window_.rotate_current_page(1);
    return spin_until([&] { return idle() && window_.isWindowModified(); });
  }
  double page0_width() const { return window_.session().info().page_sizes.at(0).width; }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

// 1. 다른 파일은 묻지 않고 새 탭에 열린다. 고친 탭의 수정 표시는 남는다
TEST_F(DocumentTabsTest, OpensSecondFileInNewTab) {
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));  // 묻는다면 모달이 열기를 막아 시간 초과
  EXPECT_EQ(find_dialog("save_changes_question"), nullptr);
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_EQ(tabs()->current(), 1);
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("bookmarks.pdf"));
  EXPECT_FALSE(window_.isWindowModified());
  action("prev_tab")->trigger();
  EXPECT_TRUE(shows(a));
  EXPECT_TRUE(window_.isWindowModified()) << "앞 탭의 편집은 그대로";
}

// 2. 같은 파일은 (다른 모양의 경로라도) 그 탭으로 간다. 실행 취소가 남는다
TEST_F(DocumentTabsTest, SameFileSwitchesToItsTab) {
  const auto a = copy("simple.pdf", "a.pdf");
  std::filesystem::create_directory(dir_ / "sub");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));
  window_.open_file(q(dir_ / "sub" / ".." / "." / "a.pdf"));
  EXPECT_TRUE(shows(a));
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_EQ(tabs()->current(), 0);
  EXPECT_TRUE(window_.undo_action()->isEnabled());
}

// 3. 배율·쪽·실행 취소·제목이 탭을 따른다
TEST_F(DocumentTabsTest, SwitchKeepsViewAndUndoPerTab) {
  ASSERT_TRUE(open_path(copy("bookmarks.pdf")));
  window_.document_view()->set_zoom(1.5);
  window_.document_view()->go_to_page(2);
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->current_page() == 2; }));
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  window_.document_view()->set_zoom(1.0);
  EXPECT_FALSE(window_.undo_action()->isEnabled());
  EXPECT_EQ(window_.document_view()->current_page(), 0);

  action("prev_tab")->trigger();
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("bookmarks.pdf")));
  EXPECT_DOUBLE_EQ(window_.document_view()->zoom(), 1.5);
  EXPECT_EQ(window_.document_view()->current_page(), 2);
  EXPECT_TRUE(window_.undo_action()->isEnabled());
  EXPECT_TRUE(window_.isWindowModified());

  action("next_tab")->trigger();
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("simple.pdf")));
  EXPECT_DOUBLE_EQ(window_.document_view()->zoom(), 1.0);
  EXPECT_FALSE(window_.undo_action()->isEnabled());
  EXPECT_FALSE(window_.isWindowModified());
}

// 4. 고친 탭 닫기: [취소] 탭이 남는다 / [저장 안 함] 닫히고 파일 그대로 / [저장] 저장하고 닫힌다
TEST_F(DocumentTabsTest, CloseTabAsksToSave) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto before = read_bytes(a);
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(rotate());
  bool asked = false;
  answer_message_box("save_changes_question", QMessageBox::RejectRole, &asked);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(asked);
  EXPECT_TRUE(shows(a));
  EXPECT_TRUE(window_.isWindowModified());

  asked = false;
  answer_message_box("save_changes_question", QMessageBox::DestructiveRole, &asked);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(asked);
  ASSERT_TRUE(spin_until([&] { return !window_.session().has_document(); }));
  EXPECT_EQ(read_bytes(a), before);

  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(rotate());
  asked = false;
  answer_message_box("save_changes_question", QMessageBox::AcceptRole, &asked);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(asked);
  ASSERT_TRUE(spin_until([&] { return !window_.session().has_document() && !window_.saving(); }));
  EXPECT_NE(read_bytes(a), before);
}

// 5. 마지막 탭을 닫으면 시작 화면, 막대는 숨는다
TEST_F(DocumentTabsTest, ClosingLastTabShowsStartPage) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  EXPECT_TRUE(tabs()->isVisible());
  window_.close_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.session().has_document(); }));
  EXPECT_TRUE(window_.start_page()->isVisible());
  EXPECT_FALSE(tabs()->isVisible());
  EXPECT_EQ(tabs()->count(), 0);
  EXPECT_FALSE(window_.close_tab_action()->isEnabled());
}

// 6. 새 탭의 암호 입력을 취소하면 탭이 남지 않는다
TEST_F(DocumentTabsTest, PasswordCancelLeavesNoTab) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  bool asked = false;
  when_dialog("password_prompt", [&](QWidget* w) {
    asked = true;
    static_cast<QDialog*>(w)->reject();
  });
  window_.open_file(q(testdata("encrypted-aes256.pdf")));
  ASSERT_TRUE(spin_until([&] { return asked; }));
  pump_events(100);
  EXPECT_EQ(tabs()->count(), 1);
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("simple.pdf")));
  EXPECT_TRUE(window_.document_view()->has_document());
}

// 7. 열지 못한 파일은 탭을 남기지 않는다
TEST_F(DocumentTabsTest, FailedOpenLeavesNoTab) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  const auto broken = dir_ / "broken.pdf";
  std::ofstream(broken).put('x');
  bool warned = false;
  auto* poll = new QTimer(&window_);  // 제목 없는 경고 상자 (QMessageBox::warning)
  poll->setInterval(10);
  QObject::connect(poll, &QTimer::timeout, poll, [&warned, poll] {
    for (QWidget* w : QApplication::topLevelWidgets()) {
      auto* box = qobject_cast<QMessageBox*>(w);
      if (box == nullptr || !box->isVisible()) continue;
      warned = true;
      poll->stop();
      box->accept();
      return;
    }
  });
  poll->start();
  window_.open_file(q(broken));
  ASSERT_TRUE(spin_until([&] { return warned; }));
  pump_events(100);
  EXPECT_EQ(tabs()->count(), 1);
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("simple.pdf")));
}

// 8. 저장 중에 다른 탭으로 가도 저장은 그 탭에서 끝난다
TEST_F(DocumentTabsTest, BackgroundSaveFinishesOnItsTab) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto before = read_bytes(a);
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));
  action("prev_tab")->trigger();
  ASSERT_TRUE(rotate());
  window_.save_action()->trigger();
  action("next_tab")->trigger();
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("bookmarks.pdf")));
  EXPECT_FALSE(window_.saving()) << "저장 중 표시는 저장하는 탭의 것";
  EXPECT_FALSE(window_.top_bar()->save_button()->is_busy());
  ASSERT_TRUE(spin_until([&] { return read_bytes(a) != before; }));
  pump_events(100);
  EXPECT_FALSE(window_.isWindowModified());
  action("prev_tab")->trigger();
  EXPECT_TRUE(shows(a));
  EXPECT_FALSE(window_.saving());
  EXPECT_FALSE(window_.isWindowModified()) << "저장한 탭은 저장됨";
}

// 9. 늦게 온 목차는 그 탭의 것이다
TEST_F(DocumentTabsTest, LateOutlineGoesToItsTab) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));
  ASSERT_TRUE(open_path(testdata("annotations.pdf")));  // 앞 탭의 목차 로드가 끝나기 전일 수 있다
  pump_events(300);
  EXPECT_EQ(window_.outline_panel()->row_count(), 0);
  action("prev_tab")->trigger();
  ASSERT_TRUE(spin_until([&] { return window_.outline_panel()->row_count() > 0; }));
  action("next_tab")->trigger();
  EXPECT_EQ(window_.outline_panel()->row_count(), 0);
}

// 10. 안 보는 탭에서 끝난 편집은 돌아왔을 때 화면에 반영된다 (run_for_tab)
TEST_F(DocumentTabsTest, BackgroundEditIsReplayed) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  ASSERT_TRUE(open_path(testdata("annotations.pdf")));
  action("prev_tab")->trigger();
  ASSERT_DOUBLE_EQ(page0_width(), 612.0);
  window_.rotate_current_page(1);
  action("next_tab")->trigger();
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("annotations.pdf")));
  pump_events(500);
  EXPECT_DOUBLE_EQ(page0_width(), 612.0) << "보는 탭은 그대로";
  EXPECT_FALSE(window_.undo_action()->isEnabled());
  action("prev_tab")->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && window_.undo_action()->isEnabled(); }));
  EXPECT_DOUBLE_EQ(page0_width(), 792.0);
  EXPECT_TRUE(window_.isWindowModified());
}

// 11. 단축키는 표와 같고, 다음·이전은 끝에서 돌아간다
TEST_F(DocumentTabsTest, ShortcutsSwitchAndClose) {
  EXPECT_EQ(action("next_tab")->shortcuts(), design::shortcuts(design::Shortcut::kNextTab));
  EXPECT_EQ(action("prev_tab")->shortcuts(), design::shortcuts(design::Shortcut::kPrevTab));
  EXPECT_EQ(window_.close_tab_action()->shortcuts(),
            design::shortcuts(design::Shortcut::kCloseTab));
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  EXPECT_FALSE(action("next_tab")->isEnabled()) << "탭이 하나면 꺼진다";
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));
  ASSERT_TRUE(open_path(testdata("annotations.pdf")));
  EXPECT_TRUE(action("next_tab")->isEnabled());
  action("next_tab")->trigger();  // 끝 → 처음
  EXPECT_EQ(tabs()->current(), 0);
  action("prev_tab")->trigger();  // 처음 → 끝
  EXPECT_EQ(tabs()->current(), 2);
}

// 12. 한글 파일 이름의 탭 글·툴팁
TEST_F(DocumentTabsTest, KoreanFileNameTab) {
  const auto path = copy("한글 파일명.pdf");
  ASSERT_TRUE(open_path(path));
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("한글 파일명.pdf"));
  auto* tab = tabs()->findChild<QWidget*>(QStringLiteral("document_tab_0"));
  ASSERT_NE(tab, nullptr);
  EXPECT_TRUE(tab->toolTip().contains(QStringLiteral("한글 파일명.pdf")));
}

// 13. 최근 문서·끌어놓기·macOS 파일 열기 이벤트도 새 탭으로 연다
TEST_F(DocumentTabsTest, OpenPathsUseNewTab) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  const auto recent = copy("bookmarks.pdf");
  emit window_.start_page()->recent_requested(q(recent));
  ASSERT_TRUE(spin_until([&] { return shows(recent); }));
  EXPECT_EQ(tabs()->count(), 2);

  const auto dropped = copy("annotations.pdf");
  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(q(dropped))});
  const QPointF at(window_.width() / 2.0, window_.height() / 2.0);
  QT_WARNING_PUSH
  QT_WARNING_DISABLE_DEPRECATED
  QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QT_WARNING_POP
  QApplication::sendEvent(&window_, &enter);
  QDropEvent drop(at, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(&window_, &drop);
  ASSERT_TRUE(spin_until([&] { return shows(dropped); }));
  EXPECT_EQ(tabs()->count(), 3);

  const auto event_file = copy("korean-embedded.pdf");
  FileOpenFilter filter(window_);
  qApp->installEventFilter(&filter);
  QFileOpenEvent file_open(q(event_file));
  QApplication::sendEvent(qApp, &file_open);
  qApp->removeEventFilter(&filter);
  ASSERT_TRUE(spin_until([&] { return shows(event_file); }));
  EXPECT_EQ(tabs()->count(), 4);
}

// 14. 창을 닫으면 고친 탭마다 묻는다 — 지금 탭 먼저, 취소하면 창이 남는다
TEST_F(DocumentTabsTest, ClosingWindowAsksEachModifiedTab) {
  ASSERT_TRUE(open_path(copy("simple.pdf", "a.pdf")));
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(open_path(copy("simple.pdf", "b.pdf")));
  ASSERT_TRUE(rotate());
  QStringList asked;  // 물을 때 보이던 탭
  when_dialog("save_changes_question", [&](QWidget* first) {
    asked << window_.top_bar()->document_tabs()->current_title();
    click_role(first, QMessageBox::DestructiveRole);
    when_dialog("save_changes_question", [&](QWidget* second) {
      asked << window_.top_bar()->document_tabs()->current_title();
      click_role(second, QMessageBox::RejectRole);
    });
  });
  // 둘 이상이면 먼저 한 번에 묻는다 (#484) — [하나씩 확인]
  when_dialog("unsaved_documents", [](QWidget* box) {
    box->findChild<QAbstractButton*>(QStringLiteral("unsaved_review"))->click();
  });
  window_.close();
  ASSERT_TRUE(spin_until([&] { return asked.size() == 2; }));
  pump_events(100);
  EXPECT_EQ(asked, (QStringList{QStringLiteral("b.pdf"), QStringLiteral("a.pdf")}));
  EXPECT_TRUE(window_.isVisible());
  EXPECT_EQ(tabs()->count(), 2);

  int answered = 0;
  when_dialog("save_changes_question", [&](QWidget* first) {
    ++answered;
    click_role(first, QMessageBox::DestructiveRole);
    when_dialog("save_changes_question", [&](QWidget* second) {
      ++answered;
      click_role(second, QMessageBox::DestructiveRole);
    });
  });
  when_dialog("unsaved_documents", [](QWidget* box) {
    box->findChild<QAbstractButton*>(QStringLiteral("unsaved_review"))->click();
  });
  window_.close();
  ASSERT_TRUE(spin_until([&] { return !window_.isVisible(); }));
  EXPECT_EQ(answered, 2);
}

// 15. 탭이 많고 창이 좁으면 뒤쪽 탭은 "⋯" 메뉴로 가고 지금 탭은 늘 보인다
TEST_F(DocumentTabsTest, TabBarOverflowsIntoMenu) {
  for (int i = 0; i < 8; ++i) {
    const std::string name = "doc-" + std::to_string(i) + ".pdf";
    ASSERT_TRUE(open_path(copy("simple.pdf", name))) << name;
  }
  window_.resize(760, 700);
  pump_events(100);
  ASSERT_GT(tabs()->overflow_count(), 0);
  auto* more = tabs()->findChild<QWidget*>(QStringLiteral("document_tabs_more"));
  ASSERT_NE(more, nullptr);
  EXPECT_TRUE(more->isVisible());
  const int current = tabs()->current();
  auto* shown = tabs()->findChild<QWidget*>(QStringLiteral("document_tab_%1").arg(current));
  ASSERT_NE(shown, nullptr);
  EXPECT_TRUE(shown->isVisible()) << "지금 탭은 늘 보인다";

  QAction* hidden = nullptr;
  for (QAction* a : tabs()->findChildren<QAction*>()) {
    if (a->objectName().startsWith(QStringLiteral("document_tabs_more_")) &&
        a->objectName() != QStringLiteral("document_tabs_more_%1").arg(current))
      hidden = a;
  }
  if (hidden == nullptr) {  // 메뉴는 열 때 채운다
    auto* menu = tabs()->findChild<QMenu*>(QStringLiteral("document_tabs_more_menu"));
    ASSERT_NE(menu, nullptr);
    QMetaObject::invokeMethod(more, "clicked");
    pump_events(50);
    for (QAction* a : menu->actions())
      if (a->objectName() != QStringLiteral("document_tabs_more_%1").arg(current)) hidden = a;
    menu->hide();
  }
  ASSERT_NE(hidden, nullptr);
  const int target = hidden->objectName().section(QLatin1Char('_'), -1).toInt();
  hidden->trigger();
  EXPECT_EQ(tabs()->current(), target);
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("doc-%1.pdf").arg(target)));
}

// 16. 원본으로 되돌리기는 같은 탭에서 다시 연다
TEST_F(DocumentTabsTest, ReopenKeepsTab) {
  const auto a = copy("simple.pdf", "a.pdf");
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(open_path(testdata("bookmarks.pdf")));
  action("prev_tab")->trigger();
  ASSERT_TRUE(rotate());
  window_.save_action()->trigger();  // 처음 덮어쓸 때 원본을 백업한다
  ASSERT_TRUE(spin_until([&] { return idle() && !window_.isWindowModified(); }));
  ASSERT_DOUBLE_EQ(page0_width(), 792.0);
  ASSERT_TRUE(window_.revert_to_original());
  ASSERT_TRUE(spin_until([&] { return shows(a) && page0_width() == 612.0; }));
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_EQ(tabs()->current(), 0);
  EXPECT_FALSE(window_.undo_action()->isEnabled()) << "다시 연 문서";
}

// 17. 인쇄 중인 탭을 닫으면 묻고, 계속하기면 탭이 남는다
TEST_F(DocumentTabsTest, CloseTabWhilePrintingAsks) {
  ASSERT_TRUE(open_path(testdata("large-1000.pdf")));
  QPrinter printer(QPrinter::HighResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  printer.setOutputFileName(q(dir_ / "out.pdf"));
  printer.setPageSize(QPageSize(QPageSize::Letter));
  ASSERT_TRUE(window_.print_with(printer));
  PrintJob* job = window_.print_job();
  ASSERT_TRUE(spin_until([&] { return job->printed_sheets() >= 1; }));
  bool asked = false;
  answer_message_box("print_busy_question", QMessageBox::RejectRole, &asked);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(asked);
  EXPECT_TRUE(window_.session().has_document());
  EXPECT_TRUE(job->active());
  // 지역 프린터가 창보다 먼저 사라지므로 끝내기 전에 인쇄를 멈춘다
  job->cancel();
  ASSERT_TRUE(spin_until([&] { return !job->active(); }));
}

// 18. 공유 주석 패널은 지금 탭의 색인을 본다
TEST_F(DocumentTabsTest, AnnotationIndexFollowsTab) {
  ASSERT_TRUE(open_path(testdata("annotations.pdf")));
  AnnotationIndex* first = window_.annotation_index();
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  AnnotationIndex* second = window_.annotation_index();
  EXPECT_NE(first, second);
  action("prev_tab")->trigger();
  EXPECT_EQ(window_.annotation_index(), first);
  action("next_tab")->trigger();
  EXPECT_EQ(window_.annotation_index(), second);
}

// 19. 저장 질문이 떠 있는 동안 새 탭의 열기가 끝나도 답은 물은 탭에 간다 (리뷰 C1): [저장] 이
// 물은 a 를 저장하고 닫는다 — 그 사이 b 로 바뀌면 b 를 저장하고 a 의 편집을 잃었다
TEST_F(DocumentTabsTest, OpenFinishingDuringSaveQuestionAnswersAskedTab) {
  const auto a = copy("simple.pdf", "a.pdf");
  const auto b = copy("bookmarks.pdf", "b.pdf");
  const auto a_before = read_bytes(a);
  const auto b_before = read_bytes(b);
  ASSERT_TRUE(open_path(a));
  ASSERT_TRUE(rotate());
  bool asked = false;
  when_dialog("save_changes_question", [&](QWidget* w) {
    asked = true;
    pump_events(500);  // 그 사이 b 의 열기 결과가 온다
    click_role(w, QMessageBox::AcceptRole);
  });
  window_.open_file(q(b));                // 숨은 새 탭에서 비동기로
  window_.close_tab_action()->trigger();  // 열기가 끝나기 전에 묻는다
  EXPECT_TRUE(asked);
  ASSERT_TRUE(spin_until([&] { return shows(b) && !window_.saving() && tabs()->count() == 1; }));
  EXPECT_NE(read_bytes(a), a_before) << "물은 탭 a 를 저장했다";
  EXPECT_EQ(read_bytes(b), b_before);
  EXPECT_FALSE(window_.isWindowModified());
}

// 20. 새 탭의 암호 창이 떠 있을 때 다른 파일을 열면 그 탭은 버려지고(끊긴 참조 없이) 새 파일이
// 열린다 (리뷰 C2 — macOS 파일 열기 이벤트)
TEST_F(DocumentTabsTest, OpeningAnotherFileDuringPasswordPrompt) {
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  bool asked = false;
  when_dialog("password_prompt", [&](QWidget* w) {
    asked = true;
    FileOpenFilter filter(window_);  // 필터가 window_.open_file 을 부른다
    qApp->installEventFilter(&filter);
    QFileOpenEvent event(q(testdata("bookmarks.pdf")));
    QApplication::sendEvent(qApp, &event);
    qApp->removeEventFilter(&filter);
    pump_events(100);  // 버린 탭을 지우는 턴이 지나간다
    // [확인]: 옛 코드는 지운 탭의 세션으로 다시 열었다 (ASan 없이도 터지기 쉬운 쪽)
    auto* dialog = static_cast<QInputDialog*>(w);
    dialog->setTextValue(QStringLiteral("wrong"));
    dialog->accept();
  });
  window_.open_file(q(testdata("encrypted-aes256.pdf")));
  ASSERT_TRUE(spin_until([&] { return asked; }));
  ASSERT_TRUE(spin_until([&] { return shows(testdata("bookmarks.pdf")); }));
  EXPECT_EQ(tabs()->count(), 2);
  EXPECT_EQ(tabs()->current_title(), QStringLiteral("bookmarks.pdf"));
}

}  // namespace
}  // namespace onpdf::app

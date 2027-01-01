// 찾아 바꾸기 (#467): 검색 패널의 바꾸기 줄, 하나 바꾸고 다음, 모두 바꾸기 미리보기

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "replace_preview_dialog.h"
#include "search_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QStatusBar>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

void press(QWidget* w, int key) {
  QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
  QApplication::sendEvent(w, &down);
}

TEST(ReplacePanel, SignalsAndStopButton) {
  SearchPanel panel;
  panel.show();
  int one = 0, all = 0, stop = 0, closed = 0;
  QObject::connect(&panel, &SearchPanel::replace_requested, &panel, [&] { ++one; });
  QObject::connect(&panel, &SearchPanel::replace_all_requested, &panel, [&] { ++all; });
  QObject::connect(&panel, &SearchPanel::stop_requested, &panel, [&] { ++stop; });
  QObject::connect(&panel, &SearchPanel::closed, &panel, [&] { ++closed; });
  auto* button = panel.findChild<QPushButton*>(QStringLiteral("replace_all"));
  ASSERT_NE(button, nullptr);
  EXPECT_FALSE(panel.replace_shown());
  EXPECT_FALSE(button->isVisible());
  panel.show_replace(true);
  EXPECT_TRUE(button->isVisible());
  press(panel.replace_edit(), Qt::Key_Return);
  EXPECT_EQ(one, 0) << "찾은 것이 없으면 바꾸지 않는다";
  panel.set_replace_state(true, true, false);
  press(panel.replace_edit(), Qt::Key_Return);
  EXPECT_EQ(one, 1);
  button->click();
  EXPECT_EQ(all, 1);
  panel.set_replace_state(false, false, true);
  button->click();
  EXPECT_EQ(all, 1);
  EXPECT_EQ(stop, 1);
  press(panel.replace_edit(), Qt::Key_Escape);
  EXPECT_EQ(closed, 1);
}

class ReplaceFlowTest : public ::testing::Test {
 protected:
  ReplaceFlowTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1000, 900);
    window_.show();
    EXPECT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open_and_search(const char* name, const char* query, const char* replacement) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    if (!spin_until([&] {
          return window_.document_view()->has_document() && window_.search_session() != nullptr;
        }))
      return false;
    window_.findChild<QAction*>(QStringLiteral("find_replace"))->trigger();
    panel()->line_edit()->setText(QString::fromUtf8(query));
    press(panel()->line_edit(), Qt::Key_Return);
    panel()->replace_edit()->setText(QString::fromUtf8(replacement));
    return settled();
  }
  bool settled() {
    return spin_until([&] {
      return !window_.edit_controller()->busy() && window_.search_session()->active() &&
             !window_.search_session()->searching() && window_.search_session()->total() > 0 &&
             button("replace_one")->isEnabled();
    });
  }
  SearchPanel* panel() { return window_.search_panel(); }
  QPushButton* button(const char* name) {
    return panel()->findChild<QPushButton*>(QLatin1String(name));
  }
  const view::SearchSession& s() { return *window_.search_session(); }
  std::size_t depth() { return window_.edit_controller()->undo_command() == nullptr ? 0u : 1u; }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(ReplaceFlowTest, ReplacesOneAndMovesToNext) {
  ASSERT_TRUE(open_and_search("text-paragraphs.pdf", "the", "the other"));
  const std::size_t total = s().total();
  ASSERT_GT(total, 2u);
  const Rect first = s().current_rects().front();
  press(panel()->replace_edit(), Qt::Key_Return);
  ASSERT_TRUE(spin_until([&] { return depth() == 1u; }));
  ASSERT_TRUE(settled());
  // "the other" 에 "the" 가 두 번 들어 있다. 방금 바꾼 글 안을 다시 고르지 않는다
  ASSERT_EQ(s().total(), total + 1);
  ASSERT_TRUE(s().current().has_value());
  const Rect next = s().current_rects().front();
  EXPECT_TRUE(s().current()->page > 0 || next.y > first.y + first.h / 2 || next.x > first.x + 20)
      << next.x << "," << next.y << " / " << first.x << "," << first.y;
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("1곳")))
      << window_.statusBar()->currentMessage().toStdString();
  window_.edit_controller()->undo();
  ASSERT_TRUE(settled());
  EXPECT_EQ(s().total(), total);
}

TEST_F(ReplaceFlowTest, ReplacesAllAfterPreviewInOneUndoStep) {
  ASSERT_TRUE(open_and_search("text-paragraphs.pdf", "the", "that"));
  const std::size_t total = s().total();
  // 취소하면 그대로
  bool shown = false;
  when_dialog("replace_preview", [&](QWidget* w) {
    shown = true;
    EXPECT_GT(w->findChild<QListWidget*>(QStringLiteral("replace_list"))->count(), 0);
    EXPECT_TRUE(w->findChild<QLabel*>(QStringLiteral("replace_summary"))
                    ->text()
                    .contains(QStringLiteral("that")));
    if (const char* shot = std::getenv("ONPDF_QA_SHOT")) window_.grab().save(QLatin1String(shot));
    if (const char* shot = std::getenv("ONPDF_QA_SHOT_DIALOG")) w->grab().save(QLatin1String(shot));
    qobject_cast<QDialog*>(w)->reject();
  });
  button("replace_all")->click();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  ASSERT_TRUE(settled());
  EXPECT_EQ(depth(), 0u);
  EXPECT_EQ(s().total(), total);

  when_dialog("replace_preview", [](QWidget* w) {
    w->findChild<QPushButton*>(QStringLiteral("replace_go"))->click();
  });
  button("replace_all")->click();
  ASSERT_TRUE(spin_until([&] { return depth() == 1u && !window_.edit_controller()->busy(); }));
  ASSERT_TRUE(spin_until([&] { return !s().searching(); }));
  EXPECT_LT(s().total(), total / 2);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("바꿨습니다")))
      << window_.statusBar()->currentMessage().toStdString();
  window_.edit_controller()->undo();
  ASSERT_TRUE(settled());
  EXPECT_EQ(s().total(), total);
  EXPECT_EQ(depth(), 0u) << "한 번에 모두 되돌아온다";
}

TEST_F(ReplaceFlowTest, SignedDocumentIsRefused) {
  ASSERT_TRUE(open_and_search("signed-dummy.pdf", "a", "b"));
  button("replace_one")->click();
  button("replace_all")->click();
  onpdf::test::pump_events(200);
  EXPECT_EQ(depth(), 0u);
  EXPECT_EQ(onpdf::test::find_dialog("replace_preview"), nullptr);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("서명")))
      << window_.statusBar()->currentMessage().toStdString();
}

// 찾을 말을 고친 직후에는 옛 결과를 바꾸지 않는다
TEST_F(ReplaceFlowTest, ChangedQueryIsSearchedFirst) {
  ASSERT_TRUE(open_and_search("text-paragraphs.pdf", "the", "that"));
  panel()->line_edit()->setText(QStringLiteral("and"));  // 디바운스 중
  button("replace_one")->click();
  ASSERT_TRUE(settled());
  EXPECT_EQ(depth(), 0u);
  EXPECT_EQ(s().query(), "and");
}

}  // namespace
}  // namespace onpdf::app

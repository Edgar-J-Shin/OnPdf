// 화면 셸 2단계 (#326): 상태 바 내용 · 보기 플로팅 바 · 읽기 모드

#include "status_strip.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "design/platform.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "input_helpers.h"
#include "main_window.h"
#include "properties_panel.h"
#include "side_panel.h"
#include "thumbnail_panel.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include "view_control_bar.h"
#include <QAction>
#include <QApplication>
#include <QLabel>
#include <QListView>
#include <QMouseEvent>
#include <QPalette>
#include <QSet>
#include <QStatusBar>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::click;
using onpdf::test::key;
using onpdf::test::pump_events;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class StatusStripTest : public ::testing::Test {
 protected:
  StatusStripTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1100, 800);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open(const char* name) {
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(testdata(name))));
    return spin_until([&] {
      return window_.windowTitle().contains(QString::fromUtf8(name)) &&
             window_.document_view()->has_document();
    });
  }
  StatusStrip* strip() { return window_.status_strip(); }
  ViewControlBar* bar() { return window_.view_control_bar(); }
  bool group_shown(WorkTab tab) { return strip()->group(tab)->isVisibleTo(window_.statusBar()); }

  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(StatusStripTest, RightSideFollowsTheWorkTab) {
  ASSERT_TRUE(open("simple.pdf"));
  for (const WorkTab tab :
       {WorkTab::kView, WorkTab::kAnnotate, WorkTab::kEdit, WorkTab::kPages, WorkTab::kView}) {
    window_.set_work_tab(tab);
    for (const WorkTab other :
         {WorkTab::kView, WorkTab::kAnnotate, WorkTab::kEdit, WorkTab::kPages}) {
      EXPECT_EQ(group_shown(other), other == tab)
          << "tab " << static_cast<int>(tab) << " group " << static_cast<int>(other);
    }
  }
  // 임시 메시지는 예전처럼 상태 막대에 보인다
  window_.statusBar()->showMessage(QStringLiteral("hello"), 1000);
  EXPECT_EQ(window_.statusBar()->currentMessage(), QStringLiteral("hello"));
  // 기존 위젯은 같은 objectName 으로 상태 막대 안에 있다
  EXPECT_NE(window_.statusBar()->findChild<QLabel*>(QStringLiteral("font_notice")), nullptr);
  EXPECT_NE(window_.statusBar()->findChild<QLabel*>(QStringLiteral("tool_state")), nullptr);
}

TEST_F(StatusStripTest, LeftSideShowsZoomAndLayout) {
  EXPECT_EQ(strip()->zoom_text(), QStringLiteral("—"));  // 문서가 없다
  ASSERT_TRUE(open("simple.pdf"));
  window_.document_view()->set_zoom(1.5);
  ASSERT_TRUE(spin_until([&] { return strip()->zoom_text() == QStringLiteral("150%"); }));
  EXPECT_EQ(bar()->zoom_text(), QStringLiteral("150%"));  // 플로팅 바와 같은 값
  // − + 는 보기 메뉴의 동작 그대로
  auto* in = strip()->left()->findChild<design::ShellButton*>(QStringLiteral("status_zoom_in"));
  auto* out = strip()->left()->findChild<design::ShellButton*>(QStringLiteral("status_zoom_out"));
  ASSERT_NE(in, nullptr);
  ASSERT_NE(out, nullptr);
  EXPECT_EQ(in->action(), window_.zoom_in_action());
  const double before = window_.document_view()->zoom();
  in->click();
  EXPECT_GT(window_.document_view()->zoom(), before);
  out->click();
  EXPECT_NEAR(window_.document_view()->zoom(), before, 1e-6);

  EXPECT_EQ(strip()->layout_text(), QStringLiteral("연속 스크롤"));
  window_.two_page_action()->trigger();
  EXPECT_EQ(strip()->layout_text(), QStringLiteral("두 쪽 보기"));
  window_.two_page_action()->trigger();
  EXPECT_EQ(strip()->layout_text(), QStringLiteral("연속 스크롤"));
}

TEST_F(StatusStripTest, ViewGroupButtonsDriveTheMenuActions) {
  ASSERT_TRUE(open("simple.pdf"));
  design::ShellButton* panel = strip()->sidebar_button();
  ASSERT_NE(panel, nullptr);
  ASSERT_TRUE(window_.sidebar()->isVisible());  // 테스트 기본값: 보임
  EXPECT_EQ(panel->text(), QStringLiteral("패널 닫기"));
  EXPECT_EQ(panel->key_text(),
            design::shortcut_text(design::shortcut(design::Shortcut::kToggleSidebar)));
  panel->click();
  EXPECT_FALSE(window_.sidebar()->isVisible());
  EXPECT_EQ(panel->text(), QStringLiteral("패널 열기"));
  panel->click();
  EXPECT_TRUE(window_.sidebar()->isVisible());
  // 전체 화면 버튼은 동작의 활성·체크를 따른다 (실제 전체 화면 전환은 offscreen 에서 하지 않는다)
  auto* full =
      strip()->right()->findChild<design::ShellButton*>(QStringLiteral("status_full_screen"));
  ASSERT_NE(full, nullptr);
  EXPECT_EQ(full->action(), window_.full_screen_action());
  EXPECT_EQ(full->text(), QStringLiteral("전체 화면"));
}

TEST_F(StatusStripTest, PagesTabCountsSelectedPages) {
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_TRUE(strip()->page_selection_text().isEmpty());  // 페이지 탭이 아니다
  window_.set_work_tab(WorkTab::kPages);
  window_.page_grid()->list()->clearSelection();
  EXPECT_EQ(strip()->page_selection_text(), QStringLiteral("2쪽"));
  window_.page_grid()->select_pages({0, 1});
  EXPECT_EQ(strip()->page_selection_text(), QStringLiteral("2쪽 · 2쪽 선택됨"));
  window_.page_grid()->select_pages({1});
  EXPECT_EQ(strip()->page_selection_text(), QStringLiteral("2쪽 · 1쪽 선택됨"));
  window_.set_work_tab(WorkTab::kView);
  EXPECT_TRUE(strip()->page_selection_text().isEmpty());
}

TEST_F(StatusStripTest, FloatingBarShowsOnlyOnTheViewTabWithADocument) {
  EXPECT_FALSE(bar()->isVisible());  // 문서가 없다
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(spin_until([&] { return bar()->isVisible(); }));
  QWidget* viewport = window_.document_view()->viewport();
  EXPECT_EQ(bar()->parentWidget(), viewport);
  // 아래 가운데, viewport 안
  EXPECT_NEAR(bar()->geometry().center().x(), viewport->width() / 2, 1);
  EXPECT_GT(bar()->geometry().top(), viewport->height() / 2);
  EXPECT_LE(bar()->geometry().bottom(), viewport->height());
  EXPECT_EQ(bar()->size(), bar()->sizeHint());
  for (const WorkTab tab : {WorkTab::kAnnotate, WorkTab::kEdit, WorkTab::kPages}) {
    window_.set_work_tab(tab);
    EXPECT_FALSE(bar()->isVisible()) << static_cast<int>(tab);
  }
  window_.set_work_tab(WorkTab::kView);
  EXPECT_TRUE(bar()->isVisible());

  // 창 크기를 바꾸면 따라온다
  window_.resize(1000, 600);
  ASSERT_TRUE(spin_until([&] {
    return std::abs(bar()->geometry().center().x() - viewport->width() / 2) <= 1 &&
           bar()->geometry().bottom() <= viewport->height();
  }));
  // viewport 가 좁으면 줄이고(읽기 모드·어두운 종이 숨김), 더 좁으면 숨긴다 — 폭은 막대가 말한 값
  const int chrome = window_.width() - viewport->width();
  window_.resize(bar()->required_width(0) + chrome, 600);  // 여백이 모자라 한 단계 줄어든다
  ASSERT_TRUE(spin_until([&] { return bar()->level() == 1 || !bar()->isVisible(); }));
  if (bar()->isVisible()) {
    EXPECT_EQ(bar()->width(), bar()->required_width(1));
    EXPECT_GE(bar()->geometry().left(), 0);
    EXPECT_LE(bar()->geometry().right(), viewport->width());
  }
  window_.resize(1100, 800);
  ASSERT_TRUE(spin_until([&] { return bar()->isVisible() && bar()->level() == 0; }));
}

TEST_F(StatusStripTest, FloatingBarButtonsFollowViewState) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(spin_until([&] { return bar()->isVisible(); }));
  design::ShellButton* one = bar()->button_for(window_.one_page_action());
  design::ShellButton* two = bar()->button_for(window_.two_page_action());
  design::ShellButton* dark = bar()->button_for(window_.dark_paper_action());
  ASSERT_NE(one, nullptr);
  ASSERT_NE(two, nullptr);
  ASSERT_NE(dark, nullptr);
  EXPECT_EQ(one->text(), QStringLiteral("한 쪽"));
  EXPECT_EQ(two->text(), QStringLiteral("두 쪽"));
  // 한 쪽 / 두 쪽은 하나만 켜진다
  EXPECT_TRUE(one->isChecked());
  EXPECT_FALSE(two->isChecked());
  two->click();
  EXPECT_TRUE(window_.document_view()->two_page());
  EXPECT_FALSE(one->isChecked());
  EXPECT_TRUE(two->isChecked());
  one->click();
  EXPECT_FALSE(window_.document_view()->two_page());
  EXPECT_TRUE(one->isChecked());
  EXPECT_FALSE(two->isChecked());
  one->click();  // 이미 한 쪽: 그대로
  EXPECT_TRUE(one->isChecked());
  EXPECT_FALSE(window_.document_view()->two_page());

  dark->click();
  EXPECT_TRUE(window_.document_view()->dark_paper());
  EXPECT_TRUE(dark->isChecked());
  dark->click();
  EXPECT_FALSE(window_.document_view()->dark_paper());

  design::ShellButton* fit = bar()->button_for(window_.fit_width_action());
  ASSERT_NE(fit, nullptr);
  fit->click();
  EXPECT_TRUE(window_.fit_width_action()->isChecked());
  EXPECT_TRUE(fit->isChecked());
}

// 어두운 종이 (#479) 는 문서 화면만 — 썸네일은 원래 색이다
TEST_F(StatusStripTest, DarkPaperLeavesThumbnailsInColor) {
  ASSERT_TRUE(open("dark-paper.pdf"));
  window_.dark_paper_action()->trigger();
  ASSERT_TRUE(window_.document_view()->dark_paper());
  ThumbnailPanel* thumbs = window_.thumbnail_panel();
  ASSERT_TRUE(spin_until([&] { return !thumbs->thumbnail(0).isNull(); }));
  const QImage image = thumbs->thumbnail(0);
  const double k = image.width() / 612.0;
  EXPECT_GT(image.pixelColor(QPoint(int(10 * k), int(10 * k))).lightness(), 200);  // 흰 여백
  // 진한 파랑 머리도 원래 색 (어두운 종이면 밝은 파랑이 된다)
  const QColor header = image.pixelColor(QPoint(int(300 * k), int((792 - 440) * k)));
  EXPECT_LT(header.lightness(), 90);
  EXPECT_GT(header.blue(), header.red() + 50);
  window_.dark_paper_action()->trigger();
}

TEST_F(StatusStripTest, ReadingModeHidesPanelsAndRestoresThem) {
  EXPECT_FALSE(window_.reading_mode_action()->isEnabled());  // 문서가 없다
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(window_.reading_mode_action()->isEnabled());
  window_.set_work_tab(WorkTab::kAnnotate);
  ASSERT_TRUE(window_.sidebar()->isVisible());
  ASSERT_TRUE(window_.tool_strip()->isVisible());
  QWidget* panel_before = window_.sidebar()->currentWidget();

  window_.reading_mode_action()->trigger();
  EXPECT_TRUE(window_.reading_mode());
  EXPECT_EQ(window_.work_tab(), WorkTab::kView);
  EXPECT_FALSE(window_.sidebar()->isVisible());
  EXPECT_FALSE(window_.tool_strip()->isVisible());
  EXPECT_TRUE(window_.top_bar()->isVisible());
  ASSERT_TRUE(spin_until([&] { return bar()->isVisible(); }));
  design::ShellButton* reading = bar()->button_for(window_.reading_mode_action());
  ASSERT_NE(reading, nullptr);
  EXPECT_TRUE(reading->isChecked());

  // 플로팅 바 버튼으로 끈다 → 원래 탭·패널
  reading->click();
  EXPECT_FALSE(window_.reading_mode());
  EXPECT_FALSE(window_.reading_mode_action()->isChecked());
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);
  EXPECT_TRUE(window_.sidebar()->isVisible());
  EXPECT_EQ(window_.sidebar()->currentWidget(), panel_before);
  EXPECT_TRUE(window_.tool_strip()->isVisible());

  // Esc 로 끈다 (문서에 포커스, 도구·선택 없음)
  window_.set_reading_mode(true);
  ASSERT_TRUE(window_.reading_mode());
  key(window_.document_view(), QEvent::KeyPress, Qt::Key_Escape);
  EXPECT_FALSE(window_.reading_mode());
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);

  // 읽기 모드에서 작업 탭을 고르면 읽기 모드를 끝내고 그 탭으로 간다
  window_.set_reading_mode(true);
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_FALSE(window_.reading_mode());
  EXPECT_FALSE(window_.reading_mode_action()->isChecked());
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  EXPECT_TRUE(window_.sidebar()->isVisible());

  // 읽기 모드에서 숨긴 패널은 탭 기억을 바꾸지 않는다
  window_.set_reading_mode(true);
  window_.set_reading_mode(false);
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  EXPECT_TRUE(window_.sidebar()->isVisible());
}

// 모양(라이트 → 다크)이 바뀌면 상태 바 글 색도 셸 역할을 따라 다시 칠한다
TEST_F(StatusStripTest, LabelsFollowAppearanceChange) {
  auto* zoom = strip()->left()->findChild<QLabel*>(QStringLiteral("status_zoom"));
  ASSERT_NE(zoom, nullptr);
  const QPalette original = QApplication::palette();
  const QColor before = zoom->palette().color(QPalette::WindowText);
  EXPECT_EQ(before, design::to_qcolor(design::current().shell.text_muted));
  QPalette dark = original;
  dark.setColor(QPalette::Window, QColor(Qt::black));
  dark.setColor(QPalette::WindowText, QColor(Qt::white));
  dark.setColor(QPalette::Base, QColor(Qt::black));
  dark.setColor(QPalette::Text, QColor(Qt::white));
  QApplication::setPalette(dark);
  pump_events(50);
  const QColor muted = design::to_qcolor(design::current().shell.text_muted);
  EXPECT_EQ(zoom->palette().color(QPalette::WindowText), muted);
  EXPECT_NE(muted, before);  // 실제로 다른 모양이 됐다
  QApplication::setPalette(original);
  pump_events(50);
  EXPECT_EQ(zoom->palette().color(QPalette::WindowText), before);
}

// 막대의 여백을 눌러도 아래 문서가 클릭을 받지 않는다
TEST_F(StatusStripTest, FloatingBarSwallowsClicksOnItsPadding) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(spin_until([&] { return bar()->isVisible(); }));
  QMouseEvent press(QEvent::MouseButtonPress, QPointF(1, 1), bar()->mapToGlobal(QPointF(1, 1)),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  press.ignore();
  QApplication::sendEvent(bar(), &press);
  EXPECT_TRUE(press.isAccepted());
}

TEST_F(StatusStripTest, NewShortcutsDoNotCollide) {
  QSet<QString> seen;
  for (const QAction* a : window_.findChildren<QAction*>()) {
    if (a->shortcut().isEmpty()) continue;
    const QString keys = a->shortcut().toString(QKeySequence::PortableText);
    EXPECT_FALSE(seen.contains(keys)) << qPrintable(keys) << " " << qPrintable(a->text());
    seen.insert(keys);
  }
  EXPECT_FALSE(window_.reading_mode_action()->shortcut().isEmpty());
}

}  // namespace
}  // namespace onpdf::app

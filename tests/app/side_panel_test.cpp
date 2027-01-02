// 화면 셸 2단계 (#326): 왼쪽 패널 알약 탭 · 작업 탭별 기억 · 검색 탭의 결과 목록

#include "side_panel.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "annotation_panel.h"
#include "dialog_helpers.h"
#include "input_helpers.h"
#include "main_window.h"
#include "outline_panel.h"
#include "search_panel.h"
#include "settings.h"
#include "thumbnail_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::click;
using onpdf::test::key;
using onpdf::test::pump_events;
using onpdf::test::spin_until;
using onpdf::test::testdata;

TEST(SidePanelWidget, PillTabsSwitchPanelsAndReselectAsksToCollapse) {
  SidePanel panel;
  auto* a = new QLabel(QStringLiteral("a"));
  auto* b = new QLabel(QStringLiteral("b"));
  panel.add_panel(a, QStringLiteral("A"), QStringLiteral("tab_a"));
  panel.add_panel(b, QStringLiteral("B"), QStringLiteral("tab_b"));
  panel.resize(240, 300);
  panel.show();
  int changed = 0, collapse = 0;
  QObject::connect(&panel, &SidePanel::currentChanged, [&](int) { ++changed; });
  QObject::connect(&panel, &SidePanel::collapse_requested, [&] { ++collapse; });
  EXPECT_EQ(panel.count(), 2);
  EXPECT_EQ(panel.currentWidget(), a);
  EXPECT_EQ(panel.tabs()->current(), 0);

  click(panel.findChild<QWidget*>(QStringLiteral("tab_b")));
  EXPECT_EQ(panel.currentWidget(), b);
  EXPECT_EQ(changed, 1);
  EXPECT_EQ(collapse, 0);
  // 고른 탭을 다시 누르면 접기 요청 (패널은 그대로)
  click(panel.findChild<QWidget*>(QStringLiteral("tab_b")));
  EXPECT_EQ(collapse, 1);
  EXPECT_EQ(changed, 1);
  EXPECT_EQ(panel.currentWidget(), b);
  // 코드로 바꾸면 알약 탭도 따라온다
  panel.setCurrentWidget(a);
  EXPECT_EQ(panel.tabs()->current(), 0);
  EXPECT_EQ(changed, 2);
  panel.setCurrentWidget(a);  // 같은 패널: 신호 없음
  EXPECT_EQ(changed, 2);
}

class SidePanelTest : public ::testing::Test {
 protected:
  SidePanelTest() : worker_(options()) {}
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  MainWindow& make_window() {
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->resize(1100, 800);
    window_->show();
    return *window_;
  }
  bool open(const char* name) {
    window_->open_file(QString::fromStdString(onpdf::path_to_utf8(testdata(name))));
    return spin_until([&] {
      return window_->document_view()->has_document() && window_->search_session() != nullptr;
    });
  }
  QWidget* pill(const char* name) {
    return window_->sidebar()->findChild<QWidget*>(QLatin1String(name));
  }
  bool search(const QString& q) {
    window_->open_find();
    window_->search_panel()->line_edit()->setText(q);
    key(window_->search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Return);
    return spin_until([&] {
      return window_->search_session()->active() && !window_->search_session()->searching();
    });
  }

  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

TEST_F(SidePanelTest, ViewTabStartsCollapsedAndEachWorkTabRemembersItsPanel) {
  Settings().set_sidebar_start(SidebarStart::kLast);  // 테스트 기본값("보임")을 끈다
  MainWindow& w = make_window();
  ASSERT_TRUE(open("simple.pdf"));
  // 기본: 보기 = 접힘, 주석 = 주석 목록, 편집 = 썸네일
  EXPECT_EQ(w.work_tab(), WorkTab::kView);
  EXPECT_FALSE(w.sidebar()->isVisible());
  EXPECT_FALSE(w.sidebar_action()->isChecked());
  w.set_work_tab(WorkTab::kAnnotate);
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.annotation_panel());
  w.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.thumbnail_panel());

  // 편집 탭에서 목차로 바꾸고, 주석 탭에서는 접는다 → 탭을 오가도 각자 유지
  click(pill("panel_tab_contents"));
  EXPECT_EQ(w.sidebar()->currentWidget(), w.outline_panel());
  w.set_work_tab(WorkTab::kAnnotate);
  EXPECT_EQ(w.sidebar()->currentWidget(), w.annotation_panel());
  click(pill("panel_tab_annotations"));  // 고른 탭 다시 누름 = 접힘
  EXPECT_FALSE(w.sidebar()->isVisible());
  EXPECT_FALSE(w.sidebar_action()->isChecked());
  w.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.outline_panel());
  w.set_work_tab(WorkTab::kAnnotate);
  EXPECT_FALSE(w.sidebar()->isVisible());
  // F4 로 다시 열면 접기 전 패널
  w.sidebar_action()->trigger();
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.annotation_panel());
  // 페이지 탭을 다녀와도 그대로
  w.set_work_tab(WorkTab::kPages);
  w.set_work_tab(WorkTab::kEdit);
  EXPECT_EQ(w.sidebar()->currentWidget(), w.outline_panel());

  // 설정에 남아 다음 실행에 돌아온다
  EXPECT_EQ(Settings().panel_state(QStringLiteral("edit")), QStringLiteral("1:contents"));
  EXPECT_EQ(Settings().panel_state(QStringLiteral("annotate")), QStringLiteral("1:annotations"));
  w.set_work_tab(WorkTab::kAnnotate);
  w.sidebar_action()->trigger();  // 접고 끝낸다
  w.close();
  QApplication::processEvents();
  window_.reset();
  MainWindow& again = make_window();
  EXPECT_EQ(again.work_tab(), WorkTab::kAnnotate);
  EXPECT_FALSE(again.sidebar()->isVisible());
  again.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(again.sidebar()->isVisible());
  EXPECT_EQ(again.sidebar()->currentWidget(), again.outline_panel());
}

TEST_F(SidePanelTest, BrokenPanelSettingFallsBackToDefaults) {
  Settings().set_sidebar_start(SidebarStart::kLast);
  Settings().set_panel_state(QStringLiteral("view"), QStringLiteral("garbage"));
  Settings().set_panel_state(QStringLiteral("edit"), QStringLiteral("1:nowhere"));
  Settings().set_panel_state(QStringLiteral("annotate"), QStringLiteral("1:search"));
  MainWindow& w = make_window();
  EXPECT_FALSE(w.sidebar()->isVisible());
  w.set_work_tab(WorkTab::kEdit);
  EXPECT_EQ(w.sidebar()->currentWidget(), w.thumbnail_panel());
  // 검색 탭으로 시작하지 않는다 (입력이 비어 있다)
  w.set_work_tab(WorkTab::kAnnotate);
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.thumbnail_panel());
}

TEST_F(SidePanelTest, FindOpensTheSearchTabAndEscapeRestoresThePanel) {
  Settings().set_sidebar_start(SidebarStart::kLast);
  MainWindow& w = make_window();
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_FALSE(w.sidebar()->isVisible());
  // 접힌 채 찾기: 패널이 열리고 검색 탭 + 입력칸 포커스
  w.open_find();
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());
  EXPECT_TRUE(w.search_panel()->isVisible());
  // Esc: 다시 접힌다. 임시로 연 것은 기억하지 않는다
  key(w.search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Escape);
  EXPECT_FALSE(w.sidebar()->isVisible());
  EXPECT_FALSE(w.sidebar_action()->isChecked());
  EXPECT_TRUE(Settings().panel_state(QStringLiteral("view")).isEmpty());

  // 목차를 보던 중 찾기 → Esc 로 목차로 돌아온다
  w.set_work_tab(WorkTab::kEdit);
  click(pill("panel_tab_contents"));
  w.open_find();
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());
  key(w.search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Escape);
  EXPECT_TRUE(w.sidebar()->isVisible());
  EXPECT_EQ(w.sidebar()->currentWidget(), w.outline_panel());

  // 검색 탭을 직접 골랐으면 Esc 뒤에도 머문다
  click(pill("panel_tab_search"));
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());
  key(w.search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Escape);
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());

  // 쪽 정리 화면에서 찾기: 문서 탭으로 돌아오며 연다
  w.set_work_tab(WorkTab::kPages);
  w.open_find();
  EXPECT_EQ(w.work_tab(), WorkTab::kEdit);
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());
}

TEST_F(SidePanelTest, SearchResultsListShowsPageAndContextAndJumps) {
  MainWindow& w = make_window();
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(search(QStringLiteral("page")));
  ASSERT_EQ(w.search_session()->total(), 2u);
  ASSERT_TRUE(spin_until([&] { return w.search_panel()->result_count() == 2; }));
  const SearchPanel::Row first = w.search_panel()->result_row(0);
  const SearchPanel::Row second = w.search_panel()->result_row(1);
  EXPECT_EQ(first.page, 0);
  EXPECT_EQ(second.page, 1);
  EXPECT_TRUE(first.text.contains(QStringLiteral("page"), Qt::CaseInsensitive))
      << qPrintable(first.text);
  EXPECT_FALSE(first.text.contains(QLatin1Char('\n')));
  EXPECT_EQ(w.search_panel()->result_row(2).page, -1);
  // 현재 결과가 목록에서 골라져 있다
  QListView* list = w.search_panel()->results_view();
  EXPECT_EQ(list->currentIndex().row(), 0);

  // 둘째 행을 누르면 그 결과가 현재가 되고 문서가 그리로 간다
  list->scrollTo(list->model()->index(1, 0));
  const QRect row = list->visualRect(list->model()->index(1, 0));
  const QPointF pos = row.center();
  QMouseEvent press(QEvent::MouseButtonPress, pos, list->viewport()->mapToGlobal(pos),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(list->viewport(), &press);
  QMouseEvent release(QEvent::MouseButtonRelease, pos, list->viewport()->mapToGlobal(pos),
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(list->viewport(), &release);
  EXPECT_EQ(w.search_session()->current_ordinal(), 2u);
  EXPECT_EQ(w.search_session()->current()->page, 1);
  EXPECT_FALSE(w.search_session()->current_is_automatic());
  EXPECT_EQ(w.search_panel()->status_text(), QStringLiteral("2 / 2"));
  EXPECT_EQ(list->currentIndex().row(), 1);
  // Enter(다음)로 돌아가면 목록 선택도 따라온다
  key(w.search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Return);
  EXPECT_EQ(w.search_session()->current_ordinal(), 1u);
  EXPECT_EQ(list->currentIndex().row(), 0);

  // 검색을 지우면 목록도 빈다
  key(w.search_panel()->line_edit(), QEvent::KeyPress, Qt::Key_Escape);
  EXPECT_EQ(w.search_panel()->result_count(), 0);
}

TEST_F(SidePanelTest, SearchResultsShowHangulContextAndSurviveDocumentChange) {
  MainWindow& w = make_window();
  ASSERT_TRUE(open("korean-embedded.pdf"));
  ASSERT_TRUE(search(QStringLiteral("한글")));
  ASSERT_TRUE(spin_until([&] { return w.search_panel()->result_count() == 1; }));
  const SearchPanel::Row row = w.search_panel()->result_row(0);
  EXPECT_EQ(row.page, 0);
  EXPECT_TRUE(row.text.contains(QStringLiteral("한글"))) << qPrintable(row.text);
  EXPECT_GT(row.text.size(), 2);  // 문맥이 붙는다

  // 검색 탭을 본 채 다른 문서를 열면 새 탭이라 목록이 비고 (옛 세션을 보지 않는다), 돌아가면
  // 그 탭의 결과가 다시 보인다 (#483)
  w.open_file(QString::fromStdString(onpdf::path_to_utf8(testdata("simple.pdf"))));
  ASSERT_TRUE(spin_until([&] {
    return w.windowTitle().contains(QStringLiteral("simple")) && w.search_session() != nullptr;
  }));
  EXPECT_EQ(w.sidebar()->currentWidget(), w.search_panel());
  EXPECT_FALSE(w.search_session()->active());
  EXPECT_EQ(w.search_panel()->result_count(), 0);
  w.findChild<QAction*>(QStringLiteral("prev_tab"))->trigger();
  ASSERT_TRUE(w.windowTitle().contains(QStringLiteral("korean-embedded")));
  EXPECT_EQ(w.search_panel()->result_count(), 1);
  EXPECT_TRUE(w.search_panel()->result_row(0).text.contains(QStringLiteral("한글")));
}

}  // namespace
}  // namespace onpdf::app

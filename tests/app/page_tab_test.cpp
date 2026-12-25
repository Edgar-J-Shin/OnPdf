// 페이지 탭 (#336, #323 6단계 — 시안 26:138): 제목·다크 쪽 툴바·힌트 줄, 왼쪽 패널 숨김, 선택 안내,
// 쪽 복제·빈 쪽 삽입, 끌기 배지 글, 썸네일 크기, 권한, 체크 배지 그리기

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "design/theme.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "page_organizer.h"
#include "page_toolbar.h"
#include "settings.h"
#include "thumbnail_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QImage>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class PageTabTest : public ::testing::Test {
 protected:
  PageTabTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) &&
             window_.document_view()->has_document() && idle();
    }));
  }
  int pages() { return window_.document_view()->page_count(); }
  ThumbnailPanel* grid() { return window_.page_grid(); }
  QWidget* named(const char* name) { return window_.findChild<QWidget*>(QLatin1String(name)); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(PageTabTest, PagesTabShowsTitleToolbarAndTipsAndHidesTheSidePanel) {
  open_copy("mixed-sizes.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  QWidget* sidebar = named("sidebar");
  ASSERT_NE(sidebar, nullptr);
  ASSERT_TRUE(sidebar->isVisible()) << "편집 탭 기본 = 썸네일 패널";
  window_.set_work_tab(WorkTab::kPages);
  ASSERT_TRUE(window_.page_organizer()->isVisible());
  EXPECT_FALSE(sidebar->isVisible()) << "격자가 썸네일이라 왼쪽 패널을 숨긴다";
  EXPECT_FALSE(window_.document_view()->isVisible());
  EXPECT_TRUE(named("page_organizer_title")->isVisible());
  EXPECT_TRUE(named("page_organizer_tips")->isVisible());
  PageToolbar* bar = window_.page_toolbar();
  ASSERT_NE(bar, nullptr);
  EXPECT_TRUE(bar->isVisible());
  for (const char* name :
       {"rotate_left_page_button", "rotate_right_page_button", "duplicate_pages_page_button",
        "extract_pages_page_button", "insert_blank_page_page_button", "delete_pages_page_button"})
    EXPECT_NE(bar->findChild<QWidget*>(QLatin1String(name)), nullptr) << name;
  // 파일에서 삽입은 "⋯" 안에만
  ASSERT_TRUE(bar->overflow_button()->isVisible());
  emit bar->overflow_menu()->aboutToShow();
  EXPECT_TRUE(bar->overflow_menu()->actions().contains(window_.insert_pages_action()));
  // 다른 탭으로 가면 그 탭의 패널 기억대로
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(sidebar->isVisible());
  EXPECT_FALSE(window_.page_organizer()->isVisible());
}

TEST_F(PageTabTest, SelectionCountUpdatesHintAndStatus) {
  open_copy("mixed-sizes.pdf");
  window_.set_work_tab(WorkTab::kPages);
  grid()->select_pages({0, 1});
  const QString hint = window_.page_organizer()->hint_text();
  EXPECT_TRUE(hint.contains(QLatin1Char('2'))) << hint.toStdString();
  auto* status = window_.findChild<QLabel*>(QStringLiteral("page_selection_state"));
  ASSERT_NE(status, nullptr);
  EXPECT_TRUE(status->text().contains(QLatin1Char('2'))) << status->text().toStdString();
}

TEST_F(PageTabTest, DuplicateCopiesEachSelectedPageAfterItself) {
  open_copy("mixed-sizes.pdf");
  ASSERT_EQ(pages(), 7);
  window_.set_work_tab(WorkTab::kPages);
  const auto sizes = window_.session().handle().info().page_sizes;
  grid()->select_pages({0, 2});
  ASSERT_TRUE(window_.duplicate_pages_action()->isEnabled());
  window_.duplicate_pages_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && pages() == 9; }));
  const auto after = window_.session().handle().info().page_sizes;
  EXPECT_DOUBLE_EQ(after[1].width, sizes[0].width) << "0쪽 사본이 바로 뒤";
  EXPECT_DOUBLE_EQ(after[4].width, sizes[2].width) << "2쪽 사본은 사본 하나만큼 밀린 4쪽";
  EXPECT_TRUE(spin_until([&] { return grid()->selected_pages() == std::vector<int>{1, 4}; }))
      << "사본을 고른다";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("쪽 복제")));
  window_.undo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && pages() == 7; }));
}

TEST_F(PageTabTest, InsertBlankPageUsesThePreviousPageSize) {
  open_copy("mixed-sizes.pdf");
  window_.set_work_tab(WorkTab::kPages);
  const auto sizes = window_.session().handle().info().page_sizes;
  grid()->select_pages({3});
  window_.insert_blank_page_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && pages() == 8; }));
  const auto after = window_.session().handle().info().page_sizes;
  EXPECT_DOUBLE_EQ(after[4].width, sizes[3].width);
  EXPECT_DOUBLE_EQ(after[4].height, sizes[3].height);
  EXPECT_TRUE(spin_until([&] { return grid()->selected_pages() == std::vector<int>{4}; }));
  window_.undo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && pages() == 7; }));
}

// 모양(밝게·어둡게)은 MainWindow 가 패널을 만든 뒤 apply_settings 에서 적용한다 — 그때 사이드바
// 목록 배경(명시한 Base)이 생성 시점의 어두운 창 색으로 남았다 (#398). 격자는 캔버스 색
TEST(ThumbnailPanelTheme, ListBackgroundFollowsAppearanceChange) {
  // offscreen 의 팔레트는 색 모양을 따르지 않으므로 모양 전환이 하는 일(앱 팔레트 교체)을 직접 한다
  const QPalette original = QApplication::palette();
  struct Restore {
    QPalette palette;
    ~Restore() { QApplication::setPalette(palette); }
  } restore{original};
  QApplication::setPalette(QPalette(QColor(40, 40, 40)));  // 시스템이 어두울 때 패널이 만들어진다
  ThumbnailPanel panel;
  const QColor dark_window = panel.palette().color(QPalette::Window);
  EXPECT_EQ(panel.list()->palette().color(QPalette::Base), dark_window);
  QApplication::setPalette(QPalette(QColor(236, 236, 236)));  // 설정 > 모양 "밝게"
  QApplication::processEvents();
  const QColor light_window = panel.palette().color(QPalette::Window);
  ASSERT_NE(light_window, dark_window);
  EXPECT_GT(light_window.lightness(), dark_window.lightness());
  EXPECT_EQ(panel.list()->palette().color(QPalette::Base), light_window);

  panel.set_grid_mode(true);
  EXPECT_EQ(panel.list()->palette().color(QPalette::Base),
            design::to_qcolor(design::current().colors.canvas));
  panel.set_grid_mode(false);
  EXPECT_EQ(panel.list()->palette().color(QPalette::Base), light_window);
}

TEST(PageTabText, MoveBadgeText) {
  EXPECT_EQ(move_badge_text({8}, 6, 12), QStringLiteral("9쪽 → 6쪽 뒤로"));
  EXPECT_EQ(move_badge_text({2}, 0, 12), QStringLiteral("3쪽 → 1쪽 앞으로"));
  EXPECT_EQ(move_badge_text({3, 4}, 8, 12), QStringLiteral("2개 쪽 → 8쪽 뒤로"));
  EXPECT_TRUE(move_badge_text({3}, 3, 12).isEmpty()) << "제자리";
  EXPECT_TRUE(move_badge_text({3}, 4, 12).isEmpty()) << "제자리";
  EXPECT_TRUE(move_badge_text({}, 4, 12).isEmpty());
  EXPECT_TRUE(move_badge_text({3}, 13, 12).isEmpty());
}

TEST_F(PageTabTest, ThumbnailSizeStepsAndIsRemembered) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kPages);
  EXPECT_EQ(grid()->grid_thumb_width(), ThumbnailPanel::kGridThumb);
  QAction* smaller = window_.page_thumb_smaller_action();
  QAction* larger = window_.page_thumb_larger_action();
  ASSERT_TRUE(smaller->isEnabled());
  EXPECT_NE(window_.findChild<QWidget*>(QStringLiteral("status_page_thumb_smaller")), nullptr);
  smaller->trigger();
  EXPECT_EQ(grid()->grid_thumb_width(), 136);
  EXPECT_EQ(grid()->thumb_width(), 136);
  smaller->trigger();
  EXPECT_EQ(grid()->grid_thumb_width(), 112);
  EXPECT_FALSE(smaller->isEnabled()) << "가장 작은 단계";
  EXPECT_EQ(Settings().page_thumb_width(), 112);
  for (int i = 0; i < 6; ++i)
    if (larger->isEnabled()) larger->trigger();
  EXPECT_EQ(grid()->grid_thumb_width(), 240);
  EXPECT_FALSE(larger->isEnabled());
  EXPECT_EQ(ThumbnailPanel::step_grid_thumb(150, 1), 200) << "가까운 단계에서 한 칸";
}

TEST_F(PageTabTest, ToolbarFollowsPagePermissions) {
  open_copy("perm-modify-only.pdf");  // 쪽 조립 금지
  window_.set_work_tab(WorkTab::kPages);
  for (QAction* action : {window_.rotate_cw_action(), window_.duplicate_pages_action(),
                          window_.insert_blank_page_action(), window_.delete_pages_action()}) {
    EXPECT_FALSE(action->isEnabled()) << action->objectName().toStdString();
    EXPECT_FALSE(action->statusTip().isEmpty());
    auto* button = window_.page_toolbar()->button_for(action);
    ASSERT_NE(button, nullptr);
    EXPECT_FALSE(button->isEnabled());
  }
  EXPECT_FALSE(window_.duplicate_pages({0}));
}

TEST_F(PageTabTest, GridPaintsACheckBadgeOnSelectedPages) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kPages);
  QListView* list = grid()->list();
  ASSERT_TRUE(spin_until([&] { return list->visualRect(list->model()->index(1, 0)).isValid(); }));
  grid()->select_pages({0});
  // 배지 원 안 위쪽 (체크 획과 겹치지 않는 곳): 썸네일 오른쪽 위에서 안쪽으로
  const auto badge_point = [&](int row) {
    const QRect area = list->visualRect(list->model()->index(row, 0));
    const QSize thumb = grid()->thumb_size(row);
    const int right = area.left() + (area.width() - thumb.width()) / 2 + thumb.width() - 1;
    const int top = area.top() + 6;
    return QPoint(right - 18 - 5 + 9, top + 5 + 4);
  };
  const QImage image = list->viewport()->grab().toImage();
  const qreal dpr = image.devicePixelRatio();
  const QColor accent = design::to_qcolor(design::current().colors.ui_accent);
  const auto near = [&](QColor c) {
    return std::abs(c.red() - accent.red()) < 24 && std::abs(c.green() - accent.green()) < 24 &&
           std::abs(c.blue() - accent.blue()) < 24;
  };
  const QPoint selected = badge_point(0) * dpr;
  const QPoint other = badge_point(1) * dpr;
  EXPECT_TRUE(near(image.pixelColor(selected))) << "선택한 쪽에 배지";
  EXPECT_FALSE(near(image.pixelColor(other))) << "고르지 않은 쪽은 배지 없음";
}

}  // namespace
}  // namespace onpdf::app

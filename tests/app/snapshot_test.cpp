// 영역을 그림으로 복사 (#395): 보기 도구 "Copy Area as Image" 로 끌어 고른 영역이 화면 배율 × 2 로
// 렌더되어 클립보드에 이미지로 들어가고, 리댁션 표시는 보이는 대로 덧그려지며, 16M px 를 넘으면
// 줄인다. 복사 권한(비트 5)이 없는 문서는 도구·복사가 꺼진다. 문맥 메뉴(빈 쪽)·보기 막대에 있고
// 작업 탭을 바꿔도 도구가 남는다
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "design/theme.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QImage>
#include <QMenu>
#include <QMouseEvent>
#include <QStatusBar>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class SnapshotTest : public ::testing::Test {
 protected:
  SnapshotTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1000, 900);
    window_.show();
    QGuiApplication::clipboard()->clear();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  void open(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    const QString file = QString::fromStdString(onpdf::path_to_utf8(copy.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(
        spin_until([&] { return window_.windowTitle().contains(file) && view()->has_document(); }));
    pump_events(50);  // update_edit_actions
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  QPointF at(onpdf::Point pt) { return view()->page_point_to_viewport(0, pt); }
  void drag(onpdf::Point from, onpdf::Point to) {
    send_mouse(QEvent::MouseButtonPress, at(from), Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, at({(from.x + to.x) / 2, (from.y + to.y) / 2}), Qt::NoButton,
               Qt::LeftButton);
    send_mouse(QEvent::MouseMove, at(to), Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at(to), Qt::LeftButton, Qt::NoButton);
  }
  QAction* snapshot_action() { return window_.tool_action(AnnotationTool::kSnapshot); }
  static bool clipboard_has_image() { return !QGuiApplication::clipboard()->image().isNull(); }
  bool wait_image() {
    return spin_until([] { return clipboard_has_image(); });
  }
  static int expected_px(double pt, double scale) {
    return static_cast<int>(std::lround(pt * scale));
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(SnapshotTest, DraggingAnAreaCopiesItAsAnImage) {
  open("simple.pdf");
  ASSERT_TRUE(snapshot_action()->isEnabled());
  EXPECT_TRUE(snapshot_action()->shortcut().isEmpty()) << "단축키 없음";
  snapshot_action()->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kSnapshot);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("끌어")));
  const double scale = view()->zoom() * window_.devicePixelRatioF() * 2.0;
  drag({100, 100}, {300, 250});
  ASSERT_TRUE(wait_image());
  const QImage image = QGuiApplication::clipboard()->image();
  // 가장자리 반올림(floor·ceil)으로 1~2px 차이가 날 수 있다
  EXPECT_NEAR(image.width(), expected_px(200, scale), 2);
  EXPECT_NEAR(image.height(), expected_px(150, scale), 2);
  EXPECT_EQ(image.devicePixelRatio(), 1.0);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSnapshot) << "이어서 복사할 수 있게 도구가 남는다";
  EXPECT_FALSE(window_.edit_controller()->can_undo()) << "복사는 편집이 아니다";
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("이미지를 복사했습니다")));
  EXPECT_FALSE(window_.statusBar()->currentMessage().contains(QStringLiteral("줄임")));
}

TEST_F(SnapshotTest, TinyDragIsIgnored) {
  open("simple.pdf");
  snapshot_action()->trigger();
  drag({100, 100}, {102, 102});  // 4pt 미만
  pump_events(200);
  EXPECT_FALSE(clipboard_has_image());
  EXPECT_EQ(view()->tool(), AnnotationTool::kSnapshot);
}

TEST_F(SnapshotTest, RedactionMarksAppearInTheCopy) {
  open("simple.pdf");
  // 글이 없는 아래쪽 빈 곳에 표시 하나
  view()->add_redaction_marks({engine::RedactionMark{0, {360, 560, 60, 60}}});
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  snapshot_action()->trigger();
  const double scale = view()->zoom() * window_.devicePixelRatioF() * 2.0;
  drag({300, 500}, {500, 650});
  ASSERT_TRUE(wait_image());
  const QImage image = QGuiApplication::clipboard()->image().convertToFormat(QImage::Format_RGB32);
  const auto pixel = [&](double page_x, double page_y) {
    return image.pixelColor(expected_px(page_x - 300, scale), expected_px(page_y - 500, scale));
  };
  EXPECT_EQ(pixel(320, 520), QColor(Qt::white)) << "표시 밖은 흰 종이";
  const QColor inside = pixel(390, 590);
  EXPECT_NE(inside, QColor(Qt::white)) << "표시 안은 반투명 표시 색이 섞인다";
  const QColor mark = design::to_qcolor(design::current().colors.redaction_mark);
  // 흰 바탕 위 알파 40 의 표시 색: 표시 색 쪽으로 기운다 (정확한 합성값까지는 보지 않는다)
  EXPECT_LT(std::abs(inside.red() - (255 * 215 + mark.red() * 40) / 255), 12);
  EXPECT_LT(std::abs(inside.blue() - (255 * 215 + mark.blue() * 40) / 255), 12);
  view()->clear_redaction_marks();
}

TEST_F(SnapshotTest, HugeAreasAreShrunkToSixteenMegapixels) {
  open("simple.pdf");
  view()->set_zoom(3.0);  // 6 px/pt 면 612×792 쪽이 17.4M px — 상한을 넘는다
  snapshot_action()->trigger();
  emit view()->snapshot_requested(0, onpdf::Rect{0, 0, 612, 792});  // 화면 밖까지 끌 수 없어 직접
  ASSERT_TRUE(wait_image());
  const QImage image = QGuiApplication::clipboard()->image();
  // 가장자리를 픽셀 단위로 올림·내림하므로 한 변에 1px 씩 넘을 수 있다 (0.1% 안)
  EXPECT_LE(static_cast<double>(image.width()) * image.height(), 16.0e6 * 1.001);
  EXPECT_GT(static_cast<double>(image.width()) * image.height(), 15.0e6);
  EXPECT_NEAR(static_cast<double>(image.width()) / image.height(), 612.0 / 792.0, 0.01);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("줄임")));
}

TEST_F(SnapshotTest, DisabledWhenCopyingIsForbidden) {
  open("perm-no-extract.pdf");
  EXPECT_FALSE(snapshot_action()->isEnabled());
  EXPECT_TRUE(snapshot_action()->statusTip().contains(QStringLiteral("복사")));
  snapshot_action()->trigger();  // 꺼진 동작은 아무 일도 없다
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  emit view()->snapshot_requested(0, onpdf::Rect{100, 100, 200, 200});  // 뷰가 보내도 거절
  pump_events(300);
  EXPECT_FALSE(clipboard_has_image());
  EXPECT_FALSE(window_.copy_action()->isEnabled());
  // 글자 복사도 막힌다 (P1): 선택이 있어도 복사 동작이 꺼진 채
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  view()->select_all_on_current_page();
  pump_events(50);
  EXPECT_TRUE(view()->has_selection());
  EXPECT_FALSE(window_.copy_action()->isEnabled());
  window_.copy_action()->trigger();
  EXPECT_TRUE(QGuiApplication::clipboard()->text().isEmpty());
}

TEST_F(SnapshotTest, LosingPermissionReturnsToTheSelectTool) {
  open("simple.pdf");
  snapshot_action()->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kSnapshot);
  open("perm-no-extract.pdf");
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kSelect)->isChecked());
}

TEST_F(SnapshotTest, ToolSurvivesTabChangesAndSitsInTheEmptyPageMenu) {
  open("simple.pdf");
  snapshot_action()->trigger();
  window_.set_work_tab(WorkTab::kAnnotate);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSnapshot);
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSnapshot);
  window_.set_work_tab(WorkTab::kView);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSnapshot);
  // 빈 쪽 오른쪽 클릭 메뉴("더 보기" 포함)에 도구가 있다
  QMenu menu;
  window_.populate_view_menu(&menu, std::make_pair(0, onpdf::Point{300, 600}));
  QStringList names;
  const std::function<void(QMenu*)> collect = [&](QMenu* m) {
    for (QAction* a : m->actions()) {
      if (a->menu() != nullptr)
        collect(a->menu());
      else
        names << a->objectName();
    }
  };
  collect(&menu);
  EXPECT_TRUE(names.contains(QStringLiteral("tool_snapshot"))) << names.join(", ").toStdString();
}

}  // namespace
}  // namespace onpdf::app

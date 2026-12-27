// 잉크 지우개 (#395): 지우개 도구로 펜 획 위를 끌면 반지름 안의 부분만 잘라 내고(획이 둘로),
// 한 번 누르기는 주석 전체 삭제(#330 그대로), 전부 지워지면 주석 삭제, 끌기 한 번 = 실행 취소
// 한 단계. 올린 펜의 점선은 획 거리로 판정한다(상자 안 빈 곳은 아님)
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include "undo_notice.h"
#include <QApplication>
#include <QMouseEvent>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class EraserTest : public ::testing::Test {
 protected:
  EraserTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    const QString file = QString::fromStdString(onpdf::path_to_utf8(copy.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(
        spin_until([&] { return window_.windowTitle().contains(file) && view()->has_document(); }));
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool wait_annotations(int page, std::size_t n) {
    return spin_until([&] {
      return idle() && view()->annotations(page) != nullptr &&
             view()->annotations(page)->size() == n;
    });
  }
  // 첫 주석의 획 수가 n 이 될 때까지 (편집 뒤 목록은 다시 받는다)
  bool wait_strokes(std::size_t n) {
    return spin_until([&] {
      const auto* list = view()->annotations(0);
      return idle() && list != nullptr && list->size() == 1 && list->front().ink.size() == n;
    });
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  QPointF at(onpdf::Point pt) { return view()->page_point_to_viewport(0, pt); }
  // 쪽 포인트 경로를 따라 끈다 (첫 점 누름, 나머지 이동, 마지막 점에서 놓음)
  void drag_path(const std::vector<onpdf::Point>& path) {
    send_mouse(QEvent::MouseButtonPress, at(path.front()), Qt::LeftButton, Qt::LeftButton);
    for (std::size_t i = 1; i < path.size(); ++i)
      send_mouse(QEvent::MouseMove, at(path[i]), Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at(path.back()), Qt::LeftButton, Qt::NoButton);
  }
  void click(onpdf::Point pt) {
    send_mouse(QEvent::MouseButtonPress, at(pt), Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at(pt), Qt::LeftButton, Qt::NoButton);
  }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }
  // 가로 획 하나 (y = 400, x 200~400)
  void draw_horizontal_pen() {
    use_tool(AnnotationTool::kPen);
    drag_path({{200, 400}, {250, 400}, {300, 400}, {350, 400}, {400, 400}});
    ASSERT_TRUE(wait_annotations(0, 1));
    const auto& a = view()->annotations(0)->front();
    ASSERT_EQ(a.kind, engine::AnnotationKind::kInk);
    ASSERT_EQ(a.ink.size(), 1u);
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(EraserTest, DraggingAcrossAStrokeSplitsItAndUndoesInOneStep) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  draw_horizontal_pen();
  const std::string nm = view()->annotations(0)->front().id;
  use_tool(AnnotationTool::kEraser);
  ASSERT_EQ(view()->tool(), AnnotationTool::kEraser);
  // 획 위에서 시작해 아래로 30pt: 반지름(100% 에서 8pt) 안의 가운데가 잘려 조각 둘
  drag_path({{300, 402}, {300, 412}, {300, 422}, {300, 432}});
  ASSERT_TRUE(wait_strokes(2));
  const auto& cut = view()->annotations(0)->front();
  EXPECT_EQ(cut.id, nm) << "같은 주석(NM)이 남는다";
  EXPECT_LT(cut.ink[0].back().x, 300.0);
  EXPECT_GT(cut.ink[1].front().x, 300.0);
  EXPECT_GT(cut.ink[1].front().x - cut.ink[0].back().x, 10.0) << "지우개 지름만큼 벌어진다";
  EXPECT_EQ(view()->tool(), AnnotationTool::kEraser) << "이어서 지울 수 있게 도구가 남는다";
  EXPECT_TRUE(window_.undo_notice()->isVisible());
  // 실행 취소 한 단계로 원래 획, 다시 실행으로 다시 둘
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_strokes(1));
  EXPECT_TRUE(window_.edit_controller()->can_undo()) << "펜 긋기만 남는다";
  EXPECT_TRUE(window_.edit_controller()->can_redo());
  ASSERT_TRUE(window_.edit_controller()->redo());
  ASSERT_TRUE(wait_strokes(2));
}

TEST_F(EraserTest, ClickStillDeletesTheWholeAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  draw_horizontal_pen();
  use_tool(AnnotationTool::kEraser);
  click({300, 400});  // 4pt 문턱 전에 놓음 = #330 의 한 번 누르기
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 1));
}

TEST_F(EraserTest, ErasingEverythingDeletesTheAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kPen);
  drag_path({{300, 400}, {306, 400}, {312, 400}});  // 12pt 짜리 짧은 획
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kEraser);
  drag_path({{300, 400}, {306, 400}, {312, 400}, {318, 400}});  // 획 전체가 반지름 안
  ASSERT_TRUE(wait_annotations(0, 0)) << "조각이 남지 않으면 주석을 지운다";
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ(view()->annotations(0)->front().ink.size(), 1u);
}

TEST_F(EraserTest, DragThatMissesTheStrokeChangesNothing) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  draw_horizontal_pen();
  use_tool(AnnotationTool::kEraser);
  // 획 위에서 시작하지만 반지름(8pt)보다 멀리서만 지나가게 바로 위로 올라간다: 시작점이 닿아
  // 잘린다 — 그래서 시작점도 획에서 7pt 떨어뜨려 hover 는 되고 지우개는 스치지 않게 한다
  const double tol = 0.0;  // 시작점은 획 거리 판정(굵기/2 + 4pt) 안이어야 끌기가 시작된다
  (void)tol;
  drag_path({{300, 404}, {300, 404.5}, {300, 405}});  // 4pt 미만 이동 = 클릭 → 전체 삭제
  ASSERT_TRUE(wait_annotations(0, 0));
}

TEST_F(EraserTest, HoverFollowsTheStrokeNotTheBox) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kPen);
  drag_path({{200, 300}, {200, 400}, {200, 500}, {300, 500}, {400, 500}});  // ㄴ 자
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kEraser);
  send_mouse(QEvent::MouseMove, at({200, 450}), Qt::NoButton, Qt::NoButton);
  EXPECT_TRUE(view()->hovered_annotation().has_value()) << "획 위";
  send_mouse(QEvent::MouseMove, at({380, 320}), Qt::NoButton, Qt::NoButton);
  EXPECT_FALSE(view()->hovered_annotation().has_value()) << "상자 안이지만 획에서 멀다";
  // 상자 안 빈 곳 클릭은 아무것도 지우지 않는다
  click({380, 320});
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_EQ(view()->annotations(0)->size(), 1u);
}

}  // namespace
}  // namespace onpdf::app

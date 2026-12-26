// 선·화살표 주석 (#391): 주석 탭의 선·화살표 도구(같은 ▾ 버튼) → 끌어 긋기(Shift = 45°, 4pt 미만 무시),
// 선분 거리 선택, 끝점 핸들 끌기, 화살표 이동, 끝 모양·점선 메뉴(선택한 선 / 새 화살표 기본값 → 설정),
// 속성 패널의 선 줄, 서명 문서 게이트, 다른 프로그램 선(지시선은 수정 불가·폴리라인 선택)
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "properties_panel.h"
#include "settings.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class LineAnnotationTest : public ::testing::Test {
 protected:
  LineAnnotationTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1000, 900);
    window_.show();
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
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
  std::optional<engine::AnnotationInfo> annot_with_id(const std::string& id, int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    for (const auto& a : *list)
      if (a.id == id) return a;
    return std::nullopt;
  }
  std::optional<engine::AnnotationInfo> last_line(int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    std::optional<engine::AnnotationInfo> found;
    for (const auto& a : *list)
      if (a.line) found = a;
    return found;
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   modifiers);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void drag(QPointF from, QPointF to, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton, modifiers);
    send_mouse(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton, modifiers);
    send_mouse(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, modifiers);
    send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton, modifiers);
  }
  void click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  void key(QWidget* to, int k, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, k, modifiers);
    QApplication::sendEvent(to, &press);
    QKeyEvent release(QEvent::KeyRelease, k, modifiers);
    QApplication::sendEvent(to, &release);
  }
  QPointF vp(int page, onpdf::Point pt) { return view()->page_point_to_viewport(page, pt); }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }
  // 선 도구로 두 점을 끌어 선을 만든다 (목록이 n 개가 될 때까지 기다린다)
  std::optional<engine::AnnotationInfo> make_line(onpdf::Point from, onpdf::Point to,
                                                  std::size_t expected,
                                                  AnnotationTool tool = AnnotationTool::kLine,
                                                  Qt::KeyboardModifiers mods = Qt::NoModifier) {
    window_.set_work_tab(WorkTab::kAnnotate);
    use_tool(tool);
    drag(vp(0, from), vp(0, to), mods);
    if (!wait_annotations(0, expected)) return std::nullopt;
    return last_line();
  }
  // 선택 도구로 선분 위를 눌러 고른다 (연속 클릭 판정 500ms 를 피한다)
  void select_line(const engine::AnnotationInfo& line, onpdf::Point on_segment) {
    use_tool(AnnotationTool::kSelect);
    pump_events(600);
    click(vp(0, on_segment));
    ASSERT_TRUE(spin_until([&] {
      const auto s = view()->selected_annotation();
      return s && s->id == line.id;
    }));
  }
  QAction* menu_action(const char* name) {
    QAction* a = window_.findChild<QAction*>(QLatin1String(name));
    EXPECT_NE(a, nullptr) << name;
    return a;
  }
  QLabel* line_style_label() {
    return window_.findChild<QLabel*>(QStringLiteral("properties_line_style"));
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

constexpr onpdf::Point kFrom{100, 200};
constexpr onpdf::Point kTo{300, 300};
constexpr onpdf::Point kMid{200, 250};

TEST_F(LineAnnotationTest, ToolsShareOneStripButtonAndAreGatedBySignature) {
  open_copy("simple.pdf");
  EXPECT_TRUE(window_.line_allowed());
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kLine)->isEnabled());
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kArrow)->isEnabled());
  window_.set_work_tab(WorkTab::kAnnotate);
  ToolStrip* strip = window_.tool_strip();
  ASSERT_NE(strip, nullptr);
  ASSERT_NE(strip->tool_button(AnnotationTool::kLine), nullptr);
  EXPECT_EQ(strip->tool_button(AnnotationTool::kLine), strip->tool_button(AnnotationTool::kArrow))
      << "둘은 같은 ▾ 버튼";
  EXPECT_EQ(strip->tool_button(AnnotationTool::kLine)->objectName(),
            QStringLiteral("line_button"));
  use_tool(AnnotationTool::kArrow);
  EXPECT_TRUE(strip->tool_button(AnnotationTool::kLine)->isChecked());
  EXPECT_TRUE(menu_action("line_end")->isEnabled());
  EXPECT_FALSE(menu_action("line_start")->isEnabled()) << "시작 끝은 고른 선에만";
  // 서명 문서: 저장이 /Subtype /Line 을 다시 쓸 수 없다(증분만) → 도구 꺼짐 + 이유
  open_copy("signed-dummy.pdf");
  ASSERT_TRUE(spin_until([&] { return !window_.line_allowed(); }));
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kLine)->isEnabled());
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kLine)->statusTip().isEmpty());
  EXPECT_FALSE(menu_action("line_ending")->isEnabled());
  EXPECT_FALSE(menu_action("line_dash")->isEnabled());
}

TEST_F(LineAnnotationTest, DragCreatesALineAndTheArrowToolAddsAHead) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto line = make_line(kFrom, kTo, 1);
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(line->kind, engine::AnnotationKind::kLine);
  ASSERT_TRUE(line->line.has_value());
  ASSERT_EQ(line->line->points.size(), 2u);
  EXPECT_NEAR(line->line->points[0].x, kFrom.x, 1.0);
  EXPECT_NEAR(line->line->points[0].y, kFrom.y, 1.0);
  EXPECT_NEAR(line->line->points[1].x, kTo.x, 1.0);
  EXPECT_NEAR(line->line->points[1].y, kTo.y, 1.0);
  EXPECT_EQ(line->line->start, engine::LineEnding::kNone);
  EXPECT_EQ(line->line->end, engine::LineEnding::kNone);
  EXPECT_TRUE(line->line->dash.empty());
  EXPECT_FALSE(line->line->polyline);
  EXPECT_TRUE(line->editable);
  EXPECT_TRUE(line->has_appearance) << "AP 는 우리가 만든다";
  EXPECT_TRUE(line->has_border);
  EXPECT_NEAR(line->border_width, 2.0, 0.01) << "새 도형의 기본 두께";
  EXPECT_EQ(line->flags & engine::kAnnotFlagPrint, engine::kAnnotFlagPrint);
  EXPECT_EQ(view()->tool(), AnnotationTool::kLine) << "도구는 유지된다";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("선 추가")));
  // 화살표 도구: 끝 모양 = 설정의 화살표 머리 (기본 열린 화살표), 머리는 놓은 쪽
  const auto arrow = make_line({100, 400}, {300, 400}, 2, AnnotationTool::kArrow);
  ASSERT_TRUE(arrow.has_value());
  ASSERT_TRUE(arrow->line.has_value());
  EXPECT_EQ(arrow->line->start, engine::LineEnding::kNone);
  EXPECT_EQ(arrow->line->end, engine::LineEnding::kOpenArrow);
  ASSERT_TRUE(window_.edit_controller()->undo());
  EXPECT_TRUE(wait_annotations(0, 1));
  ASSERT_TRUE(window_.edit_controller()->undo());
  EXPECT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(window_.edit_controller()->redo());
  EXPECT_TRUE(wait_annotations(0, 1));
  const auto back = last_line();
  ASSERT_TRUE(back && back->line);
  EXPECT_NEAR(back->line->points[1].x, kTo.x, 1.0);
}

TEST_F(LineAnnotationTest, ShiftSnapsTo45DegreesAndShortDragsAreIgnored) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  // 4pt 미만은 선이 아니다
  window_.set_work_tab(WorkTab::kAnnotate);
  use_tool(AnnotationTool::kLine);
  drag(vp(0, {100, 200}), vp(0, {102, 201}));
  pump_events(300);
  EXPECT_TRUE(wait_annotations(0, 0));
  // Shift: 거의 수평인 끌기는 수평으로 (길이는 유지)
  const auto line = make_line({100, 300}, {300, 320}, 1, AnnotationTool::kLine, Qt::ShiftModifier);
  ASSERT_TRUE(line && line->line);
  EXPECT_NEAR(line->line->points[1].y, 300.0, 1.0) << "0° 로 맞춘다";
  EXPECT_NEAR(line->line->points[1].x, 100.0 + std::hypot(200.0, 20.0), 1.5);
}

TEST_F(LineAnnotationTest, ClickOnTheSegmentSelectsButAnEmptyBoundingBoxCornerDoesNot) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto line = make_line(kFrom, kTo, 1);
  ASSERT_TRUE(line.has_value());
  select_line(*line, kMid);
  // 상자 안이지만 선분에서 먼 모서리는 선이 아니다
  view()->clear_annotation_selection();
  pump_events(600);
  click(vp(0, {kFrom.x + 10, kTo.y - 10}));
  pump_events(200);
  const auto s = view()->selected_annotation();
  EXPECT_FALSE(s.has_value()) << "모서리 클릭은 선을 고르지 않는다";
}

TEST_F(LineAnnotationTest, EndpointHandleDragMovesOneEndAndArrowKeysMoveTheWholeLine) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto line = make_line(kFrom, kTo, 1);
  ASSERT_TRUE(line.has_value());
  select_line(*line, kMid);
  pump_events(200);
  // 끝점 핸들을 오른쪽으로 40pt
  drag(vp(0, kTo), vp(0, {kTo.x + 40, kTo.y}));
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && std::abs(l->line->points[1].x - (kTo.x + 40)) < 1.0;
  }));
  auto moved = annot_with_id(line->id);
  ASSERT_TRUE(moved && moved->line);
  EXPECT_NEAR(moved->line->points[0].x, kFrom.x, 1.0) << "다른 끝은 그대로";
  EXPECT_NEAR(moved->line->points[0].y, kFrom.y, 1.0);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("선 끝점 이동")))
      << window_.undo_action()->text().toStdString();
  // 화살표 키: 선 전체가 옮겨진다 (Shift = 10pt)
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return s && s->id == line->id;
  }));
  key(view(), Qt::Key_Down, Qt::ShiftModifier);
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && std::abs(l->line->points[0].y - (kFrom.y + 10)) < 0.5;
  }));
  moved = annot_with_id(line->id);
  EXPECT_NEAR(moved->line->points[1].y, kTo.y + 10, 0.5);
  EXPECT_NEAR(moved->line->points[1].x, kTo.x + 40, 1.0);
  // 두 단계 취소 → 처음 자리
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && std::abs(l->line->points[1].x - kTo.x) < 1.0 &&
           std::abs(l->line->points[0].y - kFrom.y) < 0.5;
  }));
}

TEST_F(LineAnnotationTest, EndingAndDashMenusChangeTheSelectedLineAndThePropertiesRow) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto line = make_line(kFrom, kTo, 1);
  ASSERT_TRUE(line.has_value());
  window_.set_work_tab(WorkTab::kEdit);
  select_line(*line, kMid);
  pump_events(300);  // 선택 막대·속성 패널은 120ms 뒤에 갱신된다
  EXPECT_TRUE(menu_action("line_start")->isEnabled());
  QLabel* label = line_style_label();
  ASSERT_NE(label, nullptr);
  EXPECT_FALSE(label->isHidden());
  EXPECT_TRUE(label->text().contains(QStringLiteral("2 pt"))) << label->text().toStdString();
  EXPECT_TRUE(label->text().contains(QStringLiteral("실선"))) << label->text().toStdString();
  menu_action("line_end_closed_arrow")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && l->line->end == engine::LineEnding::kClosedArrow;
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("선 모양 변경")))
      << window_.undo_action()->text().toStdString();
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return s && s->id == line->id;
  }));
  menu_action("line_dash_dashed")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && !l->line->dash.empty();
  }));
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return s && s->id == line->id;
  }));
  pump_events(300);
  EXPECT_TRUE(label->text().contains(QStringLiteral("점선"))) << label->text().toStdString();
  EXPECT_TRUE(label->text().contains(QStringLiteral("닫힌 화살표"))) << label->text().toStdString();
  EXPECT_TRUE(menu_action("line_end_closed_arrow")->isChecked());
  EXPECT_TRUE(menu_action("line_dash_dashed")->isChecked());
  // 시작 끝도 바꿀 수 있다
  menu_action("line_start_circle")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id(line->id);
    return idle() && l && l->line && l->line->start == engine::LineEnding::kCircle &&
           l->line->end == engine::LineEnding::kClosedArrow;
  }));
  // 새 선의 기본값은 그대로다
  EXPECT_EQ(window_.arrow_end(), engine::LineEnding::kOpenArrow);
  EXPECT_FALSE(window_.line_dashed());
}

TEST_F(LineAnnotationTest, WithoutASelectionTheMenusSetTheDefaultsAndSettings) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  window_.set_work_tab(WorkTab::kAnnotate);
  use_tool(AnnotationTool::kArrow);
  menu_action("line_end_circle")->trigger();
  EXPECT_EQ(window_.arrow_end(), engine::LineEnding::kCircle);
  EXPECT_EQ(Settings().arrow_end(), engine::LineEnding::kCircle);
  menu_action("line_dash_dashed")->trigger();
  EXPECT_TRUE(window_.line_dashed());
  EXPECT_TRUE(Settings().line_dashed());
  EXPECT_TRUE(menu_action("line_end_circle")->isChecked());
  EXPECT_TRUE(menu_action("line_dash_dashed")->isChecked());
  const auto arrow = make_line({100, 400}, {300, 400}, 1, AnnotationTool::kArrow);
  ASSERT_TRUE(arrow && arrow->line);
  EXPECT_EQ(arrow->line->end, engine::LineEnding::kCircle);
  EXPECT_FALSE(arrow->line->dash.empty());
  // 선 도구는 끝 모양 없이, 점선 기본값만 따른다
  const auto plain = make_line({100, 450}, {300, 450}, 2, AnnotationTool::kLine);
  ASSERT_TRUE(plain && plain->line);
  EXPECT_EQ(plain->line->end, engine::LineEnding::kNone);
  EXPECT_FALSE(plain->line->dash.empty());
  // 두께 메뉴도 선택이 없으면 새 도형·선의 기본값
  menu_action("width_4")->trigger();
  const auto thick = make_line({100, 500}, {300, 500}, 3, AnnotationTool::kLine);
  ASSERT_TRUE(thick.has_value());
  EXPECT_NEAR(thick->border_width, 4.0, 0.01);
}

TEST_F(LineAnnotationTest, ForeignLinesAreListedAndLeaderLinesCannotBeChanged) {
  open_copy("annotation-lines.pdf");
  ASSERT_TRUE(wait_annotations(0, 5));
  // 쪽은 Letter(792pt): 사용자 y → 쪽 포인트 y = 792 − y
  const auto plain = annot_with_id("ln-plain");
  ASSERT_TRUE(plain && plain->line);
  EXPECT_EQ(plain->kind, engine::AnnotationKind::kLine);
  EXPECT_EQ(plain->line->end, engine::LineEnding::kClosedArrow);
  EXPECT_FALSE(plain->line->has_leader);
  const auto poly = annot_with_id("pl-plain");
  ASSERT_TRUE(poly && poly->line);
  EXPECT_EQ(poly->kind, engine::AnnotationKind::kPolyLine);
  EXPECT_TRUE(poly->line->polyline);
  ASSERT_EQ(poly->line->points.size(), 4u);
  const auto leader = annot_with_id("ln-leader");
  ASSERT_TRUE(leader && leader->line);
  EXPECT_TRUE(leader->line->has_leader);
  // 폴리라인은 선분 가운데를 눌러 고른다 ((350,142)-(420,92) 의 가운데)
  select_line(*poly, {385, 117});
  pump_events(300);
  EXPECT_TRUE(menu_action("line_start")->isEnabled());
  QLabel* label = line_style_label();
  ASSERT_NE(label, nullptr);
  EXPECT_FALSE(label->isHidden());
  auto* kind = window_.findChild<QLabel*>(QStringLiteral("properties_kind"));
  if (kind != nullptr && window_.work_tab() == WorkTab::kEdit)
    EXPECT_EQ(kind->text(), QStringLiteral("폴리라인"));
  // 지시선: 고를 수는 있으나 시작 끝 메뉴가 꺼지고 끝점 끌기가 선을 바꾸지 않는다
  view()->clear_annotation_selection();
  select_line(*leader, {186, 242});
  pump_events(300);
  EXPECT_FALSE(menu_action("line_start")->isEnabled());
  drag(vp(0, {300, 242}), vp(0, {340, 242}));
  pump_events(500);
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  const auto still = annot_with_id("ln-leader");
  ASSERT_TRUE(still && still->line);
  EXPECT_NEAR(still->line->points[1].x, 300.0, 0.5) << "지시선의 끝점은 옮기지 않는다";
  EXPECT_FALSE(window_.edit_controller()->can_undo());
  // 다른 프로그램 선의 끝 모양을 바꾸면 NM 이 붙고 다시 선택된다
  view()->clear_annotation_selection();
  select_line(*plain, {186, 117});  // (72,142)-(300,92) 의 가운데
  pump_events(300);
  menu_action("line_end_open_arrow")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return idle() && s && s->line && s->line->end == engine::LineEnding::kOpenArrow &&
           s->id.starts_with("ln-plain");
  }));
}

// 선 편집이 막힌 문서(서명 — 저장이 /Subtype 을 다시 쓸 수 없다)에서는 다른 프로그램 선을 끌거나
// 화살표 키로 옮겨도 set_line 으로 가지 않는다 — 옮기면 line_plan 이 생겨 증분 저장이 거절된다
// (리뷰 W1). 서명 + 선 픽스처가 없어 뷰의 게이트(set_line_editable) 만 직접 끈다
TEST_F(LineAnnotationTest, BlockedLinesAreSelectableButNotMovable) {
  open_copy("annotation-lines.pdf");
  ASSERT_TRUE(wait_annotations(0, 5));
  const auto plain = annot_with_id("ln-plain");
  ASSERT_TRUE(plain && plain->line);
  view()->set_line_editable(false);
  select_line(*plain, {186, 117});
  pump_events(300);
  ASSERT_TRUE(view()->selected_annotation().has_value()) << "고르기는 된다";
  drag(vp(0, {186, 117}), vp(0, {226, 117}));
  pump_events(500);
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  // MainWindow::update_edit_actions 가 상태 변화마다 set_line_editable(line_allowed_) 로 되돌리므로
  // (서명 문서라면 늘 false) 다음 동작 전에 다시 끈다
  view()->set_line_editable(false);
  key(view(), Qt::Key_Right, Qt::ShiftModifier);
  pump_events(300);
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  const auto still = annot_with_id("ln-plain");
  ASSERT_TRUE(still && still->line);
  EXPECT_NEAR(still->line->points[0].x, 72.0, 0.5) << "끌기·화살표 모두 옮기지 않는다";
  EXPECT_FALSE(window_.edit_controller()->can_undo());
  // 다시 허용하면 끌기가 옮긴다
  view()->set_line_editable(true);
  view()->clear_annotation_selection();
  select_line(*plain, {186, 117});
  pump_events(600);  // 연속 클릭 판정(500ms)을 지나서, 선분의 다른 점에서 끈다
  drag(vp(0, {150, 124.9}), vp(0, {190, 124.9}));
  ASSERT_TRUE(spin_until([&] {
    const auto l = annot_with_id("ln-plain");
    return idle() && l && l->line && std::abs(l->line->points[0].x - 112.0) < 1.0;
  }));
}

}  // namespace
}  // namespace onpdf::app

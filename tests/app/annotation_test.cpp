// 주석 UI (#35): 도구 모드, 드래그 → 마크업, 메모 대화상자, 펜, 선택·삭제·색 변경, 권한, 서명 경고,
// 인쇄 포함
#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "annotation_dialog.h"
#include "annotation_panel.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "palette.h"
#include "properties_panel.h"
#include "selection_toolbar.h"
#include "settings.h"
#include "side_panel.h"
#include "thumbnail_panel.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include "undo_notice.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QEventLoop>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPrinter>
#include <QScrollBar>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class AnnotationTest : public ::testing::Test {
 protected:
  AnnotationTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  bool open_path(const std::filesystem::path& path) {
    const QString file = QString::fromStdString(onpdf::path_to_utf8(path.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(path)));
    return spin_until(
        [&] { return window_.windowTitle().contains(file) && view()->has_document(); });
  }
  bool open(const char* name) { return open_path(testdata(name)); }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    EXPECT_TRUE(open_path(copy));
    return copy;
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool wait_idle() {
    return spin_until([&] { return idle(); });
  }
  bool wait_text(int page) {
    return spin_until([&] { return view()->text_index(page) != nullptr; });
  }
  // 쪽의 주석 목록이 n 개로 갱신될 때까지
  bool wait_annotations(int page, std::size_t n) {
    return spin_until([&] {
      return idle() && view()->annotations(page) != nullptr &&
             view()->annotations(page)->size() == n;
    });
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void drag(QPointF from, QPointF to) {
    send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  }
  void click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  QPointF char_center(int page, int ch) {
    const auto& box = view()->text_index(page)->chars[static_cast<std::size_t>(ch)].box;
    return view()->page_point_to_viewport(page, {box.x + box.w / 2, box.y + box.h / 2});
  }
  // 첫 쪽 글자 0~9 를 드래그
  void drag_first_word(int page = 0) { drag(char_center(page, 0), char_center(page, 9)); }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(AnnotationTest, ToolSwitchChangesCursor) {
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kSelect)->isChecked());
  use_tool(AnnotationTool::kNote);
  EXPECT_EQ(view()->tool(), AnnotationTool::kNote);
  send_mouse(QEvent::MouseMove, QPointF(300, 300), Qt::NoButton, Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::CrossCursor);
  use_tool(AnnotationTool::kSelect);
  send_mouse(QEvent::MouseMove, QPointF(300, 300), Qt::NoButton, Qt::NoButton);
  EXPECT_NE(view()->viewport()->cursor().shape(), Qt::CrossCursor);
}

TEST_F(AnnotationTest, EveryToolHasAnIconAndAStripButton) {
  // 도구는 메뉴 아이콘(#208)과 그 탭의 도구 줄 버튼(#330)을 갖는다
  ToolStrip* strip = window_.tool_strip();
  ASSERT_NE(strip, nullptr);
  const auto has_ink = [](const QIcon& icon) {
    const QImage img = icon.pixmap(QSize(20, 20)).toImage();
    int ink = 0;
    for (int y = 0; y < img.height(); ++y)
      for (int x = 0; x < img.width(); ++x) ink += qAlpha(img.pixel(x, y)) > 0 ? 1 : 0;
    return ink > 15;
  };
  for (int i = 0; i < kAnnotationToolCount; ++i) {
    const auto tool = static_cast<AnnotationTool>(i);
    QAction* action = window_.tool_action(tool);
    SCOPED_TRACE(action->text().toStdString());
    EXPECT_TRUE(has_ink(action->icon()));
    EXPECT_FALSE(action->toolTip().isEmpty());
    if (tool == AnnotationTool::kSnapshot) {  // 보기 도구 (#395): 보기 막대·메뉴에만, 도구 줄 없음
      window_.set_work_tab(WorkTab::kAnnotate);
      EXPECT_EQ(strip->tool_button(tool), nullptr);
      continue;
    }
    window_.set_work_tab(WorkTab::kAnnotate);
    if (strip->tool_button(tool) == nullptr) window_.set_work_tab(WorkTab::kEdit);
    design::ShellButton* button = strip->tool_button(tool);
    ASSERT_NE(button, nullptr);
    EXPECT_FALSE(button->text().isEmpty());
    EXPECT_FALSE(button->text().contains(QLatin1Char('&')));
    EXPECT_FALSE(button->accessibleName().isEmpty());
    EXPECT_TRUE(button->isCheckable());
  }
  for (design::ShellButton* b : {strip->width_button(), strip->opacity_button()}) {
    EXPECT_FALSE(b->text().isEmpty());
    EXPECT_NE(b->menu(), nullptr);
  }
  EXPECT_TRUE(has_ink(window_.delete_annotation_action()->icon()));
}

TEST_F(AnnotationTest, HighlightDragCreatesAnnotationAndUndoRemovesIt) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_text(0));
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kHighlight);
  drag_first_word();
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto& a = (*view()->annotations(0))[0];
  EXPECT_EQ(a.kind, engine::AnnotationKind::kHighlight);
  EXPECT_EQ(a.flags & engine::kAnnotFlagPrint, engine::kAnnotFlagPrint);
  EXPECT_FALSE(view()->has_selection()) << "주석이 선택 역할을 이어받는다";
  EXPECT_EQ(view()->tool(), AnnotationTool::kHighlight)
      << "명령을 실행해도 도구는 유지된다 (리뷰 W1)";
  EXPECT_TRUE(window_.isWindowModified());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("하이라이트 추가")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 0));
  EXPECT_FALSE(window_.isWindowModified());
  EXPECT_EQ(view()->tool(), AnnotationTool::kHighlight);
  ASSERT_TRUE(window_.edit_controller()->redo());
  ASSERT_TRUE(wait_annotations(0, 1));
  // 바쁜 동안의 요청은 거절되지만 도구는 남는다
  window_.rotate_current_page(1);
  ASSERT_TRUE(window_.edit_controller()->busy());
  EXPECT_FALSE(window_.add_note(0, {100, 100}, QStringLiteral("x")));
  EXPECT_EQ(view()->tool(), AnnotationTool::kHighlight);
  ASSERT_TRUE(wait_idle());
}

TEST_F(AnnotationTest, MarkupShortcutUsesCurrentSelection) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_text(0));
  drag_first_word();  // 선택 도구: 텍스트 선택
  ASSERT_TRUE(view()->has_selection());
  ASSERT_TRUE(window_.add_markup_from_selection(engine::AnnotationKind::kUnderline));
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ((*view()->annotations(0))[0].kind, engine::AnnotationKind::kUnderline);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("밑줄 추가")));
  EXPECT_FALSE(window_.add_markup_from_selection(engine::AnnotationKind::kStrikeOut))
      << "선택이 지워졌다";
}

TEST_F(AnnotationTest, NoteToolOpensEditorAndCreatesNote) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kNote);
  bool asked = false;
  when_dialog("note_editor", [&](QWidget* w) {
    asked = true;
    w->findChild<QPlainTextEdit*>(QStringLiteral("note_text"))
        ->setPlainText(QStringLiteral("검토 필요"));
    qobject_cast<QDialog*>(w)->accept();
  });
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(spin_until([&] { return asked; }));
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto& a = (*view()->annotations(0))[0];
  EXPECT_EQ(a.kind, engine::AnnotationKind::kText);
  EXPECT_EQ(a.contents, "검토 필요");
  EXPECT_NEAR(a.rect.x + a.rect.w / 2, 300, 0.1);
  EXPECT_NEAR(a.rect.y + a.rect.h / 2, 300, 0.1);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("메모 추가")));
  // 빈 내용으로 확인하면 만들지 않는다
  when_dialog("note_editor", [&](QWidget* w) { qobject_cast<QDialog*>(w)->accept(); });
  click(view()->page_point_to_viewport(0, {200, 500}));
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->annotations(0)->size(), 1u);
}

// 펜이 쪽 아래로 나가도 점이 쪽 맨 위로 튀지 않는다 (리뷰 W2): 시작 쪽 좌표로 투영한 뒤 클램프
TEST_F(AnnotationTest, PenDragBeyondPageEdgeStaysAtEdge) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  view()->set_zoom(0.5);  // 1쪽 아래 2쪽이 보이게
  use_tool(AnnotationTool::kPen);
  const QPointF start = view()->page_point_to_viewport(0, {300, 700});
  const QPointF beyond = view()->page_point_to_viewport(0, {300, 900});  // 1쪽(792pt) 아래 = 2쪽 위
  send_mouse(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseMove, view()->page_point_to_viewport(0, {300, 780}), Qt::NoButton,
             Qt::LeftButton);
  send_mouse(QEvent::MouseMove, beyond, Qt::NoButton, Qt::LeftButton);
  send_mouse(QEvent::MouseButtonRelease, beyond, Qt::LeftButton, Qt::NoButton);
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto& a = (*view()->annotations(0))[0];
  EXPECT_EQ(a.kind, engine::AnnotationKind::kInk);
  EXPECT_GT(a.rect.y, 600) << "쪽 맨 위(y≈0)로 튄 점이 없어야 한다";
  EXPECT_GE(a.rect.bottom(), 790) << "쪽 아래 가장자리에서 멈춘다";
  EXPECT_EQ(view()->annotations(1) == nullptr ? 0u : view()->annotations(1)->size(), 0u);
}

// 화면에 없는(NoView) 주석은 고를 수 없다 (리뷰 W4)
TEST_F(AnnotationTest, HiddenAnnotationsAreNotSelectable) {
  ASSERT_TRUE(open("print-flags.pdf"));
  ASSERT_TRUE(wait_annotations(0, 2));
  const engine::AnnotationInfo* hidden = nullptr;
  const engine::AnnotationInfo* visible = nullptr;
  for (const auto& a : *view()->annotations(0)) {
    if (a.flags & engine::kAnnotFlagNoView)
      hidden = &a;
    else
      visible = &a;
  }
  ASSERT_NE(hidden, nullptr);
  ASSERT_NE(visible, nullptr);
  const auto center = [](const onpdf::Rect& r) {
    return onpdf::Point{r.x + r.w / 2, r.y + r.h / 2};
  };
  click(view()->page_point_to_viewport(0, center(hidden->rect)));
  EXPECT_FALSE(view()->selected_annotation().has_value());
  click(view()->page_point_to_viewport(0, center(visible->rect)));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  EXPECT_EQ(view()->selected_annotation()->kind, engine::AnnotationKind::kSquare);
}

TEST_F(AnnotationTest, PenDragCreatesInk) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kPen);
  drag(view()->page_point_to_viewport(0, {100, 400}),
       view()->page_point_to_viewport(0, {200, 420}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto& a = (*view()->annotations(0))[0];
  EXPECT_EQ(a.kind, engine::AnnotationKind::kInk);
  EXPECT_LE(a.rect.x, 100);
  EXPECT_GE(a.rect.right(), 200);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("펜 추가")));
}

TEST_F(AnnotationTest, SelectDeleteAndRecolorAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("메모")));
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  EXPECT_EQ(view()->selected_annotation()->kind, engine::AnnotationKind::kText);
  EXPECT_TRUE(window_.delete_annotation_action()->isEnabled());
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("메모")));
  // 색 변경 → 선택한 주석만 바뀌고 기본 색은 그대로 (리뷰 I3)
  const engine::Color default_before = window_.annotation_color();
  window_.set_annotation_color({0, 200, 0, 255});
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 색 변경")));
  EXPECT_EQ(window_.annotation_color(), default_before);
  ASSERT_TRUE(wait_annotations(0, 1));
  // (색 값 자체는 렌더로 AP 가 생기면 조회 API 가 읽지 못한다 — 색 왕복은 단위 테스트가 보장한다)
  // 선택이 없으면 기본 색이 바뀐다
  QKeyEvent esc0(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(view(), &esc0);
  window_.set_annotation_color({0, 150, 255, 255});
  EXPECT_EQ(window_.annotation_color(), (engine::Color{0, 150, 255, 255}));
  EXPECT_FALSE(window_.edit_controller()->busy());
  // 다시 선택 후 Delete
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
  QApplication::sendEvent(view(), &del);
  ASSERT_TRUE(wait_annotations(0, 0));
  EXPECT_FALSE(view()->selected_annotation().has_value());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 삭제")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ((*view()->annotations(0))[0].contents, "메모");
  // 다시 고른 뒤 Escape 로 해제
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(view(), &esc);
  EXPECT_FALSE(view()->selected_annotation().has_value());
}

TEST_F(AnnotationTest, ExistingLinksAreNotSelectable) {
  ASSERT_TRUE(open("annotations.pdf"));
  ASSERT_TRUE(wait_annotations(0, 6));
  // 세 번째 링크 사각형(사용자 좌표 72..300 × 320..340 → 쪽 포인트 y = 792-340..792-320) 가운데
  // 클릭
  click(view()->page_point_to_viewport(0, {186, 462}));
  EXPECT_FALSE(view()->selected_annotation().has_value());
  // Square(사용자 72..300 × 480..620 → 쪽 포인트 y 172..312) 는 선택된다
  click(view()->page_point_to_viewport(0, {186, 242}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  EXPECT_EQ(view()->selected_annotation()->kind, engine::AnnotationKind::kSquare);
}

// ---------------------------------------------------------------- 주석 목록 (UX 3단계)

TEST_F(AnnotationTest, AnnotationListShowsAndSelectsAnnotations) {
  ASSERT_TRUE(open("annotations.pdf"));
  ASSERT_TRUE(wait_annotations(0, 6));
  std::size_t expected = 0;
  for (const engine::AnnotationInfo& a : *view()->annotations(0)) {
    if (a.kind != engine::AnnotationKind::kLink && a.kind != engine::AnnotationKind::kOther &&
        (a.flags & engine::kAnnotFlagHidden) == 0)
      ++expected;
  }
  ASSERT_GT(expected, 0u);
  auto* panel = window_.annotation_panel();
  ASSERT_NE(panel, nullptr);
  window_.sidebar()->setCurrentWidget(panel);  // 탭이 보일 때 읽는다
  ASSERT_TRUE(spin_until([&] { return !panel->loading() && panel->annotation_count() > 0; }));
  EXPECT_EQ(panel->annotation_count(), static_cast<int>(expected));  // 링크는 목록에 없다
  QTreeWidget* tree = panel->tree();
  ASSERT_GE(tree->topLevelItemCount(), 1);
  QTreeWidgetItem* first = tree->topLevelItem(0)->child(0);
  ASSERT_NE(first, nullptr);
  // 다른 도구를 쓰던 중이어도 목록에서 고르면 선택 도구로 바꿔 그 주석을 고른다
  use_tool(AnnotationTool::kHighlight);
  emit tree->itemClicked(first, 0);
  ASSERT_TRUE(spin_until([&] { return view()->selected_annotation().has_value(); }));
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_EQ(QString::fromStdString(view()->selected_annotation()->id),
            first->data(0, Qt::UserRole + 1).toString());
}

TEST_F(AnnotationTest, StatusBarShowsToolAndEscReturnsToSelect) {
  ASSERT_TRUE(open("simple.pdf"));
  auto* label = window_.findChild<QLabel*>(QStringLiteral("tool_state"));
  ASSERT_NE(label, nullptr);
  EXPECT_FALSE(label->isVisible());  // 선택 도구
  use_tool(AnnotationTool::kHighlight);
  EXPECT_TRUE(label->isVisible());
  EXPECT_FALSE(label->text().contains(QLatin1Char('&')));
  // 지울 것이 없을 때 Esc 는 선택 도구로 돌아간다
  QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(view(), &esc);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kSelect)->isChecked());
  EXPECT_FALSE(label->isVisible());
}

TEST_F(AnnotationTest, WorkTabPicksTheToolStripItems) {
  ASSERT_TRUE(open("simple.pdf"));
  ToolStrip* strip = window_.tool_strip();
  // 편집 탭: 텍스트·이미지·리댁션
  window_.work_tab_action(WorkTab::kEdit)->trigger();
  EXPECT_NE(strip->tool_button(AnnotationTool::kText), nullptr);
  EXPECT_EQ(strip->tool_button(AnnotationTool::kHighlight), nullptr);
  EXPECT_FALSE(strip->width_button()->isVisible());
  use_tool(AnnotationTool::kImage);  // 텍스트 도구는 번들 글꼴이 있을 때만 켜진다
  ASSERT_EQ(view()->tool(), AnnotationTool::kImage);
  // 주석 탭: 마크업·메모·펜·도형·지우개만. 지금 도구(이미지)가 빠지면 선택 도구로
  window_.work_tab_action(WorkTab::kAnnotate)->trigger();
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);
  EXPECT_EQ(strip->mode(), ToolStrip::Mode::kAnnotate);
  EXPECT_NE(strip->tool_button(AnnotationTool::kHighlight), nullptr);
  EXPECT_NE(strip->tool_button(AnnotationTool::kEraser), nullptr);
  EXPECT_EQ(strip->tool_button(AnnotationTool::kText), nullptr);
  EXPECT_EQ(strip->tool_button(AnnotationTool::kRedact), nullptr);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kImage)->isEnabled());  // 메뉴에는 그대로
  EXPECT_TRUE(strip->isVisible());
  // 문서 위쪽 가운데에 뜨고, 첫 쪽은 그 아래에서 시작한다
  const QRect bar = strip->geometry();
  EXPECT_NEAR(bar.center().x(), view()->viewport()->rect().center().x(), 1);
  EXPECT_EQ(view()->verticalScrollBar()->value(), 0);
  EXPECT_GE(view()->page_point_to_viewport(0, {0, 0}).y(), bar.bottom() - strip->shadow_extent());
  // 보기 탭: 도구 줄을 숨기고 여백도 되돌린다
  window_.work_tab_action(WorkTab::kView)->trigger();
  EXPECT_FALSE(strip->isVisible());
  EXPECT_EQ(view()->top_inset(), 0);
}

TEST_F(AnnotationTest, ToolStripPicksToolsAndColors) {
  ASSERT_TRUE(open("simple.pdf"));
  window_.set_work_tab(WorkTab::kAnnotate);
  ToolStrip* strip = window_.tool_strip();
  design::ShellButton* pen = strip->tool_button(AnnotationTool::kPen);
  pen->click();
  EXPECT_EQ(view()->tool(), AnnotationTool::kPen);
  EXPECT_TRUE(pen->isChecked());
  pen->click();  // 켜진 도구를 다시 누르면 선택 도구로
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_FALSE(pen->isChecked());
  EXPECT_TRUE(strip->tool_button(AnnotationTool::kSelect)->isChecked());
  strip->tool_button(AnnotationTool::kSelect)->click();
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  // 메뉴에서 같은 도구를 다시 골라도 그대로
  use_tool(AnnotationTool::kPen);
  use_tool(AnnotationTool::kPen);
  EXPECT_EQ(view()->tool(), AnnotationTool::kPen);
  // 도형 ▾ 은 사각형·원을 모은다
  design::ShellButton* shapes = strip->tool_button(AnnotationTool::kSquare);
  EXPECT_EQ(shapes, strip->tool_button(AnnotationTool::kCircle));
  EXPECT_FALSE(shapes->isChecked());
  ASSERT_EQ(shapes->menu()->actions().size(), 2);
  shapes->menu()->actions().last()->trigger();
  EXPECT_EQ(view()->tool(), AnnotationTool::kCircle);
  EXPECT_TRUE(shapes->isChecked());
  // 색 동그라미: 고른 색이 새 주석의 색이 되고 하나만 켜진다
  strip->swatch(1)->click();
  EXPECT_EQ(window_.annotation_color(), kPalette[1]);
  EXPECT_TRUE(strip->swatch(1)->isChecked());
  EXPECT_FALSE(strip->swatch(0)->isChecked());
  strip->swatch(1)->click();  // 다시 눌러도 꺼지지 않는다
  EXPECT_TRUE(strip->swatch(1)->isChecked());
  EXPECT_FALSE(strip->color_button()->swatch().has_value());
  window_.set_annotation_color(kPalette[5]);  // 동그라미에 없는 색은 ▾ 가 보여 준다
  EXPECT_FALSE(strip->swatch(1)->isChecked());
  EXPECT_EQ(strip->color_button()->swatch(), kPalette[5]);
  // 편집 탭은 새 텍스트의 색을 보여 준다
  window_.settings().set_text_color({0, 0, 0, 255});
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_EQ(strip->color_button()->swatch(), (engine::Color{0, 0, 0, 255}));
  window_.set_work_tab(WorkTab::kAnnotate);
  EXPECT_EQ(strip->color_button()->swatch(), kPalette[5]);
}

TEST_F(AnnotationTest, NarrowToolStripShrinksIntoTheOverflowMenu) {
  ASSERT_TRUE(open("simple.pdf"));
  window_.set_work_tab(WorkTab::kAnnotate);
  ToolStrip* strip = window_.tool_strip();
  ASSERT_TRUE(strip->fit(10000));
  EXPECT_EQ(strip->level(), 0);
  EXPECT_FALSE(strip->overflow_button()->isVisibleTo(strip));
  design::ShellButton* pen = strip->tool_button(AnnotationTool::kPen);
  EXPECT_FALSE(pen->icon_only());
  const int full = strip->sizeHint().width();
  // 먼저 이름 → 아이콘
  ASSERT_TRUE(strip->fit(full - 1));
  EXPECT_EQ(strip->level(), 1);
  EXPECT_TRUE(pen->icon_only());
  EXPECT_FALSE(strip->overflow_button()->isVisibleTo(strip));
  // 더 좁으면 "⋯" 로
  ASSERT_TRUE(strip->fit(strip->sizeHint().width() - 1));
  EXPECT_FALSE(strip->opacity_button()->isVisibleTo(strip));
  EXPECT_TRUE(strip->overflow_button()->isVisibleTo(strip));
  emit strip->overflow_menu()->aboutToShow();
  EXPECT_TRUE(
      strip->overflow_menu()->actions().contains(strip->opacity_button()->menu()->menuAction()));
  EXPECT_FALSE(strip->fit(10));
  EXPECT_EQ(strip->level(), strip->max_level());
}

TEST_F(AnnotationTest, EraserDeletesTheClickedAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("하나")));
  ASSERT_TRUE(wait_annotations(0, 1));
  ASSERT_TRUE(window_.add_note(0, {300, 400}, QStringLiteral("둘")));
  ASSERT_TRUE(wait_annotations(0, 2));
  use_tool(AnnotationTool::kEraser);
  ASSERT_EQ(view()->tool(), AnnotationTool::kEraser);
  // 빈 곳: 아무 일도 없다
  click(view()->page_point_to_viewport(0, {100, 600}));
  EXPECT_FALSE(window_.edit_controller()->busy());
  // 올린 주석에 점선: 문서를 떠나거나 지우면 남지 않는다
  const QPointF first = view()->page_point_to_viewport(0, {300, 300});
  send_mouse(QEvent::MouseMove, first, Qt::NoButton, Qt::NoButton);
  ASSERT_TRUE(view()->hovered_annotation().has_value());
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(view()->viewport(), &leave);
  EXPECT_FALSE(view()->hovered_annotation().has_value());
  send_mouse(QEvent::MouseMove, first, Qt::NoButton, Qt::NoButton);
  ASSERT_TRUE(view()->hovered_annotation().has_value());
  click(first);
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_FALSE(view()->hovered_annotation().has_value());
  EXPECT_EQ((*view()->annotations(0))[0].contents, "둘");
  EXPECT_EQ(view()->tool(), AnnotationTool::kEraser) << "이어서 지울 수 있게 도구가 남는다";
  EXPECT_TRUE(window_.undo_notice()->isVisible());
  // 실행 취소 한 단계
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 2));
  ASSERT_TRUE(window_.edit_controller()->redo());
  ASSERT_TRUE(wait_annotations(0, 1));
}

TEST_F(AnnotationTest, AnnotationListFollowsEdits) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  auto* panel = window_.annotation_panel();
  window_.sidebar()->setCurrentWidget(panel);
  ASSERT_TRUE(spin_until([&] { return !panel->loading(); }));
  EXPECT_EQ(panel->annotation_count(), 0);
  EXPECT_FALSE(panel->tree()->isVisible());
  // 형광펜을 달면 목록에 한 줄이 생긴다
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kHighlight);
  drag_first_word();
  ASSERT_TRUE(wait_annotations(0, 1));
  const bool listed =
      spin_until([&] { return !panel->loading() && panel->annotation_count() == 1; });
  ASSERT_TRUE(listed) << "loading=" << panel->loading() << " count=" << panel->annotation_count()
                      << " visible_to_window=" << panel->isVisibleTo(&window_)
                      << " visible=" << panel->isVisible()
                      << " current_tab=" << (window_.sidebar()->currentWidget() == panel);
  EXPECT_TRUE(panel->tree()->isVisible());
}

// ---------------------------------------------------------------- 도형 (#39)

TEST_F(AnnotationTest, SquareDragCreatesShapeAndTinyDragDoesNot) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kSquare);
  EXPECT_EQ(view()->tool(), AnnotationTool::kSquare);
  send_mouse(QEvent::MouseMove, view()->page_point_to_viewport(0, {150, 450}), Qt::NoButton,
             Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::CrossCursor);
  // 4pt 미만 드래그는 아무것도 만들지 않는다
  drag(view()->page_point_to_viewport(0, {150, 450}),
       view()->page_point_to_viewport(0, {152, 452}));
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->annotations(0)->size(), 0u);
  // 역방향 드래그도 정규화된다
  drag(view()->page_point_to_viewport(0, {300, 520}),
       view()->page_point_to_viewport(0, {100, 440}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto& a = (*view()->annotations(0))[0];
  EXPECT_EQ(a.kind, engine::AnnotationKind::kSquare);
  EXPECT_NEAR(a.rect.x, 100, 1.0);
  EXPECT_NEAR(a.rect.y, 440, 1.0);
  EXPECT_NEAR(a.rect.w, 200, 1.0);
  EXPECT_NEAR(a.rect.h, 80, 1.0);
  EXPECT_FLOAT_EQ(a.border_width, 2.0f);
  EXPECT_FLOAT_EQ(a.opacity, 1.0f);
  EXPECT_TRUE(a.flags & engine::kAnnotFlagPrint);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("사각형 추가")));
  EXPECT_TRUE(window_.isWindowModified());
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 0));
  // 원
  use_tool(AnnotationTool::kCircle);
  drag(view()->page_point_to_viewport(0, {320, 440}),
       view()->page_point_to_viewport(0, {440, 560}));
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ((*view()->annotations(0))[0].kind, engine::AnnotationKind::kCircle);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("원 추가")));
  // Escape 는 그리던 도형을 버린다 (리뷰 W3)
  send_mouse(QEvent::MouseButtonPress, view()->page_point_to_viewport(0, {100, 600}),
             Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseMove, view()->page_point_to_viewport(0, {200, 680}), Qt::NoButton,
             Qt::LeftButton);
  QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(view(), &esc);
  send_mouse(QEvent::MouseButtonRelease, view()->page_point_to_viewport(0, {200, 680}),
             Qt::LeftButton, Qt::NoButton);
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->annotations(0)->size(), 1u);
}

// 이동 (#217): 그린 펜 선을 선택 도구로 끌어 옮기고, 실행 취소로 돌아온다. 옮긴 뒤에도 선택이
// 남는다
TEST_F(AnnotationTest, PenStrokeDragsToNewPlaceAndUndoes) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kPen);
  drag(view()->page_point_to_viewport(0, {100, 400}),
       view()->page_point_to_viewport(0, {200, 420}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const engine::AnnotationInfo before = (*view()->annotations(0))[0];
  use_tool(AnnotationTool::kSelect);
  const onpdf::Point grab{before.rect.x + before.rect.w / 2, before.rect.y + before.rect.h / 2};
  send_mouse(QEvent::MouseMove, view()->page_point_to_viewport(0, grab), Qt::NoButton,
             Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::SizeAllCursor);
  drag(view()->page_point_to_viewport(0, grab),
       view()->page_point_to_viewport(0, {grab.x + 50, grab.y + 100}));
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto* list = view()->annotations(0);
    return list != nullptr && list->size() == 1 && (*list)[0].rect.y > before.rect.y + 90;
  }));
  const engine::AnnotationInfo after = (*view()->annotations(0))[0];
  EXPECT_EQ(after.id, before.id);
  EXPECT_NEAR(after.rect.x, before.rect.x + 50, 4.0);  // 펜 /Rect 는 선 굵기만큼 다시 잡힌다
  EXPECT_NEAR(after.rect.y, before.rect.y + 100, 4.0);
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 이동")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_annotation().has_value(); }))
      << "옮긴 주석이 계속 선택돼 있다";
  EXPECT_EQ(view()->selected_annotation()->id, before.id);
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto* list = view()->annotations(0);
    return list != nullptr && list->size() == 1 && (*list)[0].rect.y < before.rect.y + 10;
  }));
  EXPECT_NEAR((*view()->annotations(0))[0].rect.x, before.rect.x, 4.0);
}

// 화살표: 1pt·Shift 10pt, 연타는 실행 취소 한 단계
TEST_F(AnnotationTest, ArrowKeysNudgeSelectedShapeAsOneUndoStep) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kSquare);
  drag(view()->page_point_to_viewport(0, {100, 440}),
       view()->page_point_to_viewport(0, {300, 520}));
  ASSERT_TRUE(wait_annotations(0, 1));
  const onpdf::Rect start = (*view()->annotations(0))[0].rect;
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {200, 480}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  for (int i = 0; i < 3; ++i) {
    QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(view(), &right);
  }
  QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::ShiftModifier);
  QApplication::sendEvent(view(), &down);
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto* list = view()->annotations(0);
    return list != nullptr && list->size() == 1 &&
           std::abs((*list)[0].rect.y - (start.y + 10)) < 0.05 &&
           std::abs((*list)[0].rect.x - (start.x + 3)) < 0.05;
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 이동")));
  ASSERT_TRUE(window_.edit_controller()->undo());  // 한 번에 처음 자리로
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto* list = view()->annotations(0);
    return list != nullptr && list->size() == 1 && std::abs((*list)[0].rect.x - start.x) < 0.05 &&
           std::abs((*list)[0].rect.y - start.y) < 0.05;
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("사각형 추가")));
}

// 형광펜은 글자에 붙은 표시라 끌어도 옮겨지지 않는다 (선택만)
TEST_F(AnnotationTest, HighlightIsNotMovable) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kHighlight);
  drag_first_word();
  ASSERT_TRUE(wait_annotations(0, 1));
  const onpdf::Rect start = (*view()->annotations(0))[0].rect;
  use_tool(AnnotationTool::kSelect);
  const onpdf::Point grab{start.x + start.w / 2, start.y + start.h / 2};
  drag(view()->page_point_to_viewport(0, grab),
       view()->page_point_to_viewport(0, {grab.x + 40, grab.y + 80}));
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("하이라이트 추가")));
  EXPECT_NEAR((*view()->annotations(0))[0].rect.y, start.y, 0.05);
}

// 다른 프로그램의 메모(NM 없음, "#index"): 첫 이동에서 NM 이 붙어도 선택이 이어진다
TEST_F(AnnotationTest, ForeignNoteMovesAndStaysSelected) {
  open_copy("annotations.pdf");
  ASSERT_TRUE(spin_until([&] { return view()->annotations(0) != nullptr; }));
  const engine::AnnotationInfo* note = nullptr;
  for (const auto& a : *view()->annotations(0))
    if (a.kind == engine::AnnotationKind::kText) note = &a;
  ASSERT_NE(note, nullptr);
  ASSERT_EQ(note->id.front(), '#');
  const onpdf::Rect start = note->rect;
  const onpdf::Point grab{start.x + start.w / 2, start.y + start.h / 2};
  drag(view()->page_point_to_viewport(0, grab),
       view()->page_point_to_viewport(0, {grab.x + 30, grab.y + 40}));
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto sel = view()->selected_annotation();
    return sel.has_value() && sel->id.rfind("onpdf-", 0) == 0;
  })) << "새 NM 으로 다시 선택";
  EXPECT_NEAR(view()->selected_annotation()->rect.x, start.x + 30, 0.05);
  EXPECT_NEAR(view()->selected_annotation()->rect.y, start.y + 40, 0.05);
}

// 편집 결과가 반영되는 순간(새 타일·썸네일은 아직 없다)에도 쪽은 편집 전 그림을 그린다 — 흰 쪽이
// 깜박이지 않는다 (#219). 새 타일이 오면 편집 뒤 그림으로 바뀐다
TEST_F(AnnotationTest, EditKeepsOldPictureUntilNewTilesArrive) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  ThumbnailPanel& thumbs = *window_.thumbnail_panel();
  // 파란 사각형 가운데 (사용자 72,500,200,120 → 쪽 포인트 172,232)
  const onpdf::Point blue_pt{172, 232};
  const auto blue_on_screen = [&] {
    const QImage shot = view()->viewport()->grab().toImage();
    const QPointF at = view()->page_point_to_viewport(0, blue_pt) * shot.devicePixelRatio();
    const QColor c = shot.pixelColor(at.toPoint());
    return c.blue() > 200 && c.red() < 60 && c.green() < 60;
  };
  ASSERT_TRUE(spin_until(blue_on_screen));
  ASSERT_TRUE(spin_until([&] { return thumbs.pending_requests() == 0; }));
  const bool had_thumbnail = !thumbs.thumbnail(0).isNull();
  bool checked = false;
  bool blue_at_change = false;
  bool thumbnail_at_change = false;
  // MainWindow 의 처리(뷰·썸네일 무효화) 뒤에 불린다 — 같은 emit 안이라 새 결과가 끼어들 틈이 없다
  QObject::connect(window_.edit_controller(), &EditController::document_changed, &window_,
                   [&](const engine::ChangeSet&) {
                     if (checked) return;
                     checked = true;
                     blue_at_change = blue_on_screen();
                     thumbnail_at_change = !thumbs.thumbnail(0).isNull();
                   });
  ASSERT_TRUE(window_.add_note(0, {400, 650}, QStringLiteral("메모")));
  ASSERT_TRUE(wait_annotations(0, 1));
  ASSERT_TRUE(checked);
  EXPECT_TRUE(blue_at_change) << "편집 직후에도 편집 전 그림이 보인다 (흰 쪽 아님)";
  if (had_thumbnail) EXPECT_TRUE(thumbnail_at_change) << "썸네일도 옛 그림을 유지한다";
  // 새 타일이 오면 메모 아이콘이 그려진다 (편집 전 그림은 버려진다)
  ASSERT_TRUE(spin_until([&] {
    const QImage shot = view()->viewport()->grab().toImage();
    const QPointF at = view()->page_point_to_viewport(0, {410, 660}) * shot.devicePixelRatio();
    return shot.pixelColor(at.toPoint()) != QColor(Qt::white);
  }));
  EXPECT_TRUE(blue_on_screen());
}

TEST_F(AnnotationTest, ReselectDoesNotLeakIntoNextDocument) {
  const auto copy = open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kSquare);
  drag(view()->page_point_to_viewport(0, {100, 440}),
       view()->page_point_to_viewport(0, {300, 520}));
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {200, 480}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  window_.set_annotation_border_width(4.0);
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] { return view()->selected_annotation().has_value(); }));  // 재선택됨
  // 저장한 파일의 사본(같은 NM)을 연다: 새 문서에서 저절로 선택되지 않는다 (리뷰 W4)
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.saving() && !window_.isWindowModified(); }));
  const auto again = dir_ / "simple-again.pdf";
  std::filesystem::copy_file(copy, again);
  ASSERT_TRUE(open_path(again));
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_FALSE(view()->selected_annotation().has_value());
}

TEST_F(AnnotationTest, DefaultsApplyToNewShapesAndPenOnly) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  // 선택이 없을 때: 새 도형·펜의 기본값만 바뀐다
  window_.set_annotation_border_width(8.0);
  window_.set_annotation_opacity(128);
  EXPECT_FALSE(window_.edit_controller()->busy());
  EXPECT_DOUBLE_EQ(window_.shape_border_width(), 8.0);
  EXPECT_EQ(window_.shape_alpha(), 128);
  EXPECT_EQ(window_.tool_strip()->width_button()->text(), QStringLiteral("8pt"));
  EXPECT_EQ(window_.tool_strip()->opacity_button()->text(), QStringLiteral("50%"));
  use_tool(AnnotationTool::kPen);
  drag(view()->page_point_to_viewport(0, {100, 400}),
       view()->page_point_to_viewport(0, {200, 420}));
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_FLOAT_EQ((*view()->annotations(0))[0].border_width, 8.0f);
  EXPECT_NEAR((*view()->annotations(0))[0].opacity, 0.5, 0.01);
  // 마크업은 기본 불투명도의 영향을 받지 않는다 (항상 100%)
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kHighlight);
  drag_first_word();
  ASSERT_TRUE(wait_annotations(0, 2));
  for (const auto& a : *view()->annotations(0)) {
    if (a.kind == engine::AnnotationKind::kHighlight) EXPECT_FLOAT_EQ(a.opacity, 1.0f);
  }
}

TEST_F(AnnotationTest, BorderWidthAndOpacityOnSelection) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kSquare);
  drag(view()->page_point_to_viewport(0, {100, 440}),
       view()->page_point_to_viewport(0, {300, 520}));
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {200, 480}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  EXPECT_TRUE(window_.tool_strip()->width_button()->isEnabled());
  EXPECT_EQ(window_.tool_strip()->width_button()->text(), QStringLiteral("2pt"));
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("2pt")));
  const double default_width = window_.shape_border_width();
  window_.set_annotation_border_width(4.0);
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("선 두께 변경")));
  EXPECT_DOUBLE_EQ(window_.shape_border_width(), default_width) << "선택이 있으면 기본값은 그대로";
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->annotations(0) && (*view()->annotations(0))[0].border_width == 4.0f;
  }));
  EXPECT_TRUE(view()->selected_annotation().has_value()) << "편집 뒤에도 같은 NM 을 다시 고른다";
  EXPECT_EQ(window_.tool_strip()->width_button()->text(), QStringLiteral("4pt"))
      << "선택 주석의 값을 보여준다";
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->annotations(0) && (*view()->annotations(0))[0].border_width == 2.0f;
  }));
  // 불투명도
  window_.set_annotation_opacity(128);
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("불투명도 변경")));
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->annotations(0) &&
           std::abs((*view()->annotations(0))[0].opacity - 0.5f) < 0.01f;
  }));
  EXPECT_EQ(window_.tool_strip()->opacity_button()->text(), QStringLiteral("50%"));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->annotations(0) && (*view()->annotations(0))[0].opacity > 0.99f;
  }));
  // 메모를 선택하면 두께 버튼은 비활성, 불투명도는 활성
  ASSERT_TRUE(window_.add_note(0, {400, 300}, QStringLiteral("메모")));
  ASSERT_TRUE(wait_annotations(0, 2));
  click(view()->page_point_to_viewport(0, {400, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  EXPECT_EQ(view()->selected_annotation()->kind, engine::AnnotationKind::kText);
  EXPECT_FALSE(window_.tool_strip()->width_button()->isEnabled());
  EXPECT_TRUE(window_.tool_strip()->opacity_button()->isEnabled());
  window_.set_annotation_border_width(4.0);
  EXPECT_FALSE(window_.edit_controller()->busy()) << "메모에는 두께 명령을 보내지 않는다";
}

// 서식 스포이트 (#319): 한 도형의 두께·불투명도를 복사해 다른 도형에 한 단계로 입힌다
TEST_F(AnnotationTest, CopyAndPasteStyleBetweenShapes) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  use_tool(AnnotationTool::kSquare);
  drag(view()->page_point_to_viewport(0, {100, 440}),
       view()->page_point_to_viewport(0, {300, 520}));
  ASSERT_TRUE(wait_annotations(0, 1));
  drag(view()->page_point_to_viewport(0, {100, 200}),
       view()->page_point_to_viewport(0, {300, 280}));
  ASSERT_TRUE(wait_annotations(0, 2));
  use_tool(AnnotationTool::kSelect);
  EXPECT_FALSE(window_.copy_style_action()->isEnabled()) << "선택이 없으면 꺼짐";
  // 첫 도형: 두께 8, 불투명도 50%
  click(view()->page_point_to_viewport(0, {200, 480}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  window_.set_annotation_border_width(8.0);
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] { return view()->selected_annotation().has_value(); }));
  window_.set_annotation_opacity(128);
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return idle() && s && s->border_width == 8.0f && std::abs(s->opacity - 0.5f) < 0.01f;
  }));
  EXPECT_FALSE(window_.paste_style_action()->isEnabled()) << "복사 전에는 꺼짐";
  ASSERT_TRUE(window_.copy_annotation_style());
  EXPECT_TRUE(window_.has_copied_style());
  // 둘째 도형에 붙인다
  click(view()->page_point_to_viewport(0, {200, 240}));
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return s && s->border_width == 2.0f;
  }));
  ASSERT_TRUE(window_.paste_style_action()->isEnabled());
  ASSERT_TRUE(window_.paste_annotation_style());
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("서식 붙여넣기")));
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return idle() && s && s->border_width == 8.0f && std::abs(s->opacity - 0.5f) < 0.01f;
  }));
  // 한 번의 취소로 둘 다 돌아온다
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return idle() && s && s->border_width == 2.0f && s->opacity > 0.99f;
  }));
}

TEST_F(AnnotationTest, BsAnnotationWidthRecreates) {
  open_copy("annotations.pdf");
  ASSERT_TRUE(wait_annotations(0, 6));
  // 다른 프로그램의 Square(/BS /W 3): 쪽 포인트 y 172..312
  click(view()->page_point_to_viewport(0, {186, 242}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  ASSERT_EQ(view()->selected_annotation()->kind, engine::AnnotationKind::kSquare);
  EXPECT_TRUE(view()->selected_annotation()->has_bs);
  EXPECT_TRUE(window_.tool_strip()->width_button()->isEnabled());
  const std::string id = view()->selected_annotation()->id;
  EXPECT_EQ(window_.tool_strip()->width_button()->text(), QStringLiteral("두께"))
      << "/BS /W 는 읽을 수 없어 값을 보이지 않는다";
  window_.set_annotation_border_width(4.0);
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("다시 만들었습니다")))
      << "편집 완료·선택 갱신 뒤에도 안내가 남는다 (리뷰 W1)";
  ASSERT_TRUE(spin_until([&] {
    if (!idle() || !view()->annotations(0)) return false;
    for (const auto& a : *view()->annotations(0))
      if (a.kind == engine::AnnotationKind::kSquare) return !a.has_bs && a.border_width == 4.0f;
    return false;
  }));
  ASSERT_EQ(view()->annotations(0)->size(), 6u);
  const auto& sq = *std::find_if(
      view()->annotations(0)->begin(), view()->annotations(0)->end(),
      [](const engine::AnnotationInfo& a) { return a.kind == engine::AnnotationKind::kSquare; });
  EXPECT_TRUE(id.empty() || id[0] == '#' || sq.id == id)
      << "편집 때 NM 이 부여되고 그 뒤로 같은 NM";
  EXPECT_NEAR(sq.opacity, 0.8, 0.01);
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_annotations(0, 6));
}

TEST_F(AnnotationTest, PermissionDisablesAnnotationTools) {
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));  // 주석 금지(비트 6)
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kSelect)->isEnabled());
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kHighlight)->isEnabled());
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kNote)->isEnabled());
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kSquare)->isEnabled());
  EXPECT_FALSE(window_.tool_action(AnnotationTool::kCircle)->isEnabled());
  EXPECT_FALSE(window_.tool_strip()->width_button()->isEnabled());
  EXPECT_FALSE(window_.tool_strip()->opacity_button()->isEnabled());
  EXPECT_FALSE(window_.add_note(0, {100, 100}, QStringLiteral("x")));
  ASSERT_TRUE(open("simple.pdf"));
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kHighlight)->isEnabled());
  use_tool(AnnotationTool::kHighlight);
  ASSERT_TRUE(open("encrypted-owner-only.pdf"));
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect) << "권한이 없어지면 선택 도구로 돌아간다";
}

TEST_F(AnnotationTest, SignatureWarningBeforeFirstAnnotation) {
  open_copy("signed-dummy.pdf");
  ASSERT_TRUE(spin_until([&] { return view()->annotations(0) != nullptr; }));
  const std::size_t before = view()->annotations(0)->size();
  bool warned = false;
  when_dialog("signature_warning", [&](QWidget* w) {
    warned = true;
    auto* box = qobject_cast<QMessageBox*>(w);
    for (QAbstractButton* b : box->buttons()) {
      if (box->buttonRole(b) == QMessageBox::AcceptRole) b->click();
    }
  });
  ASSERT_TRUE(window_.add_note(0, {100, 100}, QStringLiteral("서명 메모")));
  ASSERT_TRUE(wait_annotations(0, before + 1));
  EXPECT_TRUE(warned);
}

TEST_F(AnnotationTest, PrintedOutputContainsHighlight) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kHighlight);
  drag_first_word();
  ASSERT_TRUE(wait_annotations(0, 1));
  QPrinter printer(QPrinter::HighResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  const auto out = dir_ / "printed.pdf";
  printer.setOutputFileName(QString::fromStdString(onpdf::path_to_utf8(out)));
  ASSERT_TRUE(window_.print_with(printer));
  ASSERT_TRUE(
      spin_until([&] { return window_.print_job() != nullptr && !window_.print_job()->active(); }));
  auto future = engine::DocumentHandle::open(worker_, out);
  auto doc = future.get();
  ASSERT_TRUE(doc) << doc.error().message;
  engine::RenderOptions o;
  o.scale = 0.5f;
  auto bmp = doc->render_page(0, o).get();
  ASSERT_TRUE(bmp);
  int yellow = 0;
  for (int y = 0; y < bmp->height; ++y) {
    for (int x = 0; x < bmp->width; ++x) {
      const auto* p = bmp->pixels.data() +
                      static_cast<std::size_t>(y) * static_cast<std::size_t>(bmp->stride) +
                      static_cast<std::size_t>(x) * 4;
      if (p[2] > 200 && p[1] > 200 && p[0] < 80) ++yellow;
    }
  }
  EXPECT_GT(yellow, 50) << "하이라이트(Print 플래그)가 인쇄 출력에 있어야 한다";
}

TEST_F(AnnotationTest, SelectionToolbarFollowsTextAndAnnotationSelection) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_text(0));
  SelectionToolbar* bar = window_.selection_toolbar();
  ASSERT_NE(bar, nullptr);
  EXPECT_FALSE(bar->isVisible());
  // 글자 선택 → 선택 바로 위에 마크업 버튼
  drag_first_word();
  ASSERT_TRUE(view()->has_selection());
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); })) << "글자 선택 뒤 막대가 떠야 한다";
  design::ShellButton* highlight = nullptr;
  for (const SelectionButton& button : bar->buttons())
    if (button.entry.item == SelectionItem::kHighlight) highlight = bar->button_for(button.action);
  ASSERT_NE(highlight, nullptr);
  EXPECT_TRUE(bar->geometry().intersects(view()->viewport()->rect()));
  // 누른 뒤에도 문서 보기가 키를 받는다
  for (auto* button : bar->findChildren<QAbstractButton*>())
    EXPECT_EQ(button->focusPolicy(), Qt::NoFocus);
  // 스크롤하면 숨었다가 멈추면 다시 뜬다
  view()->verticalScrollBar()->setValue(view()->verticalScrollBar()->value() + 5);
  EXPECT_FALSE(bar->isVisible());
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); }));
  highlight->click();
  ASSERT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ((*view()->annotations(0))[0].kind, engine::AnnotationKind::kHighlight);
  ASSERT_TRUE(spin_until([&] { return !bar->isVisible(); })) << "선택이 지워지면 숨는다";
  // 주석 선택 → 색·삭제
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("메모")));
  ASSERT_TRUE(wait_annotations(0, 2));
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); })) << "주석 선택 뒤 막대가 떠야 한다";
  // 고른 것을 끄는 동안 숨었다가 놓으면 다시 뜬다
  const QPointF at = view()->page_point_to_viewport(0, {300, 300});
  send_mouse(QEvent::MouseMove, at, Qt::NoButton, Qt::LeftButton);
  EXPECT_FALSE(bar->isVisible());
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); }));
  design::ShellButton* del = bar->button_for(window_.delete_annotation_action());
  ASSERT_NE(del, nullptr);
  for (const SelectionButton& button : bar->buttons())
    EXPECT_NE(button.entry.item, SelectionItem::kWidth) << "메모에는 두께가 없다";
  del->click();
  ASSERT_TRUE(wait_annotations(0, 1));
  ASSERT_TRUE(spin_until([&] { return !bar->isVisible(); }));
}

TEST_F(AnnotationTest, ViewMenuShowsSevenItemsAndMore) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_text(0));
  // 위에 보이는 항목 수 (구분선·"더 보기" 제외)와 "더 보기" 하위 메뉴
  const auto top_items = [](QMenu& menu) {
    int n = 0;
    for (QAction* a : menu.actions())
      if (!a->isSeparator() &&
          (a->menu() == nullptr || a->menu()->objectName() != QStringLiteral("view_menu_more")))
        ++n;
    return n;
  };
  const auto more_menu = [](QMenu& menu) {
    return menu.findChild<QMenu*>(QStringLiteral("view_menu_more"));
  };
  {  // 선택 없음: 보기·회전, 나머지는 더 보기
    QMenu menu;
    window_.populate_view_menu(&menu);
    EXPECT_LE(top_items(menu), 7);
    EXPECT_TRUE(menu.actions().contains(window_.rotate_cw_action()));
    ASSERT_NE(more_menu(menu), nullptr);
    EXPECT_FALSE(more_menu(menu)->actions().isEmpty());
  }
  {  // 글자 선택: 복사와 마크업
    drag_first_word();
    ASSERT_TRUE(view()->has_selection());
    QMenu menu;
    window_.populate_view_menu(&menu);
    EXPECT_LE(top_items(menu), 7);
    bool has_highlight = false;
    for (QAction* a : menu.actions())
      if (a->shortcut() == QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H)) has_highlight = true;
    EXPECT_TRUE(has_highlight);
    EXPECT_FALSE(menu.actions().contains(window_.delete_annotation_action()));
  }
  // 메모를 오른쪽 클릭하면 그 메모를 고르고, 메뉴에 삭제가 있다
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("메모")));
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kSelect);
  view()->clear_selection();
  const QPoint pos = view()->page_point_to_viewport(0, {300, 300}).toPoint();
  bool menu_shown = false;
  QTimer::singleShot(0, [&] {
    if (QWidget* popup = QApplication::activePopupWidget()) {
      menu_shown = popup->objectName() == QStringLiteral("view_menu");
      popup->close();
    }
  });
  QContextMenuEvent event(QContextMenuEvent::Mouse, pos, view()->viewport()->mapToGlobal(pos));
  QApplication::sendEvent(view()->viewport(), &event);
  EXPECT_TRUE(menu_shown);
  ASSERT_TRUE(view()->selected_annotation().has_value());
  QMenu menu;
  window_.populate_view_menu(&menu);
  EXPECT_LE(top_items(menu), 7);
  EXPECT_TRUE(menu.actions().contains(window_.delete_annotation_action()));
}

TEST(PropertiesPanelText, FormatsPdfDates) {
  EXPECT_EQ(format_pdf_date("D:20261213093000+09'00'"), QStringLiteral("2026-12-13 09:30"));
  EXPECT_EQ(format_pdf_date("20261213093000Z"), QStringLiteral("2026-12-13 09:30"));
  EXPECT_EQ(format_pdf_date("yesterday"), QStringLiteral("yesterday"));
}

TEST_F(AnnotationTest, PropertiesPanelShowsSelectedAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  PropertiesPanel* panel = window_.properties_panel();
  ASSERT_NE(panel, nullptr);
  EXPECT_FALSE(panel->isVisible()) << "보기 탭에는 오른쪽 자리가 없다 (#334)";
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(panel->isVisible()) << "편집 탭은 기본 켬";
  EXPECT_FALSE(panel->showing_annotation());
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("검토 필요")));
  ASSERT_TRUE(wait_annotations(0, 1));
  use_tool(AnnotationTool::kSelect);
  click(view()->page_point_to_viewport(0, {300, 300}));
  ASSERT_TRUE(view()->selected_annotation().has_value());
  ASSERT_TRUE(spin_until([&] { return panel->showing_annotation(); }));
  auto* contents = panel->findChild<QLabel*>(QStringLiteral("properties_contents"));
  ASSERT_NE(contents, nullptr);
  EXPECT_EQ(contents->text(), QStringLiteral("검토 필요"));
  auto* kind = panel->findChild<QLabel*>(QStringLiteral("properties_kind"));
  ASSERT_NE(kind, nullptr);
  EXPECT_FALSE(kind->text().isEmpty());
  auto* edit = panel->findChild<QToolButton*>(QStringLiteral("edit_note_properties"));
  ASSERT_NE(edit, nullptr);
  EXPECT_TRUE(edit->isEnabled()) << "메모는 패널에서 고칠 수 있다";
  QToolButton* del = nullptr;
  for (auto* b : panel->findChildren<QToolButton*>())
    if (b->defaultAction() == window_.delete_annotation_action()) del = b;
  ASSERT_NE(del, nullptr);
  del->click();
  ASSERT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(spin_until([&] { return !panel->showing_annotation(); }));
  EXPECT_EQ(panel->page(), PropertiesPanel::Page::kDocument) << "선택 없음 = 문서 정보";
  window_.properties_action()->trigger();
  EXPECT_FALSE(panel->isVisible());
}

}  // namespace
}  // namespace onpdf::app

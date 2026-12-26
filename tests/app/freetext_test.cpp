// 텍스트 상자 주석 (#390): 주석 탭의 텍스트 상자·타자기 도구 → 문서 위 편집기 → 확정으로 FreeText
// 주석, 빈 글은 만들지 않음, 두 번 클릭·Enter 수정, 모서리 핸들 크기 조절, 색·크기·두께·채움 메뉴
// (선택한 상자 / 새 상자의 기본값), 화살표 이동, 속성 패널의 스타일 줄, 실행 취소
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "inline_text_editor.h"
#include "main_window.h"
#include "palette.h"
#include "properties_panel.h"
#include "right_panel.h"
#include "settings.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QTextEdit>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::find_inline_editor;
using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class FreeTextTest : public ::testing::Test {
 protected:
  FreeTextTest() : worker_(options()), window_(worker_, dispatcher_) {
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
  // 쪽의 첫 텍스트 상자 (목록이 새로 왔을 때의 값)
  std::optional<engine::AnnotationInfo> first_box(int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    for (const auto& a : *list)
      if (a.kind == engine::AnnotationKind::kFreeText) return a;
    return std::nullopt;
  }
  std::optional<engine::AnnotationInfo> box_with_id(const std::string& id, int page = 0) {
    const auto* list = view()->annotations(page);
    if (list == nullptr) return std::nullopt;
    for (const auto& a : *list)
      if (a.id == id) return a;
    return std::nullopt;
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
  void double_click(QPointF at) {
    click(at);
    QMouseEvent dbl(QEvent::MouseButtonDblClick, at, view()->viewport()->mapToGlobal(at.toPoint()),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &dbl);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  void key(QWidget* to, int k, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, k, modifiers);
    QApplication::sendEvent(to, &press);
    QKeyEvent release(QEvent::KeyRelease, k, modifiers);
    QApplication::sendEvent(to, &release);
  }
  QPointF vp(int page, onpdf::Point pt) { return view()->page_point_to_viewport(page, pt); }
  QPointF center_of(int page, const onpdf::Rect& r) {
    return vp(page, {r.x + r.w / 2, r.y + r.h / 2});
  }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }
  InlineTextEditor* wait_editor() {
    InlineTextEditor* editor = nullptr;
    spin_until([&] { return (editor = find_inline_editor()) != nullptr; });
    return editor;
  }
  bool wait_editor_closed() {
    return spin_until([&] { return find_inline_editor() == nullptr; });
  }
  // 텍스트 상자 도구로 빈 자리를 끌어 글을 넣고 확정한다
  std::optional<engine::AnnotationInfo> make_box(const onpdf::Rect& rect, const QString& text) {
    window_.set_work_tab(WorkTab::kAnnotate);
    use_tool(AnnotationTool::kFreeText);
    drag(vp(0, {rect.x, rect.y}), vp(0, {rect.right(), rect.bottom()}));
    InlineTextEditor* editor = wait_editor();
    if (editor == nullptr) return std::nullopt;
    editor->text_edit()->insertPlainText(text);
    key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
    if (!wait_annotations(0, 1)) return std::nullopt;
    return first_box();
  }
  // 선택 도구로 상자를 고른다 (연속 클릭 판정 500ms 를 피한다)
  void select_box(const engine::AnnotationInfo& box) {
    use_tool(AnnotationTool::kSelect);
    pump_events(600);
    click(center_of(0, box.rect));
    ASSERT_TRUE(spin_until([&] {
      const auto s = view()->selected_annotation();
      return s && s->id == box.id;
    }));
  }
  QAction* menu_action(const char* name) {
    QAction* a = window_.findChild<QAction*>(QLatin1String(name));
    EXPECT_NE(a, nullptr) << name;
    return a;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

constexpr onpdf::Rect kBox{200, 400, 220, 60};

TEST_F(FreeTextTest, ToolsAreInTheAnnotateStripAndGatedByTheFont) {
  open_copy("simple.pdf");
  EXPECT_TRUE(window_.freetext_allowed());
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kFreeText)->isEnabled());
  EXPECT_TRUE(window_.tool_action(AnnotationTool::kTypewriter)->isEnabled());
  window_.set_work_tab(WorkTab::kAnnotate);
  ToolStrip* strip = window_.tool_strip();
  ASSERT_NE(strip, nullptr);
  ASSERT_NE(strip->tool_button(AnnotationTool::kFreeText), nullptr);
  EXPECT_EQ(strip->tool_button(AnnotationTool::kFreeText),
            strip->tool_button(AnnotationTool::kTypewriter))
      << "둘은 같은 ▾ 버튼";
  EXPECT_EQ(strip->tool_button(AnnotationTool::kFreeText)->objectName(),
            QStringLiteral("freetext_button"));
  // 텍스트 상자 도구를 고르면 글자 크기 칸이 주석 탭에도 보인다
  use_tool(AnnotationTool::kFreeText);
  EXPECT_TRUE(strip->tool_button(AnnotationTool::kFreeText)->isChecked());
  EXPECT_FALSE(strip->text_size_combo()->isHidden());
  use_tool(AnnotationTool::kSelect);
  EXPECT_TRUE(strip->text_size_combo()->isHidden());
}

TEST_F(FreeTextTest, DragThenCommitCreatesATextBoxAnnotation) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto box = make_box(kBox, QStringLiteral("Hello 한글"));
  ASSERT_TRUE(box.has_value());
  EXPECT_EQ(box->kind, engine::AnnotationKind::kFreeText);
  EXPECT_EQ(box->contents, "Hello 한글");
  EXPECT_TRUE(box->editable);
  EXPECT_TRUE(box->has_appearance) << "AP 는 우리가 만든다";
  EXPECT_EQ(box->flags & engine::kAnnotFlagPrint, engine::kAnnotFlagPrint);
  ASSERT_TRUE(box->freetext.has_value());
  EXPECT_NEAR(box->freetext->font_size, 12.0, 0.01) << "기본 크기";
  EXPECT_NEAR(box->freetext->border_width, 1.0, 0.01);
  EXPECT_FALSE(box->freetext->fill.has_value());
  EXPECT_EQ(box->freetext->text_color.r, 0);
  EXPECT_NEAR(box->rect.x, kBox.x, 2.0);
  EXPECT_NEAR(box->rect.y, kBox.y, 2.0);
  EXPECT_NEAR(box->rect.w, kBox.w, 2.0);
  EXPECT_NEAR(box->rect.h, kBox.h, 2.0);
  EXPECT_TRUE(wait_editor_closed());
  // 새 상자는 선택 도구로 돌아가 바로 선택된다 (핸들·속성을 이어 다룰 수 있게)
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_TRUE(spin_until([&] {
    const auto s = view()->selected_annotation();
    return s && s->id == box->id;
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("텍스트 상자 추가")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  EXPECT_TRUE(wait_annotations(0, 0));
  ASSERT_TRUE(window_.edit_controller()->redo());
  EXPECT_TRUE(wait_annotations(0, 1));
  EXPECT_EQ(first_box()->contents, "Hello 한글");
}

TEST_F(FreeTextTest, ClickWithTheToolUsesADefaultSizeAndEmptyTextMakesNothing) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  window_.set_work_tab(WorkTab::kAnnotate);
  use_tool(AnnotationTool::kFreeText);
  click(vp(0, {200, 400}));
  InlineTextEditor* editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  EXPECT_TRUE(editor->multiline());
  // 빈 글로 확정하면 상자가 생기지 않고 편집기만 닫힌다
  key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
  EXPECT_TRUE(wait_editor_closed());
  pump_events(200);
  EXPECT_TRUE(wait_annotations(0, 0));
  // 다시 클릭하고 글을 넣으면 기본 크기(160×40) 상자
  click(vp(0, {200, 400}));
  editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  editor->text_edit()->insertPlainText(QStringLiteral("abc"));
  key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto box = first_box();
  ASSERT_TRUE(box.has_value());
  EXPECT_NEAR(box->rect.w, 160.0, 2.0);
  EXPECT_NEAR(box->rect.h, 40.0, 2.0);
}

TEST_F(FreeTextTest, TypewriterClickMakesASingleLineBoxWithoutBorder) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  window_.set_work_tab(WorkTab::kAnnotate);
  use_tool(AnnotationTool::kTypewriter);
  click(vp(0, {200, 400}));
  InlineTextEditor* editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  EXPECT_FALSE(editor->multiline()) << "타자기는 Enter 가 확정";
  editor->text_edit()->insertPlainText(QStringLiteral("Typed here"));
  key(editor->text_edit(), Qt::Key_Return);
  ASSERT_TRUE(wait_annotations(0, 1));
  const auto box = first_box();
  ASSERT_TRUE(box.has_value());
  EXPECT_EQ(box->contents, "Typed here");
  ASSERT_TRUE(box->freetext.has_value());
  EXPECT_NEAR(box->freetext->border_width, 0.0, 0.01);
  EXPECT_FALSE(box->freetext->fill.has_value());
  EXPECT_NEAR(box->rect.x, 200.0, 2.0);
  EXPECT_NEAR(box->rect.y, 400.0, 2.0);
  EXPECT_LT(box->rect.h, 30.0) << "한 줄 높이";
  EXPECT_GT(box->rect.w, 30.0);
}

TEST_F(FreeTextTest, DoubleClickAndEnterEditTheSelectedBox) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  auto box = make_box(kBox, QStringLiteral("First"));
  ASSERT_TRUE(box.has_value());
  select_box(*box);
  pump_events(600);
  double_click(center_of(0, box->rect));
  InlineTextEditor* editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  EXPECT_EQ(editor->text(), QStringLiteral("First"));
  editor->text_edit()->moveCursor(QTextCursor::End);
  editor->text_edit()->insertPlainText(QStringLiteral(" and second"));
  key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
  ASSERT_TRUE(spin_until([&] {
    const auto b = box_with_id(box->id);
    return idle() && b && b->contents == "First and second";
  }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("텍스트 상자 편집")));
  // Enter 로도 연다 (선택한 상자)
  pump_events(600);
  box = box_with_id(box->id);
  ASSERT_TRUE(box.has_value());
  select_box(*box);
  key(view(), Qt::Key_Return);
  editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  EXPECT_EQ(editor->text(), QStringLiteral("First and second"));
  key(editor->text_edit(), Qt::Key_Escape);
  EXPECT_TRUE(wait_editor_closed());
  // 같은 글로 확정하면 Command 가 없다
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto b = box_with_id(box->id);
    return idle() && b && b->contents == "First";
  }));
}

TEST_F(FreeTextTest, CornerHandleResizesTheSelectedBox) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto box = make_box(kBox, QStringLiteral("Resize me"));
  ASSERT_TRUE(box.has_value());
  select_box(*box);
  pump_events(600);
  const QPointF corner = vp(0, {box->rect.right(), box->rect.bottom()});
  send_mouse(QEvent::MouseMove, corner, Qt::NoButton, Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::SizeFDiagCursor);
  drag(corner, corner + QPointF(60, 30));
  ASSERT_TRUE(spin_until([&] {
    const auto b = box_with_id(box->id);
    return idle() && b && b->rect.w > box->rect.w + 20.0;
  }));
  const auto grown = box_with_id(box->id);
  ASSERT_TRUE(grown.has_value());
  EXPECT_NEAR(grown->rect.x, box->rect.x, 1.0) << "반대 모서리 고정";
  EXPECT_NEAR(grown->rect.y, box->rect.y, 1.0);
  EXPECT_GT(grown->rect.h, box->rect.h + 10.0);
  EXPECT_EQ(grown->contents, "Resize me");
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("주석 크기 변경")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto b = box_with_id(box->id);
    return idle() && b && std::abs(b->rect.w - box->rect.w) < 0.5;
  }));
}

TEST_F(FreeTextTest, MenusRestyleTheSelectedBox) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto box = make_box(kBox, QStringLiteral("Style"));
  ASSERT_TRUE(box.has_value());
  select_box(*box);
  const auto current = [&] { return box_with_id(box->id); };
  // 글자 색
  menu_action("color_1")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto b = current();
    return idle() && b && b->freetext && b->freetext->text_color.r == kPalette[1].r &&
           b->freetext->text_color.g == kPalette[1].g && b->freetext->text_color.b == kPalette[1].b;
  }));
  EXPECT_EQ(window_.annotation_color(), (engine::Color{255, 255, 0, 255}))
      << "새 주석의 기본 색은 그대로";
  // 테두리 두께
  menu_action("width_4")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto b = current();
    return idle() && b && b->freetext && std::abs(b->freetext->border_width - 4.0) < 0.01;
  }));
  // 채움
  menu_action("fill_2")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto b = current();
    return idle() && b && b->freetext && b->freetext->fill && b->freetext->fill->r == kPalette[2].r;
  }));
  menu_action("fill_none")->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto b = current();
    return idle() && b && b->freetext && !b->freetext->fill;
  }));
  // 글자 크기 (선택 막대의 크기 ▾)
  QAction* size_menu = menu_action("selection_text_size");
  QAction* eighteen = nullptr;
  for (QAction* a : size_menu->menu()->actions())
    if (std::abs(a->data().toDouble() - 18.0) < 0.01) eighteen = a;
  ASSERT_NE(eighteen, nullptr);
  eighteen->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto b = current();
    return idle() && b && b->freetext && std::abs(b->freetext->font_size - 18.0) < 0.01;
  }));
  EXPECT_EQ(current()->contents, "Style") << "스타일만 바뀐다";
  EXPECT_TRUE(view()->selected_annotation().has_value()) << "편집 뒤에도 선택 유지";
}

TEST_F(FreeTextTest, DefaultsFollowTheToolWhenNothingIsSelected) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  window_.set_work_tab(WorkTab::kAnnotate);
  use_tool(AnnotationTool::kFreeText);
  menu_action("color_2")->trigger();
  EXPECT_EQ(window_.freetext_style().text_color.r, kPalette[2].r);
  EXPECT_EQ(window_.freetext_style().text_color.g, kPalette[2].g);
  EXPECT_EQ(window_.annotation_color(), (engine::Color{255, 255, 0, 255}))
      << "도형·펜의 기본 색은 그대로";
  menu_action("width_2")->trigger();
  EXPECT_NEAR(window_.freetext_style().border_width, 2.0, 0.01);
  EXPECT_NEAR(window_.shape_border_width(), 2.0, 0.01) << "도형 기본값은 그대로 (기본 2)";
  menu_action("fill_3")->trigger();
  ASSERT_TRUE(window_.freetext_style().fill.has_value());
  EXPECT_EQ(window_.freetext_style().fill->r, kPalette[3].r);
  // 새 상자는 그 기본값으로 만들어진다
  const auto box = make_box(kBox, QStringLiteral("Styled"));
  ASSERT_TRUE(box.has_value());
  ASSERT_TRUE(box->freetext.has_value());
  EXPECT_EQ(box->freetext->text_color.r, kPalette[2].r);
  EXPECT_NEAR(box->freetext->border_width, 2.0, 0.01);
  ASSERT_TRUE(box->freetext->fill.has_value());
  EXPECT_EQ(box->freetext->fill->r, kPalette[3].r);
  // 설정에 남는다
  EXPECT_EQ(Settings().freetext_text_color().r, kPalette[2].r);
  EXPECT_NEAR(Settings().freetext_border_width(), 2.0, 0.01);
}

TEST_F(FreeTextTest, ArrowKeysMoveTheBoxAndKeepItsText) {
  open_copy("simple.pdf");
  ASSERT_TRUE(wait_annotations(0, 0));
  const auto box = make_box(kBox, QStringLiteral("Move"));
  ASSERT_TRUE(box.has_value());
  select_box(*box);
  key(view(), Qt::Key_Right, Qt::ShiftModifier);
  ASSERT_TRUE(spin_until([&] {
    const auto b = box_with_id(box->id);
    return idle() && b && std::abs(b->rect.x - (box->rect.x + 10.0)) < 0.5;
  }));
  const auto moved = box_with_id(box->id);
  EXPECT_EQ(moved->contents, "Move");
  EXPECT_TRUE(moved->has_appearance);
  EXPECT_NEAR(moved->rect.w, box->rect.w, 0.5);
}

TEST_F(FreeTextTest, PropertiesPanelShowsTheStyleOfAForeignBox) {
  open_copy("annotation-freetext.pdf");
  ASSERT_TRUE(spin_until([&] { return idle() && view()->annotations(0) != nullptr; }));
  const auto plain = box_with_id("ft-plain");
  ASSERT_TRUE(plain.has_value());
  ASSERT_TRUE(plain->freetext.has_value());
  window_.set_work_tab(WorkTab::kEdit);
  select_box(*plain);
  pump_events(300);  // 선택 막대·속성 패널은 120ms 뒤에 갱신된다
  auto* label = window_.findChild<QLabel*>(QStringLiteral("properties_freetext_style"));
  ASSERT_NE(label, nullptr);
  EXPECT_TRUE(label->text().contains(QStringLiteral("pt"))) << label->text().toStdString();
  auto* kind = window_.findChild<QLabel*>(QStringLiteral("properties_kind"));
  ASSERT_NE(kind, nullptr);
  EXPECT_EQ(kind->text(), QStringLiteral("텍스트 상자"));
  // 다른 프로그램 상자도 글을 고칠 수 있다 (말풍선 상자는 아니다)
  key(view(), Qt::Key_Return);
  InlineTextEditor* editor = wait_editor();
  ASSERT_NE(editor, nullptr);
  EXPECT_EQ(editor->text(), QString::fromStdString(plain->contents));
  key(editor->text_edit(), Qt::Key_Escape);
  EXPECT_TRUE(wait_editor_closed());
  const auto callout = box_with_id("ft-callout");
  ASSERT_TRUE(callout.has_value());
  select_box(*callout);
  key(view(), Qt::Key_Return);
  pump_events(300);
  EXPECT_EQ(find_inline_editor(), nullptr) << "말풍선 상자는 여기서 고치지 않는다";
}

}  // namespace
}  // namespace onpdf::app

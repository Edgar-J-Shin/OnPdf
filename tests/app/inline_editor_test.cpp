// 문서 위 텍스트 편집기 (#342): 편집 탭 두 번 클릭으로 열기·자리·Esc 취소·Enter·Ctrl/⌘+Enter 확정,
// 문단 줄바꿈이 확정 결과와 같은지, 글꼴에 없는 글자 밑줄·확정 막힘, 저장·다른 편집 전 확정, 배율
// 따라가기, 입력기 조합, 회전 쪽은 모달 입력 창
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"
#include "onpdf/edit/rotate_page.h"

#include "../test_support.h"
#include "annotation_dialog.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "inline_edit_model.h"
#include "inline_text_editor.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QImage>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QStatusBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextLayout>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>
#include <set>

namespace onpdf::app {
namespace {

using onpdf::test::answer_message_box;
using onpdf::test::find_inline_editor;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class InlineEditorTest : public ::testing::Test {
 protected:
  InlineEditorTest() : worker_(options()), window_(worker_, dispatcher_) {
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
  bool wait_lines(int page) {
    return spin_until([&] {
      return idle() && view()->text_lines(page) != nullptr && view()->text_index(page) != nullptr;
    });
  }
  std::optional<engine::TextLineInfo> line_containing(int page, const QString& needle) {
    const auto* lines = view()->text_lines(page);
    if (lines == nullptr) return std::nullopt;
    for (const auto& l : *lines)
      if (QString::fromStdString(l.text).contains(needle)) return l;
    return std::nullopt;
  }
  bool wait_text_contains(int page, const QString& needle) {
    return spin_until([&] {
      if (!idle() || view()->text_index(page) == nullptr) return false;
      return QString::fromStdString(view()->text_index(page)->all_text()).contains(needle);
    });
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void double_click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
    QMouseEvent dbl(QEvent::MouseButtonDblClick, at, view()->viewport()->mapToGlobal(at.toPoint()),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &dbl);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  QPointF center_of(int page, const onpdf::Rect& r) {
    return view()->page_point_to_viewport(page, {r.x + r.w / 2, r.y + r.h / 2});
  }
  void key(QWidget* to, int k, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, k, modifiers);
    QApplication::sendEvent(to, &press);
    QKeyEvent release(QEvent::KeyRelease, k, modifiers);
    QApplication::sendEvent(to, &release);
  }
  // 편집 탭에서 그 글을 품은 줄을 두 번 눌러 편집기를 연다
  InlineTextEditor* open_editor_on(const QString& needle, int page = 0) {
    window_.set_work_tab(WorkTab::kEdit);
    if (!wait_lines(page)) return nullptr;
    const auto line = line_containing(page, needle);
    if (!line) return nullptr;
    double_click(center_of(page, line->bbox));
    InlineTextEditor* editor = nullptr;
    spin_until([&] { return (editor = find_inline_editor()) != nullptr; });
    return editor;
  }
  void wait_refresh() { onpdf::test::pump_events(250); }  // 밑줄·폭 요청 (100ms 모음)

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(InlineEditorTest, EditTabDoubleClickOpensEditorOverTheLine) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(editor->text(), QString::fromStdString(line->text));
  EXPECT_FALSE(editor->multiline()) << "줄은 Enter 가 확정";
  // 자리: 편집 대상 왼쪽 위 = 줄 상자 왼쪽 위 (테두리 2px 바깥)
  const QRectF target = view()->page_rect_to_viewport(0, line->bbox);
  EXPECT_NEAR(editor->geometry().left() + 2, target.left(), 2.0);
  EXPECT_NEAR(editor->geometry().top() + 2, target.top(), 2.0);
  EXPECT_FALSE(view()->has_selection()) << "두 번 클릭이 낱말을 고르지 않았다";
  // 한 줄 Enter = 확정
  editor->set_text(QStringLiteral("Hello edited inline"));
  key(editor->text_edit(), Qt::Key_Return);
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello edited inline")));
  EXPECT_TRUE(window_.isWindowModified());
}

TEST_F(InlineEditorTest, LineOutlineIsNotDrawnUnderTheEditor) {
  // #353: 텍스트 도구로 고른 줄을 두 번 누르면 줄 선택 테두리와 편집기 테두리가 두 겹으로 보였다
  open_copy("text-lines-basic.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  view()->set_tool(AnnotationTool::kText);
  ASSERT_TRUE(wait_lines(0));
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  const QPointF at = center_of(0, line->bbox);
  send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  ASSERT_TRUE(view()->selected_line().has_value());
  const QColor accent = design::to_qcolor(design::current().colors.accent);
  const auto accent_outside = [&](const QRect& skip) {
    const QRect
        outline =  // 매번 다시 잰다 — 편집기를 여닫으면 도구 줄이 바뀌어 쪽이 움직일 수 있다
        view()->page_rect_to_viewport(0, line->bbox).adjusted(-2, -2, 2, 2).toAlignedRect();
    const QImage img = view()->viewport()->grab().toImage();
    const double dpr = img.devicePixelRatio();
    int count = 0;
    for (int x = outline.left() - 1; x <= outline.right() + 1; ++x)
      for (int y = outline.top() - 1; y <= outline.bottom() + 1; ++y) {
        const bool edge = x <= outline.left() + 1 || x >= outline.right() - 1 ||
                          y <= outline.top() + 1 || y >= outline.bottom() - 1;
        if (!edge || skip.contains(x, y)) continue;
        const QColor c = img.pixelColor(static_cast<int>(x * dpr), static_cast<int>(y * dpr));
        if (std::abs(c.red() - accent.red()) + std::abs(c.green() - accent.green()) +
                std::abs(c.blue() - accent.blue()) <
            60)
          ++count;
      }
    return count;
  };
  ASSERT_GT(accent_outside({}), 0) << "편집 전에는 줄 선택 테두리가 보인다";
  double_click(at);
  InlineTextEditor* editor = nullptr;
  ASSERT_TRUE(spin_until([&] { return (editor = find_inline_editor()) != nullptr; }));
  onpdf::test::pump_events(50);
  EXPECT_EQ(accent_outside(editor->geometry()), 0) << "편집기 밖에 줄 테두리가 남았다";
  EXPECT_FALSE(editor->text_edit()->testAttribute(Qt::WA_MacShowFocusRect));
  // 편집기 테두리는 선택 테두리와 같은 자리에서 시작하고, 높이는 Qt 줄 상자가 아니라 글자 잉크라
  // 아래로 늘어나지 않는다 (선택 → 편집에서 테두리가 옮겨 가 보였다)
  const QRectF target = view()->page_rect_to_viewport(0, line->bbox);
  EXPECT_NEAR(editor->geometry().left(), target.left() - 3, 1.0);
  EXPECT_NEAR(editor->geometry().top(), target.top() - 3, 1.0);
  EXPECT_NEAR(editor->geometry().bottom() + 1, target.bottom() + 3, 3.0);
  editor->cancel();
  onpdf::test::pump_events(50);
  if (view()->selected_line()) EXPECT_GT(accent_outside({}), 0) << "닫으면 선택 테두리가 돌아온다";
}

TEST_F(InlineEditorTest, SingleLineTextSpansTheOriginalWidth) {
  // #353: PDF 글꼴이 없어 대체 글꼴로 그리면 글이 원래 줄보다 좁게(맑은 고딕 → Apple SD Gothic Neo
  // 8%) 보였다 — 한 줄 편집기는 원래 줄 폭에 맞춘 자간으로 그린다 (배율을 바꿔도)
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  const auto text_width = [&] {
    const QTextLayout* l = editor->text_edit()->document()->begin().layout();
    return l->lineCount() > 0 ? l->lineAt(0).naturalTextWidth() : 0.0;
  };
  const double target = view()->page_rect_to_viewport(0, line->bbox).width();
  EXPECT_NEAR(text_width(), target, target * 0.02);
  view()->set_zoom(view()->zoom() * 2.0);
  onpdf::test::pump_events(50);
  const double zoomed = view()->page_rect_to_viewport(0, line->bbox).width();
  EXPECT_NEAR(text_width(), zoomed, zoomed * 0.02);
  editor->cancel();
}

TEST_F(InlineEditorTest, RepaintRectsMatchTheLaidOutLines) {
  // #353: 끌어 고르면 선택 아래쪽이 비어 있다가 다른 앱으로 가면 채워졌다 — Qt 는 다시 그릴 자리를
  // blockBoundingRect 의 왼쪽 위 + 줄 위치로 잡는데, 블록 상자가 이미 줄 위치를 담고 있어 두 번
  // 더해졌다. 커서 자리(같은 계산)가 줄 상자와 같아야 한다
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  QTextEdit* edit = editor->text_edit();
  const QTextLayout* l = edit->document()->begin().layout();
  ASSERT_GT(l->lineCount(), 0);
  const QTextLine line = l->lineAt(0);
  QTextCursor cursor(edit->document());
  cursor.setPosition(1);
  const QRect r = edit->cursorRect(cursor);
  const QPoint offset(edit->horizontalScrollBar()->value(), edit->verticalScrollBar()->value());
  EXPECT_NEAR(r.top() + offset.y(), line.y(), 1.0);
  EXPECT_NEAR(r.height(), line.height(), 1.0);
  editor->cancel();
}

TEST_F(InlineEditorTest, ViewTabDoubleClickOpensEditorWithoutSwitchingTabs) {
  // #469: 보기 탭에서도 두 번 클릭이 편집기를 연다 (낱말 선택이 아니다). 탭은 그대로
  open_copy("text-lines-basic.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_EQ(window_.work_tab(), WorkTab::kView);
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  double_click(center_of(0, line->bbox));
  InlineTextEditor* editor = nullptr;
  spin_until([&] { return (editor = find_inline_editor()) != nullptr; });
  ASSERT_NE(editor, nullptr);
  EXPECT_EQ(editor->text(), QString::fromStdString(line->text));
  EXPECT_EQ(window_.work_tab(), WorkTab::kView) << "두 번 클릭 편집은 탭을 바꾸지 않는다";
  EXPECT_FALSE(view()->has_selection()) << "두 번 클릭이 낱말을 고르지 않았다";
  editor->set_text(QStringLiteral("Edited from the view tab"));
  key(editor->text_edit(), Qt::Key_Return);
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Edited from the view tab")));
  EXPECT_TRUE(window_.isWindowModified());
}

TEST_F(InlineEditorTest, AnnotateTabDoubleClickOpensEditorWithSelectTool) {
  // #469: 주석 탭도 선택 도구면 두 번 클릭 = 편집
  open_copy("text-lines-basic.pdf");
  window_.set_work_tab(WorkTab::kAnnotate);
  ASSERT_TRUE(wait_lines(0));
  ASSERT_EQ(view()->tool(), AnnotationTool::kSelect);
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  double_click(center_of(0, line->bbox));
  InlineTextEditor* editor = nullptr;
  spin_until([&] { return (editor = find_inline_editor()) != nullptr; });
  ASSERT_NE(editor, nullptr);
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);
  editor->cancel();
  EXPECT_EQ(find_inline_editor(), nullptr);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(InlineEditorTest, AnnotateTabDoubleClickWithHighlightToolDoesNotEdit) {
  // #469: 주석 도구가 켜져 있으면 두 번 클릭은 그 도구 몫이다
  open_copy("text-lines-basic.pdf");
  window_.set_work_tab(WorkTab::kAnnotate);
  view()->set_tool(AnnotationTool::kHighlight);
  ASSERT_TRUE(wait_lines(0));
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  double_click(center_of(0, line->bbox));
  onpdf::test::pump_events(100);
  EXPECT_EQ(find_inline_editor(), nullptr);
}

TEST_F(InlineEditorTest, EscapeCancelsWithoutChangingTheDocument) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  editor->set_text(QStringLiteral("Should not be applied"));
  key(editor->text_edit(), Qt::Key_Escape);
  EXPECT_EQ(find_inline_editor(), nullptr);
  onpdf::test::pump_events(100);
  EXPECT_TRUE(idle());
  EXPECT_FALSE(window_.isWindowModified());
  EXPECT_EQ(view()->inline_editor(), nullptr);
}

TEST_F(InlineEditorTest, ParagraphEnterBreaksAndControlEnterCommits) {
  open_copy("text-paragraphs.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  EXPECT_TRUE(editor->multiline());
  editor->text_edit()->moveCursor(QTextCursor::End);
  key(editor->text_edit(), Qt::Key_Return);
  EXPECT_NE(find_inline_editor(), nullptr) << "문단의 Enter 는 줄바꿈";
  editor->text_edit()->insertPlainText(QStringLiteral("New last line."));
  EXPECT_TRUE(editor->text().contains(QLatin1Char('\n')));
  key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("New last line.")));
}

// 편집기의 줄바꿈은 확정 명령과 같은 규칙이다: 폭 표가 온 뒤 편집기 줄 수 = 확정 뒤 상자 줄 수
TEST_F(InlineEditorTest, EditorLineBreaksMatchTheCommittedParagraph) {
  open_copy("text-paragraphs.pdf");
  for (const QString& needle :
       {QStringLiteral("The quick brown fox"), QStringLiteral("한글 텍스트 추가")}) {
    SCOPED_TRACE(needle.toStdString());
    InlineTextEditor* editor = open_editor_on(needle);
    ASSERT_NE(editor, nullptr);
    wait_refresh();  // 폭 표
    EXPECT_GE(editor->line_count(), 2) << "문단 줄바꿈 그대로 보인다";
    // 줄이 다시 나뉘도록 줄인다 (늘리면 아래 내용과 겹쳐 확인 창이 뜬다)
    const QString original = editor->text();
    editor->set_text(original.left(original.size() * 2 / 3));
    wait_refresh();
    const int shown = editor->line_count();
    EXPECT_GE(shown, 1);
    key(editor->text_edit(), Qt::Key_Return, Qt::ControlModifier);
    ASSERT_TRUE(spin_until([&] { return idle() && view()->selected_text_box().has_value(); }));
    const auto box = *view()->selected_text_box();
    ASSERT_TRUE(spin_until([&] { return view()->text_objects(0) != nullptr; }));
    std::set<long> baselines;  // 상자의 줄 = 서로 다른 기준선
    for (const auto& o : *view()->text_objects(0))
      if (o.box == box.box) baselines.insert(std::lround(o.baseline_origin.y));
    EXPECT_EQ(shown, static_cast<int>(baselines.size()));
  }
}

// 맞춤 문단(양쪽·가운데·오른쪽)에서 화면 글꼴이 PDF 글자 폭보다 넓어도 줄은 모델이 정한 자리에서만
// 나뉜다 (#445: Chrome 이 만든 HelveticaNeue 양쪽 맞춤 문단이 "directl|y" 처럼 낱말 가운데에서
// 끊기고 뒤 줄이 모두 밀렸다 — 맞춤 폭이 Qt 줄 나누기 한도였다)
TEST(InlineEditorLayoutTest, AlignedParagraphKeepsModelLineBreaksWhenScreenFontIsWider) {
  const QString text = QStringLiteral(
      "Planted roofs were on average cooler at midday than bare roofs, and the floor directly "
      "below used less electricity for cooling. The effect was largest where the soil was at "
      "least deep, and it varied with the way the plants were watered.");
  for (const auto align : {engine::ParagraphAlign::kJustified, engine::ParagraphAlign::kCenter,
                           engine::ParagraphAlign::kRight}) {
    SCOPED_TRACE(static_cast<int>(align));
    engine::TextParagraphInfo info;
    info.id = "q:test/3";
    info.text = text.toStdString();
    info.width = 200.0;
    info.font_size = 10.0;
    info.leading = 12.0;
    info.alignment = align;
    engine::TextRunInfo run;
    run.text = info.text;
    run.font_size = 10.0;
    run.baseline_origin = {0.0, 8.0};
    info.runs.push_back(run);
    const onpdf::Rect target{0.0, 0.0, 200.0, 36.0};
    auto model = std::make_shared<InlineEditModel>(
        InlineEditModel::paragraph(info, target, {}, nullptr));
    // 원본 글꼴 폭: 글자마다 2.5pt — 10pt 화면 글꼴(글자 약 5pt)의 절반
    std::vector<InlineEditModel::GlyphTable> tables;
    std::vector<std::u32string> chars;
    for (auto& [source, asked] : model->initial_query()) {
      tables.emplace_back(asked.size(), 2.5);
      chars.push_back(asked);
    }
    model->merge_tables(tables, chars);
    std::u32string cps;
    for (const char32_t c : text.toStdU32String()) cps += c;
    const auto expected = model->lay_out(cps);
    ASSERT_GE(expected.size(), 3u) << "모델이 여러 줄로 나눈다";

    QWidget parent;
    InlineTextEditor editor(0, target, model, true, &parent);
    QTextCharFormat format;
    format.setProperty(InlineTextEditor::kPointSizeProperty, 10.0);
    editor.set_content(text, {{static_cast<int>(text.size()), format}});
    editor.place({0.0, 0.0}, 2.0);
    editor.relayout();

    std::vector<int> starts;
    for (QTextBlock b = editor.text_edit()->document()->begin(); b.isValid(); b = b.next())
      for (int i = 0; i < b.layout()->lineCount(); ++i)
        starts.push_back(b.position() + b.layout()->lineAt(i).textStart());
    ASSERT_EQ(starts.size(), expected.size()) << "줄 수가 모델과 같다";
    for (std::size_t i = 0; i < starts.size(); ++i)
      EXPECT_EQ(starts[i], expected[i].start) << "줄 " << i;  // 글이 ASCII 라 UTF-16 = 코드 포인트
  }
}

TEST_F(InlineEditorTest, MissingGlyphIsUnderlinedAndBlocksCommit) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  editor->set_text(QString::fromUtf8("Hello 😀"));
  wait_refresh();
  EXPECT_EQ(editor->missing(), std::u32string(U"😀"));
  editor->request_commit();
  EXPECT_EQ(find_inline_editor(), editor) << "확정이 막혀 열린 채";
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QString::fromUtf8("😀")));
  // 저장 전 정리도 멈춘다
  EXPECT_FALSE(window_.settle_form_edits());
  EXPECT_FALSE(window_.isWindowModified());
  // 고치면 정리가 확정한다
  editor->set_text(QStringLiteral("Hello settled"));
  EXPECT_TRUE(window_.settle_form_edits());
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello settled")));
}

// 입력하는 동안 원래(임베딩) 글꼴에 없는 글자를 점선으로 긋고, 편집기 아래에 대체 글꼴을 알린다
// (#477). 원래 글꼴에 있는 글자만 남기면 밑줄과 안내가 사라진다
TEST_F(InlineEditorTest, SubstitutedCharactersAreMarkedWhileTyping) {
  open_copy("text-lines-type3.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("한글 텍스트 줄"));
  ASSERT_NE(editor, nullptr);
  EXPECT_TRUE(editor->substituted().empty()) << "처음 글은 원래 글꼴에 있다";
  editor->set_text(QStringLiteral("한글 ABA 텍스트"));
  ASSERT_TRUE(spin_until([&] { return editor->substituted() == std::u32string(U"AB"); }));
  EXPECT_TRUE(editor->missing().empty()) << "대체 글꼴로는 그릴 수 있다";
  design::StatusChip* note = editor->font_note();
  ASSERT_NE(note, nullptr);
  EXPECT_TRUE(note->isVisible());
  EXPECT_EQ(note->tone(), design::StatusChip::Tone::kWarn);
  EXPECT_GE(note->geometry().top(), editor->geometry().bottom()) << "편집기 아래";
  editor->set_text(QStringLiteral("한글 텍스트"));
  ASSERT_TRUE(spin_until([&] { return editor->substituted().empty(); }));
  EXPECT_FALSE(note->isVisible());
  key(editor->text_edit(), Qt::Key_Escape);
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(spin_until([&] {
    return window_.findChildren<design::StatusChip*>(QStringLiteral("inline_font_note")).isEmpty();
  })) << "편집기와 함께 사라진다";
}

// 리뷰 W1: 확인 창(서식 바뀜)을 거절하면 편집기가 고친 글 그대로 열려 있다 — 정리도 멈춘다
TEST_F(InlineEditorTest, DecliningTheConfirmationKeepsTheEditorOpen) {
  open_copy("text-lines-basic.pdf");
  // 굵게 섞인 줄: 비임베딩 구간인데 (빈 카탈로그라) 같은 글꼴이 없어 서식을 잃는다고 묻는다
  InlineTextEditor* editor = open_editor_on(QStringLiteral("Bold start"));
  ASSERT_NE(editor, nullptr);
  const QString edited = editor->text() + QStringLiteral(" kept");
  editor->set_text(edited);
  bool asked = false;
  answer_message_box("mixed_line_confirm", QMessageBox::RejectRole, &asked);
  EXPECT_FALSE(window_.settle_form_edits()) << "거절하면 저장 전 정리도 멈춘다";
  EXPECT_TRUE(asked);
  ASSERT_EQ(find_inline_editor(), editor) << "편집기를 닫지 않는다";
  EXPECT_EQ(editor->text(), edited);
  EXPECT_FALSE(window_.isWindowModified());
  // 다시 시도할 수 있다: 이번엔 취소
  key(editor->text_edit(), Qt::Key_Escape);
  EXPECT_EQ(find_inline_editor(), nullptr);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(InlineEditorTest, AnotherEditCommitsTheOpenEditorFirst) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  editor->set_text(QStringLiteral("Hello before rotate"));
  // 쪽 회전 요청: 편집기를 먼저 확정하고 이번 요청은 하지 않는다 (대상이 바뀐다)
  EXPECT_FALSE(window_.edit_controller()->run(std::make_shared<edit::RotatePageCommand>(0, 1)));
  EXPECT_EQ(find_inline_editor(), nullptr);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello before rotate")));
  // 그 뒤에는 그대로 실행된다
  EXPECT_TRUE(window_.edit_controller()->run(std::make_shared<edit::RotatePageCommand>(0, 1)));
}

TEST_F(InlineEditorTest, FollowsZoom) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  const QFont before =
      editor->text_edit()->document()->begin().begin().fragment().charFormat().font();
  view()->set_zoom(view()->zoom() * 2.0);
  onpdf::test::pump_events(50);
  ASSERT_EQ(find_inline_editor(), editor);
  const QRectF target = view()->page_rect_to_viewport(0, editor->target());
  EXPECT_NEAR(editor->geometry().left() + 2, target.left(), 2.0);
  EXPECT_NEAR(editor->geometry().top() + 2, target.top(), 2.0);
  const QFont after =
      editor->text_edit()->document()->begin().begin().fragment().charFormat().font();
  EXPECT_NEAR(after.pixelSize(), before.pixelSize() * 2, 2) << "글자도 배율을 따른다";
  editor->cancel();
}

TEST_F(InlineEditorTest, CompositionIsPartOfTheTextOnlyWhenCommitted) {
  open_copy("text-paragraphs.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("한글 텍스트 추가"));
  ASSERT_NE(editor, nullptr);
  editor->text_edit()->moveCursor(QTextCursor::End);
  const auto send = [&](const QString& preedit, const QString& commit) {
    QList<QInputMethodEvent::Attribute> attrs;
    attrs.append({QInputMethodEvent::Cursor, static_cast<int>(preedit.size()), 1, {}});
    QInputMethodEvent ev(preedit, attrs);
    ev.setCommitString(commit);
    QApplication::sendEvent(editor->text_edit(), &ev);
  };
  const QString original = editor->text();
  send(QStringLiteral("하"), {});
  send(QStringLiteral("한"), {});
  EXPECT_EQ(editor->text(), original) << "조합 중 글자는 글이 아니다";
  EXPECT_NE(find_inline_editor(), nullptr);
  send({}, QStringLiteral("한"));
  EXPECT_EQ(editor->text(), original + QStringLiteral("한"));
  editor->cancel();
}

TEST_F(InlineEditorTest, RotatedPageUsesTheDialog) {
  open_copy("mixed-sizes.pdf");
  view()->go_to_page(5);
  ASSERT_TRUE(wait_lines(5));
  const auto line = line_containing(5, QStringLiteral("Rotate"));
  ASSERT_TRUE(line.has_value());
  ASSERT_FALSE(line->upright);
  bool asked = false;
  when_dialog("text_input", [&](QWidget* w) {
    asked = true;
    static_cast<AnnotationDialog*>(w)->reject();
  });
  window_.edit_text_at(5, {line->bbox.x + line->bbox.w / 2, line->bbox.y + line->bbox.h / 2});
  ASSERT_TRUE(spin_until([&] { return asked; }));
  EXPECT_EQ(find_inline_editor(), nullptr);
}

TEST_F(InlineEditorTest, ContextMenuEditGoesToTheEditTab) {
  open_copy("text-lines-basic.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_EQ(window_.work_tab(), WorkTab::kView);
  const auto line = line_containing(0, QStringLiteral("The quick brown fox"));
  ASSERT_TRUE(line.has_value());
  window_.edit_text_at(0, {line->bbox.x + line->bbox.w / 2, line->bbox.y + line->bbox.h / 2});
  InlineTextEditor* editor = nullptr;
  ASSERT_TRUE(spin_until([&] { return (editor = find_inline_editor()) != nullptr; }));
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  // 탭을 떠나면 확정 (바꾼 것이 없으면 그냥 닫힌다)
  window_.set_work_tab(WorkTab::kView);
  EXPECT_EQ(find_inline_editor(), nullptr);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(InlineEditorTest, EditorBackgroundIsTheColourBehindTheLine) {
  // #353: 색 띠 위 흰 글을 편집하면 바탕이 흰 종이라 글이 보이지 않고, 고르면 반전되지 않은 것처럼
  // 보였다 — 편집기 바탕은 줄 둘레의 렌더 색이다
  open_copy("text-paragraphs-table.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(
      spin_until([&] { return view()->pending_visible_tiles() == 0; }));  // 그려진 쪽에서 잰다
  InlineTextEditor* editor = open_editor_on(QStringLiteral("Vision"));
  ASSERT_NE(editor, nullptr);
  const QColor paper = editor->paper();
  EXPECT_LT(paper.blue() - paper.red(), 255);
  EXPECT_GT(paper.blue() - paper.red(), 80) << paper.name().toStdString();  // 파란 띠
  // 흰 글이 바탕 위에 보인다 (바탕과 크게 다른 픽셀이 있다)
  onpdf::test::pump_events(100);
  const QImage shot = editor->text_edit()->grab().toImage().convertToFormat(QImage::Format_RGB32);
  int bright = 0;
  for (int y = 0; y < shot.height(); ++y)
    for (int x = 0; x < shot.width(); ++x)
      if (qRed(shot.pixel(x, y)) > 200 && qGreen(shot.pixel(x, y)) > 200) ++bright;
  EXPECT_GT(bright, 10);
  editor->cancel();
  // 흰 바탕 위 줄은 그대로 종이색
  InlineTextEditor* plain = open_editor_on(QStringLiteral("Kim Minchul"));
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->paper(), QColor(Qt::white));
  plain->cancel();
}

// 리뷰 C2 (#486): 편집기를 연 채 탭을 닫으면 먼저 확정하고 저장을 묻는다 — 확정 전에는 수정이
// 아니라서 묻지 않고 닫으면 입력이 사라진다
TEST_F(InlineEditorTest, ClosingTheTabCommitsTheEditorAndAsksToSave) {
  open_copy("text-lines-basic.pdf");
  InlineTextEditor* editor = open_editor_on(QStringLiteral("The quick brown fox"));
  ASSERT_NE(editor, nullptr);
  editor->set_text(QStringLiteral("Hello edited inline"));
  ASSERT_FALSE(window_.isWindowModified());
  bool asked = false;
  answer_message_box("save_changes_question", QMessageBox::RejectRole, &asked);
  window_.close_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return asked; }));
  EXPECT_TRUE(window_.isWindowModified()) << "편집기를 확정했다";
  EXPECT_TRUE(view()->has_document()) << "취소하면 닫지 않는다";
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello edited inline")));
}

}  // namespace
}  // namespace onpdf::app

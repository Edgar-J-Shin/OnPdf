// 기존 텍스트 줄 수정 (#65) 앱: hover 상자, 클릭 선택·상태 표시줄, 두 번 클릭 → 수정 창 → 대체 글꼴
// 안내·새 상자 선택, Delete → 삭제, 실행 취소, 불가 줄 안내, 권한·서명 게이트
#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "annotation_dialog.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "selection_toolbar.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTimer>
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;
using onpdf::test::when_inline_editor;

class TextLineToolTest : public ::testing::Test {
 protected:
  TextLineToolTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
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
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    const QString file = QString::fromStdString(onpdf::path_to_utf8(copy.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    EXPECT_TRUE(
        spin_until([&] { return window_.windowTitle().contains(file) && view()->has_document(); }));
    return copy;
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool wait_idle() {
    return spin_until([&] { return idle(); });
  }
  bool wait_lines(int page) {
    return spin_until([&] { return idle() && view()->text_lines(page) != nullptr; });
  }
  const engine::TextLineInfo* line_containing(int page, const QString& needle) {
    const auto* lines = view()->text_lines(page);
    if (lines == nullptr) return nullptr;
    for (const auto& l : *lines) {
      if (QString::fromStdString(l.text).contains(needle)) return &l;
    }
    return nullptr;
  }
  bool wait_text_contains(int page, const QString& needle) {
    return spin_until([&] {
      if (!idle() || view()->text_index(page) == nullptr) return false;
      return QString::fromStdString(view()->text_index(page)->all_text()).contains(needle);
    });
  }
  bool wait_text_missing(int page, const QString& needle) {
    return spin_until([&] {
      if (!idle() || view()->text_index(page) == nullptr) return false;
      return !QString::fromStdString(view()->text_index(page)->all_text()).contains(needle);
    });
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  void wait_past_double_click() {
    QElapsedTimer timer;
    timer.start();
    spin_until([&] { return timer.elapsed() > 600; });
  }
  QPointF center_of(int page, const engine::TextLineInfo& line) {
    return view()->page_point_to_viewport(
        page, {line.bbox.x + line.bbox.w / 2, line.bbox.y + line.bbox.h / 2});
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(TextLineToolTest, HoverSelectEditDeleteUndo) {
  open_copy("text-lines-basic.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* hello = line_containing(0, QStringLiteral("Hello world line"));
  ASSERT_NE(hello, nullptr);
  const engine::TextLineInfo hello_info = *hello;
  // 선택 도구에서는 글자 클릭이 글자 선택이다 (줄 선택 없음)
  click(center_of(0, hello_info));
  EXPECT_FALSE(view()->selected_line().has_value());
  // 텍스트 도구: hover → I 빔 + 점선 상자
  window_.tool_action(AnnotationTool::kText)->trigger();
  ASSERT_EQ(view()->tool(), AnnotationTool::kText);
  send_mouse(QEvent::MouseMove, center_of(0, hello_info), Qt::NoButton, Qt::NoButton);
  EXPECT_EQ(view()->viewport()->cursor().shape(), Qt::IBeamCursor);
  // 클릭 선택 → 상태 표시줄
  click(center_of(0, hello_info));
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_EQ(view()->selected_line()->info.id, hello_info.id);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("Helvetica")));
  EXPECT_TRUE(window_.delete_annotation_action()->isEnabled());
  // Enter → 수정 창 → 대체 글꼴(비임베딩 Helvetica)로 교체 + 안내 + 새 상자 선택
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("Hello edited line"));
    w->request_commit();
  });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello edited line")));
  EXPECT_FALSE(QString::fromStdString(view()->text_index(0)->all_text())
                   .contains(QStringLiteral("Hello world line")));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("줄 수정")));
  EXPECT_TRUE(window_.isWindowModified());
  ASSERT_TRUE(spin_until([&] { return view()->selected_object().has_value(); }))
      << "새 텍스트 상자가 선택된다";
  EXPECT_FALSE(view()->selected_line().has_value());
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("NotoSansKR-subset")))
      << "대체 글꼴 안내 (실제 글꼴 이름)";
  // 실행 취소 → 원래 줄
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello world line")));
  ASSERT_TRUE(wait_lines(0));
  window_.tool_action(AnnotationTool::kText)->trigger();
  // Delete 로 다른 줄 삭제
  const engine::TextLineInfo* gone = line_containing(0, QStringLiteral("Delete me entirely"));
  ASSERT_NE(gone, nullptr);
  const engine::TextLineInfo gone_info = *gone;
  click(center_of(0, gone_info));
  ASSERT_TRUE(view()->selected_line().has_value());
  QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
  QApplication::sendEvent(view(), &del);
  ASSERT_TRUE(wait_text_missing(0, QStringLiteral("Delete me entirely")));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("줄 삭제")));
  EXPECT_FALSE(view()->selected_line().has_value()) << "편집 뒤 줄 선택은 해제된다";
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Delete me entirely")));
}

// #69: 줄을 고르고 크기 콤보·색 팔레트 → 그 줄만 (원본 글꼴 유지, 기본값 불변), ofont 상자도 원본
// 글꼴 유지
TEST_F(TextLineToolTest, SizeComboAndPaletteApplyToSelectedLine) {
  open_copy("text-lines-type3.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* korean = line_containing(0, QStringLiteral("한글 텍스트 줄"));
  ASSERT_NE(korean, nullptr);
  const engine::TextLineInfo info = *korean;
  window_.tool_action(AnnotationTool::kText)->trigger();
  // 불가 줄(보이지 않는 글)을 고른 채 크기·색을 바꾸면 안내만, 기본값·문서 불변 (리뷰 W2)
  const engine::TextLineInfo* invisible =
      line_containing(0, QStringLiteral("Invisible OCR layer text"));
  ASSERT_NE(invisible, nullptr);
  ASSERT_FALSE(invisible->editable);
  const double default_size = window_.text_size();
  const engine::Color default_color = window_.annotation_color();
  click(center_of(0, *invisible));
  ASSERT_TRUE(view()->selected_line().has_value());
  window_.set_text_size(36);
  window_.set_annotation_color({0, 0, 255, 255});
  ASSERT_TRUE(wait_idle());
  EXPECT_DOUBLE_EQ(window_.text_size(), default_size);
  EXPECT_EQ(window_.annotation_color().b, default_color.b);
  EXPECT_FALSE(window_.edit_controller()->can_undo());
  EXPECT_FALSE(window_.statusBar()->currentMessage().isEmpty()) << "불가 사유 안내";
  click(center_of(0, info));
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_EQ(view()->selected_line()->info.id, info.id);
  EXPECT_EQ(window_.text_size_combo()->currentData().toInt(), 18)
      << "콤보는 선택한 줄의 크기를 비춘다";
  // 선택 막대 (#330): 고칠 수 있는 줄이면 지금 크기·색, 수정할 수 없는 줄에는 뜨지 않는다
  SelectionToolbar* bar = window_.selection_toolbar();
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); }));
  ASSERT_EQ(bar->buttons().size(), 6) << "복사한 스타일이 없으면 붙여넣기는 없다";
  EXPECT_EQ(bar->buttons().at(1).entry.item, SelectionItem::kTextSize);
  EXPECT_TRUE(bar->buttons().at(1).text.contains(QStringLiteral("18")));
  EXPECT_EQ(bar->buttons().at(2).swatch, info.color);
  click(center_of(0, *line_containing(0, QStringLiteral("Invisible OCR layer text"))));
  test::pump_events(300);
  EXPECT_FALSE(bar->isVisible());
  click(center_of(0, info));
  ASSERT_TRUE(view()->selected_line().has_value());
  window_.set_text_size(36);
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) && view()->text_objects(0)->size() == 1 &&
           std::abs((*view()->text_objects(0))[0].font_size - 36.0) < 0.05;
  }));
  EXPECT_DOUBLE_EQ(window_.text_size(), default_size) << "기본값은 그대로";
  EXPECT_TRUE((*view()->text_objects(0))[0].original_font) << "원본 글꼴 유지";
  EXPECT_EQ((*view()->text_objects(0))[0].text, "한글 텍스트 줄");
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("줄 서식 변경")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }))
      << "선택 도구로 돌아가 새 상자 선택";
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  // ofont 상자의 색 → 원본 글꼴 유지 (번들 글꼴로 바뀌지 않는다)
  window_.set_annotation_color({0, 0, 255, 255});
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) && view()->text_objects(0)->size() == 1 &&
           (*view()->text_objects(0))[0].color.b == 255;
  }));
  EXPECT_TRUE((*view()->text_objects(0))[0].original_font);
  EXPECT_NEAR((*view()->text_objects(0))[0].font_size, 36.0, 0.05);
  EXPECT_NE(window_.annotation_color().b, 255) << "기본 색은 그대로";
  // 같은 상자의 서식 연타(크기 → 색)는 한 단계로 합쳐져 실행 취소 한 번에 원래 줄로 (#79)
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("줄 서식 변경")));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until(
      [&] { return idle() && view()->text_objects(0) && view()->text_objects(0)->empty(); }));
  EXPECT_FALSE(window_.edit_controller()->can_undo()) << "합쳐져 한 단계뿐";
  ASSERT_TRUE(wait_lines(0));
  EXPECT_NE(line_containing(0, QStringLiteral("한글 텍스트 줄")), nullptr);
}

// #238: 글꼴·크기·색이 섞인 줄은 수정·서식 변경 전에 묻는다 (줄 전체가 첫 부분 서식이 된다).
// 서식 구간 보존 (#239): 굵게 섞인 비임베딩 줄(Helvetica-Bold + Helvetica)은 이 컴퓨터에서 글꼴을
// 찾지 못하면(테스트 카탈로그는 비어 있다) 굵기를 잃으므로 먼저 묻는다. 계속하면 구간은 따로 남는다
TEST_F(TextLineToolTest, MixedLineAsksWhenRunFontsAreMissing) {
  using onpdf::test::answer_message_box;
  open_copy("text-lines-basic.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* found = line_containing(0, QStringLiteral("Bold start"));
  ASSERT_NE(found, nullptr);
  const engine::TextLineInfo bold = *found;
  ASSERT_EQ(bold.runs.size(), 2u);
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, bold));
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("서식 구간 2개")))
      << window_.statusBar()->currentMessage().toStdString();
  // 크기 콤보 [취소] → 문서 불변, 콤보는 줄 크기로 돌아온다
  bool asked = false;
  QString text;
  answer_message_box("mixed_line_confirm", QMessageBox::RejectRole, &asked, &text);
  window_.set_text_size(30);
  EXPECT_TRUE(asked);
  EXPECT_TRUE(text.contains(QStringLiteral("Helvetica-Bold"))) << text.toStdString();
  ASSERT_TRUE(wait_idle());
  EXPECT_FALSE(window_.edit_controller()->can_undo());
  EXPECT_NEAR(window_.text_size_combo()->currentData().toDouble(), bold.font_size, 0.05);
  // [그래도 수정] → 구간마다 30pt, 객체 둘 (줄 전체가 한 글꼴이 되지 않는다)
  asked = false;
  answer_message_box("mixed_line_confirm", QMessageBox::AcceptRole, &asked);
  window_.set_text_size(30);
  EXPECT_TRUE(asked);
  ASSERT_TRUE(spin_until([&] { return idle() && window_.edit_controller()->can_undo(); }));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("줄 서식 변경")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  const auto box = *view()->selected_text_box();
  ASSERT_EQ(box.runs.size(), 2u);
  EXPECT_EQ(box.lines, 1);
  EXPECT_EQ(box.text, bold.text);
  EXPECT_NEAR(box.runs[0].font_size, 30.0, 0.05);
  EXPECT_NEAR(box.runs[1].font_size, 30.0, 0.05);
}

// 색만 섞인 줄은 글꼴이 하나라 잃을 서식이 없다 — 묻지 않고 구간마다 같은 색으로 바꾼다
TEST_F(TextLineToolTest, MixedColorLineKeepsRunsWithoutAsking) {
  open_copy("text-lines-color.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* found = line_containing(0, QStringLiteral("red word"));
  ASSERT_NE(found, nullptr);
  const engine::TextLineInfo mixed = *found;
  ASSERT_EQ(mixed.runs.size(), 3u);
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, mixed));
  ASSERT_TRUE(view()->selected_line().has_value());
  // 응답을 걸지 않는다 — 물으면 멈춤 감시가 실패로 끝낸다
  window_.set_annotation_color({0, 0, 0, 255});  // 첫 부분과 같은 색이어도 빨강 구간이 바뀐다
  ASSERT_TRUE(spin_until([&] { return idle() && window_.edit_controller()->can_undo(); }));
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Plain red word end")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  const auto box = *view()->selected_text_box();
  ASSERT_EQ(box.runs.size(), 3u);
  for (const auto& run : box.runs) EXPECT_EQ(run.color.r, 0);
}

// 임베딩 글꼴 구간(text-lines-runs): 묻지 않고 글을 고쳐도 굵은 구간·보통 구간이 따로 남는다.
// 고친 상자를 다시 고쳐도 구간이 유지된다
TEST_F(TextLineToolTest, EmbeddedRunsAreKeptWhenEditing) {
  open_copy("text-lines-runs.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* found = line_containing(0, QStringLiteral("한글 제목"));
  ASSERT_NE(found, nullptr);
  const engine::TextLineInfo bold = *found;
  ASSERT_EQ(bold.runs.size(), 2u);
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, bold));
  ASSERT_TRUE(view()->selected_line().has_value());
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("한글 제목 둘째 메모 작성자"));
    w->request_commit();
  });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("한글 제목 둘째 메모 작성자")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  auto box = *view()->selected_text_box();
  ASSERT_EQ(box.runs.size(), 2u);
  EXPECT_EQ(box.runs[0].text, "한글 제목 둘째");
  EXPECT_TRUE(box.runs[0].font_name.ends_with("-Bold")) << box.runs[0].font_name;
  EXPECT_FALSE(box.runs[1].font_name.ends_with("-Bold")) << box.runs[1].font_name;
  // 상자 재수정 (선택 도구에서 두 번 클릭과 같은 경로)
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("한글 제목 둘째 메모 작성자 셋째"));
    w->request_commit();
  });
  box = *view()->selected_text_box();
  Q_EMIT view()->text_edit_requested(box.page, box);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("메모 작성자 셋째")));
  ASSERT_TRUE(spin_until([&] {
    auto selected = view()->selected_text_box();
    return idle() && selected && selected->runs.size() == 2 &&
           selected->runs[1].text == "메모 작성자 셋째";
  }));
}

// 문단 리플로우 (#248): 문단에 속한 줄을 세 번 클릭하면 문단이 골라지고(상태 표시줄 "문단 · 4줄"),
// Enter 로 문단 글을 고치면 다시 줄바꿈된 문단 상자가 된다. 그 상자를 다시 고쳐도 문단이다
TEST_F(TextLineToolTest, TripleClickSelectsParagraphAndEditReflows) {
  open_copy("text-paragraphs.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* found = line_containing(0, QStringLiteral("important"));
  ASSERT_NE(found, nullptr);
  ASSERT_NE(found->paragraph, nullptr);
  const engine::TextLineInfo line = *found;
  const std::string text = line.paragraph->text;
  window_.tool_action(AnnotationTool::kText)->trigger();
  const QPointF at = center_of(0, line);
  click(at);
  click(at);
  click(at);
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_TRUE(view()->selected_line()->paragraph);
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("문단")))
      << window_.statusBar()->currentMessage().toStdString();
  EXPECT_EQ(onpdf::test::find_inline_editor(), nullptr) << "세 번째 클릭이 줄 수정을 막았다";
  const QString edited = QString::fromStdString(text) + QStringLiteral(" And one more sentence.");
  when_inline_editor([&](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    EXPECT_EQ(edit->toPlainText().toStdString(), text);
    edit->setPlainText(edited);
    w->request_commit();
  });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("sentence.")));  // 줄이 다시 나뉘어 단어 단위로
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  const auto box = *view()->selected_text_box();
  EXPECT_TRUE(box.paragraph);
  EXPECT_EQ(box.text, edited.toStdString());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("문단")))
      << window_.undo_action()->text().toStdString();
  // 상자 재수정도 문단
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(edit->toPlainText() + QStringLiteral(" Again."));
    w->request_commit();
  });
  Q_EMIT view()->text_edit_requested(box.page, box);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Again.")));
}

// 겹침 확인 창(#248·#252)의 단추: push = "아래 내용 내리기"(objectName paragraph_push_below),
// 아니면 "그래도 넣기"(내리기가 아닌 AcceptRole). 내리기 단추가 켜져 있었는지 enabled 에 담는다
void answer_overlap(bool push, bool* answered, bool* push_enabled = nullptr, bool* seen = nullptr) {
  when_dialog("paragraph_overlap_confirm", [push, answered, push_enabled, seen](QWidget* w) {
    auto* box = qobject_cast<QMessageBox*>(w);
    if (box == nullptr) return;
    if (seen != nullptr) *seen = true;
    auto* push_button = box->findChild<QPushButton*>(QStringLiteral("paragraph_push_below"));
    if (push_enabled != nullptr) *push_enabled = push_button != nullptr && push_button->isEnabled();
    for (QAbstractButton* button : box->buttons()) {
      const bool is_push = button == push_button;
      if (push ? !is_push : (is_push || box->buttonRole(button) != QMessageBox::AcceptRole))
        continue;
      if (!button->isEnabled()) break;
      if (answered != nullptr) *answered = true;
      button->click();
      return;
    }
    box->reject();  // 누를 단추가 없다 (내리기가 꺼져 있다) — 테스트가 answered 로 실패를 본다
  });
}

// 늘어난 문단이 아래 사각형과 겹치면 묻는다: 취소 = 그대로, 그래도 넣기 = 적용
TEST_F(TextLineToolTest, ParagraphOverlapAsksBeforePlacing) {
  using onpdf::test::answer_message_box;
  open_copy("text-paragraphs.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* found = line_containing(0, QStringLiteral("첫째 둘째"));
  ASSERT_NE(found, nullptr);
  const engine::TextLineInfo line = *found;
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, line));
  ASSERT_TRUE(view()->selected_line().has_value());
  auto* select = window_.findChild<QAction*>(QStringLiteral("select_paragraph"));
  ASSERT_NE(select, nullptr);
  select->trigger();
  ASSERT_TRUE(view()->selected_line()->paragraph);
  const QString longer = QString::fromStdString(line.paragraph->text) +
                         QStringLiteral(" 저장 열기 회전 쪽 저장 열기 회전 쪽 저장 열기 회전 쪽");
  const auto answer_text = [&] {
    when_inline_editor([&](InlineTextEditor* w) {
      auto* edit = w->text_edit();
      ASSERT_NE(edit, nullptr);
      edit->setPlainText(longer);
      w->request_commit();
    });
  };
  bool asked = false;
  answer_text();
  answer_message_box("paragraph_overlap_confirm", QMessageBox::RejectRole, &asked);
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(spin_until([&] { return asked; }));
  ASSERT_TRUE(wait_idle());
  EXPECT_FALSE(window_.edit_controller()->can_undo());
  // 다시: 그래도 넣기
  ASSERT_TRUE(view()->selected_line().has_value());
  asked = false;
  answer_text();
  answer_overlap(false, &asked);
  QKeyEvent again(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &again);
  ASSERT_TRUE(spin_until([&] { return asked; }));
  ASSERT_TRUE(spin_until([&] { return idle() && window_.edit_controller()->can_undo(); }));
}

// #252: 겹침 확인 창의 "아래 내용 내리기" → 같은 단의 아래 글이 내려가고, 실행 취소 한 번에
// 원래대로. 아래에 주석이 있는 문단은 단추가 꺼져 있다
TEST_F(TextLineToolTest, ParagraphOverlapOffersPushBelow) {
  open_copy("text-paragraphs-flow.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const auto below_y = [&]() -> double {
    const engine::TextLineInfo* l = line_containing(0, QStringLiteral("Helvetica line below"));
    return l != nullptr ? l->bbox.y : -1.0;
  };
  const double before = below_y();
  ASSERT_GT(before, 0.0);
  const auto edit_paragraph = [&](const QString& needle, const QString& extra, bool push,
                                  bool* push_enabled) {
    const engine::TextLineInfo* found = line_containing(0, needle);
    ASSERT_NE(found, nullptr) << needle.toStdString();
    const engine::TextLineInfo line = *found;
    window_.tool_action(AnnotationTool::kText)->trigger();
    click(center_of(0, line));
    ASSERT_TRUE(view()->selected_line().has_value());
    window_.findChild<QAction*>(QStringLiteral("select_paragraph"))->trigger();
    ASSERT_TRUE(view()->selected_line()->paragraph);
    const QString longer = QString::fromStdString(line.paragraph->text) + extra;
    when_inline_editor([&](InlineTextEditor* w) {
      auto* edit = w->text_edit();
      ASSERT_NE(edit, nullptr);
      edit->setPlainText(longer);
      w->request_commit();
    });
    bool seen = false;
    answer_overlap(push, nullptr, push_enabled, &seen);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(view(), &enter);
    ASSERT_TRUE(spin_until([&] { return seen; }));
    ASSERT_TRUE(wait_idle());
  };
  bool enabled = false;
  edit_paragraph(QStringLiteral("quick brown fox jumps over"),
                 QStringLiteral(" while the paragraph wraps to the same width"), true, &enabled);
  EXPECT_TRUE(enabled);
  ASSERT_TRUE(spin_until([&] { return idle() && window_.edit_controller()->can_undo(); }));
  EXPECT_TRUE(spin_until([&] { return idle() && below_y() > before + 10.0; }))
      << "아래 글이 내려갔다";
  window_.edit_controller()->undo();
  EXPECT_TRUE(spin_until([&] { return idle() && std::abs(below_y() - before) < 0.01; }))
      << "실행 취소 한 번에 원래대로";
  // 아래에 주석: 단추가 꺼져 있다
  enabled = true;
  edit_paragraph(QStringLiteral("Paragraph with a note"),
                 QStringLiteral(" and the quick brown fox jumps over the lazy dog"), true,
                 &enabled);
  EXPECT_FALSE(enabled);
}

// #73: 카탈로그에 원본 글꼴과 같은 이름이 있으면 그 글꼴(CFF 포함)로, 없으면 번들로
TEST_F(TextLineToolTest, FallbackFontComesFromCatalog) {
  edit::FontEntry helvetica;
  helvetica.path = testdata("fonts") / "NotoSansCJKkr-subset.otf";
  helvetica.family =
      "Helvetica";  // 카탈로그 이름(매칭 기준)은 BaseFont 와 같게, 실제 파일은 CFF 서브셋
  helvetica.style = "Regular";
  helvetica.cff = true;
  helvetica.hangul = true;
  helvetica.glyph_count = 484;
  window_.set_font_catalog(
      std::make_shared<const edit::FontCatalog>(edit::FontCatalog::from_entries({helvetica})));
  open_copy("text-lines-basic.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* hello = line_containing(0, QStringLiteral("Hello world line"));
  ASSERT_NE(hello, nullptr);
  EXPECT_EQ(hello->font_name, "Helvetica");
  const engine::TextLineInfo hello_info = *hello;
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, hello_info));
  ASSERT_TRUE(view()->selected_line().has_value());
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("Hello 한글 CID"));
    w->request_commit();
  });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello 한글 CID")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  EXPECT_EQ(view()->selected_text_box()->font_name, "NotoSansCJKkr-subset")
      << "카탈로그 글꼴(CFF)로 넣었다";
  EXPECT_TRUE(
      window_.statusBar()->currentMessage().contains(QStringLiteral("NotoSansCJKkr-subset")));
  // 같은 상자의 크기 변경도 같은 글꼴을 유지한다 (번들로 바뀌지 않는다)
  window_.set_text_size(30);
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) && !view()->text_objects(0)->empty() &&
           std::abs((*view()->text_objects(0))[0].font_size - 30.0) < 0.05;
  }));
  EXPECT_EQ((*view()->text_objects(0))[0].font_name, "NotoSansCJKkr-subset");
  // 저장하면 CFF 글꼴이 규격(FontFile3)으로 바뀐다
  const auto saved_path = dir_ / "saved.pdf";
  ASSERT_TRUE(window_.save_to(QString::fromStdString(onpdf::path_to_utf8(saved_path))));
  ASSERT_TRUE(spin_until([&] { return idle() && std::filesystem::exists(saved_path); }));
  auto census = engine::QpdfTools::font_census(saved_path);
  ASSERT_TRUE(census) << census.error().message;
  EXPECT_EQ(census->fontfile2_otto, 0);
  EXPECT_EQ(census->fontfile3_opentype, 1);
  // 카탈로그를 비우면 번들로
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello world line")));
  ASSERT_TRUE(wait_lines(0));
  window_.set_font_catalog(
      std::make_shared<const edit::FontCatalog>(edit::FontCatalog::from_entries({})));
  window_.tool_action(AnnotationTool::kText)->trigger();
  const engine::TextLineInfo* again = line_containing(0, QStringLiteral("Hello world line"));
  ASSERT_NE(again, nullptr);
  const engine::TextLineInfo again_info = *again;
  click(center_of(0, again_info));
  ASSERT_TRUE(view()->selected_line().has_value());
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("Hello 한글 again"));
    w->request_commit();
  });
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(wait_text_contains(0, QStringLiteral("Hello 한글 again")));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  EXPECT_EQ(view()->selected_text_box()->font_name, "NotoSansKR-subset") << "카탈로그가 비면 번들";
  EXPECT_TRUE(window_.has_font_catalog()) << "주입한 카탈로그가 스캔 결과로 덮이지 않는다";
}

// 원본 글 옮기기 (#465): 고른 줄을 끌기·화살표, 선택 유지, 취소, 못 옮길 때 안내
TEST_F(TextLineToolTest, DragAndArrowsMoveTheSelectedLine) {
  open_copy("text-move.pdf");
  window_.tool_action(AnnotationTool::kText)->trigger();
  ASSERT_TRUE(wait_lines(0));
  const auto box_of = [&](const char* text) { return line_containing(0, text)->bbox; };
  const onpdf::Rect start = box_of("Plain line"), other = box_of("Next row");
  const auto drag = [&](const char* text, onpdf::Point by) {
    const engine::TextLineInfo line = *line_containing(0, text);
    const QPointF from = center_of(0, line);
    const QPointF to = view()->page_point_to_viewport(
        0, {line.bbox.x + line.bbox.w / 2 + by.x, line.bbox.y + line.bbox.h / 2 + by.y});
    send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  };
  const auto settled = [&](const char* text, double x, double y) {
    return spin_until([&] {
      if (!idle() || view()->text_lines(0) == nullptr) return false;
      const auto* line = line_containing(0, text);
      return line != nullptr && std::abs(line->bbox.x - x) < 1.0 &&
             std::abs(line->bbox.y - y) < 1.0;
    });
  };
  drag("Plain line", {40, 20});  // 고르지 않은 줄은 끌어도 그대로 — 고르기만 한다
  ASSERT_TRUE(wait_idle());
  ASSERT_TRUE(view()->selected_line());
  EXPECT_EQ(window_.edit_controller()->undo_command(), nullptr);
  wait_past_double_click();
  drag("Plain line", {40, 20});
  ASSERT_TRUE(settled("Plain line", start.x + 40, start.y + 20));
  EXPECT_NEAR(box_of("Next row").x, other.x, 0.01);
  ASSERT_TRUE(view()->selected_line()) << "옮긴 뒤에도 고른 채로 남는다";
  EXPECT_NEAR(view()->selected_line()->info.bbox.x, start.x + 40, 1.0);

  const double x = box_of("Plain line").x;
  QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
  for (int k = 0; k < 5; ++k) QApplication::sendEvent(view(), &right);
  ASSERT_TRUE(settled("Plain line", x + 5, start.y + 20));
  ASSERT_TRUE(view()->selected_line());
  EXPECT_NEAR(view()->selected_line()->info.bbox.x, x + 5, 0.1);
  ASSERT_TRUE(window_.edit_controller()->undo());  // 화살표 다섯 번 = 한 번
  ASSERT_TRUE(settled("Plain line", x, start.y + 20));
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(settled("Plain line", start.x, start.y));
  EXPECT_EQ(window_.edit_controller()->undo_command(), nullptr);

  // 다른 내용과 클립을 나눠 쓰는 글: 틀 밖으로는 못 옮긴다 — 안내하고 테두리도 제자리
  view()->clear_line_selection();
  const onpdf::Rect shared = box_of("Shared cell");
  click(center_of(0, *line_containing(0, "Shared cell")));
  wait_past_double_click();
  drag("Shared cell", {0, 80});
  ASSERT_TRUE(wait_idle());
  EXPECT_TRUE(spin_until([&] {
    return window_.statusBar()->currentMessage().contains(QStringLiteral("틀을 함께"));
  })) << window_.statusBar()->currentMessage().toStdString();
  ASSERT_TRUE(view()->selected_line());
  EXPECT_NEAR(view()->selected_line()->info.bbox.y, shared.y, 0.01);
}

TEST_F(TextLineToolTest, UneditableLineAndSignedDocumentAreExplained) {
  open_copy("text-lines-form.pdf");
  ASSERT_TRUE(wait_lines(0));
  const engine::TextLineInfo* inside = line_containing(0, QStringLiteral("Inside form first line"));
  ASSERT_NE(inside, nullptr);
  EXPECT_TRUE(inside->editable);
  EXPECT_EQ(line_containing(0, QStringLiteral("Nested form line")), nullptr)
      << "2단계 Form 안의 줄은 목록에 없다";
  // 서명 문서: 선택은 되지만 안내만
  open_copy("signed-dummy.pdf");
  ASSERT_TRUE(wait_lines(0));
  const auto* lines = view()->text_lines(0);
  ASSERT_NE(lines, nullptr);
  if (!lines->empty()) {
    const engine::TextLineInfo first = lines->front();
    window_.tool_action(AnnotationTool::kText)->trigger();
    click(center_of(0, first));
    ASSERT_TRUE(view()->selected_line().has_value());
    EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("서명")))
        << window_.statusBar()->currentMessage().toStdString()
        << " sig=" << window_.document_view()->has_document();
    QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(view(), &del);
    ASSERT_TRUE(wait_idle());
    EXPECT_FALSE(window_.edit_controller()->can_undo()) << "서명 문서는 줄을 지우지 않는다";
  }
}

TEST_F(TextLineToolTest, PermissionGatesLineEditing) {
  open_copy("perm-no-assemble.pdf");
  ASSERT_TRUE(wait_lines(0));
  const auto* lines = view()->text_lines(0);
  ASSERT_NE(lines, nullptr);
  ASSERT_FALSE(lines->empty());
  const engine::TextLineInfo first = lines->front();
  send_mouse(QEvent::MouseMove, center_of(0, first), Qt::NoButton, Qt::NoButton);
  if (!window_.tool_action(AnnotationTool::kText)->isEnabled()) {  // 내용 수정 권한 없음
    EXPECT_NE(view()->viewport()->cursor().shape(), Qt::IBeamCursor)
        << "권한이 없으면 hover 하지 않는다";
    click(center_of(0, first));
    QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(view(), &del);
    ASSERT_TRUE(wait_idle());
    EXPECT_FALSE(window_.edit_controller()->can_undo());
  }
}

// #141: 행렬 배율 줄(`1 Tf` + `Tm 18`)의 유효 크기는 18 이고 ofont 재수정 뒤 상자 크기도 유효
// 크기로 보고된다. 수정한 줄(OnPdf 상자)은 텍스트 도구에서 다시 고르고 두 번 클릭으로 재수정, 선택
// 도구에서는 상자 안 드래그로 글자를 고를 수 있다
TEST_F(TextLineToolTest, ScaledLineKeepsEffectiveSizeAndStaysSelectable) {
  open_copy("text-lines-type3.pdf");
  ASSERT_TRUE(wait_lines(0));
  ASSERT_TRUE(spin_until([&] { return view()->text_index(0) != nullptr; }));
  const engine::TextLineInfo* scaled = line_containing(0, QStringLiteral("줄 텍스트"));
  ASSERT_NE(scaled, nullptr);
  const engine::TextLineInfo info = *scaled;
  EXPECT_NEAR(info.font_size, 18.0, 0.05) << "1 Tf × Tm 18 = 유효 18pt";
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(center_of(0, info));
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_EQ(window_.text_size_combo()->currentData().toInt(), 18);
  // 크기 36 → ofont 재수정: 상자 크기는 유효 크기(36)로 보고된다 (이전: Tf 값 2)
  QStringList messages;
  QObject::connect(window_.statusBar(), &QStatusBar::messageChanged, &window_,
                   [&messages](const QString& m) { messages << m; });
  window_.set_text_size(36);
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) && view()->text_objects(0)->size() == 1;
  })) << "editable="
      << info.editable << " reason=" << info.reason << " font=" << info.font_name
      << " status: " << messages.join(QStringLiteral(" | ")).toStdString();
  const engine::TextObjectInfo box = (*view()->text_objects(0))[0];
  EXPECT_TRUE(box.original_font);
  EXPECT_NEAR(box.font_size, 36.0, 0.05);
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect);
  EXPECT_EQ(window_.text_size_combo()->currentData().toInt(), 36) << "콤보도 유효 크기";
  // 목록에 없는 크기를 직접 입력: 콤보 입력칸 → 10.5pt
  window_.text_size_combo()->lineEdit()->setText(QStringLiteral("10.5 pt"));
  emit window_.text_size_combo()->lineEdit()->editingFinished();
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) && view()->text_objects(0)->size() == 1 &&
           std::abs((*view()->text_objects(0))[0].font_size - 10.5) < 0.05;
  }));
  ASSERT_TRUE(spin_until([&] { return view()->selected_text_box().has_value(); }));
  EXPECT_TRUE(window_.text_size_combo()->currentText().contains(QStringLiteral("10.5")));
  // 선택 도구: 빈 곳을 눌러 선택을 풀고, 상자 안을 드래그하면 글자가 선택된다 (이동이 아니다)
  const onpdf::Rect bbox = view()->selected_text_box()->bbox;
  click(view()->page_point_to_viewport(0, {bbox.x + bbox.w + 150, bbox.y + bbox.h / 2}));
  EXPECT_FALSE(view()->selected_text_box().has_value());
  const QPointF from = view()->page_point_to_viewport(0, {bbox.x + 1, bbox.y + bbox.h / 2});
  const QPointF to = view()->page_point_to_viewport(0, {bbox.x + bbox.w - 1, bbox.y + bbox.h / 2});
  send_mouse(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseMove, (from + to) / 2, Qt::NoButton, Qt::LeftButton);
  send_mouse(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
  send_mouse(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
  EXPECT_TRUE(view()->selected_text_box().has_value()) << "클릭은 상자를 고른다";
  bool truncated = false;
  EXPECT_TRUE(view()->selected_text(&truncated).contains(QStringLiteral("텍스트")))
      << "드래그는 글자를 고른다";
  EXPECT_TRUE(wait_idle());
  EXPECT_NEAR(view()->selected_text_box()->bbox.x, bbox.x, 0.5) << "이동하지 않았다";
  // 텍스트 도구: 수정한 상자를 클릭하면 상자가 선택되고 두 번 클릭은 재수정 요청
  window_.tool_action(AnnotationTool::kText)->trigger();
  int edit_requests = 0;
  QObject::connect(
      view(), &DocumentView::text_edit_requested, &window_,
      [&edit_requests](int, const DocumentView::SelectedTextBox&) { ++edit_requests; });
  click(view()->page_point_to_viewport(0, {bbox.x + bbox.w / 2, bbox.y + bbox.h / 2}));
  EXPECT_TRUE(view()->selected_text_box().has_value()) << "텍스트 도구도 OnPdf 상자를 고른다";
  EXPECT_FALSE(view()->selected_line().has_value());
  QApplication::processEvents();
  // 두 번 클릭이 여는 문서 위 편집기는 바로 닫는다 — 요청 신호가 났는지만 본다
  bool cancelled = false;
  when_inline_editor([&cancelled](InlineTextEditor* w) {
    cancelled = true;
    w->cancel();
  });
  const QPointF center =
      view()->page_point_to_viewport(0, {bbox.x + bbox.w / 2, bbox.y + bbox.h / 2});
  send_mouse(QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseButtonRelease, center, Qt::LeftButton, Qt::NoButton);
  send_mouse(QEvent::MouseButtonPress, center, Qt::LeftButton, Qt::LeftButton);
  send_mouse(QEvent::MouseButtonRelease, center, Qt::LeftButton, Qt::NoButton);
  EXPECT_GE(edit_requests, 1) << "같은 상자 두 번 클릭 = 재수정";
  // 폴링이 다음 테스트로 새지 않게 편집기를 닫을 때까지 (#342)
  EXPECT_TRUE(spin_until([&] { return cancelled; }));
}

}  // namespace
}  // namespace onpdf::app

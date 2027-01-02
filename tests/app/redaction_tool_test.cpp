// 리댁션 도구 (#207): 사각형·글자 드래그 → 표시, 선택·삭제·Escape, 적용 확인 창(redaction_apply) →
// ApplyRedactionsCommand(실행 취소 포함), 건너뛰기 목록, 닫기·열기 가드, 구조 편집 뒤 표시 비움,
// 제한 문서의 권한 암호 해제, 서명 문서 비활성
#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/rotate_page.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QRadioButton>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::answer_input_dialog;
using onpdf::test::answer_message_box;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class RedactionToolTest : public ::testing::Test {
 protected:
  RedactionToolTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
    window_.set_auto_print_after_unlock(false);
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
  void key(int k) {
    QKeyEvent press(QEvent::KeyPress, k, Qt::NoModifier);
    QApplication::sendEvent(view(), &press);
  }
  QPointF at(int page, double x, double y) { return view()->page_point_to_viewport(page, {x, y}); }
  QPointF char_center(int page, int ch) {
    const auto& box = view()->text_index(page)->chars[static_cast<std::size_t>(ch)].box;
    return view()->page_point_to_viewport(page, {box.x + box.w / 2, box.y + box.h / 2});
  }
  void use_tool(AnnotationTool tool) { window_.tool_action(tool)->trigger(); }
  QAction* redact_tool() { return window_.tool_action(AnnotationTool::kRedact); }
  std::string page_text(int page) {
    if (!wait_text(page)) return {};
    return view()->text_index(page)->all_text();
  }
  // 빈 자리(글자 없음)에 사각형 표시 하나
  void mark_empty_area(int page = 0) { drag(at(page, 100, 500), at(page, 200, 560)); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(RedactionToolTest, RectangleDragMakesMarkAndDeleteRemovesIt) {
  open_copy("redact-quote.pdf");
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kRedact);
  EXPECT_EQ(view()->tool(), AnnotationTool::kRedact);
  EXPECT_FALSE(window_.apply_redactions_action()->isEnabled());
  mark_empty_area();
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  EXPECT_EQ(view()->redaction_marks()[0].page, 0);
  EXPECT_NEAR(view()->redaction_marks()[0].rect.x, 100, 1.0);
  EXPECT_NEAR(view()->redaction_marks()[0].rect.w, 100, 1.0);
  EXPECT_FALSE(window_.isWindowModified()) << "표시는 문서를 바꾸지 않는다";
  EXPECT_TRUE(window_.apply_redactions_action()->isEnabled());
  EXPECT_TRUE(window_.clear_redaction_marks_action()->isEnabled());
  // 4pt 미만은 표시가 아니다
  drag(at(0, 300, 500), at(0, 301, 501));
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  // 표시 클릭 = 선택, Escape = 해제, Delete = 삭제
  click(at(0, 150, 530));
  EXPECT_EQ(view()->selected_redaction_mark(), 0);
  key(Qt::Key_Escape);
  EXPECT_EQ(view()->selected_redaction_mark(), -1);
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  click(at(0, 150, 530));
  key(Qt::Key_Delete);
  EXPECT_TRUE(view()->redaction_marks().empty());
  EXPECT_FALSE(window_.apply_redactions_action()->isEnabled());
  // 지우기 동작
  mark_empty_area();
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  window_.clear_redaction_marks_action()->trigger();
  EXPECT_TRUE(view()->redaction_marks().empty());
}

TEST_F(RedactionToolTest, TextDragMakesLineMarksAndApplyRemovesText) {
  open_copy("redact-quote.pdf");
  ASSERT_TRUE(wait_text(0));
  ASSERT_TRUE(page_text(0).find("Narrow spaced") != std::string::npos);
  use_tool(AnnotationTool::kRedact);
  drag(char_center(0, 0), char_center(0, 9));  // "Narrow spa"
  ASSERT_EQ(view()->redaction_marks().size(), 1u) << "한 줄 안의 드래그는 표시 하나";
  EXPECT_FALSE(view()->has_selection()) << "표시가 선택 역할을 이어받는다";
  bool shown = false;
  when_dialog("redaction_apply", [&](QWidget* w) {
    shown = true;
    auto* skipped = w->findChild<QListWidget*>(QStringLiteral("redaction_skipped"));
    EXPECT_EQ(skipped, nullptr) << "건너뛸 표시가 없으면 목록이 없다";
    auto* images = w->findChild<QCheckBox*>(QStringLiteral("redaction_remove_images"));
    ASSERT_NE(images, nullptr);
    EXPECT_TRUE(images->isChecked());
    qobject_cast<QDialog*>(w)->accept();
  });
  window_.apply_redactions_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shown && idle() && window_.isWindowModified(); }));
  EXPECT_TRUE(view()->redaction_marks().empty()) << "적용한 표시는 지운다";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("리댁션")));
  const std::string after = page_text(0);
  EXPECT_EQ(after.find("Narrow"), std::string::npos) << after;
  EXPECT_NE(after.find("Plain line that stays"), std::string::npos) << after;
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(wait_idle());
  EXPECT_FALSE(window_.isWindowModified());
  EXPECT_NE(page_text(0).find("Narrow spaced"), std::string::npos);
  ASSERT_TRUE(window_.edit_controller()->redo());
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(page_text(0).find("Narrow"), std::string::npos);
}

TEST_F(RedactionToolTest, CancelKeepsMarksAndDocument) {
  open_copy("redact-quote.pdf");
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kRedact);
  drag(char_center(0, 0), char_center(0, 9));
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  bool shown = false;
  when_dialog("redaction_apply", [&](QWidget* w) {
    shown = true;
    qobject_cast<QDialog*>(w)->reject();
  });
  window_.apply_redactions_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  EXPECT_FALSE(window_.isWindowModified());
  EXPECT_NE(page_text(0).find("Narrow spaced"), std::string::npos);
}

TEST_F(RedactionToolTest, SharedFormMarkIsListedAsSkipped) {
  open_copy("text-lines-form.pdf");
  view()->go_to_page(2);
  ASSERT_TRUE(wait_text(2));
  use_tool(AnnotationTool::kRedact);
  drag(char_center(2, 0), char_center(2, 5));  // 공유 Form 안의 줄
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  bool shown = false;
  when_dialog("redaction_apply", [&](QWidget* w) {
    shown = true;
    auto* skipped = w->findChild<QListWidget*>(QStringLiteral("redaction_skipped"));
    ASSERT_NE(skipped, nullptr);
    EXPECT_EQ(skipped->count(), 1);
    EXPECT_TRUE(skipped->item(0)->text().contains(QStringLiteral("3")));  // 쪽 번호
    auto* rest = w->findChild<QRadioButton*>(QStringLiteral("redaction_apply_rest"));
    EXPECT_NE(rest, nullptr);
    auto* buttons = w->findChild<QDialogButtonBox*>();
    ASSERT_NE(buttons, nullptr);
    EXPECT_FALSE(buttons->button(QDialogButtonBox::Ok)->isEnabled())
        << "적용할 수 있는 표시가 없으면 적용 불가";
    qobject_cast<QDialog*>(w)->reject();
  });
  window_.apply_redactions_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(RedactionToolTest, PendingMarksGuardOpeningAnotherFile) {
  const auto first = open_copy("redact-quote.pdf");
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kRedact);
  mark_empty_area();
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  bool asked = false;
  // 다른 파일은 새 탭이라 표시를 건드리지 않고, 표시가 남은 탭을 닫을 때 묻는다 (#483)
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  EXPECT_TRUE(view()->redaction_marks().empty());
  window_.findChild<QAction*>(QStringLiteral("prev_tab"))->trigger();
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  answer_message_box("redaction_pending", QMessageBox::RejectRole, &asked);
  window_.close_tab_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return asked; }));
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("redact-quote.pdf")))
      << "취소하면 닫지 않는다";
  EXPECT_EQ(view()->redaction_marks().size(), 1u);
  asked = false;
  answer_message_box("redaction_pending", QMessageBox::DestructiveRole, &asked);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(asked);
  ASSERT_TRUE(
      spin_until([&] { return window_.windowTitle().contains(QStringLiteral("simple.pdf")); }));
  EXPECT_TRUE(view()->redaction_marks().empty());
}

TEST_F(RedactionToolTest, StructuralChangeClearsMarks) {
  open_copy("redact-image.pdf");
  ASSERT_TRUE(wait_text(0));
  use_tool(AnnotationTool::kRedact);
  mark_empty_area();
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  ASSERT_TRUE(window_.edit_controller()->run(
      std::make_shared<edit::DeletePagesCommand>(std::vector<int>{1})));
  ASSERT_TRUE(wait_idle());
  EXPECT_EQ(view()->page_count(), 1);
  EXPECT_TRUE(view()->redaction_marks().empty()) << "쪽 번호가 바뀌면 표시를 비운다";
}

// 리뷰 수정: 쪽 회전은 그 쪽의 표시만 지운다 (좌표가 더는 맞지 않는다) — 다른 쪽 표시는 남는다
TEST_F(RedactionToolTest, RotationClearsMarksOnlyOnRotatedPages) {
  open_copy("redact-image.pdf");
  ASSERT_TRUE(wait_text(0));
  ASSERT_TRUE(wait_text(1));
  use_tool(AnnotationTool::kRedact);
  mark_empty_area(0);
  mark_empty_area(1);
  ASSERT_EQ(view()->redaction_marks().size(), 2u);
  ASSERT_TRUE(window_.edit_controller()->run(std::make_shared<edit::RotatePageCommand>(0, 1)));
  ASSERT_TRUE(wait_idle());
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  EXPECT_EQ(view()->redaction_marks().front().page, 1);
}

// 리뷰 수정: 표시 버리기에 동의해도 뒤따르는 저장 질문을 취소하면 표시가 남는다
TEST_F(RedactionToolTest, CancellingSaveQuestionKeepsMarks) {
  open_copy("redact-image.pdf");
  ASSERT_TRUE(wait_text(0));
  ASSERT_TRUE(wait_text(1));
  ASSERT_TRUE(window_.edit_controller()->run(std::make_shared<edit::RotatePageCommand>(0, 1)));
  ASSERT_TRUE(wait_idle());
  use_tool(AnnotationTool::kRedact);
  mark_empty_area(1);
  ASSERT_EQ(view()->redaction_marks().size(), 1u);
  bool discard_asked = false, save_asked = false;
  answer_message_box("redaction_pending", QMessageBox::DestructiveRole, &discard_asked);
  answer_message_box("save_changes_question", QMessageBox::RejectRole, &save_asked);
  window_.close_tab_action()->trigger();  // 탭 닫기가 묻는다 (#483)
  ASSERT_TRUE(spin_until([&] { return save_asked; }));
  EXPECT_TRUE(discard_asked);
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("redact-image.pdf")));
  EXPECT_EQ(view()->redaction_marks().size(), 1u) << "저장 질문을 취소하면 표시도 남는다";
}

TEST_F(RedactionToolTest, RestrictedDocumentAsksForPermissionsPassword) {
  // 열기 암호 + 권한 암호(권한은 전부 허용)로 저장한 뒤 열기 암호로 다시 연다: 내용 수정은 되지만
  // 소유자가 아니다 (#185 규칙 — 리댁션은 권한 암호가 필요)
  const auto path = open_copy("simple.pdf");
  when_dialog("document_security", [](QWidget* w) {
    auto line = [w](const char* name, const QString& text) {
      w->findChild<QLineEdit*>(QString::fromLatin1(name))->setText(text);
    };
    w->findChild<QCheckBox*>(QStringLiteral("open_required"))->setChecked(true);
    line("user_password", QStringLiteral("u-pw"));
    line("user_confirm", QStringLiteral("u-pw"));
    w->findChild<QCheckBox*>(QStringLiteral("restrict"))->setChecked(true);
    line("owner_password", QStringLiteral("owner"));
    line("owner_confirm", QStringLiteral("owner"));
    qobject_cast<QDialog*>(w)->accept();
  });
  window_.security_action()->trigger();
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.saving() && !window_.isWindowModified(); }));
  window_.close_tab_action()->trigger();  // 같은 파일은 그 탭으로 가므로 먼저 닫는다 (#483)
  answer_input_dialog("password_prompt", QStringLiteral("u-pw"));
  ASSERT_TRUE(open_path(path));
  ASSERT_TRUE(window_.session().info().permissions.modify_contents);
  ASSERT_FALSE(window_.session().info().security.owner_access);
  ASSERT_TRUE(redact_tool()->isEnabled()) << "도구는 켜 두고 누르면 권한 암호를 묻는다";
  bool asked = false;
  answer_message_box("redaction_unlock_question", QMessageBox::RejectRole, &asked);
  use_tool(AnnotationTool::kRedact);
  ASSERT_TRUE(spin_until([&] { return asked; }));
  EXPECT_EQ(view()->tool(), AnnotationTool::kSelect) << "취소하면 선택 도구로";
  asked = false;
  bool entered = false;
  answer_message_box("redaction_unlock_question", QMessageBox::AcceptRole, &asked);
  answer_input_dialog("print_unlock_password", QStringLiteral("owner"), &entered);
  use_tool(AnnotationTool::kRedact);
  ASSERT_TRUE(spin_until([&] {
    return entered && window_.session().info().security.owner_access &&
           view()->tool() == AnnotationTool::kRedact;
  }));
  EXPECT_TRUE(redact_tool()->isChecked());
}

TEST_F(RedactionToolTest, SignedDocumentDisablesTool) {
  open_copy("signed-dummy.pdf");
  EXPECT_FALSE(redact_tool()->isEnabled());
  EXPECT_FALSE(redact_tool()->statusTip().isEmpty());
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  EXPECT_TRUE(redact_tool()->isEnabled());
}

}  // namespace
}  // namespace onpdf::app

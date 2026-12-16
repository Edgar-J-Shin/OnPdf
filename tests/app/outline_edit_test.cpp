// 목차(책갈피) 편집 앱 흐름 (#256): 추가 → 이름 → 끌어 옮기기 → 삭제 → 실행 취소 → 저장 → 다시
// 열기, 편집할 수 없는 문서의 안내
#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "outline_panel.h"
#include "side_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QToolButton>
#include <QTreeView>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class OutlineEditTest : public ::testing::Test {
 protected:
  OutlineEditTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    EXPECT_TRUE(spin_until(
        [&] { return window_.document_view()->has_document() && panel().outline() != nullptr; }));
    return copy;
  }
  OutlinePanel& panel() { return *window_.outline_panel(); }
  QAction* add_action() { return window_.findChild<QAction*>(QStringLiteral("add_bookmark")); }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  // 목차 제목 "깊이|제목" 전위 순서
  std::vector<std::string> titles() {
    std::vector<std::string> out;
    if (const auto* o = panel().outline())
      for (const auto& item : o->items)
        out.push_back(std::to_string(item.depth) + "|" + item.title);
    return out;
  }
  bool wait_titles(const std::vector<std::string>& expected) {
    return spin_until([&] { return idle() && titles() == expected; });
  }
  // 열린 이름 편집기에 글을 넣고 Enter
  bool type_title(const QString& text) {
    QLineEdit* editor = nullptr;
    if (!spin_until([&] {
          editor = panel().tree()->findChild<QLineEdit*>();
          return editor != nullptr && editor->isVisible();
        }))
      return false;
    editor->setText(text);
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(editor, &press);
    return true;
  }
  QString id_of(int item) {
    return QString::fromStdString(panel().outline()->items.at(static_cast<std::size_t>(item)).id);
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(OutlineEditTest, AddRenameMoveDeleteUndoAndSave) {
  const auto copy = open_copy("simple.pdf");  // 목차 없음
  ASSERT_TRUE(spin_until([&] { return panel().editable(); }));
  EXPECT_TRUE(add_action()->isEnabled());

  // [+] → 새 항목 + 이름 편집기
  auto* add = panel().findChild<QToolButton*>(QStringLiteral("outline_add"));
  ASSERT_NE(add, nullptr);
  add->click();
  ASSERT_TRUE(wait_titles({"0|제목 없음"}));
  EXPECT_EQ(window_.sidebar()->currentWidget(), &panel());
  ASSERT_TRUE(type_title(QStringLiteral("첫 장")));
  ASSERT_TRUE(wait_titles({"0|첫 장"}));

  // 2쪽에서 편집 메뉴로 추가 → 고른 항목의 다음 형제. 편집기는 Esc 로 닫는다
  window_.document_view()->go_to_page(1);
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->current_page() == 1; }));
  add_action()->trigger();
  ASSERT_TRUE(wait_titles({"0|첫 장", "0|제목 없음"}));
  const auto& second = panel().outline()->items.at(1);
  ASSERT_TRUE(second.target.has_value());
  EXPECT_EQ(second.target->page, 1);
  if (auto* editor = panel().tree()->findChild<QLineEdit*>()) {
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(editor, &esc);
  }

  // 끌어 놓기: 둘째를 첫째 위에 → 하위로
  ASSERT_TRUE(panel().drop_ids({id_of(1)}, panel().index_of(id_of(0)), -1));
  ASSERT_TRUE(wait_titles({"0|첫 장", "1|제목 없음"}));

  // Delete 키로 하위 삭제
  panel().select_items({id_of(1)});
  panel().tree()->setFocus();
  QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
  QApplication::sendEvent(panel().tree(), &del);
  ASSERT_TRUE(wait_titles({"0|첫 장"}));

  window_.undo_action()->trigger();  // 삭제 취소
  ASSERT_TRUE(wait_titles({"0|첫 장", "1|제목 없음"}));
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("책갈피")));
  window_.undo_action()->trigger();  // 옮기기 취소
  ASSERT_TRUE(wait_titles({"0|첫 장", "0|제목 없음"}));
  EXPECT_TRUE(window_.isWindowModified());

  ASSERT_TRUE(window_.save_to(QString::fromStdString(onpdf::path_to_utf8(copy))));
  ASSERT_TRUE(spin_until([&] { return idle() && !window_.isWindowModified(); }));
  auto reopened = engine::DocumentHandle::open(worker_, copy).get();
  ASSERT_TRUE(reopened.has_value());
  auto outline = reopened->load_outline(engine::Priority::kNormal).get();
  ASSERT_TRUE(outline.has_value());
  ASSERT_EQ(outline->items.size(), 2u);
  EXPECT_EQ(outline->items[0].title, "첫 장");
  EXPECT_EQ(outline->items[1].target->page, 1);
}

// #264: 다른 편집이 도는 동안 확정한 이름은 버리지 않고 편집이 끝나면 적용한다
TEST_F(OutlineEditTest, RenameWhileBusyIsQueued) {
  open_copy("outline-edit.pdf");
  ASSERT_TRUE(spin_until([&] { return panel().editable() && idle(); }));
  add_action()->trigger();  // 워커에서 도는 동안
  ASSERT_FALSE(idle());
  emit panel().rename_requested(QStringLiteral("s3"), QStringLiteral("둘째 장"));
  ASSERT_TRUE(spin_until([&] {
    if (!idle() || panel().outline() == nullptr) return false;
    for (const auto& item : panel().outline()->items)
      if (item.title == "둘째 장") return true;
    return false;
  }));
}

// #264: 제목이 빈 항목의 이름 편집기는 "(제목 없음)" 이 아니라 빈 칸으로 시작한다
TEST_F(OutlineEditTest, UntitledEditorStartsEmpty) {
  open_copy("simple.pdf");
  ASSERT_TRUE(spin_until([&] { return panel().editable(); }));
  panel().findChild<QToolButton*>(QStringLiteral("outline_add"))->click();
  ASSERT_TRUE(type_title(QString()));  // 빈 제목으로 확정
  ASSERT_TRUE(wait_titles({"0|"}));
  const QModelIndex index = panel().index_of(id_of(0));
  ASSERT_TRUE(index.isValid());
  EXPECT_EQ(index.data().toString(), QStringLiteral("(제목 없음)"));
  panel().tree()->setCurrentIndex(index);
  panel().tree()->edit(index);
  QLineEdit* editor = nullptr;
  ASSERT_TRUE(spin_until([&] {
    editor = panel().tree()->findChild<QLineEdit*>();
    return editor != nullptr && editor->isVisible();
  }));
  EXPECT_TRUE(editor->text().isEmpty()) << editor->text().toStdString();
  QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(editor, &esc);
}

TEST_F(OutlineEditTest, BlockedDocumentDisablesEditingWithReason) {
  open_copy("signed-dummy.pdf");
  ASSERT_TRUE(spin_until([&] { return idle() && panel().outline() != nullptr; }));
  EXPECT_FALSE(panel().editable());
  EXPECT_FALSE(add_action()->isEnabled());
  auto* add = panel().findChild<QToolButton*>(QStringLiteral("outline_add"));
  ASSERT_NE(add, nullptr);
  EXPECT_FALSE(add->isEnabled());
  EXPECT_TRUE(add->toolTip().contains(QStringLiteral("서명")));
}

}  // namespace
}  // namespace onpdf::app

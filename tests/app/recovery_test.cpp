// 저장하지 않은 편집 복구 (#379): 편집 뒤 복구 파일, 비정상 종료 뒤 되살리기·버리기·나중에, 저장·
// 닫기·실행 취소로 지우기, 암호·리댁션 문서 제외, 목차·서명. 비정상 종료는 창을 닫지 않고 없애
// 흉내 낸다

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/outline_commands.h"
#include "onpdf/edit/redaction_commands.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "recovery_store.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

namespace onpdf::app {
namespace {

using namespace std::chrono_literals;
using onpdf::test::answer_message_box;
using onpdf::test::read_bytes;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

QString qpath(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

class RecoveryTest : public ::testing::Test {
 protected:
  RecoveryTest() : worker_(options()) { reset(); }
  ~RecoveryTest() override {
    window_.reset();
    reset();
  }
  static void reset() {
    Settings().reset_all();
    QDir(recovery::root()).removeRecursively();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  MainWindow& make_window() {
    window_.reset();  // 닫지 않고 없앤다 = 비정상 종료
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->set_recovery_delay(1ms);
    window_->show();
    return *window_;
  }
  bool shows(const std::filesystem::path& path) {
    return spin_until([&] {
      return window_->windowTitle().contains(qpath(path.filename())) &&
             window_->document_view()->has_document() && idle();
    });
  }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_->open_file(qpath(copy));
    EXPECT_TRUE(shows(copy));
    return copy;
  }
  bool idle() { return !window_->edit_controller()->busy() && !window_->saving(); }
  bool rotate() {
    window_->rotate_current_page(1);
    return spin_until([&] { return idle(); });
  }
  // 복구 파일이 다 쓰였다 (쓰는 창이 살아 있는 동안은 잠겨 있어 pending() 에는 안 나온다)
  static bool written() {
    return spin_until([] {
      for (const QFileInfo& dir :
           QDir(recovery::root()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (QFileInfo::exists(QDir(dir.absoluteFilePath()).filePath(QStringLiteral("info.ini"))))
          return true;
      }
      return false;
    });
  }
  static bool empty() {
    return QDir(recovery::root()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();
  }
  // 워커와 이벤트를 비울 만큼 돌린다 — "쓰지 않는다" 확인용
  static void settle() {
    const auto until = std::chrono::steady_clock::now() + 300ms;
    (void)spin_until([until] { return std::chrono::steady_clock::now() >= until; });
  }
  void answer(const char* button) {
    when_dialog("recovery_question", [button](QWidget* d) {
      d->findChild<QPushButton*>(QString::fromLatin1(button))->click();
    });
  }
  // 화면의 1쪽 높이 (100pt 단위 — 배율과 무관)
  double page0_height() {
    const DocumentView* view = window_->document_view();
    const QPointF a = view->page_point_to_viewport(0, {0, 0});
    const QPointF b = view->page_point_to_viewport(0, {100, 100});
    const QPointF next = view->page_point_to_viewport(1, {0, 0});
    return (next.y() - a.y()) / (b.y() - a.y());
  }

  onpdf::test::ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

TEST_F(RecoveryTest, RestoresEditsAfterCrash) {
  make_window();
  const auto copy = open_copy("simple.pdf");
  const auto before = read_bytes(copy);
  const double upright = page0_height();
  ASSERT_TRUE(rotate());
  const double rotated = page0_height();
  EXPECT_LT(rotated, upright * 0.85);
  ASSERT_TRUE(written());
  EXPECT_TRUE(recovery::pending().empty()) << "쓰는 중인 것은 다른 실행에 보이지 않는다";

  Settings().set_crash_notice(false);  // 안내를 꺼 두었어도 묻는다
  MainWindow& w = make_window();
  ASSERT_EQ(recovery::pending().size(), 1u);
  EXPECT_FALSE(recovery::pending().front().original_changed());
  answer("recovery_restore");
  EXPECT_FALSE(w.maybe_show_crash_notice(QString()));
  ASSERT_TRUE(shows(copy));
  EXPECT_TRUE(w.isWindowModified());
  EXPECT_NEAR(page0_height(), rotated, 0.1);
  EXPECT_EQ(read_bytes(copy), before) << "저장하기 전에는 원본 그대로";

  // 되살린 채 또 죽어도 남아 있다
  MainWindow& again = make_window();
  answer("recovery_restore");
  EXPECT_FALSE(again.maybe_show_crash_notice(QString()));
  ASSERT_TRUE(shows(copy));

  // 저장하면 원래 파일에 쓰이고 복구 파일은 사라진다
  ASSERT_TRUE(again.save_to(qpath(copy)));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_FALSE(again.isWindowModified());
  EXPECT_TRUE(empty());
  const auto saved = engine::DocumentHandle::open(worker_, copy).get();
  ASSERT_TRUE(saved.has_value());
  EXPECT_DOUBLE_EQ(saved->info().page_sizes[0].width, 792.0);
}

TEST_F(RecoveryTest, DiscardAndNotNow) {
  make_window();
  const auto copy = open_copy("simple.pdf");
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());

  MainWindow& later = make_window();
  answer("recovery_later");
  Settings().clear_session_marker();  // 충돌 안내는 crash_report_test 가 본다
  EXPECT_TRUE(later.maybe_show_crash_notice(QString()));
  EXPECT_EQ(recovery::pending().size(), 1u);

  // 그 사이 원본이 바뀌면 묻는 창이 알린다
  std::filesystem::copy_file(testdata("mixed-sizes.pdf"), copy,
                             std::filesystem::copy_options::overwrite_existing);
  EXPECT_TRUE(recovery::pending().front().original_changed());
  Settings().clear_session_marker();
  QString note;
  when_dialog("recovery_question", [&note](QWidget* d) {
    note = qobject_cast<QMessageBox*>(d)->informativeText();
    d->findChild<QPushButton*>(QStringLiteral("recovery_discard"))->click();
  });
  EXPECT_TRUE(make_window().maybe_show_crash_notice(QString()));
  EXPECT_TRUE(note.contains(QStringLiteral("\n\n"))) << note.toStdString();
  EXPECT_TRUE(empty());
}

TEST_F(RecoveryTest, UndoSaveAndCloseRemoveTheFile) {
  MainWindow& w = make_window();
  open_copy("simple.pdf");
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());
  ASSERT_TRUE(w.edit_controller()->undo());  // 저장된 상태로 돌아왔다
  ASSERT_TRUE(spin_until([&] { return idle() && empty(); }));

  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());
  ASSERT_TRUE(w.save_to(qpath(dir_ / "other.pdf")));  // 다른 이름으로 저장해도
  ASSERT_TRUE(spin_until([&] { return idle() && empty(); }));

  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());
  bool asked = false;
  answer_message_box("save_changes_question", QMessageBox::DestructiveRole, &asked);  // 저장 안 함
  w.close();
  ASSERT_TRUE(spin_until([&] { return asked && !w.isVisible(); }));
  settle();
  EXPECT_TRUE(empty());
}

TEST_F(RecoveryTest, EncryptedAndRedactedDocumentsAreNotKept) {
  MainWindow& w = make_window();
  open_copy("encrypted-owner-only.pdf");
  w.edit_controller()->run(std::make_shared<edit::AddOutlineItemCommand>(
      engine::OutlineInsert{.title = "x", .target = {}}));
  (void)rotate();
  settle();
  EXPECT_TRUE(empty());

  make_window();
  open_copy("simple.pdf");
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());
  // 리댁션을 적용하면 그 전 내용이 담긴 복구 파일을 지우고, 취소해도 다시 쓰지 않는다
  EditController* edit = window_->edit_controller();
  ASSERT_TRUE(edit->run(std::make_shared<edit::ApplyRedactionsCommand>(
      std::vector<engine::RedactionMark>{{0, {10, 10, 100, 100}}}, engine::RedactionOptions{})));
  ASSERT_TRUE(spin_until([&] { return idle() && empty(); }));
  ASSERT_EQ(edit->undo_id(), "redact");
  ASSERT_TRUE(edit->undo());
  settle();
  EXPECT_TRUE(window_->isWindowModified());
  EXPECT_TRUE(empty());
}

TEST_F(RecoveryTest, KeepsOutlineEdits) {
  make_window();
  const auto copy = open_copy("outline-edit.pdf");
  engine::OutlineInsert spec;
  spec.title = "되살릴 책갈피";
  ASSERT_TRUE(window_->edit_controller()->run(
      std::make_shared<edit::AddOutlineItemCommand>(std::move(spec))));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(window_->isWindowModified());
  ASSERT_TRUE(written());
  window_.reset();
  ASSERT_EQ(recovery::pending().size(), 1u);
  QFile kept(recovery::pending().front().file);
  ASSERT_TRUE(kept.open(QIODevice::ReadOnly));
  const auto reopened =
      engine::DocumentHandle::open(worker_, onpdf::path_from_utf8(kept.fileName().toStdString()))
          .get();
  ASSERT_TRUE(reopened.has_value());
  const auto outline = reopened->load_outline().get();
  ASSERT_TRUE(outline.has_value());
  bool found = false;
  for (const auto& item : outline->items) found = found || item.title == "되살릴 책갈피";
  EXPECT_TRUE(found);
}

TEST_F(RecoveryTest, SignedDocumentKeepsItsOriginalBytes) {
  make_window();
  const auto copy = open_copy("signed-dummy.pdf");
  const auto before = read_bytes(copy);
  ASSERT_TRUE(rotate());
  ASSERT_TRUE(written());
  window_.reset();
  ASSERT_EQ(recovery::pending().size(), 1u);
  const auto kept =
      read_bytes(onpdf::path_from_utf8(recovery::pending().front().file.toUtf8().toStdString()));
  ASSERT_GT(kept.size(), before.size());
  EXPECT_TRUE(std::equal(before.begin(), before.end(), kept.begin())) << "증분: 서명이 유지된다";
}

}  // namespace
}  // namespace onpdf::app

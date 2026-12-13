// 병합·분할 (#37): 결과 열기, 암호 오류 안내, 입력=출력 거절, 분할 파일 생성·완료 창, 수정 문서
// 분할 전 저장 확인
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "compare_dialog.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "outline_panel.h"
#include "structure_options_dialog.h"
#include "ui_dispatcher.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEventLoop>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QTimer>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::answer_input_dialog;
using onpdf::test::answer_message_box;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

QString q(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

class MergeSplitTest : public ::testing::Test {
 protected:
  MergeSplitTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open_path(const std::filesystem::path& path) {
    const QString file = q(path.filename());
    window_.open_file(q(path));
    return spin_until([&] {
      return window_.windowTitle().contains(file) && window_.document_view()->has_document();
    });
  }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    EXPECT_TRUE(open_path(copy));
    return copy;
  }
  bool wait_job() {
    return spin_until([&] { return !window_.structure_job()->active(); });
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(MergeSplitTest, MergeOpensResultWithPrimaryOutline) {
  const auto out = dir_ / "merged.pdf";
  ASSERT_TRUE(window_.merge_files({{testdata("bookmarks.pdf"), ""},
                                   // 평문 결과에 암호 문서를 넣으려면 권한 암호 (#195)
                                   {testdata("encrypted-aes256.pdf"), "owner"},
                                   {testdata("korean-embedded.pdf"), ""}},
                                  q(out)));
  EXPECT_TRUE(window_.structure_job()->active());
  EXPECT_FALSE(window_.merge_action()->isEnabled()) << "작업 중에는 다시 시작하지 못한다";
  ASSERT_TRUE(wait_job());
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("merged.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(window_.document_view()->page_count(), 13);
  ASSERT_TRUE(spin_until([&] { return window_.outline_panel()->row_count() == 15; }))
      << "첫 문서의 목차가 유지된다";
  EXPECT_TRUE(window_.merge_action()->isEnabled());
  EXPECT_TRUE(std::filesystem::exists(out));
}

TEST_F(MergeSplitTest, MergeFailureIsExplainedAndLeavesNoFile) {
  const auto out = dir_ / "merged.pdf";
  // 틀린 암호 → 작업 결과로 돌아와 그 파일의 암호를 묻는다. 취소하면 병합이 끝나고 파일은 없다
  bool asked = false;
  when_dialog("merge_password", [&asked](QWidget* w) {
    auto* dialog = qobject_cast<QInputDialog*>(w);
    ASSERT_NE(dialog, nullptr);
    asked = true;
    EXPECT_TRUE(dialog->labelText().contains(QStringLiteral("encrypted-aes256.pdf")));
    dialog->reject();
  });
  ASSERT_TRUE(window_.merge_files(
      {{testdata("simple.pdf"), ""}, {testdata("encrypted-aes256.pdf"), "wrong"}}, q(out)));
  ASSERT_TRUE(spin_until([&] { return asked && !window_.structure_job()->active(); }));
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("취소")));
  EXPECT_FALSE(std::filesystem::exists(out));
  // 암호와 무관한 실패(손상 파일)는 안내 상자
  QString message;
  bool answered = false;
  answer_message_box("structure_failed", QMessageBox::AcceptRole, &answered, &message);
  ASSERT_TRUE(
      window_.merge_files({{testdata("simple.pdf"), ""}, {testdata("truncated.pdf"), ""}}, q(out)));
  ASSERT_TRUE(spin_until([&] { return answered && !window_.structure_job()->active(); }));
  EXPECT_TRUE(message.contains(QStringLiteral("truncated.pdf"))) << message.toStdString();
  EXPECT_FALSE(std::filesystem::exists(out));
  // 입력 = 출력은 시작조차 하지 않는다
  const auto copy = dir_ / "a.pdf";
  std::filesystem::copy_file(testdata("simple.pdf"), copy);
  EXPECT_FALSE(window_.merge_files({{copy, ""}}, q(copy)));
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("같습니다")));
  EXPECT_FALSE(window_.merge_files({}, q(out)));
}

TEST_F(MergeSplitTest, SplitWritesPiecesAndReports) {
  open_copy("bookmarks.pdf");
  const auto out_dir = dir_ / "pieces";
  std::filesystem::create_directory(out_dir);
  QString message;
  bool answered = false;
  answer_message_box("split_done", QMessageBox::AcceptRole, &answered, &message);
  ASSERT_TRUE(window_.split_document(3, q(out_dir)));
  ASSERT_TRUE(spin_until([&] { return answered && !window_.structure_job()->active(); }));
  EXPECT_TRUE(message.contains(QStringLiteral("4개"))) << message.toStdString();
  for (const char* name :
       {"bookmarks-1.pdf", "bookmarks-2.pdf", "bookmarks-3.pdf", "bookmarks-4.pdf"}) {
    EXPECT_TRUE(std::filesystem::exists(out_dir / name)) << name;
  }
  std::size_t n = 0;
  for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(out_dir)) ++n;
  EXPECT_EQ(n, 4u) << "임시 파일이 남지 않는다";
  EXPECT_EQ(window_.document_view()->page_count(), 10) << "현재 문서는 그대로";
  EXPECT_FALSE(window_.isWindowModified());
  EXPECT_FALSE(window_.split_document(0, q(out_dir)));
}

// 같은 폴더에 다시 나누면 덮어쓰기를 한 번 묻는다 (리뷰 W3). 취소하면 파일이 그대로다
TEST_F(MergeSplitTest, SplitAsksBeforeOverwriting) {
  open_copy("bookmarks.pdf");
  const auto out_dir = dir_ / "pieces";
  std::filesystem::create_directory(out_dir);
  bool done = false;
  answer_message_box("split_done", QMessageBox::AcceptRole, &done);
  ASSERT_TRUE(window_.split_document(5, q(out_dir)));
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  const auto first = out_dir / "bookmarks-1.pdf";
  const auto before = std::filesystem::last_write_time(first);
  bool asked = false;
  answer_message_box("split_overwrite", QMessageBox::RejectRole, &asked);
  EXPECT_FALSE(window_.split_document(5, q(out_dir)));
  EXPECT_TRUE(asked);
  EXPECT_FALSE(window_.structure_job()->active());
  EXPECT_EQ(std::filesystem::last_write_time(first), before);
  bool accepted = false;
  answer_message_box("split_overwrite", QMessageBox::AcceptRole, &accepted);
  bool done2 = false;
  answer_message_box("split_done", QMessageBox::AcceptRole, &done2);
  ASSERT_TRUE(window_.split_document(5, q(out_dir)));
  ASSERT_TRUE(spin_until([&] { return accepted && done2 && !window_.structure_job()->active(); }));
}

// 암호 문서가 첫 입력이어도 결과가 열린다(평문) (리뷰 C1). 평문으로 풀려면 권한 암호 (#195)
TEST_F(MergeSplitTest, MergeWithEncryptedFirstInputOpensPlainResult) {
  const auto out = dir_ / "plain.pdf";
  ASSERT_TRUE(window_.merge_files(
      {{testdata("encrypted-aes256.pdf"), "owner"}, {testdata("simple.pdf"), ""}}, q(out)));
  ASSERT_TRUE(wait_job());
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("plain.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(window_.document_view()->page_count(), 4);
}

// 암호 문서를 열어 둔 채 분할하면 세션의 암호로 읽는다 (리뷰 W2)
TEST_F(MergeSplitTest, SplitUsesSessionPasswordForEncryptedDocument) {
  const auto copy = dir_ / "locked.pdf";
  std::filesystem::copy_file(testdata("encrypted-aes256.pdf"), copy);
  window_.open_file(q(copy));
  // 암호 요청 → 세션에 직접 암호로 다시 연다 (대화상자 우회)
  ASSERT_TRUE(spin_until([&] { return !window_.document_view()->has_document() || true; }, 500));
  window_.session_open_for_test(q(copy), QStringLiteral("user"));
  ASSERT_TRUE(spin_until([&] {
    return window_.document_view()->has_document() &&
           window_.windowTitle().contains(QStringLiteral("locked.pdf"));
  }));
  const auto out_dir = dir_ / "locked-pieces";
  std::filesystem::create_directory(out_dir);
  // 열기 암호(user)로 연 암호 문서: 원본과 같은 보안으로만 나눌 수 있다 (#195, UI 기본값)
  bool done = false;
  answer_message_box("split_done", QMessageBox::AcceptRole, &done);
  ASSERT_TRUE(window_.split_document(1, q(out_dir), engine::OutputSecurity::copy({}, {})));
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  for (const char* name : {"locked-1.pdf", "locked-2.pdf"}) {
    EXPECT_FALSE(engine::QpdfTools::page_count(out_dir / name)) << name << ": 암호 없이 열림";
    EXPECT_TRUE(engine::QpdfTools::page_count(out_dir / name, "user")) << name;
  }
  // 평문으로 나누면 제한 우회 — 거절하고 파일을 만들지 않는다
  const auto plain_dir = dir_ / "plain-pieces";
  std::filesystem::create_directory(plain_dir);
  bool failed = false;
  QString text;
  answer_message_box("structure_failed", QMessageBox::AcceptRole, &failed, &text);
  ASSERT_TRUE(window_.split_document(1, q(plain_dir)));
  ASSERT_TRUE(spin_until([&] { return failed && !window_.structure_job()->active(); }));
  EXPECT_FALSE(std::filesystem::exists(plain_dir / "locked-1.pdf"));
}

// 분할 옵션 (#195): 평문 원본은 "암호 없음" 이 기본이고 "새 보안 설정…" 으로 모든 조각에 같은 암호
TEST_F(MergeSplitTest, SplitOptionsSetNewSecurity) {
  StructureOptionsDialog dialog(StructureOptionsDialog::Mode::kSplit, {11, false, true});
  auto* every = dialog.findChild<QSpinBox*>(QStringLiteral("split_every"));
  auto* security = dialog.findChild<QComboBox*>(QStringLiteral("output_security"));
  ASSERT_NE(every, nullptr);
  ASSERT_NE(security, nullptr);
  EXPECT_EQ(security->findData(static_cast<int>(StructureOptionsDialog::Choice::kKeep)), -1)
      << "평문 원본에는 원본과 같게가 없다";
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kPlain);
  every->setValue(5);
  bool asked = false;
  when_dialog("document_security", [&](QWidget* d) {
    asked = true;
    d->findChild<QCheckBox*>(QStringLiteral("open_required"))->setChecked(true);
    d->findChild<QLineEdit*>(QStringLiteral("user_password"))->setText(QStringLiteral("pw-1"));
    d->findChild<QLineEdit*>(QStringLiteral("user_confirm"))->setText(QStringLiteral("pw-1"));
    qobject_cast<QDialog*>(d)->accept();
  });
  const int set = security->findData(static_cast<int>(StructureOptionsDialog::Choice::kSet));
  security->setCurrentIndex(set);
  emit security->activated(set);  // 사용자가 고른 것처럼 — 문서 보안 대화상자가 뜬다
  ASSERT_TRUE(asked);
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kSet);
  EXPECT_EQ(dialog.security().user_password, "pw-1");

  const auto copy = open_copy("bookmarks.pdf");
  (void)copy;
  const auto out_dir = dir_ / "secured";
  std::filesystem::create_directory(out_dir);
  bool done = false;
  answer_message_box("split_done", QMessageBox::AcceptRole, &done);
  ASSERT_TRUE(window_.split_document(dialog.every(), q(out_dir),
                                     engine::OutputSecurity::set(dialog.security())));
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  const auto first = out_dir / "bookmarks-1.pdf";
  ASSERT_TRUE(std::filesystem::exists(first));
  EXPECT_FALSE(engine::QpdfTools::page_count(first)) << "새 열기 암호";
  auto pages = engine::QpdfTools::page_count(first, "pw-1");
  ASSERT_TRUE(pages);
  EXPECT_EQ(*pages, 5);
}

// 취소하면 이전 항목으로 돌아간다
TEST_F(MergeSplitTest, SplitOptionsCancelSecurityRestoresChoice) {
  StructureOptionsDialog dialog(StructureOptionsDialog::Mode::kSplit, {4, true, true});
  auto* security = dialog.findChild<QComboBox*>(QStringLiteral("output_security"));
  ASSERT_NE(security, nullptr);
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kKeep) << "암호 원본은 원본과 같게";
  when_dialog("document_security", [](QWidget* d) { qobject_cast<QDialog*>(d)->reject(); });
  const int set = security->findData(static_cast<int>(StructureOptionsDialog::Choice::kSet));
  security->setCurrentIndex(set);
  emit security->activated(set);
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kKeep);
}

// 소유자 권한 없이 연 암호 원본: 원본과 같게만 고를 수 있다
TEST_F(MergeSplitTest, SplitOptionsBlockRemovingSecurityWithoutOwner) {
  StructureOptionsDialog dialog(StructureOptionsDialog::Mode::kSplit, {2, true, false});
  auto* security = dialog.findChild<QComboBox*>(QStringLiteral("output_security"));
  ASSERT_NE(security, nullptr);
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kKeep);
  auto* model = qobject_cast<QStandardItemModel*>(security->model());
  ASSERT_NE(model, nullptr);
  for (int i = 0; i < security->count(); ++i) {
    const bool keep =
        security->itemData(i).toInt() == static_cast<int>(StructureOptionsDialog::Choice::kKeep);
    EXPECT_EQ(model->item(i)->isEnabled(), keep) << i;
  }
}

// 열기 암호로 연 암호 문서를 평문으로 합치면 거절 — 안내에 권한 암호
TEST_F(MergeSplitTest, MergeRefusesRemovingSecurityWithoutOwner) {
  const auto out = dir_ / "refused.pdf";
  bool failed = false;
  QString text;
  answer_message_box("structure_failed", QMessageBox::AcceptRole, &failed, &text);
  ASSERT_TRUE(window_.merge_files(
      {{testdata("simple.pdf"), ""}, {testdata("encrypted-aes256.pdf"), "user"}}, q(out)));
  ASSERT_TRUE(spin_until([&] { return failed && !window_.structure_job()->active(); }));
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_TRUE(text.contains(QStringLiteral("권한"))) << text.toStdString();
}

// 병합 옵션: 첫 파일과 같게가 기본 — 첫 파일이 암호 문서면 결과도 같은 암호
TEST_F(MergeSplitTest, MergeKeepsFirstFileSecurity) {
  StructureOptionsDialog dialog(StructureOptionsDialog::Mode::kMerge, {});
  EXPECT_EQ(dialog.findChild<QSpinBox*>(QStringLiteral("split_every")), nullptr);
  EXPECT_EQ(dialog.choice(), StructureOptionsDialog::Choice::kKeep);
  const auto out = dir_ / "kept.pdf";
  ASSERT_TRUE(window_.merge_files(
      {{testdata("encrypted-aes256.pdf"), "user"}, {testdata("simple.pdf"), ""}}, q(out),
      engine::OutputSecurity::copy({}, {})));
  ASSERT_TRUE(wait_job());
  EXPECT_FALSE(engine::QpdfTools::page_count(out)) << "첫 파일의 암호";
  auto pages = engine::QpdfTools::page_count(out, "user");
  ASSERT_TRUE(pages);
  EXPECT_EQ(*pages, 4);
}

// 암호 없는 입력으로 시작하면 작업 결과(kPasswordRequired)로 돌아와 묻고 다시 시도한다 — 메인
// 스레드는 파일을 읽지 않는다 (리뷰 I4)
TEST_F(MergeSplitTest, MergeAsksPasswordFromJobResultAndRetries) {
  const auto out = dir_ / "retry.pdf";
  bool asked = false;
  answer_input_dialog("merge_password", QStringLiteral("owner"), &asked);  // 평문 결과 (#195)
  ASSERT_TRUE(window_.merge_files(
      {{testdata("simple.pdf"), ""}, {testdata("encrypted-aes256.pdf"), ""}}, q(out)));
  ASSERT_TRUE(spin_until([&] { return asked; }));
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("retry.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(window_.document_view()->page_count(), 4);
}

// #204: 병합 입력 암호도 SASLprep 결과 → 원문 순. 전각으로 입력해도 한 번만 묻고 병합된다
TEST_F(MergeSplitTest, MergeAcceptsFullwidthPassword) {
  const auto out = dir_ / "fullwidth.pdf";
  int asked = 0;
  when_dialog("merge_password", [&asked](QWidget* w) {
    auto* dialog = qobject_cast<QInputDialog*>(w);
    ASSERT_NE(dialog, nullptr);
    ++asked;
    dialog->setTextValue(QStringLiteral("ｏｗｎｅｒ"));
    dialog->accept();
  });
  ASSERT_TRUE(window_.merge_files(
      {{testdata("simple.pdf"), ""}, {testdata("encrypted-aes256.pdf"), ""}}, q(out)));
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("fullwidth.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(asked, 1);
  EXPECT_EQ(window_.document_view()->page_count(), 4);
}

TEST_F(MergeSplitTest, SplitAsksToSaveModifiedDocumentFirst) {
  open_copy("simple.pdf");
  window_.rotate_current_page(1);
  ASSERT_TRUE(spin_until([&] { return !window_.edit_controller()->busy(); }));
  ASSERT_TRUE(window_.isWindowModified());
  bool asked = false;
  answer_message_box("save_changes_question", QMessageBox::RejectRole,
                     &asked);  // 취소 → 분할하지 않는다
  window_.split_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return asked; }));
  EXPECT_FALSE(window_.structure_job()->active());
  EXPECT_TRUE(window_.isWindowModified());
}

TEST_F(MergeSplitTest, SplitActionNeedsDocument) {
  EXPECT_FALSE(window_.split_action()->isEnabled());
  EXPECT_TRUE(window_.merge_action()->isEnabled());
  ASSERT_TRUE(open_path(testdata("simple.pdf")));
  EXPECT_TRUE(window_.split_action()->isEnabled());
}

// 쪽 추출 (#313): 고른 쪽(떨어진 쪽 포함)만 새 파일 하나로. 원본·현재 문서는 그대로
TEST_F(MergeSplitTest, ExtractPagesWritesSelectedPagesToNewFile) {
  const auto source = open_copy("bookmarks.pdf");
  ASSERT_TRUE(window_.extract_pages_action()->isEnabled());
  const auto out = dir_ / "picked.pdf";
  QString message;
  bool answered = false;
  answer_message_box("extract_done", QMessageBox::RejectRole, &answered, &message);
  ASSERT_TRUE(window_.extract_pages({4, 0, 1, 1}, q(out)));
  ASSERT_TRUE(spin_until([&] { return answered && !window_.structure_job()->active(); }));
  EXPECT_TRUE(message.contains(QStringLiteral("picked.pdf"))) << message.toStdString();
  auto count = engine::QpdfTools::page_count(out, "");
  ASSERT_TRUE(count.has_value());
  EXPECT_EQ(*count, 3);
  EXPECT_EQ(window_.document_view()->page_count(), 10) << "현재 문서는 그대로";
  EXPECT_FALSE(window_.isWindowModified());
  // 원본에 덮어쓰기, 빈 선택, 범위 밖 쪽은 시작하지 않는다
  EXPECT_FALSE(window_.extract_pages({0}, q(source)));
  EXPECT_FALSE(window_.extract_pages({}, q(dir_ / "none.pdf")));
  EXPECT_FALSE(window_.extract_pages({10}, q(dir_ / "none.pdf")));
  EXPECT_FALSE(std::filesystem::exists(dir_ / "none.pdf"));
  EXPECT_FALSE(window_.structure_job()->active());
}

// 원본 백업·되돌리기 (#315): 처음 덮어써 저장할 때 원래 파일을 백업하고, 되돌리면 그 파일이
// 돌아온다
TEST_F(MergeSplitTest, RevertToOriginalRestoresFileFromBeforeFirstSave) {
  const auto copy = open_copy("bookmarks.pdf");
  EXPECT_FALSE(window_.revert_action()->isEnabled()) << "백업이 없으면 꺼져 있다";
  EXPECT_FALSE(window_.revert_to_original());
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9; }));
  ASSERT_TRUE(window_.save_to(q(copy)));
  ASSERT_TRUE(spin_until([&] { return !window_.isWindowModified(); }));
  EXPECT_EQ(engine::QpdfTools::page_count(copy, "").value_or(0), 9);
  ASSERT_TRUE(spin_until([&] { return window_.revert_action()->isEnabled(); }));
  // 두 번째 저장은 백업을 바꾸지 않는다 — 되돌리면 처음 원본(10쪽)이다
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 8; }));
  ASSERT_TRUE(window_.save_to(q(copy)));
  ASSERT_TRUE(spin_until([&] {
    return !window_.isWindowModified() && engine::QpdfTools::page_count(copy, "").value_or(0) == 8;
  }));
  ASSERT_TRUE(spin_until([&] { return window_.revert_action()->isEnabled(); }));
  ASSERT_TRUE(window_.revert_to_original());
  EXPECT_EQ(engine::QpdfTools::page_count(copy, "").value_or(0), 10);
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 10; }));
  EXPECT_FALSE(window_.isWindowModified());
}

// 전후 비교 (#317): 원본(디스크 파일)과 편집 중인 문서의 같은 쪽을 나란히 렌더한다
TEST_F(MergeSplitTest, CompareShowsOriginalAndCurrentSideBySide) {
  open_copy("bookmarks.pdf");
  ASSERT_TRUE(spin_until([&] { return window_.compare_action()->isEnabled(); }));
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->page_count() == 9; }));
  QPointer<CompareDialog> dialog = window_.compare_with_original();
  ASSERT_NE(dialog, nullptr);
  ASSERT_TRUE(spin_until([&] { return dialog && dialog->ready(); }));
  EXPECT_EQ(dialog->before_page_count(), 10);
  EXPECT_EQ(dialog->after_page_count(), 9);
  EXPECT_EQ(dialog->page_count(), 10);
  ASSERT_FALSE(dialog->before_image().isNull());
  ASSERT_FALSE(dialog->after_image().isNull());
  EXPECT_NE(dialog->before_image(), dialog->after_image()) << "첫 쪽을 지웠으니 다르다";
  // 지금 문서에 없는 마지막 쪽: 원본만 보인다
  dialog->set_page(9);
  ASSERT_TRUE(spin_until([&] { return dialog->ready(); }));
  EXPECT_FALSE(dialog->before_image().isNull());
  EXPECT_TRUE(dialog->after_image().isNull());
  EXPECT_TRUE(window_.isWindowModified()) << "비교는 문서를 저장하지 않는다";
  dialog->close();
}

}  // namespace
}  // namespace onpdf::app

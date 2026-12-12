// 복구 저장 (#281): 손상 문서 열기 안내(repair_notice, 설정 게이트), 메뉴 → 사본 생성 → "사본
// 열기", 서명 경고, 소유자 없는 보안 변경 거절·원본 보안 복사, 바쁨·출력=원본 거절
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QMessageBox>
#include <QStatusBar>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::answer_message_box;
using onpdf::test::find_dialog;
using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString q(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

class RepairTest : public ::testing::Test {
 protected:
  RepairTest() : worker_(options()), window_(worker_, dispatcher_) {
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
  QAction* repair_action() { return window_.findChild<QAction*>(QStringLiteral("repair_action")); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

// 손상 문서를 열면 복구 안내가 뜨고, 복구는 깨끗한 사본을 만들며 "사본 열기" 로 그 사본을 연다
TEST_F(RepairTest, RepairCreatesCopyAndOffersOpen) {
  bool noticed = false;
  QString notice_text;
  answer_message_box("repair_notice", QMessageBox::RejectRole, &noticed, &notice_text);
  open_copy("bad-xref.pdf");
  ASSERT_TRUE(spin_until([&] { return noticed; }));
  EXPECT_TRUE(notice_text.contains(QStringLiteral("손상"))) << notice_text.toStdString();

  const auto out = dir_ / "fixed.pdf";
  QString message;
  bool done = false;
  answer_message_box("repair_done", QMessageBox::AcceptRole, &done, &message);  // 사본 열기
  ASSERT_TRUE(window_.repair_document(q(out)));
  EXPECT_TRUE(window_.structure_job()->active());
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  EXPECT_TRUE(message.contains(QStringLiteral("사본"))) << message.toStdString();
  ASSERT_TRUE(std::filesystem::exists(out));
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check) << check.error().message;
  EXPECT_TRUE(check->warnings.empty()) << "복구 사본은 경고까지 깨끗";
  // 사본이 열린다 (깨끗하므로 안내는 다시 뜨지 않는다)
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("fixed.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(window_.document_view()->page_count(), 2);
  pump_events(100);
  EXPECT_EQ(find_dialog("repair_notice"), nullptr);
}

// 안내는 설정으로 끌 수 있고(상태 표시줄 한 줄), 깨끗한 문서에는 뜨지 않는다
TEST_F(RepairTest, RepairNoticeIsGatedBySettingAndHealth) {
  window_.settings().set_repair_notice(false);
  open_copy("garbage-header.pdf");
  ASSERT_TRUE(spin_until(
      [&] { return window_.statusBar()->currentMessage().contains(QStringLiteral("손상")); }));
  EXPECT_EQ(find_dialog("repair_notice"), nullptr);
  // 깨끗한 문서: 켜도 안내 없음
  window_.settings().set_repair_notice(true);
  open_copy("simple.pdf");
  pump_events(200);
  EXPECT_EQ(find_dialog("repair_notice"), nullptr);
}

// 서명 문서는 복구 전에 경고한다 — 취소하면 아무것도 하지 않는다
TEST_F(RepairTest, RepairSignatureWarningBeforeDialog) {
  open_copy("signed-dummy.pdf");
  bool warned = false;
  QString text;
  answer_message_box("repair_signature_warning", QMessageBox::RejectRole, &warned, &text);
  QAction* action = repair_action();
  ASSERT_NE(action, nullptr);
  ASSERT_TRUE(action->isEnabled());
  action->trigger();
  ASSERT_TRUE(spin_until([&] { return warned; }));
  EXPECT_TRUE(text.contains(QStringLiteral("서명"))) << text.toStdString();
  EXPECT_FALSE(window_.structure_job()->active());
  pump_events(100);
  EXPECT_EQ(find_dialog("repair_options"), nullptr) << "취소하면 옵션 대화상자로 가지 않는다";
}

// 열기 암호로 연 암호 문서: 평문 사본은 제한 우회라 거절, 원본 보안 복사는 된다 (#185·#195 규칙)
TEST_F(RepairTest, RepairKeepsSecurityWithoutOwnerPassword) {
  const auto copy = dir_ / "locked.pdf";
  std::filesystem::copy_file(testdata("encrypted-aes256.pdf"), copy);
  window_.open_file(q(copy));
  ASSERT_TRUE(spin_until([&] { return !window_.document_view()->has_document() || true; }, 500));
  window_.session_open_for_test(q(copy), QStringLiteral("user"));
  ASSERT_TRUE(spin_until([&] {
    return window_.document_view()->has_document() &&
           window_.windowTitle().contains(QStringLiteral("locked.pdf"));
  }));
  const auto out = dir_ / "fixed.pdf";
  bool failed = false;
  QString text;
  answer_message_box("structure_failed", QMessageBox::AcceptRole, &failed, &text);
  ASSERT_TRUE(window_.repair_document(q(out)));  // 기본 평문 → kSecurityError
  ASSERT_TRUE(spin_until([&] { return failed && !window_.structure_job()->active(); }));
  EXPECT_TRUE(text.contains(QStringLiteral("권한"))) << text.toStdString();
  EXPECT_FALSE(std::filesystem::exists(out));
  // 원본과 같게(kCopy): 사본도 같은 암호, "현재 문서 유지" 를 고르면 창은 그대로
  bool done = false;
  answer_message_box("repair_done", QMessageBox::RejectRole, &done);
  ASSERT_TRUE(window_.repair_document(q(out), engine::OutputSecurity::copy({}, {})));
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  EXPECT_FALSE(engine::QpdfTools::page_count(out)) << "암호 없이 열리면 안 된다";
  EXPECT_TRUE(engine::QpdfTools::page_count(out, "user"));
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("locked.pdf"))) << "현재 문서 유지";
}

// 작업 중에는 다시 시작하지 못하고, 출력 = 원본은 시작조차 하지 않는다
TEST_F(RepairTest, RepairBusyAndSameOutputAreRejected) {
  bool noticed = false;
  answer_message_box("repair_notice", QMessageBox::RejectRole, &noticed);
  const auto copy = open_copy("bad-xref.pdf");
  ASSERT_TRUE(spin_until([&] { return noticed; }));
  EXPECT_FALSE(window_.repair_document(q(copy))) << "출력 = 원본 거절";
  EXPECT_TRUE(window_.statusBar()->currentMessage().contains(QStringLiteral("다른")));
  const auto out = dir_ / "fixed.pdf";
  bool done = false;
  answer_message_box("repair_done", QMessageBox::RejectRole, &done);
  ASSERT_TRUE(window_.repair_document(q(out)));
  QAction* action = repair_action();
  ASSERT_NE(action, nullptr);
  EXPECT_FALSE(action->isEnabled()) << "작업 중에는 비활성";
  EXPECT_FALSE(window_.repair_document(q(dir_ / "fixed2.pdf")));
  ASSERT_TRUE(spin_until([&] { return done && !window_.structure_job()->active(); }));
  EXPECT_TRUE(action->isEnabled());
  EXPECT_FALSE(window_.isWindowModified()) << "현재 문서는 그대로";
}

}  // namespace
}  // namespace onpdf::app

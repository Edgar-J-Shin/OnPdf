// 문서 보안 (#181): 대화상자 검증, 적용 → 수정 표시 → 저장 → 다시 열 때 암호, 서명 문서 안내,
// 소유자 권한 없는 제한 문서의 권한 암호 흐름
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "design/components.h"
#include "design/theme.h"
#include "dialog_helpers.h"
#include "document_security_dialog.h"
#include "document_view.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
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

template <class T>
T* child(QWidget* parent, const char* name) {
  return parent->findChild<T*>(QString::fromLatin1(name));
}

void fill(QWidget* dialog, const char* name, const QString& text) {
  child<QLineEdit>(dialog, name)->setText(text);
}

// 대화상자 입력: 열기 암호·권한 암호(비면 끔)·복사 허용
void fill_security(QWidget* dialog, const QString& open, const QString& owner, bool allow_copy) {
  child<QCheckBox>(dialog, "open_required")->setChecked(!open.isEmpty());
  fill(dialog, "user_password", open);
  fill(dialog, "user_confirm", open);
  child<QCheckBox>(dialog, "restrict")->setChecked(!owner.isEmpty());
  fill(dialog, "owner_password", owner);
  fill(dialog, "owner_confirm", owner);
  child<QCheckBox>(dialog, "allow_copy")->setChecked(allow_copy);
}

TEST(DocumentSecurityDialog, ValidatesPasswords) {
  DocumentSecurityDialog dialog({});
  EXPECT_TRUE(dialog.problem().isEmpty()) << "아무것도 켜지 않음 = 평문";
  EXPECT_FALSE(dialog.security().encrypted());
  fill_security(&dialog, QStringLiteral("abc"), QString(), true);
  fill(&dialog, "user_confirm", QStringLiteral("abd"));
  EXPECT_FALSE(dialog.problem().isEmpty()) << "확인 불일치";
  fill(&dialog, "user_confirm", QStringLiteral("abc"));
  EXPECT_TRUE(dialog.problem().isEmpty());
  child<QCheckBox>(&dialog, "restrict")->setChecked(true);
  EXPECT_FALSE(dialog.problem().isEmpty()) << "제한하는데 권한 암호 없음";
  fill(&dialog, "owner_password", QStringLiteral("abc"));
  fill(&dialog, "owner_confirm", QStringLiteral("abc"));
  EXPECT_FALSE(dialog.problem().isEmpty()) << "두 암호가 같음";
  fill(&dialog, "owner_password", QStringLiteral("own"));
  fill(&dialog, "owner_confirm", QStringLiteral("own"));
  child<QCheckBox>(&dialog, "allow_copy")->setChecked(false);
  auto* print = child<QComboBox>(&dialog, "print_permission");
  print->setCurrentIndex(print->findData(static_cast<int>(engine::PrintPermission::kNone)));
  EXPECT_TRUE(dialog.problem().isEmpty());
  const engine::DocumentSecurity s = dialog.security();
  EXPECT_EQ(s.user_password, "abc");
  EXPECT_EQ(s.owner_password, "own");
  EXPECT_FALSE(s.permissions.copy);
  EXPECT_EQ(s.permissions.print, engine::PrintPermission::kNone);
  // 확인을 누르면 오류를 보이고 닫히지 않는다
  fill(&dialog, "owner_confirm", QStringLiteral("x"));
  dialog.accept();
  EXPECT_EQ(dialog.result(), QDialog::Rejected);
  EXPECT_FALSE(child<QLabel>(&dialog, "security_error")->text().isEmpty());
}

// #191: PDFKit(macOS 미리보기·Safari)은 ASCII 가 아닌 열기 암호를 풀지 못한다 — 경고(막지 않음)
TEST(DocumentSecurityDialog, WarnsAboutNonAsciiPasswords) {
  DocumentSecurityDialog dialog({});
  auto* warning = child<QLabel>(&dialog, "security_ascii_warning");
  ASSERT_NE(warning, nullptr);
  EXPECT_TRUE(warning->isHidden());
  fill_security(&dialog, QStringLiteral("한글암호"), QString(), true);
  EXPECT_FALSE(warning->isHidden()) << "한글 열기 암호";
  EXPECT_TRUE(dialog.problem().isEmpty()) << "막지는 않는다";
  fill_security(&dialog, QStringLiteral("abc123"), QString(), true);
  EXPECT_TRUE(warning->isHidden()) << "ASCII";
  fill_security(&dialog, QStringLiteral("abc123"), QStringLiteral("권한"), true);
  EXPECT_FALSE(warning->isHidden()) << "한글 권한 암호";
  child<QCheckBox>(&dialog, "restrict")->setChecked(false);
  EXPECT_TRUE(warning->isHidden()) << "끈 쪽 암호는 보지 않는다";
  fill_security(&dialog, QStringLiteral("café"), QString(), true);
  EXPECT_FALSE(warning->isHidden()) << "라틴 확장 문자도";
}

// #197: 확인을 누르면 문제 칸이 디자인 시스템 오류 상태(critical_bg)로 강조되고, 고치면 풀린다
TEST(DocumentSecurityDialog, HighlightsTheInvalidField) {
  DocumentSecurityDialog dialog({});
  const QColor error = design::to_qcolor(design::current().colors.critical_bg);
  fill_security(&dialog, QStringLiteral("abc"), QString(), true);  // 칸이 켜진 뒤의 원래 색
  const QColor normal = child<QLineEdit>(&dialog, "user_confirm")->palette().color(QPalette::Base);
  fill(&dialog, "user_confirm", QStringLiteral("abd"));
  dialog.accept();
  auto* confirm = child<QLineEdit>(&dialog, "user_confirm");
  EXPECT_EQ(dialog.error_field(), confirm) << "확인 불일치 → 확인 칸";
  EXPECT_EQ(confirm->palette().color(QPalette::Base), error);
  EXPECT_FALSE(child<QLabel>(&dialog, "security_error")->isHidden());
  // 사용자가 고치기 시작하면 원래대로
  confirm->end(false);
  confirm->backspace();  // 사용자 편집과 같은 경로 (textEdited)
  EXPECT_EQ(dialog.error_field(), nullptr);
  EXPECT_EQ(confirm->palette().color(QPalette::Base), normal);
  EXPECT_TRUE(child<QLabel>(&dialog, "security_error")->isHidden());
  // 빈 권한 암호 → 권한 암호 칸, 같은 두 암호 → 권한 암호 칸
  fill_security(&dialog, QStringLiteral("abc"), QString(), true);
  child<QCheckBox>(&dialog, "restrict")->setChecked(true);
  dialog.accept();
  EXPECT_EQ(dialog.error_field(), child<QLineEdit>(&dialog, "owner_password"));
  fill_security(&dialog, QStringLiteral("same"), QStringLiteral("same"), true);
  dialog.accept();
  EXPECT_EQ(dialog.error_field(), child<QLineEdit>(&dialog, "owner_password"));
  EXPECT_EQ(dialog.result(), QDialog::Rejected) << "닫히지 않는다";
}

TEST(DocumentSecurityDialog, NormalizesKoreanPasswordToNfc) {
  DocumentSecurityDialog dialog({});
  const QString nfd = QStringLiteral("한글").normalized(QString::NormalizationForm_D);
  fill_security(&dialog, nfd, QString(), true);
  EXPECT_EQ(dialog.security().user_password, "한글") << "NFC";
}

// #204: 새 암호는 SASLprep 결과(전각 → ASCII 등). 금지 문자·양방향 위반은 그 칸에 안내
TEST(DocumentSecurityDialog, AppliesSaslprepAndRejectsProhibitedCharacters) {
  DocumentSecurityDialog dialog({});
  fill_security(&dialog, QStringLiteral("ＡＢＣ"), QStringLiteral("ﬁsh 1"), true);
  EXPECT_TRUE(dialog.problem().isEmpty());
  EXPECT_EQ(dialog.security().user_password, "ABC") << "전각";
  EXPECT_EQ(dialog.security().owner_password, "fish 1") << "합자·NBSP";
  // 제어 문자가 든 열기 암호 → 열기 암호 칸
  fill_security(&dialog, QStringLiteral("ab\u0001"), QStringLiteral("owner"), true);
  EXPECT_FALSE(dialog.problem().isEmpty());
  dialog.accept();
  EXPECT_EQ(dialog.error_field(), child<QLineEdit>(&dialog, "user_password"));
  EXPECT_EQ(dialog.result(), QDialog::Rejected);
  // RTL·LTR 이 섞인 권한 암호 → 권한 암호 칸
  fill_security(&dialog, QStringLiteral("abc"), QStringLiteral("שלום abc"), true);
  dialog.accept();
  EXPECT_EQ(dialog.error_field(), child<QLineEdit>(&dialog, "owner_password"));
  // 매핑으로 비는 암호(소프트 하이픈만) → 거절
  fill_security(&dialog, QStringLiteral("­"), QString(), true);
  EXPECT_FALSE(dialog.problem().isEmpty());
  // 길이는 SASLprep 결과 바이트로: 전각 64자는 UTF-8 192 바이트지만 ASCII 64 바이트가 된다
  fill_security(&dialog, QString(64, QChar(0xFF21)), QString(), true);
  EXPECT_TRUE(dialog.problem().isEmpty());
  EXPECT_EQ(dialog.security().user_password.size(), 64u);
}

class DocumentSecurityTest : public ::testing::Test {
 protected:
  DocumentSecurityTest() : worker_(options()), window_(worker_, dispatcher_) {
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
  std::filesystem::path copy_of(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    return copy;
  }
  const engine::DocumentInfo& info() const { return window_.session().info(); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(DocumentSecurityTest, ProtectSaveAndReopenAsksForPassword) {
  const auto path = copy_of("simple.pdf");
  ASSERT_TRUE(open_path(path));
  ASSERT_TRUE(window_.security_action()->isEnabled());
  EXPECT_FALSE(window_.isWindowModified());
  bool shown = false;
  when_dialog("document_security", [&](QWidget* w) {
    shown = true;
    fill_security(w, QStringLiteral("열기암호"), QStringLiteral("owner-pw"), false);
    qobject_cast<QDialog*>(w)->accept();
  });
  window_.security_action()->trigger();
  ASSERT_TRUE(shown);
  EXPECT_TRUE(window_.isWindowModified()) << "보안 변경은 저장 전까지 수정 상태";
  ASSERT_TRUE(window_.save_action()->isEnabled());
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.saving() && !window_.isWindowModified(); }));
  EXPECT_EQ(window_.session().password(), QStringLiteral("owner-pw"))
      << "세션 암호는 디스크 파일의 새 권한 암호";

  // 탭을 닫고 다시 열면 열기 암호를 묻는다
  window_.close_tab_action()->trigger();  // 같은 파일은 그 탭으로 가므로 먼저 닫는다 (#483)
  bool asked = false;
  answer_input_dialog("password_prompt", QStringLiteral("열기암호"), &asked);
  ASSERT_TRUE(open_path(path));
  EXPECT_TRUE(asked);
  EXPECT_TRUE(info().security.encrypted);
  EXPECT_EQ(info().security.revision, 6);
  EXPECT_TRUE(info().security.requires_open_password);
  EXPECT_FALSE(info().security.owner_access);
  EXPECT_FALSE(info().permissions.extract) << "복사 금지";
  EXPECT_FALSE(window_.isWindowModified()) << "새로 열면 보안 보류 상태가 없다";
}

TEST_F(DocumentSecurityTest, RemovePasswordFromOwnerOpenedDocument) {
  const auto path = copy_of("encrypted-aes256.pdf");
  bool asked = false;
  answer_input_dialog("password_prompt", QStringLiteral("owner"), &asked);
  ASSERT_TRUE(open_path(path));
  ASSERT_TRUE(asked);
  ASSERT_TRUE(info().security.owner_access);
  when_dialog("document_security", [](QWidget* w) {
    EXPECT_TRUE(child<QCheckBox>(w, "open_required")->isChecked()) << "지금 상태로 시작";
    fill_security(w, QString(), QString(), true);  // 둘 다 끔 = 암호 해제
    qobject_cast<QDialog*>(w)->accept();
  });
  window_.security_action()->trigger();
  ASSERT_TRUE(window_.isWindowModified());
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.saving() && !window_.isWindowModified(); }));
  window_.close_tab_action()->trigger();  // 같은 파일은 그 탭으로 가므로 먼저 닫는다 (#483)
  ASSERT_TRUE(open_path(path)) << "암호 없이 열린다";
  EXPECT_FALSE(info().security.encrypted);
}

// #185: 권한을 전부 허용했어도 권한 암호가 따로 있으면 열기 암호로 연 사용자에게는 권한 암호를
// 묻는다
TEST_F(DocumentSecurityTest, SeparateOwnerPasswordIsRequired) {
  const auto path = copy_of("simple.pdf");
  ASSERT_TRUE(open_path(path));
  when_dialog("document_security", [](QWidget* w) {
    fill_security(w, QStringLiteral("u-pw"), QStringLiteral("o-pw"), true);  // 권한은 전부 허용
    qobject_cast<QDialog*>(w)->accept();
  });
  window_.security_action()->trigger();
  window_.save_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return !window_.saving() && !window_.isWindowModified(); }));
  window_.close_tab_action()->trigger();  // 같은 파일은 그 탭으로 가므로 먼저 닫는다 (#483)
  answer_input_dialog("password_prompt", QStringLiteral("u-pw"));
  ASSERT_TRUE(open_path(path));
  EXPECT_TRUE(info().permissions.modify_contents);
  EXPECT_FALSE(info().security.owner_access);
  bool asked = false;
  answer_message_box("security_unlock_question", QMessageBox::RejectRole, &asked);
  window_.security_action()->trigger();
  EXPECT_TRUE(asked) << "권한 암호를 묻는다";
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(DocumentSecurityTest, SignedDocumentCannotChangeSecurity) {
  ASSERT_TRUE(open_path(copy_of("signed-dummy.pdf")));
  bool answered = false;
  answer_message_box("security_signed", QMessageBox::AcceptRole, &answered);
  window_.security_action()->trigger();
  EXPECT_TRUE(answered);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(DocumentSecurityTest, RestrictedDocumentAsksForPermissionsPassword) {
  ASSERT_TRUE(open_path(copy_of("encrypted-owner-only.pdf")));
  ASSERT_FALSE(info().security.owner_access);
  bool asked = false;
  bool entered = false;
  bool shown = false;
  answer_message_box("security_unlock_question", QMessageBox::AcceptRole, &asked);
  answer_input_dialog("print_unlock_password", QStringLiteral("owner"), &entered);
  when_dialog("document_security", [&](QWidget* w) {
    shown = true;
    qobject_cast<QDialog*>(w)->reject();
  });
  window_.security_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  EXPECT_TRUE(asked);
  EXPECT_TRUE(entered);
  EXPECT_TRUE(info().security.owner_access) << "권한 암호로 다시 열었다";
  EXPECT_FALSE(window_.isWindowModified()) << "취소하면 바뀌는 것 없음";
}

}  // namespace
}  // namespace onpdf::app

// 용량 줄인 사본 (#473): 사본 생성 → "사본 열기", 줄지 않음(파일 없음), 옵션 대화상자의 단계·권한,
// 서명 경고, 손실 단계 권한 거절, 취소·출력=원본 거절
#include "onpdf/core/engine/compress.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QMessageBox>
#include <QStandardItemModel>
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
using onpdf::test::when_dialog;

QString q(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

class CompressTest : public ::testing::Test {
 protected:
  CompressTest() : worker_(options()), window_(worker_, dispatcher_) {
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
  bool job_done() { return !window_.structure_job()->active(); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

// 사본이 작아지고, 완료 상자의 [사본 열기] 로 그 사본을 연다. 원본은 그대로
TEST_F(CompressTest, CreatesSmallerCopyAndOffersOpen) {
  const auto original = open_copy("compress-images.pdf");
  const auto before = std::filesystem::file_size(original);
  const auto out = dir_ / "작은 사본.pdf";
  bool done = false;
  QString message;
  answer_message_box("compress_done", QMessageBox::AcceptRole, &done, &message);
  ASSERT_TRUE(window_.compress_document(q(out), engine::CompressLevel::kBalanced));
  EXPECT_FALSE(window_.compress_action()->isEnabled()) << "작업 중에는 다시 시작하지 않는다";
  ASSERT_TRUE(spin_until([&] { return done && job_done(); }));
  EXPECT_TRUE(message.contains(QStringLiteral("작은"))) << message.toStdString();
  ASSERT_TRUE(std::filesystem::exists(out));
  EXPECT_LT(std::filesystem::file_size(out), before / 5);
  EXPECT_EQ(std::filesystem::file_size(original), before);
  ASSERT_TRUE(spin_until([&] {
    return window_.windowTitle().contains(QStringLiteral("작은 사본.pdf")) &&
           window_.document_view()->has_document();
  }));
  EXPECT_EQ(window_.document_view()->page_count(), 11);
}

// 더 줄일 것이 없으면 파일을 쓰지 않고 알린다
TEST_F(CompressTest, NothingToReduceWritesNoFile) {
  const auto once = dir_ / "once.pdf";
  engine::CompressOptions o;
  o.level = engine::CompressLevel::kSmall;
  auto made = engine::compress_file_safely({testdata("compress-images.pdf"), ""}, once, o);
  ASSERT_TRUE(made && made->saved);
  ASSERT_TRUE(open_path(once));
  const auto out = dir_ / "twice.pdf";
  bool nothing = false;
  QString message;
  answer_message_box("compress_nothing", QMessageBox::AcceptRole, &nothing, &message);
  ASSERT_TRUE(window_.compress_document(q(out), engine::CompressLevel::kSmall));
  ASSERT_TRUE(spin_until([&] { return nothing && job_done(); }));
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_FALSE(message.isEmpty());
  pump_events(50);
  EXPECT_EQ(find_dialog("compress_done"), nullptr);
}

// 메뉴 → 옵션 대화상자: 단계는 설정의 마지막 값에서 시작한다
TEST_F(CompressTest, OptionsDialogStartsAtSavedLevel) {
  window_.settings().set_compress_level(engine::CompressLevel::kSmall);
  open_copy("compress-images.pdf");
  bool seen = false;
  int level = -1;
  int enabled_items = 0;
  when_dialog("compress_options", [&](QWidget* w) {
    auto* combo = w->findChild<QComboBox*>(QStringLiteral("compress_level"));
    if (combo != nullptr) {
      level = combo->currentData().toInt();
      auto* model = qobject_cast<QStandardItemModel*>(combo->model());
      for (int i = 0; model != nullptr && i < combo->count(); ++i)
        enabled_items += model->item(i)->isEnabled() ? 1 : 0;
    }
    seen = w->findChild<QLabel*>(QStringLiteral("compress_level_note")) != nullptr;
    qobject_cast<QDialog*>(w)->reject();
  });
  ASSERT_TRUE(window_.compress_action()->isEnabled());
  window_.compress_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return seen; }));
  EXPECT_EQ(level, static_cast<int>(engine::CompressLevel::kSmall));
  EXPECT_EQ(enabled_items, 3);
  EXPECT_FALSE(window_.structure_job()->active()) << "취소하면 시작하지 않는다";
}

// 수정 금지 문서(권한 암호 없이 연): 대화상자는 무손실만, 엔진도 손실 단계를 거절한다
TEST_F(CompressTest, LossyLevelsNeedModifyPermission) {
  open_copy("perm-assemble-only.pdf");
  bool seen = false;
  int level = -1;
  int enabled_items = 0;
  when_dialog("compress_options", [&](QWidget* w) {
    auto* combo = w->findChild<QComboBox*>(QStringLiteral("compress_level"));
    if (combo != nullptr) {
      level = combo->currentData().toInt();
      auto* model = qobject_cast<QStandardItemModel*>(combo->model());
      for (int i = 0; model != nullptr && i < combo->count(); ++i)
        enabled_items += model->item(i)->isEnabled() ? 1 : 0;
    }
    seen = true;
    qobject_cast<QDialog*>(w)->reject();
  });
  window_.compress_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return seen; }));
  EXPECT_EQ(level, static_cast<int>(engine::CompressLevel::kLossless));
  EXPECT_EQ(enabled_items, 1);

  const auto out = dir_ / "lossy.pdf";
  bool failed = false;
  QString text;
  answer_message_box("structure_failed", QMessageBox::AcceptRole, &failed, &text);
  ASSERT_TRUE(window_.compress_document(q(out), engine::CompressLevel::kBalanced,
                                        engine::OutputSecurity::copy({}, {})));
  ASSERT_TRUE(spin_until([&] { return failed && job_done(); }));
  EXPECT_TRUE(text.contains(QStringLiteral("무손실"))) << text.toStdString();
  EXPECT_TRUE(text.contains(QStringLiteral("원본"))) << "원본 불변을 함께 알린다";
  EXPECT_FALSE(std::filesystem::exists(out));
}

// 서명 문서는 옵션 전에 경고한다 — 취소하면 아무것도 하지 않는다
TEST_F(CompressTest, SignatureWarningBeforeDialog) {
  open_copy("signed-dummy.pdf");
  bool warned = false;
  QString text;
  answer_message_box("compress_signature_warning", QMessageBox::RejectRole, &warned, &text);
  window_.compress_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return warned; }));
  EXPECT_TRUE(text.contains(QStringLiteral("서명"))) << text.toStdString();
  pump_events(100);
  EXPECT_EQ(find_dialog("compress_options"), nullptr);
  EXPECT_FALSE(window_.structure_job()->active());
}

// 진행 창의 취소: 작업 스레드가 그림 사이에서 멈추고 파일을 쓰지 않는다
TEST_F(CompressTest, CancelWritesNoFile) {
  open_copy("compress-images.pdf");
  window_.set_compress_cancel_for_testing([] { return true; });
  const auto out = dir_ / "out.pdf";
  ASSERT_TRUE(window_.compress_document(q(out), engine::CompressLevel::kBalanced));
  window_.structure_job()->cancel();  // 진행 창의 [취소] 와 같다
  ASSERT_TRUE(spin_until([&] { return job_done(); }));
  pump_events(50);
  EXPECT_FALSE(std::filesystem::exists(out));
  EXPECT_EQ(find_dialog("compress_done"), nullptr);
  EXPECT_EQ(find_dialog("structure_failed"), nullptr);
}

TEST_F(CompressTest, OutputMustDifferFromOriginal) {
  const auto original = open_copy("compress-images.pdf");
  EXPECT_FALSE(window_.compress_document(q(original), engine::CompressLevel::kBalanced));
  EXPECT_FALSE(window_.structure_job()->active());
}

}  // namespace
}  // namespace onpdf::app

// 쪽 꾸밈 앱 흐름 (#260): 대화상자 → 쪽 번호·워터마크 적용 → 실행 취소 → 다시 적용 → 다시 열면
// 설정이 채워짐 → 모두 지우기, 권한 없는 문서의 메뉴
#include "onpdf/edit/page_decorations.h"

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "page_decorations_dialog.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QCheckBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class PageDecorationsTest : public ::testing::Test {
 protected:
  PageDecorationsTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] { return window_.document_view()->has_document(); }));
    // 테스트는 저장소 서브셋 글꼴을 쓴다 (번들 글꼴 없이도 돈다)
    ASSERT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
  }
  QAction* action() {
    return window_.findChild<QAction*>(QStringLiteral("page_decorations_action"));
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  std::optional<edit::PageDecorationSpec> current_spec() {
    auto info = window_.session().handle().load_page_decorations().get();
    if (!info || info->config.empty()) return std::nullopt;
    auto spec = edit::parse_decorations(info->config);
    if (!spec) return std::nullopt;
    return *spec;
  }
  int decorated_pages() {
    auto info = window_.session().handle().load_page_decorations().get();
    return info ? info->pages : -1;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(PageDecorationsTest, ApplyUndoReopenAndClear) {
  open_copy("deco-pages.pdf");
  ASSERT_TRUE(spin_until([&] { return action()->isEnabled(); }));
  bool seen = false;
  when_dialog("page_decorations", [&](QWidget* dialog) {
    seen = true;
    dialog->findChild<QCheckBox*>(QStringLiteral("page_decorations_number"))->setChecked(true);
    dialog->findChild<QPlainTextEdit*>(QStringLiteral("page_decorations_watermark"))
        ->setPlainText(QStringLiteral("DRAFT"));
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_apply"));
    ASSERT_TRUE(apply->isEnabled());
    apply->click();
  });
  action()->trigger();
  // 대화상자가 닫힌 뒤 Command 가 실행 취소 스택에 올라갈 때까지 (워커의 꾸밈 수만 보면 메인
  // 스레드가 결과를 받기 전이라 실행 취소가 아무것도 하지 않는다 — CI 에서 실패)
  ASSERT_TRUE(spin_until([&] { return seen && idle() && window_.undo_action()->isEnabled(); }));
  ASSERT_GT(decorated_pages(), 0);
  EXPECT_TRUE(window_.isWindowModified());
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("쪽 꾸밈")));

  window_.undo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && decorated_pages() == 0; }));
  ASSERT_TRUE(spin_until([&] { return window_.redo_action()->isEnabled(); }));
  window_.redo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && decorated_pages() > 0; }));
  ASSERT_TRUE(spin_until([&] { return window_.undo_action()->isEnabled(); }));

  // 다시 열면 설정이 채워져 있고 [모두 지우기]가 있다
  bool cleared = false;
  when_dialog("page_decorations", [&](QWidget* dialog) {
    EXPECT_TRUE(
        dialog->findChild<QCheckBox*>(QStringLiteral("page_decorations_number"))->isChecked());
    EXPECT_EQ(dialog->findChild<QPlainTextEdit*>(QStringLiteral("page_decorations_watermark"))
                  ->toPlainText(),
              QStringLiteral("DRAFT"));
    auto* clear = dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_clear"));
    ASSERT_NE(clear, nullptr);
    cleared = true;
    clear->click();
  });
  action()->trigger();
  ASSERT_TRUE(spin_until([&] { return cleared && idle(); }));
  ASSERT_TRUE(spin_until([&] { return decorated_pages() == 0; }));
}

// #264: 쪽 번호가 든 꾸밈이 있는 문서에서 쪽을 지우면 번호가 어긋났다고 알린다
TEST_F(PageDecorationsTest, StructuralEditWarnsAboutNumbers) {
  open_copy("deco-pages.pdf");
  ASSERT_TRUE(spin_until([&] { return action()->isEnabled(); }));
  when_dialog("page_decorations", [&](QWidget* dialog) {
    dialog->findChild<QCheckBox*>(QStringLiteral("page_decorations_number"))->setChecked(true);
    dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_apply"))->click();
  });
  action()->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && window_.undo_action()->isEnabled(); }));
  ASSERT_TRUE(window_.delete_pages({0}));
  ASSERT_TRUE(spin_until([&] {
    return idle() && window_.statusBar()->currentMessage().contains(QStringLiteral("쪽 번호"));
  })) << window_.statusBar()->currentMessage().toStdString();
}

// #268: 이미지 워터마크 — 고른 이미지로 적용, 다시 열면 문서 안 이미지가 채워지고 글만 바꿔
// 적용해도 이미지가 남는다 (원본 파일 없이)
TEST_F(PageDecorationsTest, ImageWatermarkAppliesAndSurvivesTextChange) {
  open_copy("deco-pages.pdf");
  ASSERT_TRUE(spin_until([&] { return action()->isEnabled(); }));
  QImage logo(80, 50, QImage::Format_ARGB32);
  logo.fill(Qt::transparent);
  {
    QPainter painter(&logo);
    painter.setBrush(Qt::red);
    painter.setPen(Qt::NoPen);
    painter.drawEllipse(logo.rect());
  }
  const auto png = dir_ / "logo.png";
  const QString png_path = QString::fromStdString(onpdf::path_to_utf8(png));
  ASSERT_TRUE(logo.save(png_path));

  bool seen = false;
  when_dialog("page_decorations", [&](QWidget* widget) {
    auto* dialog = qobject_cast<PageDecorationsDialog*>(widget);
    ASSERT_NE(dialog, nullptr);
    ASSERT_TRUE(dialog->set_image_file(png_path));
    dialog->findChild<QSpinBox*>(QStringLiteral("page_decorations_image_opacity"))->setValue(40);
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_apply"));
    ASSERT_TRUE(apply->isEnabled());
    seen = true;
    apply->click();
  });
  action()->trigger();
  ASSERT_TRUE(spin_until([&] { return seen && idle() && window_.undo_action()->isEnabled(); }));
  auto spec = current_spec();
  ASSERT_TRUE(spec && spec->image);
  EXPECT_EQ(spec->image->opacity, 40);
  EXPECT_EQ(spec->image->width_px, 80);
  const std::string fingerprint = spec->image->fingerprint;

  // 다시 열기: 문서 안 이미지가 채워져 있다. 글 워터마크만 더해 적용 — 이미지 원본 없이 유지
  bool reopened = false;
  when_dialog("page_decorations", [&](QWidget* widget) {
    auto* dialog = qobject_cast<PageDecorationsDialog*>(widget);
    ASSERT_NE(dialog, nullptr);
    EXPECT_TRUE(dialog->spec().image.has_value());
    dialog->findChild<QPlainTextEdit*>(QStringLiteral("page_decorations_watermark"))
        ->setPlainText(QStringLiteral("DRAFT"));
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_apply"));
    ASSERT_TRUE(apply->isEnabled());
    reopened = true;
    apply->click();
  });
  action()->trigger();
  ASSERT_TRUE(spin_until([&] {
    if (!reopened || !idle()) return false;
    auto now = current_spec();
    return now && now->watermark == "DRAFT";
  }));
  spec = current_spec();
  ASSERT_TRUE(spec && spec->image);
  EXPECT_EQ(spec->image->fingerprint, fingerprint);
}

TEST_F(PageDecorationsTest, InvalidRangeDisablesApply) {
  open_copy("deco-pages.pdf");
  ASSERT_TRUE(spin_until([&] { return action()->isEnabled(); }));
  bool checked = false;
  when_dialog("page_decorations", [&](QWidget* dialog) {
    dialog->findChild<QCheckBox*>(QStringLiteral("page_decorations_number"))->setChecked(true);
    dialog->findChild<QLineEdit*>(QStringLiteral("page_decorations_ranges"))
        ->setText(QStringLiteral("9-12"));
    EXPECT_FALSE(
        dialog->findChild<QPushButton*>(QStringLiteral("page_decorations_apply"))->isEnabled());
    EXPECT_TRUE(
        dialog->findChild<QLabel*>(QStringLiteral("page_decorations_problem"))->isVisible());
    checked = true;
    static_cast<QDialog*>(dialog)->reject();
  });
  action()->trigger();
  ASSERT_TRUE(spin_until([&] { return checked; }));
}

TEST_F(PageDecorationsTest, NoContentPermissionDisablesMenu) {
  open_copy("perm-assemble-only.pdf");
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_FALSE(action()->isEnabled());
  EXPECT_FALSE(action()->statusTip().isEmpty());
}

}  // namespace
}  // namespace onpdf::app

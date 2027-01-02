// 쪽을 PNG·JPEG 로 내보내기 (#385): 크기·이름 계산, 대화상자, 저장하지 않은 편집·주석 포함, 권한,
// 취소, 쓰기 실패
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "page_image_dialog.h"
#include "page_image_job.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::answer_message_box;
using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

QString q(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p));
}

TEST(PageImageSizeTest, FollowsResolutionUntilTheLimit) {
  const PageImageSize letter = page_image_size({612, 792}, 300);
  EXPECT_EQ(letter.width, 2550);
  EXPECT_EQ(letter.height, 3300);
  EXPECT_FALSE(letter.reduced);
  const PageImageSize a0 = page_image_size({2384, 3370}, 600);
  EXPECT_TRUE(a0.reduced);
  EXPECT_LE(static_cast<double>(a0.width) * a0.height, kMaxPageImagePixels * 1.001);
  EXPECT_NEAR(static_cast<double>(a0.width) / a0.height, 2384.0 / 3370.0, 0.001);
  const PageImageSize strip = page_image_size({10, 14400}, 600);  // JPEG 한 변의 한계
  EXPECT_TRUE(strip.reduced);
  EXPECT_LE(strip.height, 65500);
}

TEST(PageImageNameTest, PadsPageNumberToPageCount) {
  EXPECT_EQ(page_image_name(QStringLiteral("도면 100%1"), 6, 120, PageImageFormat::kPng),
            QStringLiteral("도면 100%1-p007.png"));
  EXPECT_EQ(page_image_name(QStringLiteral("a"), 0, 9, PageImageFormat::kJpeg),
            QStringLiteral("a-p1.jpg"));
}

TEST(PageImageDialogTest, ChoosesPagesAndShowsPixels) {
  PageImageDialog dialog({{{612, 792}, {792, 612}, {612, 792}, {612, 792}}, 1, {0, 1, 3}, true},
                         {PageImageFormat::kJpeg, 72});
  auto* ranges = dialog.findChild<QLineEdit*>(QStringLiteral("page_image_ranges"));
  auto* summary = dialog.findChild<QLabel*>(QStringLiteral("page_image_summary"));
  auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
  // 썸네일에서 고른 쪽이 범위로 들어온다
  EXPECT_EQ(ranges->text(), QStringLiteral("1-2, 4"));
  EXPECT_EQ(dialog.pages(), (std::vector<int>{0, 1, 3}));
  EXPECT_EQ(dialog.options(), (PageImageOptions{PageImageFormat::kJpeg, 72}));
  EXPECT_NE(dialog.findChild<QLabel*>(QStringLiteral("page_image_redaction_notice")), nullptr);
  ranges->setText(QStringLiteral("9"));
  EXPECT_FALSE(ok->isEnabled());
  ranges->setText(QStringLiteral("1-3, 2"));  // 겹쳐도 한 번씩
  EXPECT_TRUE(ok->isEnabled());
  EXPECT_EQ(dialog.pages(), (std::vector<int>{0, 1, 2}));
  dialog.findChild<QRadioButton*>(QStringLiteral("page_image_current"))->setChecked(true);
  EXPECT_EQ(dialog.pages(), std::vector<int>{1});
  EXPECT_TRUE(summary->text().contains(QStringLiteral("792"))) << summary->text().toStdString();
  dialog.findChild<QRadioButton*>(QStringLiteral("page_image_all"))->setChecked(true);
  EXPECT_EQ(dialog.pages().size(), 4U);
}

class PageImageTest : public ::testing::Test {
 protected:
  PageImageTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool open(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(q(copy));
    return spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) &&
             window_.document_view()->has_document() && window_.export_pages_action()->isEnabled();
    });
  }
  bool wait_done() {
    return spin_until([&] { return window_.page_image_job() == nullptr; });
  }
  QString out(const char* name) { return q(dir_ / name); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(PageImageTest, WritesOneFilePerPageWithResolution) {
  EXPECT_FALSE(window_.export_pages_action()->isEnabled());
  ASSERT_TRUE(open("mixed-sizes.pdf"));
  bool answered = false;
  QString text;
  answer_message_box("page_images_done", QMessageBox::AcceptRole, &answered, &text);
  ASSERT_TRUE(window_.export_page_images({0, 1}, {PageImageFormat::kPng, 150},
                                         {out("a.png"), out("b.png")}));
  // 내보내는 동안은 쪽을 바꿀 수 없다
  EXPECT_FALSE(window_.export_pages_action()->isEnabled());
  EXPECT_FALSE(window_.rotate_pages({0}, 1));
  ASSERT_TRUE(wait_done());
  ASSERT_TRUE(spin_until([&] { return answered; }));
  EXPECT_TRUE(window_.export_pages_action()->isEnabled());
  const auto sizes = window_.session().handle().info().page_sizes;
  for (int i : {0, 1}) {
    const QImage image(out(i == 0 ? "a.png" : "b.png"));
    ASSERT_FALSE(image.isNull());
    const auto& size = sizes[static_cast<std::size_t>(i)];
    EXPECT_EQ(image.width(), std::lround(size.width * 150 / 72));
    EXPECT_EQ(image.height(), std::lround(size.height * 150 / 72));
    EXPECT_NEAR(image.dotsPerMeterX() * 0.0254, 150, 0.1);
  }
}

// 16MP 를 넘는 쪽은 띠로 나눠 그린다: 한 번에 그린 것과 같아야 한다
TEST_F(PageImageTest, BandsJoinWithoutSeams) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(window_.export_page_images({0}, {PageImageFormat::kPng, 600}, {out("big.png")}));
  ASSERT_TRUE(wait_done());
  const QImage image = QImage(out("big.png")).convertToFormat(QImage::Format_RGB32);
  ASSERT_EQ(image.width(), 5100);
  ASSERT_EQ(image.height(), 6600);
  engine::RenderOptions render;
  render.scale = 600.0F / 72.0F;
  // 렌더 자식의 공유 메모리는 이만한 그림을 한 번에 담지 못한다: 워커에서 바로 그려 비교한다
  auto document = engine::DocumentHandle::open(worker_, testdata("simple.pdf")).get();
  ASSERT_TRUE(document.has_value());
  auto whole = document->render_page(0, render).get();
  ASSERT_TRUE(whole.has_value()) << whole.error().message;
  ASSERT_EQ(whole->width, image.width());
  ASSERT_EQ(whole->height, image.height());
  std::int64_t different = 0;
  for (int y = 0; y < image.height(); ++y) {
    const auto* a = image.constScanLine(y);
    const auto* b = whole->row(y);
    for (int x = 0; x < image.width(); ++x)
      if (std::abs(int{a[x * 4]} - int{b[x * 4]}) > 16) ++different;
  }
  EXPECT_LT(static_cast<double>(different), 0.001 * image.width() * image.height());
}

TEST_F(PageImageTest, JpegHasUnsavedEdits) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(window_.rotate_pages({0}, 1));  // 저장하지 않은 편집
  ASSERT_TRUE(spin_until([&] {
    return window_.edit_controller()->is_modified() && window_.export_pages_action()->isEnabled();
  }));
  ASSERT_TRUE(window_.export_page_images({0}, {PageImageFormat::kJpeg, 72}, {out("turned.jpg")}));
  ASSERT_TRUE(wait_done());
  QImageReader reader(out("turned.jpg"));
  EXPECT_EQ(reader.format(), QByteArray("jpeg"));
  const QImage image = reader.read();
  EXPECT_EQ(image.width(), 792);
  EXPECT_EQ(image.height(), 612);
}

TEST_F(PageImageTest, CancelStopsAndKeepsFinishedFiles) {
  ASSERT_TRUE(open("large-1000.pdf"));
  std::vector<int> pages;
  QStringList paths;
  for (int i = 0; i < 300; ++i) {
    pages.push_back(i);
    paths << out(("p" + std::to_string(i) + ".png").c_str());
  }
  ASSERT_TRUE(window_.export_page_images(pages, {PageImageFormat::kPng, 72}, paths));
  ASSERT_TRUE(spin_until([&] { return QFileInfo::exists(paths[0]); }));
  window_.close();
  EXPECT_TRUE(window_.isVisible());  // 내보내는 동안은 닫히지 않는다
  window_.findChild<QProgressDialog*>(QStringLiteral("page_images_progress"))
      ->findChild<QPushButton*>()
      ->click();
  ASSERT_TRUE(wait_done());
  EXPECT_TRUE(QFileInfo::exists(paths.front()));
  EXPECT_FALSE(QFileInfo::exists(paths.back()));
  EXPECT_TRUE(window_.export_pages_action()->isEnabled());
}

// 내보내는 중 다른 문서는 새 탭에 열리고 (묻지 않는다), 내보내는 탭을 닫을 때 묻는다 (#483):
// 계속하기면 닫지 않고, 취소를 고르면 내보내기를 멈추고 닫는다
TEST_F(PageImageTest, OpeningAnotherDocumentAsksFirst) {
  ASSERT_TRUE(open("large-1000.pdf"));
  std::vector<int> pages;
  QStringList paths;
  for (int i = 0; i < 1000; ++i) {
    pages.push_back(i);
    paths << out(("p" + std::to_string(i) + ".png").c_str());
  }
  ASSERT_TRUE(window_.export_page_images(pages, {PageImageFormat::kPng, 72}, paths));
  const PageImageJob* job = window_.page_image_job();
  ASSERT_NE(job, nullptr);
  ASSERT_TRUE(open("simple.pdf"));  // 묻는다면 모달이 열기를 막아 시간 초과
  EXPECT_EQ(window_.page_image_job(), nullptr);  // 새 탭은 내보내지 않는다
  EXPECT_TRUE(job->active());
  window_.findChild<QAction*>(QStringLiteral("prev_tab"))->trigger();
  ASSERT_EQ(window_.page_image_job(), job);

  bool kept = false;
  answer_message_box("page_images_busy_question", QMessageBox::RejectRole, &kept);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(kept);
  ASSERT_NE(window_.page_image_job(), nullptr);
  EXPECT_TRUE(window_.page_image_job()->active());
  bool cancelled = false;
  answer_message_box("page_images_busy_question", QMessageBox::AcceptRole, &cancelled);
  window_.close_tab_action()->trigger();
  EXPECT_TRUE(cancelled);
  EXPECT_TRUE(
      spin_until([&] { return window_.windowTitle().contains(QStringLiteral("simple.pdf")); }));
  EXPECT_FALSE(QFileInfo::exists(paths.back()));
}

TEST_F(PageImageTest, ReportsWriteFailure) {
  ASSERT_TRUE(open("simple.pdf"));
  bool answered = false;
  answer_message_box("page_images_done", QMessageBox::AcceptRole, &answered);
  ASSERT_TRUE(
      window_.export_page_images({0}, {PageImageFormat::kPng, 72}, {out("no-such-folder/a.png")}));
  ASSERT_TRUE(wait_done());
  EXPECT_TRUE(spin_until([&] { return answered; }));
}

TEST_F(PageImageTest, NotAllowedWhenCopyingIsForbidden) {
  const auto copy = dir_ / "locked.pdf";
  std::filesystem::copy_file(testdata("perm-no-extract.pdf"), copy);
  window_.open_file(q(copy));
  ASSERT_TRUE(spin_until([&] { return window_.document_view()->has_document(); }));
  pump_events(50);
  EXPECT_FALSE(window_.export_pages_action()->isEnabled());
  EXPECT_FALSE(window_.export_page_images({0}, {}, {out("x.png")}));
  EXPECT_FALSE(QFileInfo::exists(out("x.png")));
}

TEST_F(PageImageTest, SettingsRememberFormatAndResolution) {
  Settings settings;
  EXPECT_EQ(settings.page_image_options(), PageImageOptions{});
  settings.set_page_image_options({PageImageFormat::kJpeg, 300});
  EXPECT_EQ(settings.page_image_options(), (PageImageOptions{PageImageFormat::kJpeg, 300}));
  settings.set_page_image_options({PageImageFormat::kPng, 7});  // 목록에 없는 해상도는 기본
  EXPECT_EQ(settings.page_image_options(), PageImageOptions{});
}

}  // namespace
}  // namespace onpdf::app

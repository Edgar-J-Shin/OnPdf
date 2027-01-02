// 새 PDF (#351): 시작 화면 [새 PDF]·이미지 드롭이 대화상자를 열고, 빈 쪽·이미지로 만든 파일을 연다.
// 읽을 수 없는 이미지는 파일을 만들지 않고, 열린 문서 위에는 만들지 않으며, 수정된 문서면 먼저
// 묻는다

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "main_window.h"
#include "new_document_dialog.h"
#include "settings.h"
#include "start_page.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QUrl>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

namespace onpdf::app {
namespace {

using onpdf::test::answer_message_box;
using onpdf::test::find_dialog;
using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

// QDragEnterEvent 의 위치 인자: Qt 6.12 는 QPointF, 6.11(CI·배포)은 QPoint 만 (start_page_test 와
// 같다)
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
QPointF drag_pos(const QPoint& p) {
  return QPointF(p);
}
#else
QPoint drag_pos(const QPoint& p) {
  return p;
}
#endif

QString utf8_path(const std::filesystem::path& path) {
  return QString::fromStdString(onpdf::path_to_utf8(path));
}

std::string read_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

class NewDocumentTest : public ::testing::Test {
 protected:
  NewDocumentTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  bool idle() {
    return !window_.edit_controller()->busy() && !window_.saving() &&
           !window_.new_document_active();
  }
  bool opened(const QString& name) {
    return window_.windowTitle().contains(name) && window_.document_view()->has_document() &&
           idle();
  }
  int pages() { return window_.session().handle().info().page_count; }
  engine::PageSize size(int page) {
    return window_.session().handle().info().page_sizes.at(static_cast<std::size_t>(page));
  }
  QString make_image(const char* name, int w, int h, const char* format) {
    QImage image(w, h, QImage::Format_RGB32);
    image.fill(QColor(40, 120, 200));
    const QString path = utf8_path(dir_ / name);
    EXPECT_TRUE(image.save(path, format));
    return path;
  }
  QString make_file(const char* name, const QByteArray& bytes) {
    const QString path = utf8_path(dir_ / name);
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(bytes);
    return path;
  }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(utf8_path(copy));
    EXPECT_TRUE(spin_until([&] { return opened(QLatin1String(name)); }));
    return copy;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(NewDocumentTest, StartPageButtonAndMenuActionOpenTheDialog) {
  ASSERT_NE(window_.start_page()->new_button(), nullptr);
  int seen = 0;
  when_dialog("new_document_dialog", [&](QWidget* w) {
    ++seen;
    static_cast<QDialog*>(w)->reject();
  });
  window_.start_page()->new_button()->click();
  ASSERT_TRUE(spin_until([&] { return seen == 1; }));

  auto* action = window_.findChild<QAction*>(QStringLiteral("new_document"));
  ASSERT_NE(action, nullptr);
  EXPECT_FALSE(action->shortcut().isEmpty());
  when_dialog("new_document_dialog", [&](QWidget* w) {
    ++seen;
    static_cast<QDialog*>(w)->reject();
  });
  action->trigger();
  ASSERT_TRUE(spin_until([&] { return seen == 2; }));
  EXPECT_FALSE(window_.document_view()->has_document()) << "취소하면 아무것도 만들지 않는다";
}

TEST_F(NewDocumentTest, CreatesBlankLandscapePagesAndOpensThem) {
  NewDocumentRequest request;
  request.options.paper = edit::Paper::kA4;
  request.options.landscape = true;
  request.count = 2;
  const auto target = dir_ / "새 문서.pdf";
  ASSERT_TRUE(window_.create_new_document(request, utf8_path(target)));
  ASSERT_TRUE(spin_until([&] { return opened(QStringLiteral("새 문서.pdf")); }));
  EXPECT_TRUE(std::filesystem::exists(target));
  EXPECT_EQ(pages(), 2);
  EXPECT_NEAR(size(1).width, 841.890, 0.01);
  EXPECT_NEAR(size(1).height, 595.276, 0.01);
  EXPECT_FALSE(window_.isWindowModified()) << "만든 파일을 연 것이라 수정 없음";
}

TEST_F(NewDocumentTest, CreatesOnePagePerImageTurnedToTheImage) {
  NewDocumentRequest request;
  request.options.images = true;
  request.options.paper = edit::Paper::kLetter;
  request.images = {make_image("wide.png", 300, 200, "PNG"),
                    make_image("tall.jpg", 200, 300, "JPG")};
  const auto target = dir_ / "photos.pdf";
  ASSERT_TRUE(window_.create_new_document(request, utf8_path(target)));
  ASSERT_TRUE(spin_until([&] { return opened(QStringLiteral("photos.pdf")); }));
  ASSERT_EQ(pages(), 2);
  EXPECT_NEAR(size(0).width, 792.0, 0.01) << "가로 이미지는 용지를 가로로";
  EXPECT_NEAR(size(0).height, 612.0, 0.01);
  EXPECT_NEAR(size(1).width, 612.0, 0.01);
  EXPECT_NEAR(size(1).height, 792.0, 0.01);
}

TEST_F(NewDocumentTest, UnreadableImageCreatesNoFile) {
  NewDocumentRequest request;
  request.options.images = true;
  request.images = {make_image("ok.png", 50, 50, "PNG"),
                    make_file("broken.png", QByteArray("not an image"))};
  const auto target = dir_ / "out.pdf";
  bool reported = false;
  QString text;
  answer_message_box("new_document_failed", QMessageBox::AcceptRole, &reported, &text);
  ASSERT_TRUE(window_.create_new_document(request, utf8_path(target)));
  ASSERT_TRUE(spin_until([&] { return reported && !window_.new_document_active(); }));
  EXPECT_TRUE(text.contains(QStringLiteral("out.pdf"))) << text.toStdString();
  EXPECT_FALSE(std::filesystem::exists(target));
  EXPECT_FALSE(window_.document_view()->has_document());
}

TEST_F(NewDocumentTest, RefusesToCreateOverTheOpenDocument) {
  const auto copy = open_copy("simple.pdf");
  const std::string before = read_bytes(copy);
  NewDocumentRequest request;
  EXPECT_FALSE(window_.create_new_document(request, utf8_path(copy)));
  EXPECT_FALSE(window_.new_document_active());
  EXPECT_EQ(read_bytes(copy), before);
}

// 새 PDF 는 새 탭에 열리므로 수정된 문서가 있어도 묻지 않고 대화상자를 연다 (#483)
TEST_F(NewDocumentTest, ModifiedDocumentAsksBeforeTheDialog) {
  open_copy("simple.pdf");
  ASSERT_TRUE(window_.rotate_pages({0}, 1));
  ASSERT_TRUE(spin_until([&] { return idle() && window_.isWindowModified(); }));
  bool shown = false;
  when_dialog("new_document_dialog", [&](QWidget* w) {
    shown = true;
    EXPECT_EQ(find_dialog("save_changes_question"), nullptr);
    static_cast<QDialog*>(w)->reject();
  });
  window_.findChild<QAction*>(QStringLiteral("new_document"))->trigger();
  ASSERT_TRUE(spin_until([&] { return shown; }));
  pump_events(100);
  EXPECT_TRUE(window_.isWindowModified());
}

TEST_F(NewDocumentTest, ImagesDroppedOnTheStartPageFillTheDialog) {
  const QStringList images = {make_image("a.png", 40, 30, "PNG"),
                              make_image("b.png", 30, 40, "PNG")};
  StartPage* page = window_.start_page();
  QMimeData mime;
  QList<QUrl> urls;
  for (const QString& path : images) urls << QUrl::fromLocalFile(path);
  mime.setUrls(urls);
  const QPoint at = page->drop_zone()->geometry().center();
  QDragEnterEvent enter(drag_pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(page, &enter);
  QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  int listed = -1;
  bool image_kind = false;
  when_dialog("new_document_dialog", [&](QWidget* w) {
    listed = w->findChild<QListWidget*>(QStringLiteral("new_image_list"))->count();
    image_kind = w->findChild<QRadioButton*>(QStringLiteral("new_kind_images"))->isChecked();
    static_cast<QDialog*>(w)->reject();
  });
  QApplication::sendEvent(page, &drop);
  ASSERT_TRUE(spin_until([&] { return listed >= 0; }));
  EXPECT_EQ(listed, 2);
  EXPECT_TRUE(image_kind);
}

// 수정된 문서가 열린 채 만들면 새 파일은 새 탭에 열리고, 수정된 탭은 그대로 남는다 (#483)
TEST_F(NewDocumentTest, OpeningTheNewFileAsksAboutUnsavedChanges) {
  open_copy("simple.pdf");
  ASSERT_TRUE(window_.rotate_pages({0}, 1));
  ASSERT_TRUE(spin_until([&] { return idle() && window_.isWindowModified(); }));
  NewDocumentRequest request;
  const auto target = dir_ / "blank.pdf";
  ASSERT_TRUE(window_.create_new_document(request, utf8_path(target)));
  ASSERT_TRUE(spin_until([&] {
    return !window_.new_document_active() &&
           window_.windowTitle().contains(QStringLiteral("blank.pdf"));
  }));
  EXPECT_TRUE(std::filesystem::exists(target));
  EXPECT_FALSE(window_.isWindowModified());
  window_.findChild<QAction*>(QStringLiteral("prev_tab"))->trigger();
  EXPECT_TRUE(window_.windowTitle().contains(QStringLiteral("simple.pdf")));
  EXPECT_TRUE(window_.isWindowModified());
}

// 바깥 파일을 목록 위에 놓으면 더한다 (목록은 InternalMove — #351 리뷰 W5)
TEST_F(NewDocumentTest, DialogListAcceptsDroppedFiles) {
  NewDocumentDialog dialog(NewDocumentDefaults{});
  dialog.resize(600, 500);
  dialog.show();
  auto* list = dialog.findChild<QListWidget*>(QStringLiteral("new_image_list"));
  ASSERT_NE(list, nullptr);
  QMimeData mime;
  mime.setUrls({QUrl::fromLocalFile(make_image("x.png", 20, 20, "PNG")),
                QUrl::fromLocalFile(make_image("y.png", 20, 20, "PNG"))});
  QWidget* viewport = list->viewport();
  const QPoint at = viewport->rect().center();
  QDragEnterEvent enter(drag_pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(viewport, &enter);
  EXPECT_TRUE(enter.isAccepted());
  QDragMoveEvent move(drag_pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(viewport, &move);
  EXPECT_TRUE(move.isAccepted());
  QDropEvent drop(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(viewport, &drop);
  EXPECT_EQ(list->count(), 2);
  EXPECT_TRUE(dialog.findChild<QRadioButton*>(QStringLiteral("new_kind_images"))->isChecked());
}

TEST_F(NewDocumentTest, DialogBuildsTheRequestAndBlocksAnEmptyImageList) {
  NewDocumentDefaults defaults;
  defaults.paper = edit::Paper::kLegal;
  defaults.landscape = true;
  NewDocumentDialog dialog(defaults);
  auto* create = dialog.findChild<QPushButton*>(QStringLiteral("new_document_create"));
  ASSERT_NE(create, nullptr);
  EXPECT_TRUE(create->isEnabled()) << "빈 쪽은 바로 만들 수 있다";
  dialog.findChild<QSpinBox*>(QStringLiteral("new_page_count"))->setValue(5);
  NewDocumentRequest request = dialog.request();
  EXPECT_FALSE(request.options.images);
  EXPECT_EQ(request.options.paper, edit::Paper::kLegal);
  EXPECT_TRUE(request.options.landscape);
  EXPECT_EQ(request.count, 5);

  dialog.findChild<QRadioButton*>(QStringLiteral("new_kind_images"))->setChecked(true);
  EXPECT_FALSE(create->isEnabled()) << "이미지가 없으면 만들 수 없다";
  EXPECT_FALSE(dialog.problem().isEmpty());

  const QString a = make_image("one.png", 10, 10, "PNG");
  const QString b = make_image("two.png", 10, 10, "PNG");
  dialog.add_images({a, utf8_path(dir_ / "notes.txt"), b});
  EXPECT_TRUE(create->isEnabled());
  EXPECT_TRUE(dialog.findChild<QLabel*>(QStringLiteral("new_document_note"))->isVisibleTo(&dialog))
      << "이미지가 아닌 파일은 빼고 알린다";
  auto* list = dialog.findChild<QListWidget*>(QStringLiteral("new_image_list"));
  ASSERT_EQ(list->count(), 2);
  list->item(1)->setSelected(true);
  dialog.findChild<QPushButton*>(QStringLiteral("new_image_up"))->click();
  request = dialog.request();
  EXPECT_TRUE(request.options.images);
  EXPECT_EQ(request.images, (QStringList{b, a})) << "위로 옮긴 순서";
  list->clearSelection();
  list->item(0)->setSelected(true);
  dialog.findChild<QPushButton*>(QStringLiteral("new_image_remove"))->click();
  EXPECT_EQ(dialog.request().images, QStringList{a});
}

}  // namespace
}  // namespace onpdf::app

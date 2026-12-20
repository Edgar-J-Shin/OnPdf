// 이미지 파일을 새 쪽으로 (#349): 페이지 탭 격자·사이드바 썸네일에 끌어 놓기, 섞인 드롭 거절,
// 읽을 수 없는 이미지, 실행 취소 한 단계, 끌기 배지 글

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "edit_controller.h"
#include "image_batch_import.h"
#include "main_window.h"
#include "settings.h"
#include "thumbnail_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QListView>
#include <QMimeData>
#include <QStatusBar>
#include <QUrl>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

class ImagePagesTest : public ::testing::Test {
 protected:
  ImagePagesTest() : worker_(options()), window_(worker_, dispatcher_) {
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
           !window_.image_import_active();
  }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) &&
             window_.document_view()->has_document() && idle();
    }));
  }
  int pages() { return window_.session().handle().info().page_count; }
  engine::PageSize size(int page) {
    return window_.session().handle().info().page_sizes.at(static_cast<std::size_t>(page));
  }
  // 임시 폴더에 그림 파일을 만든다
  QString make_image(const char* name, int w, int h, const char* format, QColor color) {
    QImage image(w, h, QImage::Format_RGB32);
    image.fill(color);
    const QString path = QString::fromStdString(onpdf::path_to_utf8(dir_ / name));
    EXPECT_TRUE(image.save(path, format));
    return path;
  }
  QString make_file(const char* name, const QByteArray& bytes) {
    const QString path = QString::fromStdString(onpdf::path_to_utf8(dir_ / name));
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(bytes);
    return path;
  }
  static std::unique_ptr<QMimeData> mime_of(const QStringList& paths) {
    auto mime = std::make_unique<QMimeData>();
    QList<QUrl> urls;
    for (const QString& p : paths) urls.push_back(QUrl::fromLocalFile(p));
    mime->setUrls(urls);
    return mime;
  }
  // 사이드바 썸네일 모델로 놓기 (dropMimeData — 사이드바 목록의 Qt 기본 드롭 경로)
  void drop_on_sidebar(const QStringList& paths, int row) {
    auto mime = mime_of(paths);
    QAbstractItemModel* model = window_.thumbnail_panel()->list()->model();
    EXPECT_FALSE(model->dropMimeData(mime.get(), Qt::CopyAction, row, 0, QModelIndex()));
  }
  QString status() { return window_.statusBar()->currentMessage(); }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(ImagePagesTest, GridDropInsertsOnePagePerImageAndOneUndoRestores) {
  open_copy("simple.pdf");
  const int before = pages();
  const engine::PageSize first = size(0);
  ASSERT_LT(first.width, first.height) << "세로 쪽 문서";
  window_.set_work_tab(WorkTab::kPages);
  ThumbnailPanel* grid = window_.page_grid();
  ASSERT_TRUE(spin_until([&] { return grid->list()->model()->rowCount() == before; }));
  const QString wide = make_image("wide.png", 400, 200, "PNG", Qt::red);
  const QString tall = make_image("tall.jpg", 200, 300, "JPEG", Qt::blue);
  auto mime = mime_of({wide, tall});
  // 맨 앞(0번 썸네일의 왼쪽 절반)에 놓는다
  QListView* list = grid->list();
  const QRect cell = list->visualRect(list->model()->index(0, 0));
  ASSERT_FALSE(cell.isEmpty());
  const QPointF at(cell.left() + 4, cell.center().y());
  ASSERT_EQ(grid->grid_drop_row(at.toPoint()), 0);
  // Qt 는 들어오기를 받은 위젯에만 이동·놓기를 보낸다
  QT_WARNING_PUSH
  QT_WARNING_DISABLE_DEPRECATED
  QDragEnterEvent enter(at.toPoint(), Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
  enter.setDropAction(Qt::CopyAction);  // offscreen 은 기본 동작이 없다
  QApplication::sendEvent(list->viewport(), &enter);
  QDragMoveEvent move(at.toPoint(), Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
  move.setDropAction(Qt::CopyAction);
  QApplication::sendEvent(list->viewport(), &move);
  QT_WARNING_POP
  EXPECT_EQ(grid->incoming_images(), 2) << "배지: 이미지 두 장";
  QDropEvent drop(at, Qt::CopyAction, mime.get(), Qt::LeftButton, Qt::NoModifier);
  drop.setDropAction(Qt::CopyAction);
  QApplication::sendEvent(list->viewport(), &drop);
  EXPECT_EQ(grid->incoming_images(), 0);
  ASSERT_TRUE(spin_until([&] { return pages() == before + 2 && idle(); }))
      << status().toStdString() << " pages=" << pages();
  // 이웃 쪽 크기를 이미지 방향에 맞춘다: 가로 이미지 → 가로 쪽, 세로 이미지 → 세로 쪽
  EXPECT_DOUBLE_EQ(size(0).width, first.height);
  EXPECT_DOUBLE_EQ(size(0).height, first.width);
  EXPECT_DOUBLE_EQ(size(1).width, first.width);
  EXPECT_DOUBLE_EQ(size(1).height, first.height);
  EXPECT_TRUE(spin_until([&] { return grid->selected_pages() == std::vector<int>{0, 1}; }))
      << "새 쪽을 고른다";
  EXPECT_TRUE(window_.undo_action()->text().contains(QStringLiteral("이미지를 쪽으로 삽입")))
      << window_.undo_action()->text().toStdString();
  EXPECT_TRUE(window_.isWindowModified());
  window_.undo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return pages() == before && idle(); }));
  EXPECT_DOUBLE_EQ(size(0).width, first.width);
  window_.redo_action()->trigger();
  ASSERT_TRUE(spin_until([&] { return pages() == before + 2 && idle(); }));
  EXPECT_DOUBLE_EQ(size(0).width, first.height);
}

TEST_F(ImagePagesTest, SidebarDropInsertsAtTheDropRow) {
  open_copy("mixed-sizes.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  const int before = pages();
  const engine::PageSize prev = size(1);  // 가로 쪽 (mixed-sizes 1쪽)
  ASSERT_GT(prev.width, prev.height);
  const QString wide = make_image("wide.png", 300, 100, "PNG", Qt::green);
  drop_on_sidebar({wide}, 2);
  ASSERT_TRUE(spin_until([&] { return pages() == before + 1 && idle(); }));
  // 앞 쪽(1쪽)이 이웃: 이미 가로라 그대로
  EXPECT_DOUBLE_EQ(size(2).width, prev.width);
  EXPECT_DOUBLE_EQ(size(2).height, prev.height);
}

TEST_F(ImagePagesTest, MixedDropIsRefusedWithoutChangingTheDocument) {
  open_copy("simple.pdf");
  const int before = pages();
  const QString wide = make_image("wide.png", 300, 100, "PNG", Qt::green);
  const QString pdf = QString::fromStdString(onpdf::path_to_utf8(testdata("bookmarks.pdf")));
  drop_on_sidebar({wide, pdf}, 0);
  ASSERT_TRUE(spin_until([&] { return status().contains(QStringLiteral("따로")); }))
      << status().toStdString();
  EXPECT_EQ(pages(), before);
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(ImagePagesTest, UnreadableImageInsertsNothingAndNamesTheFile) {
  open_copy("simple.pdf");
  const int before = pages();
  const QString good = make_image("good.png", 100, 100, "PNG", Qt::red);
  const QString bad = make_file("broken.png", QByteArray("\x89PNG\r\n\x1a\nnot really", 18));
  drop_on_sidebar({good, bad}, 1);
  ASSERT_TRUE(spin_until([&] { return status().contains(QStringLiteral("broken.png")); }))
      << status().toStdString();
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_EQ(pages(), before) << "전부 아니면 없음";
  EXPECT_FALSE(window_.isWindowModified());
}

TEST_F(ImagePagesTest, OpeningAnotherDocumentCancelsThePendingImport) {
  open_copy("simple.pdf");
  QStringList many;
  for (int i = 0; i < 6; ++i)
    many.push_back(make_image(QStringLiteral("big%1.png").arg(i).toUtf8().constData(), 1600, 1200,
                              "PNG", Qt::yellow));
  ASSERT_TRUE(window_.insert_image_pages(many, 0));
  ASSERT_TRUE(window_.image_import_active());
  open_copy("mixed-sizes.pdf");
  EXPECT_FALSE(window_.image_import_active());
  onpdf::test::pump_events(300);
  EXPECT_EQ(pages(), 7) << "옛 문서용 이미지가 새 문서에 들어가지 않는다";
  EXPECT_FALSE(window_.isWindowModified());
}

// 취소한 작업이 아직 큰 파일을 읽는 동안 새로 시작해도 기다리지 않고, 새 결과만 온다 (리뷰 W1)
TEST_F(ImagePagesTest, RestartAfterCancelDoesNotWaitForTheOldWork) {
  QStringList big;
  for (int i = 0; i < 4; ++i)
    big.push_back(make_image(QStringLiteral("old%1.png").arg(i).toUtf8().constData(), 3000, 2000,
                             "PNG", Qt::yellow));
  const QString small = make_image("small.png", 20, 10, "PNG", Qt::red);
  ImageBatchImport import(dispatcher_);
  int finished = 0;
  QObject::connect(&import, &ImageBatchImport::finished, [&] { ++finished; });
  ASSERT_TRUE(import.start(big));
  import.cancel();
  EXPECT_FALSE(import.active());
  ASSERT_TRUE(import.start({small}));
  ASSERT_TRUE(spin_until([&] { return finished > 0; }));
  onpdf::test::pump_events(200);  // 취소한 작업의 늦은 결과가 오지 않는다
  EXPECT_EQ(finished, 1);
  auto outcome = import.take_outcome();
  ASSERT_TRUE(outcome.has_value());
  ASSERT_EQ(outcome->size(), 1U);
  EXPECT_EQ(outcome->front().pixel_width, 20);
}

TEST(ImagePagesBadge, InsertBadgeTextNamesTheTargetPosition) {
  EXPECT_EQ(insert_badge_text(0, 1, 3), QString());
  EXPECT_EQ(insert_badge_text(2, 4, 3), QString()) << "행 수 밖";
  EXPECT_TRUE(insert_badge_text(1, 0, 3).contains(QStringLiteral("1쪽 앞")))
      << insert_badge_text(1, 0, 3).toStdString();
  EXPECT_TRUE(insert_badge_text(3, 2, 3).contains(QLatin1Char('3')));
  EXPECT_TRUE(insert_badge_text(3, 2, 3).contains(QStringLiteral("2쪽 뒤")));
}

}  // namespace
}  // namespace onpdf::app

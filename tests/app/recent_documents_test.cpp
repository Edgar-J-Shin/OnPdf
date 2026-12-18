// 최근 문서 (#338, 시안 8:320): 설정 메타·고정·지우기, 썸네일 캐시, 시각 글, 카드 그리기,
// MainWindow 의 기록(쪽 수·썸네일, 암호 문서는 썸네일 없음)·설정 버튼

#include "recent_documents.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "design/shell_widgets.h"
#include "design/tokens.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "recent_thumbs.h"
#include "settings.h"
#include "start_page.h"
#include "top_bar.h"
#include "ui_dispatcher.h"
#include <QDialog>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QListView>
#include <QPainter>
#include <QSettings>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::answer_input_dialog;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

// Settings 는 Qt 형식 절대 경로("C:/…")로 저장한다 — 비교도 같은 형식으로
QString qt_path(const std::filesystem::path& p) {
  return QFileInfo(QString::fromStdString(onpdf::path_to_utf8(p))).absoluteFilePath();
}

QString touch(const std::filesystem::path& dir, const char* name) {
  const QString path = qt_path(dir / name);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly)) return path;
  file.write("%PDF-1.4\n");
  return path;
}

TEST(RecentDocumentsTest, SettingsKeepTimePagesPinsAndRemovals) {
  ScopedTempDir dir;
  Settings settings;
  const QString a = touch(dir.path(), "a.pdf");
  const QString b = touch(dir.path(), "b.pdf");
  const QString c = touch(dir.path(), "한글 문서.pdf");
  settings.add_recent(a);
  settings.add_recent(b);
  settings.add_recent(c);
  settings.set_recent_info(b, 24, false);
  settings.set_recent_info(c, 3, true);

  auto docs = settings.recent_documents();
  ASSERT_EQ(docs.size(), 3U);
  EXPECT_EQ(docs[0].path, c);  // 최근이 앞
  EXPECT_TRUE(docs[0].locked);
  EXPECT_EQ(docs[1].pages, 24);
  EXPECT_TRUE(docs[1].opened.isValid());
  EXPECT_EQ(docs[2].pages, -1);

  settings.set_recent_pinned(a, true);
  docs = settings.recent_documents();
  ASSERT_EQ(docs.size(), 3U);
  EXPECT_EQ(docs[0].path, a) << "고정이 먼저";
  EXPECT_TRUE(docs[0].pinned);
  EXPECT_FALSE(docs[1].pinned);

  // 고정은 10개 제한에서 밀려나지 않는다
  for (int i = 0; i < Settings::kMaxRecent + 2; ++i)
    settings.add_recent(touch(dir.path(), QStringLiteral("n%1.pdf").arg(i).toUtf8().constData()));
  docs = settings.recent_documents();
  EXPECT_EQ(docs.front().path, a);
  EXPECT_EQ(static_cast<int>(docs.size()), Settings::kMaxRecent + 1);

  settings.remove_recent(a);
  docs = settings.recent_documents();
  EXPECT_TRUE(std::none_of(docs.begin(), docs.end(), [&](auto& d) { return d.path == a; }));
  EXPECT_FALSE(settings.recent_files().contains(a));

  // 사라진 파일은 고정이어도 걸러 낸다
  settings.set_recent_pinned(b, true);
  QFile::remove(b);
  docs = settings.recent_documents();
  EXPECT_TRUE(std::none_of(docs.begin(), docs.end(), [&](auto& d) { return d.path == b; }));
  settings.sync();
  const QVariantMap meta = QSettings(Settings::default_path(), QSettings::IniFormat)
                               .value(QStringLiteral("files/recent_meta"))
                               .toMap();
  EXPECT_FALSE(meta.contains(b)) << "사라진 파일의 메타가 쌓이지 않는다";
  ASSERT_FALSE(docs.empty());
  EXPECT_TRUE(meta.contains(docs.front().path)) << "목록에 있는 파일의 메타는 남는다";

  EXPECT_EQ(settings.start_view(), StartView::kCards);
  settings.set_start_view(StartView::kList);
  EXPECT_EQ(Settings().start_view(), StartView::kList);
}

TEST(RecentDocumentsTest, ThumbnailCacheSavesLoadsRemovesAndPrunes) {
  ScopedTempDir dir;
  const QString a = touch(dir.path(), "a.pdf");
  const QString b = touch(dir.path(), "b.pdf");
  QImage image(100, 130, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(recent_thumbs::save(a, image));
  ASSERT_TRUE(recent_thumbs::save(b, image));
  EXPECT_TRUE(recent_thumbs::root().startsWith(QFileInfo(Settings::default_path()).absolutePath()))
      << "테스트 INI 옆 — 사용자 캐시를 건드리지 않는다";
  EXPECT_EQ(recent_thumbs::load(a).size(), image.size());
  recent_thumbs::prune({b});
  EXPECT_TRUE(recent_thumbs::load(a).isNull());
  EXPECT_FALSE(recent_thumbs::load(b).isNull());
  recent_thumbs::remove(b);
  EXPECT_TRUE(recent_thumbs::load(b).isNull());

  // 목록에서 지우면 썸네일도
  Settings settings;
  settings.add_recent(a);
  ASSERT_TRUE(recent_thumbs::save(a, image));
  settings.remove_recent(a);
  EXPECT_TRUE(recent_thumbs::load(a).isNull());
}

TEST(RecentDocumentsTest, TimeTextIsRelativeAndLocalized) {
  const QDateTime now(QDate(2026, 12, 18), QTime(15, 30));
  const QLocale saved;
  QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));  // CI 러너처럼
  EXPECT_EQ(recent_time_text(now.addSecs(-20), now), QStringLiteral("방금"));
  EXPECT_TRUE(recent_time_text(QDateTime(QDate(2026, 12, 18), QTime(9, 5)), now)
                  .startsWith(QStringLiteral("오늘 ")));
  EXPECT_EQ(recent_time_text(QDateTime(QDate(2026, 12, 17), QTime(9, 5)), now),
            QStringLiteral("어제"));
  EXPECT_EQ(
      recent_time_text(QDateTime(QDate(2026, 12, 9), QTime(9, 5)), now).remove(QLatin1Char(' ')),
      QStringLiteral("12월9일"));
  EXPECT_EQ(recent_time_text(QDateTime(QDate(2025, 3, 2), QTime(9, 5)), now),
            QStringLiteral("2025-03-02"));
  EXPECT_EQ(recent_time_text(QDateTime(), now), QString());
  RecentEntry entry{QStringLiteral("/a.pdf"), QDateTime(QDate(2026, 12, 17), QTime(1, 0)), 1};
  EXPECT_EQ(recent_meta_text(entry, now), QStringLiteral("어제 · 1쪽"));
  QLocale::setDefault(saved);
}

TEST(RecentDocumentsTest, CardPaintsTheThumbnailAndLockPlaceholder) {
  StartPage page;
  page.resize(1000, 700);
  page.show();
  std::vector<RecentDocument> docs(2);
  docs[0].entry = {QStringLiteral("/a.pdf"), {}, 1, false};
  docs[0].thumb = QImage(124, 160, QImage::Format_RGB32);
  docs[0].thumb.fill(QColor(200, 30, 30));
  docs[1].entry = {QStringLiteral("/b.pdf"), {}, 1, false, true};
  page.set_documents(std::move(docs));
  QListView* view = page.recent_view();
  const QImage shot = view->viewport()->grab().toImage();
  const qreal dpr = shot.devicePixelRatio();
  const QRect first = view->visualRect(page.model()->index(0));
  const QPoint thumb_center = first.topLeft() + QPoint(13 + RecentDelegate::kThumbWidth / 2,
                                                       13 + RecentDelegate::kThumbHeight / 2);
  const QColor c = shot.pixelColor(thumb_center * dpr);
  EXPECT_GT(c.red(), 150);
  EXPECT_LT(c.green(), 80) << "썸네일 이미지가 카드에 그려진다";
  const QRect second = view->visualRect(page.model()->index(1));
  const QPoint lock = second.topLeft() + QPoint(13 + RecentDelegate::kThumbWidth / 2,
                                                13 + RecentDelegate::kThumbHeight / 2);
  EXPECT_NE(shot.pixelColor(lock * dpr), shot.pixelColor((lock + QPoint(40, -50)) * dpr))
      << "암호 문서는 자물쇠";
}

class RecentWindowTest : public ::testing::Test {
 protected:
  RecentWindowTest() : worker_(options()) {}
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  std::unique_ptr<MainWindow> make_window() {
    auto window = std::make_unique<MainWindow>(worker_, dispatcher_);
    window->resize(1200, 900);
    window->show();
    return window;
  }
  QString copy(const char* name) {
    const auto to = dir_ / name;
    std::filesystem::copy_file(testdata(name), to);
    return qt_path(to);
  }
  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
};

TEST_F(RecentWindowTest, OpeningRecordsPagesAndThumbnailForTheNextStartScreen) {
  const QString path = copy("mixed-sizes.pdf");
  {
    auto window = make_window();
    EXPECT_TRUE(window->top_bar()->settings_button()->isVisible()) << "문서 없음 → 설정";
    window->open_file(path);
    ASSERT_TRUE(spin_until([&] { return window->document_view()->has_document(); }));
    EXPECT_FALSE(window->top_bar()->settings_button()->isVisible());
    ASSERT_TRUE(spin_until([&] { return !recent_thumbs::load(path).isNull(); }));
    const QImage thumb = recent_thumbs::load(path);
    EXPECT_EQ(thumb.width(), recent_thumbs::kWidth);
  }
  auto next = make_window();  // 다음 실행의 시작 화면
  StartPage* start = next->start_page();
  ASSERT_TRUE(start->isVisible());
  ASSERT_EQ(start->model()->rowCount(), 1);
  const RecentDocument& doc = start->model()->documents().front();
  EXPECT_EQ(doc.entry.path, path);
  EXPECT_EQ(doc.entry.pages, 7);
  EXPECT_FALSE(doc.entry.locked);
  EXPECT_FALSE(doc.thumb.isNull());

  // 고정·지우기는 파일 메뉴의 최근 목록과 같이 간다
  emit start->pin_requested(path, true);
  ASSERT_EQ(start->model()->rowCount(), 1);
  EXPECT_TRUE(start->model()->documents().front().entry.pinned);
  emit start->remove_requested(path);
  EXPECT_EQ(start->model()->rowCount(), 0);
  EXPECT_FALSE(next->settings().recent_files().contains(path));
  EXPECT_TRUE(recent_thumbs::load(path).isNull());
}

TEST_F(RecentWindowTest, PasswordDocumentsKeepNoThumbnail) {
  const QString path = copy("encrypted-rc4-user.pdf");
  {
    auto window = make_window();
    answer_input_dialog("password_prompt", QStringLiteral("user"));
    window->open_file(path);
    ASSERT_TRUE(spin_until([&] { return window->document_view()->has_document(); }));
    onpdf::test::pump_events(300);
  }
  EXPECT_TRUE(recent_thumbs::load(path).isNull());
  const auto docs = Settings().recent_documents();
  ASSERT_EQ(docs.size(), 1U);
  EXPECT_TRUE(docs.front().locked);
  EXPECT_EQ(docs.front().pages, 2);
}

TEST_F(RecentWindowTest, SettingsButtonOpensPreferences) {
  auto window = make_window();
  bool shown = false;
  when_dialog("settings_dialog", [&](QWidget* dialog) {
    shown = true;
    static_cast<QDialog*>(dialog)->reject();
  });
  window->top_bar()->settings_button()->click();
  EXPECT_TRUE(spin_until([&] { return shown; }));
}

TEST_F(RecentWindowTest, SettingsButtonNeverWidensTheMinimumTopBar) {
  TopBar bar;
  bar.resize(1200, 52);
  bar.show();
  EXPECT_TRUE(bar.settings_button()->isVisible());
  // 가장 좁은 폭에서는 숨는다 — 창 최소 폭(Windows 640px 복원)을 밀어내지 않는다
  bar.resize(bar.minimumSizeHint().width(), 52);
  EXPECT_FALSE(bar.settings_button()->isVisible());
  bar.resize(1200, 52);
  EXPECT_TRUE(bar.settings_button()->isVisible());
}

TEST_F(RecentWindowTest, StartPageNeverWidensTheMinimumWindow) {
  // 드롭 영역 제목·버튼 줄은 글꼴에 따라 넓어진다(Windows 에서 문서 없는 창이 758px 아래로 줄지
  // 않아 640px 창 복원이 깨졌다) — 시작 화면은 바깥 여백 말고는 창 최소 폭에 보태지 않는다
  auto window = make_window();
  window->show();
  onpdf::test::pump_events(50);
  EXPECT_LE(window->start_page()->minimumSizeHint().width(), 2 * design::space::kXl + 1);
  window->resize(640, 480);
  onpdf::test::pump_events(50);
  EXPECT_EQ(window->width(), 640);
}

}  // namespace
}  // namespace onpdf::app

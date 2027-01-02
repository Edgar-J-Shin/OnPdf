// 기억한 파일 다시 열기 (#360, 샌드박스 북마크): 가짜 북마크 공급자로 MainWindow 의 기록·다시 열기·
// 옮긴 파일·찾을 수 없음 안내·충돌 뒤 다시 열기·접근 권한 수명을 본다 (앱 테스트는 샌드박스 밖)

#include "file_access_service.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "crash_report.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "settings.h"
#include "start_page.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <filesystem>
#include <gtest/gtest.h>
#include <map>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

QString qt_path(const std::filesystem::path& p) {
  return QFileInfo(QString::fromStdString(onpdf::path_to_utf8(p))).absoluteFilePath();
}

// 가짜 북마크: 바이트 = "fake:<경로>". 옮긴 파일은 moved 표를 따른다. 살아 있는 접근 권한 수를 센다
struct FakeState {
  std::map<QString, QString> moved;
  int created = 0;
  int opened = 0;
  int live_leases = 0;
  bool deny = false;
};
FakeState& fake() {
  static FakeState state;
  return state;
}

class FakeBookmarks : public BookmarkProvider {
 public:
  std::optional<QByteArray> create(const QString& path) override {
    ++fake().created;
    return QByteArray("fake:") + path.toUtf8();
  }
  std::optional<Access> open(const QByteArray& bookmark, Failure* failure) override {
    ++fake().opened;
    if (fake().deny) {
      if (failure != nullptr) *failure = Failure::kDenied;
      return std::nullopt;
    }
    QString path = QString::fromUtf8(bookmark.mid(5));
    if (auto it = fake().moved.find(path); it != fake().moved.end()) path = it->second;
    if (!QFileInfo::exists(path)) {
      if (failure != nullptr) *failure = Failure::kMissing;
      return std::nullopt;
    }
    ++fake().live_leases;
    Access access;
    access.path = path;
    access.lease = std::shared_ptr<void>(nullptr, [](void*) { --fake().live_leases; });
    return access;
  }
};

class FileAccessWindowTest : public ::testing::Test {
 protected:
  FileAccessWindowTest() : worker_(options()) {
    fake() = FakeState{};
    FileAccessService::set_provider_factory_for_testing(
        []() -> std::unique_ptr<BookmarkProvider> { return std::make_unique<FakeBookmarks>(); });
    FileAccessService::set_enabled_for_testing(true);
  }
  ~FileAccessWindowTest() override {
    window_.reset();
    FileAccessService::set_provider_factory_for_testing(nullptr);
    FileAccessService::set_enabled_for_testing(std::nullopt);
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  MainWindow& make_window() {
    window_ = std::make_unique<MainWindow>(worker_, dispatcher_);
    window_->resize(1100, 800);
    window_->show();
    return *window_;
  }
  QString copy(const char* name, const char* as = nullptr) {
    const auto to = dir_ / (as != nullptr ? as : name);
    std::filesystem::copy_file(testdata(name), to);
    return qt_path(to);
  }
  // 정상 종료 (closeEvent 가 세션 표식을 지운다 — 그냥 소멸하면 충돌로 남는다)
  void close_window() {
    window_->close();
    QApplication::processEvents();
    window_.reset();
  }
  bool open_and_wait(MainWindow& w, const QString& path) {
    w.open_file(path);
    return spin_until([&] { return w.document_view()->has_document(); });
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  std::unique_ptr<MainWindow> window_;
};

TEST_F(FileAccessWindowTest, OpeningRemembersABookmark) {
  const QString path = copy("simple.pdf");
  MainWindow& w = make_window();
  ASSERT_TRUE(open_and_wait(w, path));
  EXPECT_TRUE(Settings().has_bookmark(path));
  EXPECT_GE(fake().created, 1);
}

TEST_F(FileAccessWindowTest, NoBookmarksOutsideTheSandbox) {
  FileAccessService::set_enabled_for_testing(false);
  const QString path = copy("simple.pdf");
  MainWindow& w = make_window();
  ASSERT_TRUE(open_and_wait(w, path));
  EXPECT_FALSE(Settings().has_bookmark(path));
  EXPECT_EQ(fake().created, 0) << "DMG·Windows 동작 불변";
}

TEST_F(FileAccessWindowTest, RecentEntryFollowsAMovedFileAndHoldsAccess) {
  const QString path = copy("simple.pdf", "before.pdf");
  {
    MainWindow& w = make_window();
    ASSERT_TRUE(open_and_wait(w, path));
    close_window();
  }
  const QString moved = qt_path(dir_ / "after.pdf");
  ASSERT_TRUE(QFile::rename(path, moved));
  fake().moved[path] = moved;
  // 원래 경로가 없어도 북마크가 있으면 목록에 남는다 (샌드박스는 존재를 볼 수 없다)
  ASSERT_TRUE(Settings().recent_files().contains(path));

  MainWindow& w = make_window();
  emit w.start_page()->recent_requested(path);
  ASSERT_TRUE(spin_until([&] { return w.document_view()->has_document(); }));
  EXPECT_EQ(fake().live_leases, 1) << "문서가 열린 동안 접근 권한을 쥔다";
  const QStringList recent = Settings().recent_files();
  EXPECT_TRUE(recent.contains(moved));
  EXPECT_FALSE(recent.contains(path));
  EXPECT_TRUE(Settings().has_bookmark(moved));

  // 다른 문서는 새 탭이라 권한을 그대로 쥐고, 탭을 닫으면 놓는다 (#483)
  ASSERT_TRUE(open_and_wait(w, copy("korean-embedded.pdf")));
  EXPECT_EQ(fake().live_leases, 1);
  w.findChild<QAction*>(QStringLiteral("prev_tab"))->trigger();
  w.close_tab_action()->trigger();
  EXPECT_TRUE(spin_until([&] { return fake().live_leases == 0; }));
}

TEST_F(FileAccessWindowTest, MissingFileOffersRemovalFromTheList) {
  const QString path = copy("simple.pdf");
  {
    MainWindow& w = make_window();
    ASSERT_TRUE(open_and_wait(w, path));
    close_window();
  }
  ASSERT_TRUE(QFile::remove(path));
  MainWindow& w = make_window();
  QString text;
  when_dialog("remembered_unavailable", [&text](QWidget* d) {
    auto* box = qobject_cast<QMessageBox*>(d);
    ASSERT_NE(box, nullptr);
    text = box->text();
    box->findChild<QPushButton*>(QStringLiteral("remembered_remove"))->click();
  });
  emit w.start_page()->recent_requested(path);
  EXPECT_TRUE(text.contains(QStringLiteral("simple.pdf"))) << text.toStdString();
  EXPECT_FALSE(w.document_view()->has_document());
  EXPECT_FALSE(Settings().recent_files().contains(path));
  EXPECT_FALSE(Settings().has_bookmark(path)) << "목록에서 빠지면 북마크도 지운다";
}

TEST_F(FileAccessWindowTest, DeniedAccessKeepsTheEntryWhenClosed) {
  const QString path = copy("simple.pdf");
  {
    MainWindow& w = make_window();
    ASSERT_TRUE(open_and_wait(w, path));
    close_window();
  }
  fake().deny = true;
  MainWindow& w = make_window();
  bool shown = false;
  when_dialog("remembered_unavailable", [&shown](QWidget* d) {
    shown = true;
    static_cast<QMessageBox*>(d)->reject();
  });
  emit w.start_page()->recent_requested(path);
  EXPECT_TRUE(shown);
  EXPECT_TRUE(Settings().recent_files().contains(path)) << "닫기는 목록을 지우지 않는다";
}

TEST_F(FileAccessWindowTest, CrashNoticeReopensThroughTheBookmark) {
  const QString path = copy("simple.pdf", "crashed.pdf");
  {
    MainWindow& w = make_window();
    ASSERT_TRUE(open_and_wait(w, path));
    close_window();
  }
  const QString moved = qt_path(dir_ / "crashed-moved.pdf");
  ASSERT_TRUE(QFile::rename(path, moved));
  fake().moved[path] = moved;
  SessionMarker marker;
  marker.path = path;
  marker.stage = QStringLiteral("opening");
  marker.since = QDateTime::currentDateTime();
  marker.last_action = QStringLiteral("open");
  marker.version = app_version();
  Settings().set_session_marker(marker);

  MainWindow& w = make_window();
  when_dialog("crash_notice", [](QWidget* d) {
    auto* reopen = d->findChild<QPushButton*>(QStringLiteral("crash_notice_open"));
    ASSERT_NE(reopen, nullptr) << "파일이 옮겨졌어도 북마크가 있으면 다시 열기";
    reopen->click();
  });
  EXPECT_TRUE(w.maybe_show_crash_notice(QString()));
  EXPECT_TRUE(spin_until([&] { return w.document_view()->has_document(); }));
  EXPECT_TRUE(Settings().recent_files().contains(moved));
  pump_events(100);
}

}  // namespace
}  // namespace onpdf::app

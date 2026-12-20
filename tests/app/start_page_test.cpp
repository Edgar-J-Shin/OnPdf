// 시작 화면 (#297 → #338, 시안 8:320): 빈 목록 안내, 카드 누르기·Enter·Delete, 오른쪽 클릭 메뉴,
// 카드/목록 전환, 드롭 영역(PDF 만), 버튼 신호

#include "start_page.h"

#include "design/shell_widgets.h"
#include "input_helpers.h"
#include "recent_documents.h"
#include <QAction>
#include <QDragEnterEvent>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QMimeData>
#include <QStringList>
#include <QUrl>
#include <QtGlobal>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::key_click;

// QDragEnterEvent 의 위치 인자: Qt 6.12 는 QPointF (QPoint 는 폐기 예정), 6.11(CI·배포)은 QPoint 만
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
QPointF drag_pos(const QPoint& p) {
  return QPointF(p);
}
#else
QPoint drag_pos(const QPoint& p) {
  return p;
}
#endif

std::vector<RecentDocument> two_docs(bool pin_second = false) {
  std::vector<RecentDocument> docs(2);
  docs[0].entry = {QStringLiteral("/docs/a.pdf"), QDateTime::currentDateTime(), 12, false};
  docs[1].entry = {QStringLiteral("/other/b.pdf"), {}, -1, pin_second};
  return docs;
}

TEST(StartPageTest, ShowsRecentDocumentsOrEmptyNotice) {
  StartPage page;
  page.resize(1000, 700);
  page.show();
  EXPECT_EQ(page.model()->rowCount(), 0);
  EXPECT_FALSE(page.recent_view()->isVisible());
  EXPECT_TRUE(page.empty_label()->isVisible());
  EXPECT_FALSE(page.view_toggle()->isVisible());

  page.set_documents(two_docs());
  ASSERT_EQ(page.model()->rowCount(), 2);
  EXPECT_TRUE(page.recent_view()->isVisible());
  EXPECT_FALSE(page.empty_label()->isVisible());
  EXPECT_TRUE(page.view_toggle()->isVisible());
  const QModelIndex first = page.model()->index(0);
  EXPECT_EQ(first.data(Qt::DisplayRole).toString(), QStringLiteral("a.pdf"));
  EXPECT_EQ(first.data(RecentModel::kMetaRole).toString(), QStringLiteral("방금 · 12쪽"));
  EXPECT_EQ(page.model()->index(1).data(RecentModel::kMetaRole).toString(), QString())
      << "시각·쪽 수를 모르면 빈 글";
}

TEST(StartPageTest, ClickEnterAndDeleteOnACard) {
  StartPage page;
  page.resize(1000, 700);
  page.show();
  page.set_documents(two_docs());
  QStringList opened;
  QStringList removed;
  QObject::connect(&page, &StartPage::recent_requested,
                   [&](const QString& path) { opened << path; });
  QObject::connect(&page, &StartPage::remove_requested,
                   [&](const QString& path) { removed << path; });
  QListView* view = page.recent_view();
  emit view->clicked(page.model()->index(1));
  ASSERT_EQ(opened, QStringList{QStringLiteral("/other/b.pdf")});  // 한 번 눌러 한 번만

  view->setCurrentIndex(page.model()->index(0));
  key_click(view, Qt::Key_Return);
  ASSERT_EQ(opened.size(), 2);
  EXPECT_EQ(opened.at(1), QStringLiteral("/docs/a.pdf"));
  key_click(view, Qt::Key_Delete);
  EXPECT_EQ(removed, QStringList{QStringLiteral("/docs/a.pdf")});
}

TEST(StartPageTest, ContextMenuRevealsPinsAndRemoves) {
  StartPage page;
  page.set_documents(two_docs(true));
  QStringList revealed;
  QList<std::pair<QString, bool>> pinned;
  QStringList removed;
  QObject::connect(&page, &StartPage::reveal_requested,
                   [&](const QString& path) { revealed << path; });
  QObject::connect(&page, &StartPage::pin_requested,
                   [&](const QString& path, bool on) { pinned.append({path, on}); });
  QObject::connect(&page, &StartPage::remove_requested,
                   [&](const QString& path) { removed << path; });

  QMenu menu;
  page.populate_menu(menu, QStringLiteral("/docs/a.pdf"));
  auto* reveal = menu.findChild<QAction*>(QStringLiteral("start_reveal"));
  auto* pin = menu.findChild<QAction*>(QStringLiteral("start_pin"));
  auto* remove = menu.findChild<QAction*>(QStringLiteral("start_remove"));
  ASSERT_NE(reveal, nullptr);
  ASSERT_NE(pin, nullptr);
  ASSERT_NE(remove, nullptr);
  EXPECT_EQ(pin->text(), QStringLiteral("고정"));
  reveal->trigger();
  pin->trigger();
  remove->trigger();
  EXPECT_EQ(revealed, QStringList{QStringLiteral("/docs/a.pdf")});
  ASSERT_EQ(pinned.size(), 1);
  EXPECT_TRUE(pinned.front().second);
  EXPECT_EQ(removed, QStringList{QStringLiteral("/docs/a.pdf")});

  QMenu second;
  page.populate_menu(second, QStringLiteral("/other/b.pdf"));
  auto* unpin = second.findChild<QAction*>(QStringLiteral("start_pin"));
  ASSERT_NE(unpin, nullptr);
  EXPECT_EQ(unpin->text(), QStringLiteral("고정 해제"));
  unpin->trigger();
  ASSERT_EQ(pinned.size(), 2);
  EXPECT_FALSE(pinned.back().second);
}

TEST(StartPageTest, ViewToggleSwitchesBetweenCardsAndList) {
  StartPage page;
  page.resize(1000, 700);
  page.show();
  page.set_documents(two_docs());
  QList<StartView> changes;
  QObject::connect(&page, &StartPage::view_mode_changed, [&](StartView v) { changes << v; });
  EXPECT_EQ(page.view_mode(), StartView::kCards);
  EXPECT_EQ(page.recent_view()->viewMode(), QListView::IconMode);
  EXPECT_EQ(page.view_toggle()->text(), QStringLiteral("목록으로 보기"));
  page.view_toggle()->click();
  EXPECT_EQ(page.view_mode(), StartView::kList);
  EXPECT_EQ(page.recent_view()->viewMode(), QListView::ListMode);
  EXPECT_EQ(page.view_toggle()->text(), QStringLiteral("카드로 보기"));
  EXPECT_EQ(page.recent_view()->visualRect(page.model()->index(0)).height(),
            RecentDelegate::kRowHeight);
  EXPECT_GE(page.recent_view()->visualRect(page.model()->index(0)).width(),
            page.recent_view()->viewport()->width() - 2)
      << "줄은 목록 폭 전체 (오른쪽 메타가 끝에 붙는다)";
  page.view_toggle()->click();
  EXPECT_EQ(changes, (QList<StartView>{StartView::kList, StartView::kCards}));
  page.set_view_mode(StartView::kList);  // 설정에서 복원: 신호 없음
  EXPECT_EQ(changes.size(), 2);
}

TEST(StartPageTest, DropAreaHighlightsAndAcceptsPdfOrImages) {
  StartPage page;
  page.resize(1000, 700);
  page.show();
  QStringList dropped;
  int rejected = 0;
  QObject::connect(&page, &StartPage::pdf_dropped, [&](const QString& path) { dropped << path; });
  QStringList images;
  QObject::connect(&page, &StartPage::drop_rejected, [&] { ++rejected; });
  QObject::connect(&page, &StartPage::images_dropped,
                   [&](const QStringList& paths) { images << paths; });
  const auto drop = [&](const QStringList& files) {
    QMimeData mime;
    QList<QUrl> urls;
    for (const QString& file : files) urls << QUrl::fromLocalFile(file);
    mime.setUrls(urls);
    const QPoint at = page.drop_zone()->geometry().center();
    QDragEnterEvent enter(drag_pos(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&page, &enter);
    EXPECT_TRUE(enter.isAccepted());
    EXPECT_TRUE(page.drop_highlighted());
    QDropEvent ev(QPointF(at), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&page, &ev);
    EXPECT_FALSE(page.drop_highlighted());
  };
  drop({QStringLiteral("/tmp/보고서.PDF")});
  drop({QStringLiteral("/tmp/photo.png"), QStringLiteral("/tmp/scan.JPG")});   // 새 PDF (#351)
  drop({QStringLiteral("/tmp/photo.png"), QStringLiteral("/tmp/notes.txt")});  // 섞이면 거절
  drop({QStringLiteral("/tmp/notes.txt")});
  EXPECT_EQ(dropped, QStringList{QStringLiteral("/tmp/보고서.PDF")});
  EXPECT_EQ(images,
            (QStringList{QStringLiteral("/tmp/photo.png"), QStringLiteral("/tmp/scan.JPG")}));
  EXPECT_EQ(rejected, 2);

  QMimeData text;
  text.setText(QStringLiteral("hello"));
  QDragEnterEvent enter(drag_pos(QPoint(10, 10)), Qt::CopyAction, &text, Qt::LeftButton,
                        Qt::NoModifier);
  enter.ignore();
  QApplication::sendEvent(&page, &enter);
  EXPECT_FALSE(enter.isAccepted()) << "파일이 아닌 끌기는 받지 않는다";
  EXPECT_FALSE(page.drop_highlighted());
}

TEST(StartPageTest, ButtonsRequestOpenAndMerge) {
  StartPage page;
  int opened = 0;
  int merged = 0;
  QObject::connect(&page, &StartPage::open_requested, [&] { ++opened; });
  QObject::connect(&page, &StartPage::merge_requested, [&] { ++merged; });
  page.open_button()->click();
  page.merge_button()->click();
  EXPECT_EQ(opened, 1);
  EXPECT_EQ(merged, 1);
  EXPECT_FALSE(page.open_button()->key_text().isEmpty()) << "Ctrl O / ⌘O 를 버튼 안에";
  page.set_merge_enabled(false);
  EXPECT_FALSE(page.merge_button()->isEnabled());
}

}  // namespace
}  // namespace onpdf::app

// 시작 화면 (docs/ux-improvement-plan.md 2단계): 최근 문서 목록·빈 목록 안내·버튼 신호

#include "start_page.h"

#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QShortcut>
#include <QStringList>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

TEST(StartPageTest, ShowsRecentFilesOrEmptyNotice) {
  StartPage page;
  page.show();
  page.set_recent({});
  EXPECT_EQ(page.recent_list()->count(), 0);
  EXPECT_FALSE(page.recent_list()->isVisible());
  EXPECT_TRUE(page.empty_label()->isVisible());

  page.set_recent({QStringLiteral("/docs/a.pdf"), QStringLiteral("/other/b.pdf")});
  ASSERT_EQ(page.recent_list()->count(), 2);
  EXPECT_TRUE(page.recent_list()->isVisible());
  EXPECT_FALSE(page.empty_label()->isVisible());
  EXPECT_TRUE(page.recent_list()->item(0)->text().startsWith(QStringLiteral("a.pdf")));
  EXPECT_EQ(page.recent_list()->item(1)->data(Qt::UserRole).toString(),
            QStringLiteral("/other/b.pdf"));
}

TEST(StartPageTest, ClickAndEnterOpenARecentFile) {
  StartPage page;
  page.show();
  page.set_recent({QStringLiteral("/docs/a.pdf"), QStringLiteral("/other/b.pdf")});
  QStringList requested;
  QObject::connect(&page, &StartPage::recent_requested,
                   [&](const QString& path) { requested << path; });
  auto* list = page.recent_list();
  emit list->itemClicked(list->item(1));
  ASSERT_EQ(requested.size(), 1);  // 한 번 눌러 한 번만 연다
  EXPECT_EQ(requested.at(0), QStringLiteral("/other/b.pdf"));

  list->setCurrentRow(0);
  const auto shortcuts = page.findChildren<QShortcut*>();
  ASSERT_FALSE(shortcuts.isEmpty());
  emit shortcuts.first()->activated();  // Enter
  ASSERT_EQ(requested.size(), 2);
  EXPECT_EQ(requested.at(1), QStringLiteral("/docs/a.pdf"));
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
  page.set_merge_enabled(false);
  EXPECT_FALSE(page.merge_button()->isEnabled());
}

}  // namespace
}  // namespace onpdf::app

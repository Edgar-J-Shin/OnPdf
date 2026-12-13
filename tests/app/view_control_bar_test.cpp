// 보기 조절 막대 (docs/ux-improvement-plan.md 2단계): 메뉴 동작 공유·배율 표시·배율 목록

#include "view_control_bar.h"

#include <QAction>
#include <QMenu>
#include <QToolButton>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

class ViewControlBarTest : public ::testing::Test {
 protected:
  ViewControlBarTest() {
    fit_width_.setObjectName(QStringLiteral("fit_width"));
    fit_width_.setCheckable(true);
    full_screen_.setObjectName(QStringLiteral("full_screen"));
    full_screen_.setCheckable(true);
    // 버튼 이름은 만들 때 동작 이름을 따르므로 이름을 정한 뒤에 만든다
    bar_ = std::make_unique<ViewControlBar>(
        ViewControlActions{&zoom_out_, &zoom_in_, &fit_width_, &fit_page_, &full_screen_});
  }
  QAction zoom_out_;
  QAction zoom_in_;
  QAction fit_width_;
  QAction fit_page_;
  QAction full_screen_;
  std::unique_ptr<ViewControlBar> bar_;
};

TEST_F(ViewControlBarTest, ButtonsShareTheMenuActions) {
  auto* fit = bar_->findChild<QToolButton*>(QStringLiteral("fit_width_button"));
  ASSERT_NE(fit, nullptr);
  EXPECT_EQ(fit->defaultAction(), &fit_width_);
  fit_width_.setChecked(true);
  EXPECT_TRUE(fit->isChecked());  // 메뉴 체크가 버튼에 그대로 보인다
  fit_width_.setEnabled(false);
  EXPECT_FALSE(fit->isEnabled());
  auto* full = bar_->findChild<QToolButton*>(QStringLiteral("full_screen_button"));
  ASSERT_NE(full, nullptr);
  int toggled = 0;
  QObject::connect(&full_screen_, &QAction::toggled, [&](bool) { ++toggled; });
  full->click();
  EXPECT_EQ(toggled, 1);
  EXPECT_TRUE(full_screen_.isChecked());
}

TEST_F(ViewControlBarTest, ShowsZoomOnlyWithDocument) {
  EXPECT_FALSE(bar_->zoom_button()->isEnabled());
  EXPECT_EQ(bar_->zoom_text(), QStringLiteral("—"));
  bar_->set_zoom(1.254, true);
  EXPECT_TRUE(bar_->zoom_button()->isEnabled());
  EXPECT_EQ(bar_->zoom_text(), QStringLiteral("125%"));
  bar_->set_zoom(2.0, false);
  EXPECT_FALSE(bar_->zoom_button()->isEnabled());
}

TEST_F(ViewControlBarTest, PresetMenuRequestsZoom) {
  QMenu* menu = bar_->zoom_button()->menu();
  ASSERT_NE(menu, nullptr);
  ASSERT_EQ(menu->actions().size(), ViewControlBar::presets().size());
  QList<double> requested;
  QObject::connect(bar_.get(), &ViewControlBar::zoom_requested,
                   [&](double zoom) { requested.append(zoom); });
  for (QAction* item : menu->actions()) {
    if (item->text() == QStringLiteral("200%")) item->trigger();
  }
  ASSERT_EQ(requested.size(), 1);
  EXPECT_DOUBLE_EQ(requested.at(0), 2.0);
}

}  // namespace
}  // namespace onpdf::app

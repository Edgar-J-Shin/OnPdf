// 보기 플로팅 바 (#326): 메뉴 동작 공유·배율 표시·배율 목록·좁을 때 단계적 축소

#include "view_control_bar.h"

#include <QAction>
#include <QMenu>
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::app {
namespace {

class ViewControlBarTest : public ::testing::Test {
 protected:
  ViewControlBarTest() {
    const struct {
      QAction* action;
      const char* name;
      bool checkable;
    } setup[] = {{&zoom_out_, "zoom_out", false},   {&zoom_in_, "zoom_in", false},
                 {&fit_width_, "fit_width", true},  {&one_page_, "one_page", true},
                 {&two_page_, "two_page", true},    {&reading_, "reading_mode", true},
                 {&dark_paper_, "dark_paper", true},  {&snapshot_, "tool_snapshot", true}};
    for (const auto& s : setup) {
      s.action->setObjectName(QLatin1String(s.name));
      s.action->setCheckable(s.checkable);
    }
    // 버튼 이름은 만들 때 동작 이름을 따르므로 이름을 정한 뒤에 만든다
    bar_ = std::make_unique<ViewControlBar>(ViewControlActions{
        &zoom_out_, &zoom_in_, &fit_width_, &one_page_, &two_page_, &reading_, &dark_paper_,
        &snapshot_});
  }
  design::ShellButton* button(const char* name) {
    return bar_->findChild<design::ShellButton*>(QLatin1String(name));
  }
  QAction zoom_out_, zoom_in_, fit_width_, one_page_, two_page_, reading_, dark_paper_, snapshot_;
  std::unique_ptr<ViewControlBar> bar_;
};

TEST_F(ViewControlBarTest, ButtonsShareTheMenuActions) {
  design::ShellButton* fit = button("fit_width_button");
  ASSERT_NE(fit, nullptr);
  EXPECT_EQ(fit->action(), &fit_width_);
  EXPECT_EQ(bar_->button_for(&fit_width_), fit);
  fit_width_.setChecked(true);
  EXPECT_TRUE(fit->isChecked());  // 메뉴 체크가 버튼에 그대로 보인다
  fit_width_.setEnabled(false);
  EXPECT_FALSE(fit->isEnabled());

  design::ShellButton* dark = button("dark_paper_button");
  ASSERT_NE(dark, nullptr);
  int toggled = 0;
  QObject::connect(&dark_paper_, &QAction::toggled, [&](bool) { ++toggled; });
  dark->click();
  EXPECT_EQ(toggled, 1);
  EXPECT_TRUE(dark_paper_.isChecked());
  EXPECT_TRUE(dark->isChecked());
  // 버튼은 스스로 뒤집지 않는다: 동작이 체크를 거부하면 버튼도 그대로
  dark_paper_.setEnabled(false);
  dark->click();
  EXPECT_EQ(toggled, 1);
  EXPECT_TRUE(dark->isChecked());
  // 글은 짧은 이름 (동작 글이 아니라 막대가 정한다)
  EXPECT_FALSE(dark->text().isEmpty());
  EXPECT_FALSE(dark->text().contains(QLatin1Char('&')));
}

TEST_F(ViewControlBarTest, SnapshotToolButtonFollowsItsAction) {  // (#395)
  design::ShellButton* snap = button("tool_snapshot_button");
  ASSERT_NE(snap, nullptr);
  EXPECT_EQ(snap->action(), &snapshot_);
  EXPECT_EQ(bar_->button_for(&snapshot_), snap);
  EXPECT_FALSE(snap->text().isEmpty());
  int triggered = 0;
  QObject::connect(&snapshot_, &QAction::triggered, [&](bool) { ++triggered; });
  snap->click();
  EXPECT_EQ(triggered, 1);
  EXPECT_TRUE(snapshot_.isChecked());
  snapshot_.setEnabled(false);  // 복사 권한이 없는 문서
  EXPECT_FALSE(snap->isEnabled());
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
  QMenu* menu = bar_->zoom_menu();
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

// 좁으면 읽기 모드·어두운 종이를 숨긴다. 폭은 막대가 말한 값으로 본다 (글꼴마다 다르다)
TEST_F(ViewControlBarTest, NarrowLevelHidesTheLastGroup) {
  bar_->set_zoom(1.0, true);
  const int full = bar_->required_width(0);
  const int narrow = bar_->required_width(1);
  EXPECT_LT(narrow, full);
  bar_->resize(bar_->sizeHint());
  bar_->show();
  EXPECT_EQ(bar_->sizeHint().width(), full);
  EXPECT_TRUE(button("reading_mode_button")->isVisibleTo(bar_.get()));
  // 버튼이 순서대로, 겹치지 않고, 막대 안에
  const auto expect_arranged = [&] {
    int x = 0;
    for (const char* name :
         {"zoom_out_button", "zoom_level", "zoom_in_button", "fit_width_button", "one_page_button",
          "two_page_button", "tool_snapshot_button", "reading_mode_button", "dark_paper_button"}) {
      design::ShellButton* b = button(name);
      ASSERT_NE(b, nullptr) << name;
      if (!b->isVisibleTo(bar_.get())) continue;
      EXPECT_GE(b->geometry().left(), x) << name;
      EXPECT_EQ(b->width(), b->sizeHint().width()) << name;
      x = b->geometry().left() + b->width();
    }
    EXPECT_LE(x, bar_->width());
  };
  expect_arranged();

  bar_->set_level(1);
  bar_->resize(bar_->sizeHint());
  EXPECT_EQ(bar_->sizeHint().width(), narrow);
  EXPECT_FALSE(button("reading_mode_button")->isVisibleTo(bar_.get()));
  EXPECT_FALSE(button("dark_paper_button")->isVisibleTo(bar_.get()));
  EXPECT_FALSE(button("tool_snapshot_button")->isVisibleTo(bar_.get()))
      << "스냅숏(#395)도 좁아지면 먼저 숨는다";
  EXPECT_TRUE(button("two_page_button")->isVisibleTo(bar_.get()));
  expect_arranged();
}

}  // namespace
}  // namespace onpdf::app

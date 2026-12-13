// 명령 팔레트 (docs/ux-improvement-plan.md 1번): 동작 모으기·걸러 내기·실행

#include "command_palette.h"

#include <QAction>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QToolBar>
#include <QTreeWidget>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

QString row_label(const CommandPalette& palette, int row) {
  QTreeWidgetItem* item = palette.list()->topLevelItem(row);
  return item != nullptr ? item->text(0) : QString();
}

void press(QWidget* target, Qt::Key key) {
  QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
  QCoreApplication::sendEvent(target, &down);
}

class CommandPaletteTest : public ::testing::Test {
 protected:
  CommandPaletteTest() {
    QMenu* page = bar_.addMenu(QStringLiteral("&Page"));
    rotate_ = page->addAction(QStringLiteral("Rotate &Right"));
    page->addSeparator();
    decorations_ = page->addAction(QStringLiteral("Page Numbers, Headers && &Watermark..."));
    QMenu* recent = page->addMenu(QStringLiteral("Open &Recent"));
    recent_file_ = recent->addAction(QStringLiteral("계약서.pdf"));
    hidden_ = page->addAction(QStringLiteral("Hidden"));
    hidden_->setVisible(false);
    QMenu* edit = bar_.addMenu(QStringLiteral("&Edit"));
    korean_ = edit->addAction(QStringLiteral("쪽 번호 넣기"));
    disabled_ = edit->addAction(QStringLiteral("Rotate Everything"));
    disabled_->setEnabled(false);
    toolbar_.setWindowTitle(QStringLiteral("Annotation"));
    toolbar_.addAction(rotate_);  // 메뉴와 겹치는 동작은 한 번만
    icon_only_ = toolbar_.addAction(QString());
    icon_only_->setToolTip(QStringLiteral("Highlight"));
  }

  QMenuBar bar_;
  QToolBar toolbar_;
  QAction* rotate_ = nullptr;
  QAction* decorations_ = nullptr;
  QAction* recent_file_ = nullptr;
  QAction* hidden_ = nullptr;
  QAction* korean_ = nullptr;
  QAction* disabled_ = nullptr;
  QAction* icon_only_ = nullptr;
};

TEST(CommandPaletteText, StripsMnemonicsButKeepsLiteralAmpersand) {
  EXPECT_EQ(strip_mnemonic(QStringLiteral("Rotate &Right")), QStringLiteral("Rotate Right"));
  EXPECT_EQ(strip_mnemonic(QStringLiteral("Headers && &Watermark")),
            QStringLiteral("Headers & Watermark"));
}

TEST_F(CommandPaletteTest, CollectsMenusSubmenusAndToolbarOnce) {
  const QList<PaletteCommand> commands = collect_commands(bar_, {&toolbar_});
  QStringList labels;
  for (const PaletteCommand& c : commands) labels << c.label;
  EXPECT_EQ(labels,
            (QStringList{QStringLiteral("Rotate Right"),
                         QStringLiteral("Page Numbers, Headers & Watermark..."),
                         QStringLiteral("계약서.pdf"), QStringLiteral("쪽 번호 넣기"),
                         QStringLiteral("Rotate Everything"), QStringLiteral("Highlight")}));
  EXPECT_EQ(commands[2].path, QStringLiteral("Page › Open Recent"));
  EXPECT_EQ(commands[5].path, QStringLiteral("Annotation"));
}

TEST_F(CommandPaletteTest, FiltersByInitialsAndRunsSelection) {
  CommandPalette palette(collect_commands(bar_, {&toolbar_}));
  palette.line_edit()->setText(QStringLiteral("ㅉㅂㅎ"));
  ASSERT_EQ(palette.list()->topLevelItemCount(), 1);
  EXPECT_EQ(row_label(palette, 0), QStringLiteral("쪽 번호 넣기"));

  int fired = 0;
  QObject::connect(korean_, &QAction::triggered, [&fired] { ++fired; });
  palette.show();
  press(palette.line_edit(), Qt::Key_Return);
  EXPECT_FALSE(palette.isVisible());
  QCoreApplication::processEvents();  // 실행은 다음 이벤트 루프에서
  EXPECT_EQ(fired, 1);
}

TEST_F(CommandPaletteTest, DisabledCommandsShowButAreSkipped) {
  CommandPalette palette(collect_commands(bar_, {&toolbar_}));
  palette.line_edit()->setText(QStringLiteral("rotate"));
  ASSERT_EQ(palette.list()->topLevelItemCount(), 2);
  // 비활성 동작은 목록에 보이지만 고를 수 없다
  EXPECT_EQ(palette.list()->currentItem()->text(0), QStringLiteral("Rotate Right"));
  press(palette.line_edit(), Qt::Key_Down);
  EXPECT_EQ(palette.list()->currentItem()->text(0), QStringLiteral("Rotate Right"));

  palette.line_edit()->setText(QStringLiteral("everything"));
  ASSERT_EQ(palette.list()->topLevelItemCount(), 1);
  EXPECT_EQ(palette.list()->currentItem(), nullptr);
  EXPECT_FALSE(palette.run_current());
}

TEST_F(CommandPaletteTest, NoMatchShowsEmptyState) {
  CommandPalette palette(collect_commands(bar_, {&toolbar_}));
  palette.show();
  palette.line_edit()->setText(QStringLiteral("zzzz"));
  EXPECT_EQ(palette.list()->topLevelItemCount(), 0);
  EXPECT_FALSE(palette.list()->isVisible());
}

}  // namespace
}  // namespace onpdf::app

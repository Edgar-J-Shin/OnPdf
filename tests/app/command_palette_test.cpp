// 명령 팔레트 (docs/ux-improvement-plan.md 1번): 동작 모으기·걸러 내기·실행

#include "command_palette.h"

#include <QAction>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMenuBar>
#include <QToolBar>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

// 보이는 줄: 구역 제목은 "# 제목"
QStringList rows(const CommandPalette& palette) {
  QStringList out;
  const QAbstractItemModel* model = palette.list()->model();
  for (int i = 0; i < model->rowCount(); ++i) {
    const QModelIndex index = model->index(i, 0);
    const bool command = index.data(CommandPalette::kIsCommandRole).toBool();
    out << (command ? QString() : QStringLiteral("# ")) + index.data().toString();
  }
  return out;
}
QStringList commands_in(const CommandPalette& palette) {
  QStringList out = rows(palette);
  out.removeIf([](const QString& r) { return r.startsWith(QStringLiteral("# ")); });
  return out;
}
QString current(const CommandPalette& palette) {
  return palette.list()->currentIndex().data().toString();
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
    rotate_->setObjectName(QStringLiteral("rotate_right"));
    rotate_->setProperty(kPaletteHintProperty, QStringLiteral("Turn the page"));
    page->addSeparator();
    decorations_ = page->addAction(QStringLiteral("Page Numbers, Headers && &Watermark..."));
    QMenu* recent = page->addMenu(QStringLiteral("Open &Recent"));
    recent_file_ = recent->addAction(QStringLiteral("계약서.pdf"));
    hidden_ = page->addAction(QStringLiteral("Hidden"));
    hidden_->setVisible(false);
    QMenu* edit = bar_.addMenu(QStringLiteral("&Edit"));
    korean_ = edit->addAction(QStringLiteral("쪽 번호 넣기"));
    korean_->setObjectName(QStringLiteral("numbers"));
    disabled_ = edit->addAction(QStringLiteral("Rotate Everything"));
    disabled_->setProperty(kPaletteHintProperty, QStringLiteral("Turn all pages"));
    disabled_->setStatusTip(QStringLiteral("Not allowed"));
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
  EXPECT_EQ(strip_mnemonic(QStringLiteral("열기(&O)...")), QStringLiteral("열기..."));
  EXPECT_EQ(strip_mnemonic(QStringLiteral("크기 (pt)")), QStringLiteral("크기 (pt)"));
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
  EXPECT_EQ(commands_in(palette), (QStringList{QStringLiteral("쪽 번호 넣기")}));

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
  ASSERT_EQ(commands_in(palette).size(), 2);
  // 비활성 동작은 목록에 보이지만 고를 수 없다
  EXPECT_EQ(current(palette), QStringLiteral("Rotate Right"));
  press(palette.line_edit(), Qt::Key_Down);
  EXPECT_EQ(current(palette), QStringLiteral("Rotate Right"));

  palette.line_edit()->setText(QStringLiteral("everything"));
  ASSERT_EQ(commands_in(palette).size(), 1);
  EXPECT_FALSE(palette.list()->currentIndex().isValid());
  EXPECT_FALSE(palette.run_current());
}

TEST_F(CommandPaletteTest, NoMatchShowsEmptyState) {
  CommandPalette palette(collect_commands(bar_, {&toolbar_}));
  palette.show();
  palette.line_edit()->setText(QStringLiteral("zzzz"));
  EXPECT_TRUE(rows(palette).isEmpty());
  EXPECT_FALSE(palette.list()->isVisible());
}

TEST_F(CommandPaletteTest, RecentCommandsComeFirstOnlyWithoutQuery) {
  const QStringList recent{QStringLiteral("gone"), QStringLiteral("numbers"), QString(),
                           QStringLiteral("numbers")};
  CommandPalette palette(collect_commands(bar_, {&toolbar_}), recent);
  const QStringList shown = rows(palette);
  ASSERT_GE(shown.size(), 4);
  EXPECT_TRUE(shown[0].startsWith(QStringLiteral("# ")));
  EXPECT_EQ(shown[1], QStringLiteral("쪽 번호 넣기"));
  EXPECT_TRUE(shown[2].startsWith(QStringLiteral("# ")));
  EXPECT_EQ(shown.count(QStringLiteral("쪽 번호 넣기")), 1) << "아래 구역에 다시 나오지 않는다";
  EXPECT_EQ(current(palette), QStringLiteral("쪽 번호 넣기"));
  // ↓ 는 구역 제목을 건너뛰고, ↑ 는 맨 위에서 멈춘다
  press(palette.line_edit(), Qt::Key_Down);
  EXPECT_EQ(current(palette), QStringLiteral("Rotate Right"));
  press(palette.line_edit(), Qt::Key_Up);
  press(palette.line_edit(), Qt::Key_Up);
  EXPECT_EQ(current(palette), QStringLiteral("쪽 번호 넣기"));
  // 질의가 있으면 구역은 하나
  palette.line_edit()->setText(QStringLiteral("rotate"));
  int sections = 0;
  for (const QString& r : rows(palette)) sections += r.startsWith(QStringLiteral("# ")) ? 1 : 0;
  EXPECT_EQ(sections, 1);
}

TEST_F(CommandPaletteTest, RunReportsTheStableId) {
  QStringList ran;
  for (const QString& query : {QStringLiteral("rotate r"), QStringLiteral("계약서")}) {
    CommandPalette palette(collect_commands(bar_, {&toolbar_}));
    QObject::connect(&palette, &CommandPalette::command_run,
                     [&ran](const QString& id) { ran << id; });
    palette.line_edit()->setText(query);
    EXPECT_TRUE(palette.run_current());
  }
  // 이름 없는 동작(최근 파일)은 빈 id 로만 알린다 — 문서 이름이 새지 않는다
  EXPECT_EQ(ran, (QStringList{QStringLiteral("rotate_right"), QString()}));
}

TEST_F(CommandPaletteTest, SecondLineIsReasonThenHintThenPath) {
  const QList<PaletteCommand> commands = collect_commands(bar_, {&toolbar_});
  EXPECT_EQ(commands[0].hint, QStringLiteral("Turn the page"));
  EXPECT_EQ(commands[1].hint, QStringLiteral("Page"));
  EXPECT_EQ(commands[4].hint, QStringLiteral("Not allowed"));
}

TEST_F(CommandPaletteTest, InitialsBadgeShowsForConsonantQueries) {
  CommandPalette palette(collect_commands(bar_, {&toolbar_}));
  EXPECT_TRUE(palette.initials_badge()->isHidden());
  palette.line_edit()->setText(QStringLiteral("ㅉㅂ"));
  EXPECT_FALSE(palette.initials_badge()->isHidden());
  palette.line_edit()->setText(QStringLiteral("쪽ㅂ"));
  EXPECT_TRUE(palette.initials_badge()->isHidden());
}

}  // namespace
}  // namespace onpdf::app

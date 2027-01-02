// 상단 바·작업 탭·메뉴 막대 숨김 (#323 1단계): Figma 시안의 화면 셸
#include "top_bar.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "command_palette.h"
#include "design/platform.h"
#include "design/shell_widgets.h"
#include "document_tab_bar.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "input_helpers.h"
#include "main_window.h"
#include "settings.h"
#include "tool_strip.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QFile>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStatusBar>
#include <QToolBar>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;

using onpdf::test::click;
using onpdf::test::key;
using onpdf::test::key_click;

// ---------------------------------------------------------------- 위젯 단독

TEST(ShellWidgets, TabStripSelectsByClickAndArrowKeys) {
  design::TabStrip strip(design::TabStrip::Style::kSegment);
  strip.add_tab(QStringLiteral("View"), QStringLiteral("a"));
  strip.add_tab(QStringLiteral("Annotate"), QStringLiteral("b"));
  strip.add_tab(QStringLiteral("Edit"), QStringLiteral("c"));
  strip.set_current(0);
  strip.show();
  int changed = 0, last_changed = -1, again = 0;
  QObject::connect(&strip, &design::TabStrip::current_changed, &strip, [&](int index) {
    ++changed;
    last_changed = index;
  });
  QObject::connect(&strip, &design::TabStrip::reselected, &strip, [&](int) { ++again; });
  EXPECT_TRUE(strip.item(0)->isChecked());
  EXPECT_EQ(strip.item(1)->objectName(), QStringLiteral("b"));
  EXPECT_EQ(strip.item(1)->accessibleName(), QStringLiteral("Annotate"));

  strip.item(1)->click();
  EXPECT_EQ(strip.current(), 1);
  EXPECT_TRUE(strip.item(1)->isChecked());
  EXPECT_FALSE(strip.item(0)->isChecked());
  ASSERT_EQ(changed, 1);
  EXPECT_EQ(last_changed, 1);

  strip.item(1)->click();  // 고른 항목을 다시 누른다: 선택은 그대로, reselected
  EXPECT_EQ(strip.current(), 1);
  EXPECT_TRUE(strip.item(1)->isChecked());
  EXPECT_EQ(changed, 1);
  EXPECT_EQ(again, 1);

  // 탭 순서에서는 고른 항목 한 칸, 화살표로 옆 항목 (비활성은 건너뛴다, 끝에서 돌지 않는다)
  EXPECT_EQ(strip.item(1)->focusPolicy(), Qt::TabFocus);
  EXPECT_EQ(strip.item(0)->focusPolicy(), Qt::NoFocus);
  QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
  QApplication::sendEvent(strip.item(1), &left);
  EXPECT_EQ(strip.current(), 0);
  QApplication::sendEvent(strip.item(0), &left);
  EXPECT_EQ(strip.current(), 0);
  strip.set_tab_enabled(1, false);
  QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
  QApplication::sendEvent(strip.item(0), &right);
  EXPECT_EQ(strip.current(), 2);
  EXPECT_EQ(changed, 3);

  strip.set_current(0);  // 코드로 고르면 신호가 없다
  EXPECT_EQ(changed, 3);
}

TEST(ShellWidgets, ButtonStateFeedsTheStateTable) {
  design::ShellButton button(design::ShellButton::Variant::kPrimary, QStringLiteral("Save"));
  button.show();
  int clicked = 0;
  QObject::connect(&button, &QAbstractButton::clicked, &button, [&] { ++clicked; });
  EXPECT_FALSE(button.button_state().hovered);
  QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
  QApplication::sendEvent(&button, &enter);
  EXPECT_TRUE(button.button_state().hovered);
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&button, &leave);
  EXPECT_FALSE(button.button_state().hovered);

  click(&button);
  EXPECT_EQ(clicked, 1);
  button.set_busy(true);  // 처리 중: 누름을 무시한다
  EXPECT_TRUE(button.button_state().busy);
  click(&button);
  key_click(&button, Qt::Key_Space);
  EXPECT_EQ(clicked, 1);
  button.set_busy(false);
  button.setEnabled(false);
  EXPECT_FALSE(button.button_state().enabled);
  click(&button);
  EXPECT_EQ(clicked, 1);

  // 그리기: 주요 버튼 가운데는 brand 계열 바탕 (글자 밖 왼쪽 가장자리 근처를 본다)
  button.setEnabled(true);
  const QImage image = button.grab().toImage();
  const QColor edge = image.pixelColor(4, image.height() / 2);
  const design::Rgba brand = design::current().shell.brand;
  EXPECT_NEAR(edge.red(), brand.r, 2);
  EXPECT_NEAR(edge.green(), brand.g, 2);
  EXPECT_NEAR(edge.blue(), brand.b, 2);
}

TEST(ShellWidgets, StatusChipAndSearchFieldSizeToTheirText) {
  design::StatusChip chip;
  EXPECT_EQ(chip.sizeHint().width(), 0);
  chip.set(QStringLiteral("Unsaved"), design::StatusChip::Tone::kWarn);
  const int warn_width = chip.sizeHint().width();
  EXPECT_GT(warn_width, 0);
  EXPECT_EQ(chip.text(), QStringLiteral("Unsaved"));
  EXPECT_EQ(chip.accessibleName(), QStringLiteral("Unsaved"));
  chip.set(QStringLiteral("Unsaved"), design::StatusChip::Tone::kNeutral);  // 점이 없다
  EXPECT_LT(chip.sizeHint().width(), warn_width);

  design::SearchField field;
  field.set_placeholder(QStringLiteral("Search features"));
  const int plain = field.sizeHint().width();
  field.set_key_text(QStringLiteral("Ctrl+K"));
  EXPECT_GT(field.sizeHint().width(), plain);
  EXPECT_LT(field.minimumSizeHint().width(), field.sizeHint().width());
  int clicked = 0;
  QObject::connect(&field, &QAbstractButton::clicked, &field, [&] { ++clicked; });
  field.show();
  key_click(&field, Qt::Key_Space);
  EXPECT_EQ(clicked, 1);
}

// ---------------------------------------------------------------- 창

class TopBarTest : public ::testing::Test {
 protected:
  TopBarTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1100, 800);
    window_.show();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  TopBar* bar() { return window_.top_bar(); }
  bool open_path(const std::filesystem::path& path) {
    const QString file = QString::fromStdString(onpdf::path_to_utf8(path.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(path)));
    return spin_until([&] {
      return window_.windowTitle().contains(file) && window_.document_view()->has_document();
    });
  }
  bool open(const char* name) { return open_path(testdata(name)); }
  std::filesystem::path open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    EXPECT_TRUE(open_path(copy));
    return copy;
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool in_tool_strip(AnnotationTool tool) {
    return window_.tool_strip()->tool_button(tool) != nullptr;
  }
  void click_tab(const char* name) {
    auto* item = bar()->findChild<QAbstractButton*>(QLatin1String(name));
    ASSERT_NE(item, nullptr) << name;
    click(item);
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(TopBarTest, HidesDocumentControlsWithoutADocument) {
  ASSERT_NE(bar(), nullptr);
  EXPECT_EQ(bar()->objectName(), QStringLiteral("top_bar"));
  EXPECT_EQ(bar()->height(), design::current().shell_metrics.top_bar_height);
  EXPECT_TRUE(bar()->isVisible());
  EXPECT_NE(bar()->findChild<QWidget*>(QStringLiteral("top_bar_logo")), nullptr);
  EXPECT_FALSE(bar()->work_tabs()->isVisible());
  EXPECT_FALSE(bar()->save_chip()->isVisible());
  EXPECT_FALSE(bar()->save_button()->isVisible());
  EXPECT_TRUE(bar()->search_field()->isVisible());  // 기능 검색은 늘 있다
  EXPECT_TRUE(bar()->document_title().isEmpty());
  for (int i = 0; i < kWorkTabCount; ++i)
    EXPECT_FALSE(window_.work_tab_action(static_cast<WorkTab>(i))->isEnabled());
  // 상단 바가 메뉴 막대 아래·문서 위에 있다 (도구 막대 영역은 쓰지 않는다)
  EXPECT_TRUE(window_.findChildren<QToolBar*>(QStringLiteral("workspace_toolbar")).isEmpty());
  EXPECT_EQ(window_.statusBar()->findChild<QWidget*>(QStringLiteral("save_state")), nullptr);
}

TEST_F(TopBarTest, ShowsFileNameAndSaveState) {
  const auto copy = open_copy("simple.pdf");
  EXPECT_EQ(bar()->document_title(), QStringLiteral("simple.pdf"));
  EXPECT_TRUE(bar()->work_tabs()->isVisible());
  EXPECT_TRUE(bar()->save_button()->isVisible());
  EXPECT_FALSE(bar()->save_button()->isEnabled());  // 바뀐 것이 없다
  EXPECT_TRUE(bar()->save_chip()->isVisible());
  EXPECT_EQ(bar()->save_chip()->objectName(), QStringLiteral("save_state"));
  EXPECT_EQ(bar()->save_state_text(), QStringLiteral("저장됨"));
  EXPECT_EQ(bar()->save_chip()->tone(), design::StatusChip::Tone::kGood);

  ASSERT_TRUE(window_.rotate_pages({0}, 1));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_EQ(bar()->save_state_text(), QStringLiteral("저장 안 된 변경 1개"));
  EXPECT_EQ(window_.save_state_text(), bar()->save_state_text());
  EXPECT_EQ(bar()->save_chip()->tone(), design::StatusChip::Tone::kWarn);
  ASSERT_TRUE(bar()->save_button()->isEnabled());

  // 상단 바 저장 = 파일 > 저장. 저장하는 동안 처리 중
  click(bar()->save_button());
  EXPECT_TRUE(window_.saving());
  EXPECT_TRUE(bar()->save_button()->is_busy());
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  EXPECT_FALSE(bar()->save_button()->is_busy());
  EXPECT_FALSE(bar()->save_button()->isEnabled());
  EXPECT_EQ(bar()->save_state_text(), QStringLiteral("저장됨"));
  EXPECT_EQ(bar()->save_chip()->tone(), design::StatusChip::Tone::kGood);
  EXPECT_FALSE(window_.isWindowModified());
}

// 상단 바의 보이는 자식이 왼쪽부터 순서대로, 겹치지 않고, 바 안에 있다
void expect_arranged(TopBar* bar) {
  int x = 0;
  for (const char* name : {"top_bar_logo", "document_tabs", "work_tabs", "save_state",
                           "command_search", "top_save", "menu_button"}) {
    auto* w = bar->findChild<QWidget*>(QLatin1String(name));
    ASSERT_NE(w, nullptr) << name;
    if (!w->isVisibleTo(bar) || w->width() == 0) continue;
    EXPECT_GE(w->geometry().left(), x) << name << " at width " << bar->width();
    x = w->geometry().left() + w->width();
  }
  EXPECT_LE(x, bar->width());
  EXPECT_GE(bar->search_field()->width(), bar->search_field()->minimumSizeHint().width());
  EXPECT_EQ(bar->work_tabs()->width(), bar->work_tabs()->sizeHint().width());
  EXPECT_EQ(bar->save_button()->width(), bar->save_button()->sizeHint().width());
}

// 좁아지면 저장 상태는 점만(글은 툴팁) 남고, 선언한 최소 폭에서도 탭·검색 배지·저장이 온전하다.
// 글꼴 폭은 플랫폼마다 달라(#324 CI) 폭은 바가 스스로 말한 값으로 잡는다
TEST(TopBarLayout, FoldsStepByStepDownToItsMinimumWidth) {
  TopBar bar;
  bar.set_document(QStringLiteral("a-rather-long-document-name.pdf"), QStringLiteral("/tmp/a.pdf"));
  bar.set_save_state(QStringLiteral("저장 안 된 변경 1개"), design::StatusChip::Tone::kWarn);
  bar.set_compact_menu(true);  // "⋯" 까지 보이는 가장 넓은 구성
  const int min_w = bar.minimumSizeHint().width();
  const int full_w = bar.sizeHint().width();
  ASSERT_LT(min_w, full_w);

  bar.resize(full_w, bar.sizeHint().height());
  bar.show();
  test::pump_events(10);
  EXPECT_FALSE(bar.save_chip()->compact());
  EXPECT_TRUE(bar.save_chip()->toolTip().isEmpty());
  expect_arranged(&bar);
  // 넓으면 탭이 창 가운데
  EXPECT_NEAR(bar.work_tabs()->geometry().center().x(), full_w / 2, 1);

  for (int w = full_w; w >= min_w; w -= 7) {
    bar.resize(w, bar.height());
    test::pump_events(1);
    expect_arranged(&bar);
  }
  bar.resize(min_w, bar.height());
  test::pump_events(10);
  expect_arranged(&bar);
  EXPECT_TRUE(bar.save_chip()->compact());
  EXPECT_EQ(bar.save_chip()->toolTip(), QStringLiteral("저장 안 된 변경 1개"));
  EXPECT_EQ(bar.save_state_text(), QStringLiteral("저장 안 된 변경 1개"));

  bar.resize(full_w, bar.height());
  test::pump_events(10);
  EXPECT_FALSE(bar.save_chip()->compact());
  expect_arranged(&bar);

  // 글이 바뀌면 다시 놓는다
  bar.set_save_state(QStringLiteral("저장됨"), design::StatusChip::Tone::kGood);
  test::pump_events(10);
  expect_arranged(&bar);
  bar.clear_document();
  test::pump_events(10);
  expect_arranged(&bar);
}

// 좁은 화면(1280px 를 반으로 나눈 창)에서도 상단 바가 창 최소 폭을 밀어내지 않는다
TEST_F(TopBarTest, FitsInANarrowWindow) {
  ASSERT_TRUE(open("simple.pdf"));
  ASSERT_TRUE(window_.rotate_pages({0}, 1));  // 가장 긴 칩 글 ("저장 안 된 변경 1개")
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  window_.set_compact_menu_for_testing(true);
  EXPECT_LE(bar()->minimumSizeHint().width(), 640);
  EXPECT_LE(window_.minimumSizeHint().width(), 640);
  expect_arranged(bar());
  window_.resize(640, 700);
  ASSERT_TRUE(spin_until([&] { return bar()->width() <= 640; }));
  test::pump_events(10);
  expect_arranged(bar());
  EXPECT_TRUE(bar()->work_tabs()->isVisible());
  EXPECT_TRUE(bar()->save_button()->isVisible());
  window_.resize(1100, 700);
  ASSERT_TRUE(spin_until([&] { return bar()->width() >= 1100; }));
  test::pump_events(10);
  expect_arranged(bar());
  EXPECT_FALSE(bar()->save_chip()->compact());
}

TEST_F(TopBarTest, WorkTabsSwitchToolStripAndPageOrganizer) {
  ASSERT_TRUE(open("simple.pdf"));
  ToolStrip* tools = window_.tool_strip();
  // 기본: 보기 — 도구 줄 숨김
  EXPECT_EQ(window_.work_tab(), WorkTab::kView);
  EXPECT_EQ(bar()->current_tab(), WorkTab::kView);
  EXPECT_FALSE(tools->isVisible());
  for (int i = 0; i < kWorkTabCount; ++i)
    EXPECT_TRUE(window_.work_tab_action(static_cast<WorkTab>(i))->isEnabled());

  click_tab("work_tab_annotate");
  EXPECT_EQ(window_.work_tab(), WorkTab::kAnnotate);
  EXPECT_TRUE(window_.work_tab_action(WorkTab::kAnnotate)->isChecked());
  EXPECT_TRUE(tools->isVisible());
  EXPECT_TRUE(in_tool_strip(AnnotationTool::kHighlight));
  EXPECT_FALSE(in_tool_strip(AnnotationTool::kText));
  // 도구 줄은 문서 보기 안에 뜬다 (#330)
  EXPECT_EQ(tools->parentWidget(), window_.document_view()->viewport());
  EXPECT_EQ(tools->y() + tools->shadow_extent(), design::current().shell_metrics.tool_strip_margin);

  click_tab("work_tab_edit");
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  EXPECT_TRUE(in_tool_strip(AnnotationTool::kText));
  EXPECT_FALSE(in_tool_strip(AnnotationTool::kHighlight));

  click_tab("work_tab_pages");
  EXPECT_EQ(window_.work_tab(), WorkTab::kPages);
  EXPECT_TRUE(window_.page_organizer_visible());
  EXPECT_TRUE(window_.page_organizer_action()->isChecked());
  EXPECT_FALSE(tools->isVisible());
  EXPECT_FALSE(window_.document_view()->isVisible());
  // 쪽 정리 동작을 끄면 마지막 문서 탭(편집)으로
  window_.page_organizer_action()->trigger();
  EXPECT_FALSE(window_.page_organizer_visible());
  EXPECT_EQ(window_.work_tab(), WorkTab::kEdit);
  EXPECT_EQ(bar()->current_tab(), WorkTab::kEdit);
  EXPECT_TRUE(window_.work_tab_action(WorkTab::kEdit)->isChecked());
  EXPECT_TRUE(tools->isVisible());
  EXPECT_TRUE(window_.document_view()->isVisible());
  // 쪽 정리 동작을 켜면 페이지 탭
  window_.set_page_organizer(true);
  EXPECT_EQ(bar()->current_tab(), WorkTab::kPages);
  EXPECT_TRUE(window_.work_tab_action(WorkTab::kPages)->isChecked());

  // 보기 메뉴 동작·단축키 (Ctrl/⌘+Alt+1~4)
  window_.work_tab_action(WorkTab::kView)->trigger();
  EXPECT_EQ(window_.work_tab(), WorkTab::kView);
  EXPECT_EQ(bar()->current_tab(), WorkTab::kView);
  EXPECT_FALSE(window_.page_organizer_visible());
  EXPECT_EQ(window_.work_tab_action(WorkTab::kView)->shortcut(),
            design::shortcut(design::Shortcut::kWorkTab1));
  EXPECT_EQ(window_.work_tab_action(WorkTab::kPages)->shortcut(),
            design::shortcut(design::Shortcut::kWorkTab4));
}

TEST_F(TopBarTest, LastDocumentTabIsRestored) {
  ASSERT_TRUE(open("simple.pdf"));
  click_tab("work_tab_annotate");
  click_tab("work_tab_pages");  // 페이지 탭은 기억하지 않는다 (문서가 있어야 한다)
  EXPECT_EQ(Settings().work_tab(), QStringLiteral("annotate"));
  MainWindow other(worker_, dispatcher_);
  EXPECT_EQ(other.work_tab(), WorkTab::kAnnotate);
  EXPECT_EQ(other.top_bar()->current_tab(), WorkTab::kAnnotate);
  // 문서 없이 페이지 탭은 열리지 않는다
  other.set_work_tab(WorkTab::kPages);
  EXPECT_EQ(other.work_tab(), WorkTab::kAnnotate);
  EXPECT_FALSE(other.page_organizer_visible());
}

TEST_F(TopBarTest, OldWorkspaceSettingMigrates) {
  const QString saved = Settings::default_path();
  const struct {
    const char* old_value;
    const char* tab;
  } cases[] = {
      {"review", "annotate"}, {"all", "edit"}, {"edit", "edit"}, {"read", "view"}, {"???", "view"}};
  for (const auto& c : cases) {
    SCOPED_TRACE(c.old_value);
    const QString ini = QString::fromStdString(onpdf::path_to_utf8(
        dir_ / (std::string(c.tab) + "-" + std::to_string(&c - cases) + ".ini").c_str()));
    {
      QSettings raw(ini, QSettings::IniFormat);
      raw.setValue(QStringLiteral("view/workspace"), QString::fromLatin1(c.old_value));
    }
    Settings::set_default_path(ini);
    {
      Settings s;
      EXPECT_EQ(s.work_tab(), QLatin1String(c.tab));
    }
    QSettings raw(ini, QSettings::IniFormat);
    EXPECT_FALSE(raw.contains(QStringLiteral("view/workspace")));  // 한 번만 옮긴다
    EXPECT_EQ(raw.value(QStringLiteral("general/work_tab")).toString(), QLatin1String(c.tab));
  }
  Settings::set_default_path(saved);
}

TEST_F(TopBarTest, SearchFieldOpensTheCommandPalette) {
  EXPECT_EQ(bar()->search_field()->objectName(), QStringLiteral("command_search"));
  EXPECT_EQ(bar()->search_field()->key_text(),
            design::shortcut_text(design::shortcut(design::Shortcut::kCommandPalette)));
  click(bar()->search_field());
  auto* palette = window_.findChild<CommandPalette*>(QStringLiteral("command_palette"));
  ASSERT_NE(palette, nullptr);
  EXPECT_TRUE(palette->isVisible());
  palette->close();
}

TEST_F(TopBarTest, CompactMenuHidesTheMenuBarButKeepsShortcuts) {
  // Windows 형태를 어느 플랫폼에서든 켜 본다
  window_.set_compact_menu_for_testing(true);
  EXPECT_TRUE(window_.compact_menu());
  EXPECT_FALSE(window_.menuBar()->isVisible());
  EXPECT_TRUE(bar()->menu_button()->isVisible());
  EXPECT_FALSE(bar()->menu_button()->accessibleName().isEmpty());

  // 메뉴 트리의 단축키 있는 동작은 전부 창에 붙어 있다 (숨긴 메뉴 막대는 단축키를 맞추지 않는다)
  int with_shortcut = 0;
  std::function<void(QMenu*)> walk = [&](QMenu* menu) {
    for (QAction* a : menu->actions()) {
      if (a->menu() != nullptr) {
        walk(a->menu());
      } else if (!a->isSeparator() && !a->shortcut().isEmpty()) {
        ++with_shortcut;
        EXPECT_TRUE(window_.actions().contains(a)) << a->text().toStdString();
      }
    }
  };
  for (QAction* top : window_.menuBar()->actions()) walk(top->menu());
  EXPECT_GT(with_shortcut, 10);

  // "⋯" 는 최상위 메뉴들을 하위 메뉴로 띄운다
  click(bar()->menu_button());
  QMenu* more = window_.more_menu();
  ASSERT_NE(more, nullptr);
  EXPECT_TRUE(more->isVisible());
  EXPECT_EQ(more->actions(), window_.menuBar()->actions());
  for (QAction* a : more->actions()) EXPECT_NE(a->menu(), nullptr);
  more->close();
  ASSERT_TRUE(spin_until([&] { return window_.more_menu() == nullptr; }));

  // Alt 만 눌렀다 떼면 같은 메뉴, 다른 키가 끼면 열지 않는다
  QWidget* target = window_.document_view();
  key(target, QEvent::KeyPress, Qt::Key_Alt);
  key(target, QEvent::KeyPress, Qt::Key_F, Qt::AltModifier);
  key(target, QEvent::KeyRelease, Qt::Key_F, Qt::AltModifier);
  key(target, QEvent::KeyRelease, Qt::Key_Alt);
  EXPECT_EQ(window_.more_menu(), nullptr);
  key(target, QEvent::KeyPress, Qt::Key_Alt);
  key(target, QEvent::KeyRelease, Qt::Key_Alt);
  ASSERT_NE(window_.more_menu(), nullptr);
  window_.more_menu()->close();
  ASSERT_TRUE(spin_until([&] { return window_.more_menu() == nullptr; }));

  // 끄면 메뉴 막대가 돌아오고 Alt 는 가로채지 않는다
  window_.set_compact_menu_for_testing(false);
  EXPECT_FALSE(bar()->menu_button()->isVisible());
  EXPECT_FALSE(window_.menuBar()->isHidden());
  key(target, QEvent::KeyPress, Qt::Key_Alt);
  key(target, QEvent::KeyRelease, Qt::Key_Alt);
  EXPECT_EQ(window_.more_menu(), nullptr);
}

TEST_F(TopBarTest, ShortcutsAreUnique) {
  ASSERT_TRUE(open("simple.pdf"));
  QHash<QString, QString> seen;  // 단축키 → 동작 이름
  std::function<void(QMenu*)> walk = [&](QMenu* menu) {
    for (QAction* a : menu->actions()) {
      if (a->menu() != nullptr) {
        walk(a->menu());
        continue;
      }
      for (const QKeySequence& keys : a->shortcuts()) {
        if (keys.isEmpty()) continue;
        const QString text = keys.toString(QKeySequence::PortableText);
        const QString name = a->text();
        if (seen.contains(text) && seen.value(text) != name)
          ADD_FAILURE() << text.toStdString() << ": " << seen.value(text).toStdString() << " / "
                        << name.toStdString();
        seen.insert(text, name);
      }
    }
  };
  for (QAction* top : window_.menuBar()->actions()) walk(top->menu());
  for (design::Shortcut tab : {design::Shortcut::kWorkTab1, design::Shortcut::kWorkTab2,
                               design::Shortcut::kWorkTab3, design::Shortcut::kWorkTab4})
    EXPECT_TRUE(seen.contains(design::shortcut(tab).toString(QKeySequence::PortableText)));
}

// 문서 탭 막대 (#483): 탭마다 버튼, 지금 탭 = checked, 좁으면 줄고 그래도 모자라면 "⋯ N" 메뉴
TEST(DocumentTabBarLayout, ShrinksThenOverflowsKeepingTheCurrentTabVisible) {
  DocumentTabBar bar;
  QList<DocumentTabItem> items;
  for (int i = 0; i < 8; ++i)
    items.append({QStringLiteral("document-%1.pdf").arg(i), QStringLiteral("/tmp/d%1.pdf").arg(i),
                  i == 2});
  bar.set_tabs(items, 6);
  EXPECT_EQ(bar.count(), 8);
  EXPECT_EQ(bar.current(), 6);
  EXPECT_EQ(bar.current_title(), QStringLiteral("document-6.pdf"));
  auto* tab6 = bar.findChild<QAbstractButton*>(QStringLiteral("document_tab_6"));
  ASSERT_NE(tab6, nullptr);
  EXPECT_TRUE(tab6->isChecked());
  EXPECT_EQ(tab6->toolTip(), QStringLiteral("/tmp/d6.pdf"));
  auto* tab2 = bar.findChild<QAbstractButton*>(QStringLiteral("document_tab_2"));
  ASSERT_NE(tab2, nullptr);
  EXPECT_TRUE(tab2->accessibleName().contains(QStringLiteral("document-2.pdf")));
  EXPECT_NE(tab2->accessibleName(), QStringLiteral("document-2.pdf"));  // 수정됨

  // 넓으면 전부 자연 폭
  bar.resize(bar.sizeHint().width(), bar.sizeHint().height());
  bar.show();
  EXPECT_EQ(bar.overflow_count(), 0);
  // 줄어들되 96px 아래로는 안 간다
  bar.resize(8 * (DocumentTabBar::kMinTabWidth + 4) + 60, bar.height());
  for (auto* b : bar.findChildren<QAbstractButton*>(QRegularExpression("^document_tab_\\d+$")))
    if (b->isVisible()) EXPECT_GE(b->width(), DocumentTabBar::kMinTabWidth);
  // 아주 좁으면 메뉴로 넘기고, 지금 탭(6)은 남는다
  bar.resize(3 * DocumentTabBar::kMinTabWidth + 40, bar.height());
  EXPECT_GT(bar.overflow_count(), 0);
  EXPECT_TRUE(tab6->isVisible());
  auto* more = bar.findChild<QAbstractButton*>(QStringLiteral("document_tabs_more"));
  ASSERT_NE(more, nullptr);
  EXPECT_TRUE(more->isVisible());
  EXPECT_TRUE(bar.findChild<QAbstractButton*>(QStringLiteral("document_tab_new"))->isVisible());

  // 신호: 누르기 = 고르기, 닫기 단추·가운데 단추 = 닫기
  QList<int> chosen, closed;
  QObject::connect(&bar, &DocumentTabBar::current_requested, [&](int i) { chosen.append(i); });
  QObject::connect(&bar, &DocumentTabBar::close_requested, [&](int i) { closed.append(i); });
  click(tab6);
  EXPECT_EQ(chosen, QList<int>{6});
  auto* close6 = tab6->findChild<QAbstractButton*>(QStringLiteral("document_tab_close"));
  ASSERT_NE(close6, nullptr);
  close6->click();
  QMouseEvent press(QEvent::MouseButtonPress, QPointF(10, 10), tab6->mapToGlobal(QPointF(10, 10)),
                    Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
  QApplication::sendEvent(tab6, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, QPointF(10, 10),
                      tab6->mapToGlobal(QPointF(10, 10)), Qt::MiddleButton, Qt::NoButton,
                      Qt::NoModifier);
  QApplication::sendEvent(tab6, &release);
  EXPECT_EQ(closed, (QList<int>{6, 6}));

  // 목록이 줄면 남는 버튼은 사라진다
  bar.set_tabs({items[0]}, 0);
  test::pump_events(10);  // 지운 버튼은 deleteLater
  EXPECT_EQ(bar.findChild<QAbstractButton*>(QStringLiteral("document_tab_3")), nullptr);
  EXPECT_EQ(bar.overflow_count(), 0);
}

// 끌어 순서 바꾸기 (#486): 문턱을 넘긴 끌기는 클릭이 아니고, 놓은 자리로 move_requested(from, to)
namespace {
// 막대 좌표 from_x → to_x 로 끈다. 버튼이 마우스를 따라 움직이므로 단계마다 지금 자리로 바꾼다
void drag_tab(QWidget* tab, int from_x, int to_x) {
  const int y = tab->height() / 2;
  const auto send = [tab, y](QEvent::Type type, int bar_x, Qt::MouseButton button,
                             Qt::MouseButtons buttons) {
    const QPointF local(bar_x - tab->x(), y);
    QMouseEvent ev(type, local, tab->mapToGlobal(local), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(tab, &ev);
  };
  send(QEvent::MouseButtonPress, from_x, Qt::LeftButton, Qt::LeftButton);
  const int step = to_x > from_x ? 10 : -10;
  for (int x = from_x + step; step > 0 ? x < to_x : x > to_x; x += step)
    send(QEvent::MouseMove, x, Qt::NoButton, Qt::LeftButton);
  send(QEvent::MouseMove, to_x, Qt::NoButton, Qt::LeftButton);
  send(QEvent::MouseButtonRelease, to_x, Qt::LeftButton, Qt::NoButton);
}
}  // namespace

TEST(DocumentTabBarLayout, DragReordersAndRightClickAsksForAMenu) {
  DocumentTabBar bar;
  QList<DocumentTabItem> items;
  for (int i = 0; i < 3; ++i)
    items.append({QStringLiteral("doc-%1.pdf").arg(i), QStringLiteral("/tmp/doc%1.pdf").arg(i)});
  bar.set_tabs(items, 0);
  bar.resize(bar.sizeHint());
  bar.show();
  QList<int> chosen;
  QList<std::pair<int, int>> moves;
  QList<int> menus;
  QObject::connect(&bar, &DocumentTabBar::current_requested, [&](int i) { chosen.append(i); });
  QObject::connect(&bar, &DocumentTabBar::move_requested,
                   [&](int from, int to) { moves.append({from, to}); });
  QObject::connect(&bar, &DocumentTabBar::context_menu_requested,
                   [&](int i, const QPoint&) { menus.append(i); });
  auto* tab0 = bar.findChild<QWidget*>(QStringLiteral("document_tab_0"));
  auto* tab2 = bar.findChild<QWidget*>(QStringLiteral("document_tab_2"));
  ASSERT_NE(tab0, nullptr);
  ASSERT_NE(tab2, nullptr);
  // 0 을 2 의 가운데 너머로 = 맨 뒤
  const int start0 = tab0->geometry().center().x();
  drag_tab(tab0, start0, tab2->geometry().center().x() + 10);
  EXPECT_EQ(moves, (QList<std::pair<int, int>>{{0, 2}}));
  EXPECT_TRUE(chosen.isEmpty()) << "끌기는 고르기가 아니다";
  EXPECT_FALSE(bar.dragging());
  // 2 를 맨 앞으로
  moves.clear();
  drag_tab(tab2, tab2->geometry().center().x(), tab0->x() + 2);
  EXPECT_EQ(moves, (QList<std::pair<int, int>>{{2, 0}}));
  // 문턱 안의 흔들림은 클릭
  moves.clear();
  drag_tab(tab0, start0, start0 + 1);
  EXPECT_TRUE(moves.isEmpty());
  EXPECT_EQ(chosen, QList<int>{0});
  // 제자리에 놓으면 아무것도 아니다
  drag_tab(tab0, start0, start0 + 30);
  EXPECT_TRUE(moves.isEmpty());
  // 오른쪽 클릭
  QContextMenuEvent menu(QContextMenuEvent::Mouse, QPoint(5, 5), tab2->mapToGlobal(QPoint(5, 5)));
  QApplication::sendEvent(tab2, &menu);
  EXPECT_EQ(menus, QList<int>{2});
  // 탭이 하나면 끌지 않는다
  bar.set_tabs({items[0]}, 0);
  drag_tab(tab0, start0, start0 + 80);
  EXPECT_FALSE(bar.dragging());
  EXPECT_TRUE(moves.isEmpty());
}

// 리뷰 W1·W2: 끄는 중 목록이 바뀌면 그 누름으로는 다시 끌지 않고, 놓기를 못 받은 끌기는 다음
// 누름이 버린다
TEST(DocumentTabBarLayout, DragIsDroppedWhenTabsChangeOrTheReleaseIsLost) {
  DocumentTabBar bar;
  QList<DocumentTabItem> items;
  for (int i = 0; i < 3; ++i)
    items.append({QStringLiteral("doc-%1.pdf").arg(i), QStringLiteral("/tmp/doc%1.pdf").arg(i)});
  bar.set_tabs(items, 0);
  bar.resize(bar.sizeHint());
  bar.show();
  QList<std::pair<int, int>> moves;
  QObject::connect(&bar, &DocumentTabBar::move_requested,
                   [&](int from, int to) { moves.append({from, to}); });
  auto* tab0 = bar.findChild<QWidget*>(QStringLiteral("document_tab_0"));
  auto* tab1 = bar.findChild<QWidget*>(QStringLiteral("document_tab_1"));
  ASSERT_NE(tab0, nullptr);
  ASSERT_NE(tab1, nullptr);
  const int y = tab0->height() / 2;
  const auto send = [y](QWidget* tab, QEvent::Type type, int bar_x, Qt::MouseButton button,
                        Qt::MouseButtons buttons) {
    const QPointF local(bar_x - tab->x(), y);
    QMouseEvent ev(type, local, tab->mapToGlobal(local), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(tab, &ev);
  };
  const int start0 = tab0->geometry().center().x();
  const int far = bar.width() - 4;
  // W1: 끄는 중에 탭 목록이 바뀐다 → 끌기가 끝나고, 같은 누름으로 더 움직여도 다시 끌지 않는다
  send(tab0, QEvent::MouseButtonPress, start0, Qt::LeftButton, Qt::LeftButton);
  send(tab0, QEvent::MouseMove, start0 + 30, Qt::NoButton, Qt::LeftButton);
  ASSERT_TRUE(bar.dragging());
  bar.set_tabs(items, 1);
  EXPECT_FALSE(bar.dragging());
  send(tab0, QEvent::MouseMove, far, Qt::NoButton, Qt::LeftButton);
  EXPECT_FALSE(bar.dragging());
  send(tab0, QEvent::MouseButtonRelease, far, Qt::LeftButton, Qt::NoButton);
  EXPECT_TRUE(moves.isEmpty());
  // W2: 놓기가 오지 않았다 (끄는 중 모달) → 다른 탭을 누르면 옛 끌기를 버린다
  send(tab0, QEvent::MouseButtonPress, start0, Qt::LeftButton, Qt::LeftButton);
  send(tab0, QEvent::MouseMove, start0 + 30, Qt::NoButton, Qt::LeftButton);
  ASSERT_TRUE(bar.dragging());
  const int start1 = tab1->geometry().center().x();
  send(tab1, QEvent::MouseButtonPress, start1, Qt::LeftButton, Qt::LeftButton);
  EXPECT_FALSE(bar.dragging());
  send(tab1, QEvent::MouseButtonRelease, start1, Qt::LeftButton, Qt::NoButton);
  EXPECT_TRUE(moves.isEmpty()) << "옛 끌기로 탭을 옮기지 않는다";
}

}  // namespace
}  // namespace onpdf::app

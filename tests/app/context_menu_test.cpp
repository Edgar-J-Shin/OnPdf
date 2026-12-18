// 오른쪽 클릭 메뉴와 최근 사용 명령 (#328, offscreen): 배치 표, 누른 대상 고르기, 잘라내기·글
// 붙여넣기·그 자리에서 텍스트 편집·메모, 썸네일 메뉴, 동작의 고정 이름
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include "annotation_dialog.h"
#include "command_palette.h"
#include "context_menus.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "main_window.h"
#include "recent_commands.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <algorithm>
#include <filesystem>
#include <gtest/gtest.h>
#include <set>

namespace onpdf::app {
namespace {

using onpdf::test::pump_events;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

TEST(RecentCommandsTest, MovesToFrontWithoutDuplicatesUpToLimit) {
  QStringList list;
  for (const char* id : {"a", "b", "a", "c"}) list = push_recent(list, QLatin1String(id), 3);
  EXPECT_EQ(list, (QStringList{"c", "a", "b"}));
  list = push_recent(list, QStringLiteral("d"), 3);
  EXPECT_EQ(list, (QStringList{"d", "c", "a"}));
  EXPECT_EQ(push_recent(list, QString(), 3), list);
}

TEST(MenuLayoutTest, EveryTargetIsShortAndTidy) {
  for (int i = 0; i < kMenuTargetCount; ++i) {
    SCOPED_TRACE(i);
    const MenuLayout layout = menu_layout(static_cast<MenuTarget>(i));
    std::set<MenuItem> seen;
    int shown = 0;
    for (const auto* list : {&layout.primary, &layout.more}) {
      ASSERT_FALSE(list->empty());
      EXPECT_NE(list->front(), MenuItem::kSeparator);
      EXPECT_NE(list->back(), MenuItem::kSeparator);
      MenuItem previous = MenuItem::kCut;
      for (MenuItem item : *list) {
        if (item == MenuItem::kSeparator) {
          EXPECT_NE(previous, MenuItem::kSeparator);
        } else {
          EXPECT_TRUE(seen.insert(item).second) << "같은 항목이 두 번";
          if (list == &layout.primary) ++shown;
        }
        previous = item;
      }
    }
    EXPECT_LE(shown, 7);
  }
}

class ContextMenuTest : public ::testing::Test {
 protected:
  ContextMenuTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(900, 900);
    window_.show();
    EXPECT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
    QApplication::clipboard()->clear();
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    const QString file = QString::fromStdString(onpdf::path_to_utf8(copy.filename()));
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(file) && view()->has_document() && ready(0);
    }));
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  bool ready(int page) {
    return idle() && view()->page_objects(page) != nullptr && view()->text_lines(page) != nullptr &&
           view()->text_index(page) != nullptr && view()->annotations(page) != nullptr;
  }
  std::size_t objects(int page) {
    const auto* list = view()->page_objects(page);
    return list == nullptr ? 0 : list->size();
  }
  // 쪽 포인트를 오른쪽 클릭한다. 메뉴는 뜨자마자 닫고, 그 항목 이름(objectName)을 돌려준다
  QStringList right_click(int page, onpdf::Point pt,
                          QContextMenuEvent::Reason reason = QContextMenuEvent::Mouse) {
    QStringList items;
    QTimer::singleShot(0, [&items] {
      auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
      ASSERT_NE(menu, nullptr);
      for (QAction* a : menu->actions())
        if (!a->isSeparator() && a->menu() == nullptr) items << a->objectName();
      menu->close();
    });
    const QPoint pos = view()->page_point_to_viewport(page, pt).toPoint();
    QContextMenuEvent event(reason, pos, view()->viewport()->mapToGlobal(pos));
    QApplication::sendEvent(view()->viewport(), &event);
    return items;
  }
  void add_box(onpdf::Point at, const char* text = "한글 문서") {
    const std::size_t before = objects(0);
    ASSERT_TRUE(window_.add_text(0, at, QString::fromUtf8(text)));
    ASSERT_TRUE(spin_until([&] { return ready(0) && objects(0) == before + 1; }));
    view()->clear_text_box_selection();
  }
  const engine::TextLineInfo* line_containing(const char* needle) {
    for (const auto& l : *view()->text_lines(0))
      if (l.text.find(needle) != std::string::npos) return &l;
    return nullptr;
  }
  static onpdf::Point center(const onpdf::Rect& r) { return {r.x + r.w / 2, r.y + r.h / 2}; }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(ContextMenuTest, SelectsWhatIsUnderTheCursor) {
  open_copy("simple.pdf");
  add_box({100, 500});
  const onpdf::Rect box = view()->page_objects(0)->back().bbox;
  // 텍스트 상자를 고르고 상자 메뉴
  QStringList items = right_click(0, center(box));
  ASSERT_TRUE(view()->selected_text_box().has_value());
  EXPECT_EQ(items, (QStringList{"cut", "copy", "menu_paste", "menu_edit_text", "menu_delete"}));
  // 메뉴 키: 선택을 바꾸지 않는다 (빈 곳에 있어도)
  items = right_click(0, {400, 700}, QContextMenuEvent::Keyboard);
  EXPECT_TRUE(view()->selected_text_box().has_value());
  EXPECT_TRUE(items.contains(QStringLiteral("cut")));
  // 빈 곳: 선택을 풀고 쪽 메뉴. 글이 없는 자리라 텍스트 편집은 없다
  items = right_click(0, {400, 700});
  EXPECT_FALSE(view()->selected_object().has_value());
  EXPECT_EQ(items, (QStringList{"menu_paste", "menu_add_note", "rotate_right", "rotate_left",
                                "select_all"}));
}

TEST_F(ContextMenuTest, KeepsTextSelectionOnlyWhenClickedInside) {
  open_copy("simple.pdf");
  view()->select_all_on_current_page();
  ASSERT_TRUE(view()->has_selection());
  const view::PageTextIndex* index = view()->text_index(0);
  const auto rects = index->selection_rects(view()->selection().range_on(0, index->char_count()));
  ASSERT_FALSE(rects.empty());
  const QStringList items = right_click(0, center(rects.front()));
  EXPECT_TRUE(view()->has_selection());
  EXPECT_EQ(items, (QStringList{"copy", "menu_edit_text", "highlight_selection", "menu_add_note"}));
  right_click(0, {400, 760});
  EXPECT_FALSE(view()->has_selection());
}

TEST_F(ContextMenuTest, ImagesOfferDeleteOrExplainWhyNot) {
  open_copy("simple.pdf");
  QImage image(100, 60, QImage::Format_ARGB32);
  image.fill(Qt::black);
  ASSERT_TRUE(window_.add_image(image, 0, {300, 600}, true));
  ASSERT_TRUE(spin_until([&] { return ready(0) && objects(0) == 1; }));
  view()->clear_text_box_selection();
  EXPECT_EQ(right_click(0, {300, 600}),
            (QStringList{"replace_image", "rotate_image", "export_image", "image_to_front",
                         "image_to_back", "menu_delete"}));
  ASSERT_TRUE(view()->selected_object().has_value());
  QMenu menu;
  window_.populate_view_menu(&menu);
  menu.findChild<QAction*>(QStringLiteral("menu_delete"))->trigger();
  EXPECT_TRUE(spin_until([&] { return ready(0) && objects(0) == 0; }));
}

TEST_F(ContextMenuTest, CutCopiesAndRemovesTheBoxInOneUndoStep) {
  open_copy("simple.pdf");
  add_box({100, 500});
  QApplication::clipboard()->setText(QStringLiteral("이전"));
  EXPECT_FALSE(window_.cut_selected_text_box()) << "고른 상자가 없다";
  EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("이전"));
  right_click(0, center(view()->page_objects(0)->back().bbox));
  ASSERT_TRUE(window_.cut_action()->isEnabled());
  window_.cut_action()->trigger();
  EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("한글 문서"));
  ASSERT_TRUE(spin_until([&] { return ready(0) && objects(0) == 0; }));
  EXPECT_FALSE(window_.cut_action()->isEnabled());
  window_.undo_action()->trigger();
  EXPECT_TRUE(spin_until([&] { return ready(0) && objects(0) == 1; }));
}

TEST_F(ContextMenuTest, PartOfABoxSelectedAsTextIsNotCutAsAWhole) {
  open_copy("simple.pdf");
  add_box({100, 500});
  const onpdf::Rect box = view()->page_objects(0)->back().bbox;
  right_click(0, center(box));
  ASSERT_TRUE(window_.cut_action()->isEnabled());
  view()->select_all_on_current_page();  // 상자를 고른 채 글자도 골랐다
  ASSERT_TRUE(view()->has_selection());
  EXPECT_FALSE(window_.cut_action()->isEnabled());
  EXPECT_FALSE(window_.cut_selected_text_box());
  // 고르지 않은 상자 위라도 텍스트 편집은 그 상자를 연다
  view()->clear_text_box_selection();
  QString shown;
  when_dialog("text_input", [&](QWidget* w) {
    shown = w->findChild<QPlainTextEdit*>(QStringLiteral("note_text"))->toPlainText();
    static_cast<AnnotationDialog*>(w)->reject();
  });
  window_.edit_text_at(0, center(box));
  EXPECT_EQ(shown, QStringLiteral("한글 문서"));
}

TEST_F(ContextMenuTest, LongPastedTextWrapsInsideThePage) {
  open_copy("simple.pdf");
  QStringList words;
  for (int i = 0; i < 40; ++i) words << QStringLiteral("한글 문서");
  QApplication::clipboard()->setText(words.join(QLatin1Char(' ')));
  ASSERT_TRUE(window_.paste_clipboard());
  ASSERT_TRUE(spin_until([&] { return ready(0) && objects(0) > 1; })) << "여러 줄";
  for (const auto& o : *view()->page_objects(0)) {
    EXPECT_GE(o.bbox.x, 0);
    EXPECT_LE(o.bbox.right(), 612);
    EXPECT_LE(o.bbox.bottom(), 792);
  }
  // 너무 긴 글·없는 쪽은 거절
  const std::size_t before = objects(0);
  QApplication::clipboard()->setText(QString(30'000, QChar(0xD55C)));
  EXPECT_FALSE(window_.paste_clipboard());
  QApplication::clipboard()->setText(QStringLiteral("한글"));
  EXPECT_FALSE(window_.paste_clipboard(std::make_pair(99, onpdf::Point{10, 10})));
  EXPECT_EQ(objects(0), before);
}

TEST_F(ContextMenuTest, PastesTextAtTheClickedPoint) {
  open_copy("simple.pdf");
  QApplication::clipboard()->setText(QStringLiteral("한글 문서\r\n"));
  QMenu menu;
  window_.populate_view_menu(&menu, std::make_pair(0, onpdf::Point{120, 450}));
  auto* paste = menu.findChild<QAction*>(QStringLiteral("menu_paste"));
  ASSERT_NE(paste, nullptr);
  paste->trigger();
  ASSERT_TRUE(spin_until([&] { return ready(0) && objects(0) == 1; }));
  const auto& box = view()->page_objects(0)->back();
  EXPECT_EQ(box.text.text, "한글 문서");
  EXPECT_NEAR(box.bbox.x, 120, 4);
  EXPECT_NEAR(box.bbox.y, 450, 15);
  // 글꼴에 없는 글자: 안내만 하고 문서는 그대로
  QApplication::clipboard()->setText(QString::fromUtf8("😀"));
  bool warned = false;
  when_dialog("text_missing_glyphs", [&](QWidget* w) {
    warned = true;
    static_cast<QMessageBox*>(w)->accept();
  });
  EXPECT_FALSE(window_.paste_clipboard());
  EXPECT_TRUE(warned);
  EXPECT_EQ(objects(0), 1u);
}

TEST_F(ContextMenuTest, EditsTheLineOrParagraphUnderTheCursor) {
  open_copy("text-lines-basic.pdf");
  const engine::TextLineInfo* line = line_containing("Hello world line");
  ASSERT_NE(line, nullptr);
  QMenu menu;
  window_.populate_view_menu(&menu, std::make_pair(0, center(line->bbox)));
  auto* edit = menu.findChild<QAction*>(QStringLiteral("menu_edit_text"));
  ASSERT_NE(edit, nullptr);
  QString shown;
  when_dialog("text_input", [&](QWidget* w) {
    shown = w->findChild<QPlainTextEdit*>(QStringLiteral("note_text"))->toPlainText();
    static_cast<AnnotationDialog*>(w)->reject();
  });
  edit->trigger();
  ASSERT_TRUE(spin_until([&] { return !shown.isEmpty(); }));
  EXPECT_TRUE(shown.contains(QStringLiteral("Hello world line")));
}

TEST_F(ContextMenuTest, EditsTheWholeParagraphOrTheSelectedBox) {
  open_copy("text-paragraphs.pdf");
  const engine::TextLineInfo* line = nullptr;
  for (const auto& l : *view()->text_lines(0))
    if (l.paragraph != nullptr) line = &l;
  ASSERT_NE(line, nullptr);
  const QString whole = QString::fromStdString(line->paragraph->text);
  QString shown;
  const auto capture = [&] {
    shown.clear();
    when_dialog("text_input", [&](QWidget* w) {
      shown = w->findChild<QPlainTextEdit*>(QStringLiteral("note_text"))->toPlainText();
      static_cast<AnnotationDialog*>(w)->reject();
    });
  };
  capture();
  window_.edit_text_at(0, center(line->bbox));
  ASSERT_TRUE(spin_until([&] { return !shown.isEmpty(); }));
  EXPECT_EQ(shown, whole);
  // OnPdf 상자: 오른쪽 클릭으로 고른 뒤 그 원문
  add_box({300, 740}, "한글");
  right_click(0, center(view()->page_objects(0)->back().bbox));
  ASSERT_TRUE(view()->selected_text_box().has_value());
  QMenu menu;
  window_.populate_view_menu(&menu);
  capture();
  menu.findChild<QAction*>(QStringLiteral("menu_edit_text"))->trigger();
  EXPECT_EQ(shown, QStringLiteral("한글"));
}

TEST_F(ContextMenuTest, RestrictedDocumentDisablesWhatItForbids) {
  open_copy("encrypted-owner-only.pdf");
  QMenu menu;
  window_.populate_view_menu(&menu, std::make_pair(0, onpdf::Point{400, 700}));
  auto* paste = menu.findChild<QAction*>(QStringLiteral("menu_paste"));
  ASSERT_NE(paste, nullptr);
  EXPECT_FALSE(paste->isEnabled());
  QMenu pages;
  window_.populate_thumbnail_menu(&pages, {0});
  const bool can_assemble = window_.rotate_cw_action()->isEnabled();
  EXPECT_EQ(pages.actions().front()->isEnabled(), can_assemble);
}

TEST_F(ContextMenuTest, EditRequestIsDroppedWhenTheDocumentChangesMeanwhile) {
  open_copy("text-lines-basic.pdf");
  const engine::TextLineInfo* line = line_containing("Hello world line");
  ASSERT_NE(line, nullptr);
  const onpdf::Point at = center(line->bbox);
  window_.edit_text_at(0, at);  // 답은 다음 이벤트 루프에 온다
  ASSERT_TRUE(window_.add_text(0, {100, 700}, QStringLiteral("한글")));
  ASSERT_TRUE(spin_until([&] { return ready(0); }));
  pump_events(200);
  EXPECT_EQ(QApplication::activeModalWidget(), nullptr);
}

TEST_F(ContextMenuTest, ThumbnailMenuRotatesThenExtractsThenDeletes) {
  open_copy("deco-pages.pdf");
  QMenu menu;
  window_.populate_thumbnail_menu(&menu, {1, 2});
  QStringList names;
  for (QAction* a : menu.actions())
    if (!a->isSeparator() && a->menu() == nullptr) names << a->text();
  ASSERT_EQ(names.size(), 5);  // 회전 둘·복제(#336)·추출·삭제
  EXPECT_TRUE(names.contains(QStringLiteral("쪽 복제")));
  auto* more = menu.findChild<QMenu*>(QStringLiteral("thumbnail_menu_more"));
  ASSERT_NE(more, nullptr);
  EXPECT_EQ(more->actions().size(), 3);  // 파일에서 앞·뒤에 삽입, 빈 쪽 삽입(#336)
  const int before = window_.document_view()->page_count();
  for (auto it = menu.actions().size() - 1; it >= 0; --it) {  // 마지막 동작 = 삭제
    QAction* a = menu.actions().at(it);
    if (a->isSeparator() || a->menu() != nullptr) continue;
    a->trigger();
    break;
  }
  EXPECT_TRUE(
      spin_until([&] { return idle() && window_.document_view()->page_count() == before - 2; }));
}

TEST_F(ContextMenuTest, EveryMenuCommandHasAUniqueStableName) {
  QList<PaletteCommand> commands =
      collect_commands(*window_.menuBar(), window_.findChildren<QToolBar*>());
  std::set<QString> seen;
  const auto* recent = window_.findChild<QMenu*>(QStringLiteral("recent_menu"));
  for (const PaletteCommand& c : commands) {
    if (recent->actions().contains(c.action.data())) continue;  // 문서마다 다른 항목
    EXPECT_FALSE(c.id.isEmpty()) << c.label.toStdString();
    EXPECT_TRUE(seen.insert(c.id).second) << c.id.toStdString();
  }
}

TEST_F(ContextMenuTest, PaletteRemembersCommandsButNotDocuments) {
  open_copy("simple.pdf");
  const auto run = [&](const QString& query) {
    CommandPalette* palette = window_.open_command_palette();
    palette->line_edit()->setText(query);
    EXPECT_TRUE(palette->run_current()) << query.toStdString();
    pump_events(20);
  };
  run(QStringLiteral("두 쪽 보기"));
  EXPECT_EQ(window_.settings().recent_commands(), (QStringList{"two_page"}));
  // 최근 파일 항목을 실행해도 남지 않는다
  auto* recent = window_.findChild<QMenu*>(QStringLiteral("recent_menu"));
  QMetaObject::invokeMethod(recent, "aboutToShow");
  run(QStringLiteral("simple.pdf"));
  ASSERT_TRUE(spin_until([&] { return ready(0); }));
  EXPECT_EQ(window_.settings().recent_commands(), (QStringList{"two_page"}));
  // 다시 열면 첫 줄
  CommandPalette* palette = window_.open_command_palette();
  EXPECT_TRUE(palette->run_current());
  EXPECT_EQ(window_.settings().recent_commands(), (QStringList{"two_page"}));
  pump_events(20);
}

}  // namespace
}  // namespace onpdf::app

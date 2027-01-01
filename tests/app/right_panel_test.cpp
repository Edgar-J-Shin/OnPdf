// 오른쪽 자리 (#334, #323 5단계): 탭별 내용(주석 카드 / 대상별 속성), 문서 정보, 텍스트·이미지 칸,
// 글꼴 대체 카드, 최근 실행, 주석 카드 필터

#include "right_panel.h"

#include "design/platform.h"

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "annotation_cards.h"
#include "annotation_dialog.h"
#include "annotation_index.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "font_popup.h"
#include "main_window.h"
#include "properties_panel.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;
using onpdf::test::when_inline_editor;

class RightPanelTest : public ::testing::Test {
 protected:
  RightPanelTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1200, 900);
    window_.show();
    EXPECT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries({})));  // 시스템 글꼴 배제 (결정적)
  }
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  PropertiesPanel* panel() { return window_.properties_panel(); }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) && view()->has_document() &&
             idle();
    }));
  }
  void send_mouse(QEvent::Type type, QPointF pos, Qt::MouseButton button,
                  Qt::MouseButtons buttons) {
    QMouseEvent ev(type, pos, view()->viewport()->mapToGlobal(pos.toPoint()), button, buttons,
                   Qt::NoModifier);
    QApplication::sendEvent(view()->viewport(), &ev);
  }
  void click(QPointF at) {
    send_mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
    send_mouse(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
  }
  template <typename T>
  T* find(const char* name) {
    auto* found = window_.findChild<T*>(QLatin1String(name));
    EXPECT_NE(found, nullptr) << name;
    return found;
  }
  // 문서 정보 칸의 값 글 전부
  QStringList document_values() {
    QStringList out;
    for (auto* label : find<QWidget>("properties_document")->findChildren<QLabel*>())
      if (label->objectName().isEmpty()) out << label->text();  // 이름 칸 + 값 칸
    return out;
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST(RightPanelText, RelativeTimes) {
  const QDateTime now(QDate(2026, 12, 18), QTime(15, 0), QTimeZone::UTC);
  EXPECT_EQ(relative_time("D:20261218145930Z", now), PropertiesPanel::tr("Just now"));
  EXPECT_EQ(relative_time("D:20261218144000Z", now),
            PropertiesPanel::tr("%n min ago", nullptr, 20));
  EXPECT_EQ(relative_time("D:20261218100000Z", now),
            PropertiesPanel::tr("%n hour(s) ago", nullptr, 5));
  // 시간대: 한국 시각 23:00 = UTC 14:00 → 1시간 전
  EXPECT_EQ(relative_time("D:20261218230000+09'00'", now),
            PropertiesPanel::tr("%n hour(s) ago", nullptr, 1));
  EXPECT_EQ(relative_time("D:20261217100000Z", now), PropertiesPanel::tr("Yesterday"));
  EXPECT_EQ(relative_time("D:20261201093000Z", now), QStringLiteral("2026-12-01"));
  EXPECT_EQ(relative_time("someday", now), QStringLiteral("someday"));
  EXPECT_TRUE(relative_time("", now).isEmpty());
  EXPECT_FALSE(parse_pdf_date("D:2026").has_value());
  EXPECT_TRUE(parse_pdf_date("D:20261218").has_value()) << "시각 없이 날짜만";
}

// 보기 탭 = 없음, 주석 탭 = 카드, 편집 탭 = 속성. 토글은 지금 탭만 바꾸고 기억한다
TEST_F(RightPanelTest, EachTabHasItsOwnRightPanel) {
  open_copy("simple.pdf");
  RightPanel* right = window_.right_panel();
  QAction* toggle = window_.properties_action();
  EXPECT_EQ(toggle->shortcut(), design::shortcut(design::Shortcut::kToggleProperties)) << "#475";
  window_.set_work_tab(WorkTab::kView);
  EXPECT_FALSE(right->isVisible());
  EXPECT_FALSE(toggle->isEnabled()) << "보기 탭에는 오른쪽 자리가 없다";
  window_.set_work_tab(WorkTab::kAnnotate);
  ASSERT_TRUE(right->isVisible()) << "기본 켬";
  EXPECT_TRUE(window_.annotation_cards()->isVisible());
  EXPECT_FALSE(panel()->isVisible());
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(panel()->isVisible());
  EXPECT_FALSE(window_.annotation_cards()->isVisible());
  ASSERT_TRUE(toggle->isEnabled());
  toggle->trigger();
  EXPECT_FALSE(right->isVisible());
  window_.set_work_tab(WorkTab::kAnnotate);
  EXPECT_TRUE(right->isVisible()) << "주석 탭은 그대로";
  window_.set_work_tab(WorkTab::kPages);
  EXPECT_FALSE(right->isVisible());
  window_.set_work_tab(WorkTab::kEdit);
  EXPECT_FALSE(right->isVisible()) << "편집 탭의 기억";
  EXPECT_FALSE(window_.settings().right_panel(QStringLiteral("edit")));
  EXPECT_TRUE(window_.settings().right_panel(QStringLiteral("annotate")));
  // 읽기 모드는 숨기고 돌아오면 그 탭 기억대로
  window_.set_work_tab(WorkTab::kAnnotate);
  window_.reading_mode_action()->trigger();
  EXPECT_FALSE(right->isVisible());
  window_.reading_mode_action()->trigger();
  EXPECT_TRUE(right->isVisible());
}

// 편집 탭 자리를 끈 채 시작하면 문서가 없는 동안 토글이 꺼져 있다 — 문서를 열면 다시 켤 수 있어야
// 한다 (리뷰: 자리가 숨김 그대로라 apply 를 건너뛰어 토글이 꺼진 채 남았다). 페이지 탭 왕복도 본다
TEST(RightPanelStart, ToggleIsEnabledAfterOpeningWithPanelOff) {
  {
    Settings settings;
    settings.set_work_tab(QStringLiteral("edit"));
    settings.set_right_panel(QStringLiteral("edit"), false);
  }
  engine::PdfiumWorker::Options o;
  o.use_system_fonts = false;
  UiDispatcher dispatcher;
  engine::PdfiumWorker worker(o);
  MainWindow window(worker, dispatcher);
  window.resize(1200, 900);
  window.show();
  QAction* toggle = window.properties_action();
  EXPECT_FALSE(toggle->isEnabled()) << "문서 없음";
  ScopedTempDir dir;
  const auto copy = dir.path() / "simple.pdf";
  std::filesystem::copy_file(testdata("simple.pdf"), copy);
  window.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
  ASSERT_TRUE(spin_until([&] { return window.document_view()->has_document(); }));
  ASSERT_TRUE(spin_until([&] { return window.windowTitle().contains(QLatin1String("simple")); }));
  EXPECT_FALSE(window.right_panel()->isVisible()) << "편집 탭 기억 = 끔";
  ASSERT_TRUE(toggle->isEnabled());
  EXPECT_FALSE(toggle->isChecked());
  toggle->trigger();
  EXPECT_TRUE(window.right_panel()->isVisible());
  window.set_work_tab(WorkTab::kPages);  // 페이지 탭: 자리 없음, 토글 꺼짐
  EXPECT_FALSE(window.right_panel()->isVisible());
  EXPECT_FALSE(toggle->isEnabled());
  window.set_work_tab(WorkTab::kEdit);
  EXPECT_TRUE(window.right_panel()->isVisible());
}

TEST_F(RightPanelTest, NothingSelectedShowsDocumentInfo) {
  open_copy("unicode-metadata.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(panel()->isVisible());
  EXPECT_EQ(panel()->page(), PropertiesPanel::Page::kDocument);
  const QStringList values = document_values();
  EXPECT_TRUE(values.contains(QStringLiteral("unicode-metadata.pdf")))
      << values.join('|').toStdString();
  EXPECT_TRUE(values.contains(QStringLiteral("onpdf pdfgen")));
  bool korean_title = false;
  for (const QString& v : values) korean_title = korean_title || v.contains(QStringLiteral("한글"));
  EXPECT_TRUE(korean_title) << "UTF-16BE 한글 제목";
}

// 텍스트 상자: 칸이 값을 보이고, 크기 칸은 선택 막대의 크기 메뉴를 연다
TEST_F(RightPanelTest, TextBoxFieldsShowValuesAndOpenTheSameActions) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(spin_until([&] { return view()->text_objects(0) != nullptr; }));
  ASSERT_TRUE(window_.add_text(0, {80, 420}, QStringLiteral("한글 텍스트")));
  ASSERT_TRUE(spin_until(
      [&] { return idle() && view()->text_objects(0) && !view()->text_objects(0)->empty(); }));
  const std::string box = view()->text_objects(0)->back().box;  // 값으로 (캐시가 바뀐다)
  view()->select_after_refresh(0, box);
  view()->invalidate_pages({0}, false);
  ASSERT_TRUE(spin_until([&] { return idle() && view()->selected_text_box().has_value(); }));
  ASSERT_TRUE(spin_until([&] { return panel()->page() == PropertiesPanel::Page::kText; }));
  auto* size = find<QToolButton>("properties_size");
  auto* font = find<QToolButton>("properties_font");
  EXPECT_TRUE(size->text().contains(QString::number(window_.text_size())))
      << size->text().toStdString();
  EXPECT_TRUE(font->text().contains(QStringLiteral("Noto"))) << font->text().toStdString();
  EXPECT_TRUE(font->isEnabled());
  ASSERT_NE(size->menu(), nullptr);
  QAction* size36 = nullptr;  // 목록의 36pt
  for (QAction* a : size->menu()->actions())
    if (a->data().toDouble() == 36.0) size36 = a;
  ASSERT_NE(size36, nullptr);
  size36->trigger();
  ASSERT_TRUE(spin_until([&] {
    const auto box = view()->selected_text_box();
    return idle() && box && std::abs(box->font_size - 36.0) < 0.05;
  }));
  ASSERT_TRUE(spin_until([&] { return size->text().contains(QStringLiteral("36")); }));
}

// 이미지 칸: 위치는 이동, 폭은 비율 잠금 크기 바꾸기 — 각각 실행 취소 한 단계
TEST_F(RightPanelTest, ImageFieldsMoveAndResize) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  const QString png = QString::fromStdString(onpdf::path_to_utf8(dir_ / "dot.png"));
  QImage image(200, 100, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(png, "PNG"));
  ASSERT_TRUE(window_.add_image_file(png, 0, {100, 100}, false));
  ASSERT_TRUE(spin_until([&] {
    const auto o = view()->selected_object();
    return idle() && o && o->kind == engine::ObjectKind::kImage && o->marked;
  }));
  ASSERT_TRUE(spin_until([&] { return panel()->page() == PropertiesPanel::Page::kImage; }));
  const onpdf::Rect before = view()->selected_object()->bbox;
  auto* x = find<QDoubleSpinBox>("properties_image_x");
  auto* w = find<QDoubleSpinBox>("properties_image_w");
  EXPECT_NEAR(x->value(), before.x, 0.05);
  EXPECT_TRUE(find<QLabel>("properties_resolution")->text().contains(QStringLiteral("200×100")));
  x->setValue(before.x + 20);
  ASSERT_TRUE(spin_until([&] {
    const auto o = view()->selected_object();
    return idle() && o && std::abs(o->bbox.x - (before.x + 20)) < 0.1;
  }));
  ASSERT_TRUE(find<QCheckBox>("properties_aspect_lock")->isChecked());
  ASSERT_TRUE(spin_until([&] { return std::abs(x->value() - (before.x + 20)) < 0.1; }));
  w->setValue(before.w * 2);
  ASSERT_TRUE(spin_until([&] {
    const auto o = view()->selected_object();
    return idle() && o && std::abs(o->bbox.w - before.w * 2) < 0.2;
  }));
  EXPECT_NEAR(view()->selected_object()->bbox.h, before.h * 2, 0.2) << "비율 잠금";
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] {
    const auto o = view()->selected_object();
    return idle() && o && std::abs(o->bbox.w - before.w) < 0.2;
  }));
}

// 줄 수정으로 원래(임베딩) 글꼴에 없는 글자를 넣으면 카드가 그 글자를 알린다. [비슷한 글꼴 찾기]는
// 원래 글꼴 이름으로 검색한 글꼴 목록, [무시]는 카드·상태 바 칩을 숨긴다
TEST_F(RightPanelTest, FontNoticeCardListsMissingCharacters) {
  open_copy("text-lines-type3.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  ASSERT_TRUE(spin_until([&] { return idle() && view()->text_lines(0) != nullptr; }));
  const engine::TextLineInfo* found = nullptr;
  for (const auto& l : *view()->text_lines(0))
    if (QString::fromStdString(l.text).contains(QStringLiteral("한글 텍스트 줄"))) found = &l;
  ASSERT_NE(found, nullptr);
  const engine::TextLineInfo line = *found;
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(view()->page_point_to_viewport(
      0, {line.bbox.x + line.bbox.w / 2, line.bbox.y + line.bbox.h / 2}));
  ASSERT_TRUE(view()->selected_line().has_value());
  when_inline_editor([](InlineTextEditor* w) {
    auto* edit = w->text_edit();
    ASSERT_NE(edit, nullptr);
    edit->setPlainText(QStringLiteral("한글 ABA 텍스트"));
    w->request_commit();
  });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(view(), &enter);
  ASSERT_TRUE(spin_until([&] { return idle() && window_.font_notice().has_value(); }));
  EXPECT_EQ(window_.font_notice()->missing, QStringLiteral("AB"));
  EXPECT_FALSE(window_.font_notice_text().isEmpty()) << "상태 바 칩";
  auto* card = find<QWidget>("font_notice_card");
  EXPECT_TRUE(card->isVisible());
  EXPECT_TRUE(find<QLabel>("font_notice_text")->text().contains(QStringLiteral("'A', 'B'")));
  // 비슷한 글꼴 찾기: 원래 글꼴 이름 첫 낱말로 검색
  find<QPushButton>("font_notice_find")->click();
  FontPopup* popup = window_.font_popup();
  ASSERT_TRUE(spin_until([&] { return popup->isVisible(); }));
  const QString original = window_.font_notice()->original_family;
  EXPECT_FALSE(original.isEmpty());
  EXPECT_EQ(popup->search()->text(), original.section(QLatin1Char(' '), 0, 0));
  popup->close();
  find<QPushButton>("font_notice_ignore")->click();
  EXPECT_FALSE(card->isVisible());
  EXPECT_FALSE(window_.font_notice().has_value());
  EXPECT_TRUE(window_.font_notice_text().isEmpty());
}

// 최근 실행(이력, #347): 최신순 + 쪽 + 시작 줄, 실행 취소한 것은 다시 실행 줄로 남고, 줄을 누르면
// 그 쪽으로
TEST_F(RightPanelTest, RecentEditsListNewestFirstAndGoToPage) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kEdit);
  auto* recent = find<QListWidget>("recent_edits");
  EXPECT_EQ(recent->count(), 1);
  EXPECT_EQ(recent->item(0)->flags(), Qt::NoItemFlags) << "아직 없음 안내";
  ASSERT_TRUE(window_.add_note(0, {100, 100}, QStringLiteral("하나")));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(window_.add_note(1, {100, 100}, QStringLiteral("둘")));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  ASSERT_TRUE(window_.add_note(0, {200, 200}, QStringLiteral("셋")));
  ASSERT_TRUE(spin_until([&] { return idle() && recent->count() == 4; }));
  EXPECT_EQ(recent->item(0)->data(Qt::UserRole).toInt(), 0);
  EXPECT_EQ(recent->item(1)->data(Qt::UserRole).toInt(), 1);
  EXPECT_TRUE(recent->item(1)->text().contains(QStringLiteral("2")));
  EXPECT_EQ(recent->item(3)->data(Qt::UserRole).toInt(), -1) << "시작 줄";
  ASSERT_TRUE(window_.edit_controller()->undo());
  ASSERT_TRUE(spin_until([&] { return idle() && recent->item(1)->font().bold(); }));
  EXPECT_EQ(recent->count(), 4) << "되돌린 것은 다시 실행 줄로 남는다";
  EXPECT_FALSE(recent->item(0)->font().bold());
  view()->go_to_page(0);
  emit recent->itemClicked(recent->item(1));
  ASSERT_TRUE(spin_until([&] { return view()->current_page() == 1; }));
}

// 주석 카드: 개수·필터·내 주석(작성자 설정)·누르면 그 주석을 고른다
TEST_F(RightPanelTest, AnnotationCardsFilterAndSelect) {
  open_copy("simple.pdf");
  window_.set_work_tab(WorkTab::kAnnotate);
  AnnotationCards* cards = window_.annotation_cards();
  ASSERT_TRUE(cards->isVisible());
  auto* mine = find<QWidget>("annotation_filter_mine");
  EXPECT_FALSE(mine->isEnabled()) << "작성자 이름이 없으면 꺼짐";
  ASSERT_TRUE(window_.add_note(0, {100, 100}, QStringLiteral("남의 메모")));
  ASSERT_TRUE(spin_until([&] { return idle(); }));
  window_.settings().set_author(QStringLiteral("검토자"));
  ASSERT_TRUE(spin_until([&] { return mine->isEnabled(); }));
  ASSERT_TRUE(window_.add_note(0, {300, 300}, QStringLiteral("내 메모")));
  ASSERT_TRUE(spin_until([&] { return idle() && cards->shown_count() == 2; }));
  EXPECT_TRUE(cards->title_text().contains(QStringLiteral("2")));
  cards->set_filter(AnnotationCards::Filter::kHighlight);
  EXPECT_EQ(cards->shown_count(), 0);
  cards->set_filter(AnnotationCards::Filter::kNote);
  EXPECT_EQ(cards->shown_count(), 2);
  cards->set_filter(AnnotationCards::Filter::kMine);
  ASSERT_EQ(cards->shown_count(), 1);
  const QModelIndex first = cards->list()->model()->index(0, 0);
  EXPECT_TRUE(first.data().toString().contains(QStringLiteral("내 메모")));
  emit cards->list()->clicked(first);
  ASSERT_TRUE(spin_until([&] { return view()->selected_annotation().has_value(); }));
  EXPECT_EQ(view()->selected_annotation()->contents, "내 메모");
}

}  // namespace
}  // namespace onpdf::app

// 고른 텍스트·이미지 다루기 (#331, offscreen): 글꼴 고르기·없는 글자 거절, 정렬, 스타일 복사,
// 이미지 교체·회전·순서·내보내기, 잠긴 이미지·서명 문서
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include "dialog_helpers.h"
#include "document_view.h"
#include "font_popup.h"
#include "image_import.h"
#include "main_window.h"
#include "selection_toolbar.h"
#include "ui_dispatcher.h"
#include "undo_notice.h"
#include <QAction>
#include <QApplication>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QStatusBar>
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

using engine::ParagraphAlign;
using onpdf::test::ScopedTempDir;
using onpdf::test::spin_until;
using onpdf::test::testdata;
using onpdf::test::when_dialog;

class ObjectActionsTest : public ::testing::Test {
 protected:
  ObjectActionsTest() : worker_(options()), window_(worker_, dispatcher_) {
    window_.resize(1000, 900);
    window_.show();
    EXPECT_TRUE(window_.set_text_font(
        QString::fromStdString(onpdf::path_to_utf8(testdata("fonts") / "NotoSansKR-subset.ttf"))));
    // 시스템 글꼴 대신 저장소 글꼴 둘: 한글이 있는 것과 없는 것
    const auto scanned = edit::FontCatalog::scan({platform::FontDir{testdata("fonts"), false}}, 1);
    std::vector<edit::FontEntry> entries;
    for (edit::FontEntry entry : scanned.entries()) {
      const std::string file = onpdf::path_to_utf8(entry.path.filename());
      if (file == "NotoSansCJKkr-subset.otf")
        entry.family = kHangulFont;
      else if (file == "SourceSans3-subset.otf")
        entry.family = kLatinFont;
      else
        continue;
      entries.push_back(std::move(entry));
    }
    EXPECT_EQ(entries.size(), 2U);
    window_.set_font_catalog(std::make_shared<const edit::FontCatalog>(
        edit::FontCatalog::from_entries(std::move(entries))));
  }
  static constexpr const char* kHangulFont = "Test Hangul";
  static constexpr const char* kLatinFont = "Test Latin";
  static engine::PdfiumWorker::Options options() {
    engine::PdfiumWorker::Options o;
    o.use_system_fonts = false;
    return o;
  }
  DocumentView* view() { return window_.document_view(); }
  QAction* action(const char* name) {
    auto* found = window_.findChild<QAction*>(QLatin1String(name));
    EXPECT_NE(found, nullptr) << name;
    return found;
  }
  void open_copy(const char* name) {
    const auto copy = dir_ / name;
    std::filesystem::copy_file(testdata(name), copy);
    window_.open_file(QString::fromStdString(onpdf::path_to_utf8(copy)));
    ASSERT_TRUE(spin_until([&] {
      return window_.windowTitle().contains(QLatin1String(name)) && view()->has_document() &&
             idle() && view()->page_objects(0) != nullptr && view()->text_lines(0) != nullptr;
    }));
  }
  bool idle() { return !window_.edit_controller()->busy() && !window_.saving(); }
  QString file(const char* name) {
    return QString::fromStdString(onpdf::path_to_utf8(dir_ / name));
  }
  void click(int page, onpdf::Point pt) {
    const QPointF at = view()->page_point_to_viewport(page, pt);
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
      QMouseEvent ev(type, at, view()->viewport()->mapToGlobal(at.toPoint()), Qt::LeftButton,
                     type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                     Qt::NoModifier);
      QApplication::sendEvent(view()->viewport(), &ev);
    }
  }
  // 글을 넣고 그 상자를 고른다 (겹치지 않는 자리)
  void add_box(const char* text, onpdf::Point at, double width = 0.0) {
    const std::size_t before = view()->text_objects(0) ? view()->text_objects(0)->size() : 0;
    ASSERT_TRUE(window_.add_text(0, at, QString::fromUtf8(text), width));
    ASSERT_TRUE(spin_until([&] {
      return idle() && view()->text_objects(0) && view()->text_objects(0)->size() > before;
    }));
    select_box(view()->text_objects(0)->back().box);
  }
  // 값으로 받는다: 뷰의 목록 안 문자열을 넘기면 invalidate_pages 가 그 목록을 지운다
  void select_box(std::string box) {
    view()->select_after_refresh(0, box);
    view()->invalidate_pages({0}, false);
    ASSERT_TRUE(spin_until([&] {
      const auto selected = view()->selected_text_box();
      return idle() && selected && selected->box == box;
    }));
  }
  std::vector<engine::TextObjectInfo> lines_of(const std::string& box) {
    std::vector<engine::TextObjectInfo> out;
    if (const auto* list = view()->text_objects(0))
      for (const auto& t : *list)
        if (t.box == box) out.push_back(t);
    return out;
  }
  // 편집이 끝나고 조건이 맞는 상자가 다시 골라질 때까지
  template <typename Pred>
  bool box_becomes(Pred pred) {
    return spin_until([&] {
      const auto selected = view()->selected_text_box();
      return idle() && selected && pred(*selected);
    });
  }
  std::optional<engine::PageObjectInfo> image(int page) {
    if (const auto* list = view()->page_objects(page))
      for (const auto& o : *list)
        if (o.kind == engine::ObjectKind::kImage && o.marked) return o;
    return std::nullopt;
  }
  QString write_image(const char* name, const char* format, QColor color, int w, int h) {
    QImage out(w, h, color.alpha() < 255 ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    out.fill(color);
    EXPECT_TRUE(out.save(file(name), format));
    return file(name);
  }
  void add_image(int page, const QString& path, onpdf::Point at) {
    ASSERT_TRUE(window_.add_image_file(path, page, at, false));
    ASSERT_TRUE(spin_until([&] {
      const auto selected = view()->selected_object();
      return idle() && selected && selected->marked && selected->kind == engine::ObjectKind::kImage;
    }));
  }
  void undo() {
    ASSERT_TRUE(window_.edit_controller()->undo());
    ASSERT_TRUE(spin_until([&] { return idle(); }));
  }

  ScopedTempDir dir_;
  UiDispatcher dispatcher_;
  engine::PdfiumWorker worker_;
  MainWindow window_;
};

TEST_F(ObjectActionsTest, FontPopupFiltersAndPicksWithTheKeyboard) {
  FontPopup popup;
  popup.set_fonts(QStringLiteral("Noto Sans KR"),
                  {QStringLiteral("Apple Gothic"), QStringLiteral("Arial")}, true);
  EXPECT_EQ(popup.visible_fonts().size(), 3);
  popup.search()->setText(QStringLiteral("applegoth"));
  EXPECT_EQ(popup.visible_fonts(), QStringList{QStringLiteral("Apple Gothic")}) << "공백 무시";
  QString picked = QStringLiteral("none");
  QObject::connect(&popup, &FontPopup::font_picked, [&](const QString& f) { picked = f; });
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(popup.search(), &enter);
  EXPECT_EQ(picked, QStringLiteral("Apple Gothic"));
  popup.search()->setText(QStringLiteral("noto"));
  QApplication::sendEvent(popup.search(), &enter);
  EXPECT_TRUE(picked.isEmpty()) << "기본 글꼴은 빈 이름";
  picked = QStringLiteral("none");
  popup.search()->setText(QStringLiteral("zzz"));
  QApplication::sendEvent(popup.search(), &enter);
  EXPECT_EQ(picked, QStringLiteral("none"));
}

TEST_F(ObjectActionsTest, ChangesTheFontOfATextBoxAndKeepsItLater) {
  open_copy("simple.pdf");
  add_box("한글 텍스트", {80, 420});
  const std::string box = view()->selected_text_box()->box;
  const std::string bundled = view()->selected_text_box()->font_name;
  const auto before = lines_of(box).front();
  ASSERT_TRUE(action("text_font")->isEnabled());
  // 없는 글자: 바꾸지 않고 알린다
  bool warned = false;
  when_dialog("font_missing_glyphs", [&](QWidget* w) {
    warned = true;
    w->close();
  });
  EXPECT_FALSE(window_.change_selected_font(QLatin1String(kLatinFont)));
  EXPECT_TRUE(warned);
  EXPECT_EQ(view()->selected_text_box()->font_name, bundled);

  ASSERT_TRUE(window_.change_selected_font(QLatin1String(kHangulFont)));
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.font_name != bundled; }));
  const std::string chosen = view()->selected_text_box()->font_name;
  EXPECT_NEAR(lines_of(box).front().baseline_origin.y, before.baseline_origin.y, 0.05);
  // 크기·정렬 편집과 폭 변경이 고른 글꼴을 지킨다 (번들로 돌아가지 않는다)
  window_.set_text_size(30);
  ASSERT_TRUE(box_becomes([&](const auto& b) { return std::abs(b.font_size - 30) < 0.05; }));
  EXPECT_EQ(view()->selected_text_box()->font_name, chosen);
  undo();
  undo();
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.font_name == bundled; }));
  // 빈 이름 = 기본 글꼴. 이미 그 글꼴이면 편집하지 않는다
  EXPECT_FALSE(window_.change_selected_font(QString()));
}

TEST_F(ObjectActionsTest, AlignsAMultiLineBoxAndNotASingleLine) {
  open_copy("simple.pdf");
  add_box("한글", {80, 300});
  EXPECT_FALSE(action("align_center")->isEnabled()) << "한 줄: 맞출 폭이 없다";
  EXPECT_FALSE(window_.align_selected_text(ParagraphAlign::kCenter));
  add_box("한글 텍스트 추가\n한글", {80, 420});
  const std::string box = view()->selected_text_box()->box;
  EXPECT_TRUE(action("align_center")->isEnabled());
  EXPECT_TRUE(action("align_left")->isChecked());
  EXPECT_FALSE(action("align_justify")->isEnabled());
  const auto left = lines_of(box);
  ASSERT_EQ(left.size(), 2U);
  ASSERT_TRUE(window_.align_selected_text(ParagraphAlign::kRight));
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.align == ParagraphAlign::kRight; }));
  const auto right = lines_of(box);
  EXPECT_NEAR(right[0].bbox.x, left[0].bbox.x, 0.1) << "가장 긴 줄은 그 자리";
  EXPECT_NEAR(right[0].bbox.right(), right[1].bbox.right(), 1.5);
  EXPECT_TRUE(action("align_right")->isChecked());
  EXPECT_FALSE(window_.align_selected_text(ParagraphAlign::kRight)) << "이미 그 정렬";
  undo();
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.align == ParagraphAlign::kLeft; }));
  EXPECT_NEAR(lines_of(box)[1].bbox.x, left[1].bbox.x, 0.1);
}

// 가운데 맞춘 상자의 폭 핸들: 끌어 놓은 테두리가 새 상자가 되고 글은 그 가운데에
TEST_F(ObjectActionsTest, ResizingACenteredBoxCentersInTheDraggedFrame) {
  open_copy("simple.pdf");
  add_box("한글 텍스트 추가\n한글", {80, 420});
  const std::string box = view()->selected_text_box()->box;
  ASSERT_TRUE(window_.align_selected_text(ParagraphAlign::kCenter));
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.align == ParagraphAlign::kCenter; }));
  const onpdf::Rect frame = view()->selected_text_box()->bbox;
  emit view() -> text_width_requested(0, QString::fromStdString(box), frame.x, frame.w + 100);
  ASSERT_TRUE(box_becomes([&](const auto& b) { return b.width > frame.w + 90; }));
  const onpdf::Rect after = view()->selected_text_box()->bbox;
  EXPECT_NEAR(after.x + after.w / 2, frame.x + (frame.w + 100) / 2, 1.5);
}

TEST_F(ObjectActionsTest, PastesATextStyleAsOneUndoStep) {
  open_copy("simple.pdf");
  add_box("한글 문서", {80, 500});
  const std::string target = view()->selected_text_box()->box;
  add_box("한글 텍스트 추가\n한글", {80, 420});
  ASSERT_TRUE(window_.change_selected_font(QLatin1String(kHangulFont)));
  ASSERT_TRUE(box_becomes([](const auto& b) { return b.lines == 2; }));
  window_.set_text_size(30);
  ASSERT_TRUE(box_becomes([](const auto& b) { return std::abs(b.font_size - 30) < 0.05; }));
  window_.set_annotation_color({200, 30, 30, 255});
  ASSERT_TRUE(box_becomes([](const auto& b) { return b.color.r == 200; }));
  const std::string font = view()->selected_text_box()->font_name;
  ASSERT_TRUE(action("copy_annotation_style")->isEnabled());
  action("copy_annotation_style")->trigger();
  ASSERT_TRUE(window_.has_copied_text_style());
  EXPECT_FALSE(window_.has_copied_style()) << "주석 서식과 따로";
  EXPECT_FALSE(window_.paste_style()) << "같은 스타일이면 편집하지 않는다";

  select_box(target);
  const auto before = *view()->selected_text_box();
  SelectionToolbar* bar = window_.selection_toolbar();
  ASSERT_TRUE(spin_until([&] { return bar->isVisible(); }));
  EXPECT_TRUE(std::any_of(bar->buttons().begin(), bar->buttons().end(), [](const auto& b) {
    return b.entry.item == SelectionItem::kPasteStyle;
  }));
  ASSERT_TRUE(action("paste_annotation_style")->isEnabled());
  action("paste_annotation_style")->trigger();
  ASSERT_TRUE(box_becomes([&](const auto& b) {
    return b.box == target && b.font_name == font && std::abs(b.font_size - 30) < 0.05 &&
           b.color.r == 200;
  }));
  undo();
  ASSERT_TRUE(box_becomes([&](const auto& b) {
    return b.box == target && b.font_name == before.font_name &&
           std::abs(b.font_size - before.font_size) < 0.05 && b.color.r == before.color.r;
  })) << "실행 취소 한 번에 원래대로";
}

TEST_F(ObjectActionsTest, ChangesTheFontOfAnExistingLine) {
  open_copy("text-lines-basic.pdf");
  const engine::TextLineInfo* line = nullptr;
  for (const auto& l : *view()->text_lines(0))
    if (l.text.find("Hello world line") != std::string::npos) line = &l;
  ASSERT_NE(line, nullptr);
  const onpdf::Point at{line->bbox.x + line->bbox.w / 2, line->bbox.y + line->bbox.h / 2};
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(0, at);
  ASSERT_TRUE(view()->selected_line().has_value());
  EXPECT_FALSE(action("align_left")->isEnabled());
  EXPECT_FALSE(action("text_align")->statusTip().isEmpty()) << "왜 안 되는지";
  ASSERT_TRUE(window_.change_selected_font(QLatin1String(kLatinFont)));
  ASSERT_TRUE(box_becomes([](const auto& b) { return !b.original_font; }));
  EXPECT_EQ(view()->selected_text_box()->text, "Hello world line");
  EXPECT_FALSE(window_.statusBar()->currentMessage().contains(QStringLiteral("원본 글꼴에 없는")))
      << "고른 글꼴은 대체가 아니다";
  EXPECT_TRUE(window_.font_notice_text().isEmpty());
  undo();
  ASSERT_TRUE(spin_until([&] {
    return idle() && view()->text_objects(0) != nullptr && view()->text_objects(0)->empty();
  }));
}

TEST_F(ObjectActionsTest, AlignsAnExistingParagraph) {
  open_copy("text-paragraphs-flow.pdf");
  const engine::TextLineInfo* line = nullptr;
  for (const auto& l : *view()->text_lines(0))
    if (l.paragraph != nullptr && l.paragraph->alignment == ParagraphAlign::kLeft) line = &l;
  ASSERT_NE(line, nullptr);
  const onpdf::Rect frame = line->paragraph->bbox;
  window_.tool_action(AnnotationTool::kText)->trigger();
  click(0, {line->bbox.x + line->bbox.w / 2, line->bbox.y + line->bbox.h / 2});
  ASSERT_TRUE(view()->selected_line().has_value());
  ASSERT_TRUE(view()->select_paragraph());
  ASSERT_TRUE(action("align_justify")->isEnabled());
  ASSERT_TRUE(window_.align_selected_text(ParagraphAlign::kRight));
  ASSERT_TRUE(box_becomes([](const auto& b) { return b.paragraph; }));
  EXPECT_EQ(view()->selected_text_box()->align, ParagraphAlign::kRight);
  EXPECT_NEAR(view()->selected_text_box()->bbox.right(), frame.right(), 3.0);
  EXPECT_TRUE(action("align_right")->isChecked());
}

TEST_F(ObjectActionsTest, RotatesReplacesAndReordersAnImage) {
  open_copy("image-order.pdf");
  add_image(1, write_image("a.png", "PNG", Qt::red, 120, 60), {60, 60});
  const auto placed = *image(1);
  EXPECT_TRUE(action("replace_image")->isEnabled());
  action("rotate_image")->trigger();
  ASSERT_TRUE(spin_until([&] { return idle() && image(1) && image(1)->bbox.w < 70; }));
  EXPECT_NEAR(image(1)->bbox.h, placed.bbox.w, 0.1);
  ASSERT_TRUE(spin_until([&] { return view()->selected_object().has_value(); }));
  ASSERT_TRUE(window_.replace_selected_image(write_image("b.jpg", "JPEG", Qt::blue, 80, 80)));
  ASSERT_TRUE(spin_until([&] { return idle() && image(1) && image(1)->pixel_width == 80; }));
  EXPECT_EQ(image(1)->filter, "DCTDecode");
  EXPECT_EQ(image(1)->id, placed.id);
  ASSERT_TRUE(spin_until([&] { return view()->selected_object().has_value(); }));
  // 흰 배경 뒤로: 가려졌다고 알리고 되돌릴 수 있다
  auto* notice = window_.findChild<UndoNotice*>();
  ASSERT_NE(notice, nullptr);
  ASSERT_TRUE(window_.reorder_selected_image(engine::ObjectOrder::kToBack));
  ASSERT_TRUE(spin_until([&] { return idle() && notice->isVisible(); }));
  ASSERT_TRUE(spin_until([&] { return view()->selected_object().has_value(); }));
  ASSERT_TRUE(window_.reorder_selected_image(engine::ObjectOrder::kToBack));
  ASSERT_TRUE(spin_until([&] {
    return idle() && window_.statusBar()->currentMessage().contains(QStringLiteral("맨 뒤"));
  })) << window_.statusBar()->currentMessage().toStdString();
  emit notice->undo_requested();
  ASSERT_TRUE(spin_until([&] { return idle() && image(1) && image(1)->index > 0; }));
}

TEST_F(ObjectActionsTest, ExportsImagesWithoutChangingTheDocument) {
  open_copy("simple.pdf");
  const QString jpeg = write_image("a.jpg", "JPEG", Qt::darkGreen, 90, 40);
  add_image(0, jpeg, {60, 300});
  window_.export_selected_image(file("out.jpg"));
  ASSERT_TRUE(spin_until([&] { return QFile::exists(file("out.jpg")); }));
  QFile a(jpeg), b(file("out.jpg"));
  ASSERT_TRUE(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
  EXPECT_EQ(a.readAll(), b.readAll()) << "JPEG 은 받은 바이트 그대로";
  add_image(0, write_image("c.png", "PNG", QColor(255, 0, 0, 128), 30, 20), {300, 300});
  const QString undo_text = window_.undo_action()->text();
  window_.export_selected_image(file("out.png"));
  ASSERT_TRUE(spin_until([&] { return QFile::exists(file("out.png")); }));
  const QImage png(file("out.png"));
  EXPECT_EQ(png.size(), QSize(30, 20));
  EXPECT_NEAR(png.pixelColor(5, 5).alpha(), 128, 2) << "투명도 유지";
  EXPECT_NEAR(png.pixelColor(5, 5).red(), 255, 2);
  EXPECT_EQ(window_.undo_action()->text(), undo_text);
}

TEST_F(ObjectActionsTest, LockedImagesCanOnlyBeExported) {
  open_copy("scanned.pdf");
  const auto& scan = view()->page_objects(0)->front();
  click(0, {scan.bbox.x + scan.bbox.w / 2, scan.bbox.y + scan.bbox.h / 2});
  ASSERT_TRUE(view()->selected_object_locked());
  for (const char* name : {"replace_image", "rotate_image", "image_to_front", "image_to_back"})
    EXPECT_FALSE(action(name)->isEnabled()) << name;
  EXPECT_TRUE(action("export_image")->isEnabled());
  EXPECT_FALSE(window_.rotate_selected_image());
}

// 서명 문서: 바이트를 다시 쓰는 일(교체·순서)은 끄고 이유를 보인다. 회전·내보내기는 된다
TEST_F(ObjectActionsTest, SignedDocumentsAllowRotatingButNotRewriting) {
  open_copy("signed-dummy.pdf");
  test::answer_message_box("signature_warning", QMessageBox::AcceptRole);
  add_image(0, write_image("a.png", "PNG", Qt::red, 120, 60), {60, 60});
  EXPECT_TRUE(action("rotate_image")->isEnabled());
  EXPECT_TRUE(action("export_image")->isEnabled());
  for (const char* name : {"replace_image", "image_to_front", "image_to_back"}) {
    EXPECT_FALSE(action(name)->isEnabled()) << name;
    EXPECT_FALSE(action(name)->statusTip().isEmpty()) << name;
  }
  EXPECT_FALSE(window_.reorder_selected_image(engine::ObjectOrder::kToBack));
  ASSERT_TRUE(window_.rotate_selected_image());
  ASSERT_TRUE(spin_until([&] { return idle() && image(0) && image(0)->bbox.w < 70; }));
}

TEST_F(ObjectActionsTest, WriteImageFileReportsAnUnwritablePath) {
  engine::ImagePixels pixels{2, 1, {0, 0, 255, 255, 255, 0, 0, 255}};
  EXPECT_FALSE(write_image_file(pixels, file("missing-folder/a.png")));
  ASSERT_TRUE(write_image_file(pixels, file("a.png")));
  EXPECT_FALSE(QImage(file("a.png")).hasAlphaChannel()) << "불투명하면 알파 채널을 빼고 쓴다";
}

}  // namespace
}  // namespace onpdf::app

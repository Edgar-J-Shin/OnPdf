// 읽은 쪽 다시 쓰기와 바뀐 부분만 남기는 실행 취소 (#471)
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/text_line_commands.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <random>

namespace onpdf::edit {
namespace {

using engine::PdfiumDocument;
using engine::TextLineInfo;
using onpdf::test::testdata;

std::shared_ptr<const FontFace> face() {
  auto loaded = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  EXPECT_TRUE(loaded);
  return loaded ? *loaded : nullptr;
}

std::string line_id(const PdfiumDocument& doc, int page, std::string_view text) {
  const auto lines = doc.text_lines(page);
  if (lines)
    for (const TextLineInfo& l : *lines)
      if (l.text.find(text) != std::string::npos) return l.id;
  return {};
}

ReplaceTextLineCommand replace(const PdfiumDocument& doc, std::string_view line, std::string text) {
  return {0, line_id(doc, 0, line), std::move(text), std::nullopt, std::nullopt, face()};
}

// 준비해 둔 쪽으로 고친 결과가 준비 없이 고친 것과 픽셀·줄까지 같다
TEST(ReadPage, WarmEditEqualsColdEdit) {
  auto cold = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  auto warm = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(cold);
  ASSERT_TRUE(warm);
  for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
           {"Hello world line", "Hello brave new world"}, {"Delete me entirely", "Keep me"}}) {
    SCOPED_TRACE(from);
    warm->allow_read_page();  // DocumentHandle 이 작업마다 부른다
    ASSERT_TRUE(warm->warm_page_edit(0));
    auto a = replace(*cold, from, to);
    auto b = replace(*warm, from, to);
    ASSERT_TRUE(a.execute(*cold));
    ASSERT_TRUE(b.execute(*warm));
    EXPECT_EQ(cold->render_page(0, {.scale = 2.0f})->pixels,
              warm->render_page(0, {.scale = 2.0f})->pixels);
    EXPECT_TRUE(line_id(*warm, 0, from).empty()) << "고친 뒤에는 옛 쪽을 쓰지 않는다";
    ASSERT_TRUE(b.undo(*warm));
    EXPECT_FALSE(line_id(*warm, 0, from).empty()) << "취소 뒤에는 옛 쪽을 쓰지 않는다";
    ASSERT_TRUE(b.execute(*warm));
  }
}

// 준비한 뒤 다른 편집이 끼어도 옛 쪽이 보이지 않는다
TEST(ReadPage, OtherEditsDropTheKeptPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const auto fresh = [&] {  // 저장해 다시 연 문서와 같은가
    auto again = PdfiumDocument::open_from_memory(*doc->save_to_memory());
    ASSERT_TRUE(again);
    ASSERT_EQ(doc->page_count(), again->page_count());
    EXPECT_EQ(doc->render_page(0, {.scale = 1.0f})->pixels,
              again->render_page(0, {.scale = 1.0f})->pixels);
    const auto a = *doc->text_lines(0), b = *again->text_lines(0);
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
      EXPECT_EQ(a[i].text, b[i].text);
      EXPECT_NEAR(a[i].bbox.x, b[i].bbox.x, 0.01);
      EXPECT_NEAR(a[i].bbox.y, b[i].bbox.y, 0.01);
    }
  };
  const auto warm = [&] {
    doc->allow_read_page();
    ASSERT_TRUE(doc->warm_page_edit(0));
  };
  warm();
  TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {60, 120};
  spec.size = 18;
  spec.utf8 = "한글";
  spec.face = face();
  AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  fresh();
  warm();
  ASSERT_TRUE(add.undo(*doc));
  fresh();
  warm();
  ASSERT_TRUE(doc->set_page_rotation(0, 1));
  fresh();
  warm();
  ASSERT_TRUE(doc->delete_pages({0}));
  fresh();
  warm();
  ASSERT_TRUE(doc->insert_blank_pages(0, {300, 200}, 1));
  fresh();
}

// 큰 그림이 든 문서를 여러 번 고쳐도 상태가 문서 크기만큼씩 늘지 않고, 상한보다 큰 문서도 여러
// 단계를 되돌린다
TEST(ReadPage, UndoKeepsOnlyWhatChanged) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  engine::ImageSpec image;
  engine::ImagePixels pixels;
  pixels.width = pixels.height = 700;
  std::mt19937 rng(3);
  for (int i = 0; i < 700 * 700; ++i) {
    const auto v = static_cast<std::uint32_t>(rng());
    pixels.bgra.insert(pixels.bgra.end(),
                       {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
                        static_cast<std::uint8_t>(v >> 16), 255});
  }
  image.source = std::move(pixels);
  image.rect = {10, 500, 100, 100};
  AddImageCommand add(0, image);
  ASSERT_TRUE(add.execute(*doc));
  const std::size_t size = doc->save_to_memory()->size();
  ASSERT_GT(size, std::size_t{1} << 20);
  doc->set_state_byte_limit(size / 2);  // 문서보다 작은 상한
  const auto lines = *doc->text_lines(0);
  std::vector<std::string> texts;
  std::vector<engine::DocumentStateId> states;
  for (const char* text : {"Hello world line", "Delete me entirely"}) {
    texts.push_back(line_id(*doc, 0, text));
    auto removed = doc->remove_text_line(0, texts.back());
    ASSERT_TRUE(removed) << removed.error().message;
    states.push_back(removed->before);
  }
  EXPECT_EQ(doc->document_state_count(), 2);
  EXPECT_LT(doc->document_state_bytes(), size + size / 5);
  ASSERT_TRUE(doc->restore_document_state(states[1]));
  EXPECT_EQ(line_id(*doc, 0, "Delete me entirely"), texts[1]);
  ASSERT_TRUE(doc->restore_document_state(states[0]));
  EXPECT_EQ(line_id(*doc, 0, "Hello world line"), texts[0]);
  EXPECT_EQ(doc->text_lines(0)->size(), lines.size());
  for (const auto state : states) doc->drop_document_state(state);
  EXPECT_EQ(doc->document_state_bytes(), 0u);
}

}  // namespace
}  // namespace onpdf::edit

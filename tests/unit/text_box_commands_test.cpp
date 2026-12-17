// 텍스트 상자 Command (#47): 이동·삭제·수정 실행 → 취소 → 재실행 (가짜 + PDFium), id·상자·폰트 캐시
// 재사용, 보상
#include "onpdf/edit/text_box_commands.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/object_commands.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf::edit {
namespace {

using onpdf::test::FakeDocument;
using onpdf::test::testdata;

std::shared_ptr<const FontFace> test_font() {
  auto face = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  EXPECT_TRUE(face);
  return face ? *face : nullptr;
}

TextBoxSpec box(int page, const std::string& text, Point origin = {72, 100}, double size = 24.0) {
  TextBoxSpec s;
  s.page = page;
  s.origin = origin;
  s.size = size;
  s.color = {200, 0, 0, 255};
  s.utf8 = text;
  s.face = test_font();
  return s;
}

TEST(TextBoxCommands, MoveExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "한글\n둘째"));
  ASSERT_TRUE(add.execute(doc));
  const auto ids = add.object_ids();
  const double y0 = doc.text_objects_on(0)[0].line.origin.y;
  MoveObjectsCommand move(0, ids, {10, 20});
  EXPECT_EQ(move.id(), "move_object");
  EXPECT_FALSE(move.undo(doc));
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.x, 82.0);
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.y, y0 + 20.0);
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[1].line.origin.x, 82.0);
  ASSERT_TRUE(move.undo(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.x, 72.0);
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.y, y0);
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.x, 82.0);
  MoveObjectsCommand missing(0, {"nope"}, {1, 1});
  EXPECT_FALSE(missing.execute(doc));
}

TEST(TextBoxCommands, RemoveExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "한글\n둘째"));
  ASSERT_TRUE(add.execute(doc));
  const auto ids = add.object_ids();
  const std::string box_id = add.box_id();
  RemoveTextBoxCommand remove(0, box_id, test_font());
  EXPECT_EQ(remove.id(), "remove_text");
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_TRUE(doc.text_objects_on(0).empty());
  EXPECT_EQ(remove.content().ids, ids);
  EXPECT_EQ(remove.content().spec.utf8, "한글\n둘째");
  EXPECT_DOUBLE_EQ(remove.content().spec.size, 24.0);
  EXPECT_EQ(remove.content().spec.color, (engine::Color{200, 0, 0, 255}));
  EXPECT_DOUBLE_EQ(remove.content().spec.origin.x, 72.0);
  EXPECT_DOUBLE_EQ(remove.content().spec.origin.y, 100.0) << "원점 = 기준선 − ascent";
  ASSERT_TRUE(remove.undo(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 2u);
  EXPECT_EQ(doc.text_objects_on(0)[0].id, ids[0]) << "같은 줄 id";
  EXPECT_EQ(doc.text_objects_on(0)[1].id, ids[1]);
  EXPECT_EQ(doc.text_objects_on(0)[0].box, box_id) << "같은 상자 id";
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "한글");
  EXPECT_EQ(doc.font_count(), 1) << "같은 글자 집합 → 같은 폰트 key";
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_TRUE(doc.text_objects_on(0).empty());
  RemoveTextBoxCommand missing(0, "nope", test_font());
  EXPECT_FALSE(missing.execute(doc));
}

// 빈 줄이 든 상자: 삭제 취소·크기 변경 뒤에도 줄 자리가 같다 (상자 원문 전체를 첫 줄 블롭에 보관,
// 리뷰 W1)
TEST(TextBoxCommands, BlankLinesSurviveRemoveUndoAndReplace) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "첫째\n\n셋째"));
  ASSERT_TRUE(add.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 2u) << "빈 줄은 객체가 없다";
  EXPECT_EQ(doc.text_objects_on(0)[0].box_text, "첫째\n\n셋째");
  const double third_y = doc.text_objects_on(0)[1].line.origin.y;
  RemoveTextBoxCommand remove(0, add.box_id(), test_font());
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_EQ(remove.content().spec.utf8, "첫째\n\n셋째");
  ASSERT_TRUE(remove.undo(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 2u);
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[1].line.origin.y, third_y) << "셋째 줄이 같은 자리";
  ReplaceTextBoxCommand recolor(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                                engine::Color{0, 0, 255, 255});
  ASSERT_TRUE(recolor.execute(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[1].line.origin.y, third_y);
  EXPECT_EQ(doc.text_objects_on(0)[0].box_text, "첫째\n\n셋째");
}

// 폭 변경 (#49): 줄 수가 늘고, 폭·원문(box_text)이 보관돼 다시 수정해도 유지, 왼쪽 끝 이동, 라벨 id
TEST(TextBoxCommands, WidthChangeWrapsAndKeepsSourceOnFake) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "한글 텍스트 추가"));
  ASSERT_TRUE(add.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 1u);
  auto face = test_font();
  const double narrow = face->shape("한글 텍스트", 24.0).width + 1;
  ReplaceTextBoxCommand wrap(0, add.box_id(), face, std::nullopt, std::nullopt, std::nullopt,
                             narrow);
  EXPECT_EQ(wrap.id(), "resize_text");
  ASSERT_TRUE(wrap.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 2u);
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "한글 텍스트");
  EXPECT_EQ(doc.text_objects_on(0)[1].line.text, "추가");
  EXPECT_EQ(doc.text_objects_on(0)[0].box_text, "한글 텍스트 추가")
      << "상자 원문은 줄바꿈 전 그대로";
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].width, narrow);
  // 색만 바꿔도 폭·줄바꿈 유지
  ReplaceTextBoxCommand recolor(0, add.box_id(), face, std::nullopt, std::nullopt,
                                engine::Color{0, 0, 255, 255});
  EXPECT_EQ(recolor.id(), "replace_text");
  ASSERT_TRUE(recolor.execute(doc));
  EXPECT_EQ(doc.text_objects_on(0).size(), 2u);
  ASSERT_TRUE(recolor.undo(doc));
  ASSERT_TRUE(wrap.undo(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 1u);
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].width, 0.0);
  ASSERT_TRUE(wrap.execute(doc));
  EXPECT_EQ(doc.text_objects_on(0).size(), 2u);
  // 왼쪽 핸들: 원점 x 이동 + 폭
  ReplaceTextBoxCommand left(0, add.box_id(), face, std::nullopt, std::nullopt, std::nullopt,
                             narrow + 50, 22.0);
  ASSERT_TRUE(left.execute(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.origin.x, 22.0);
}

TEST(TextBoxCommands, ReplaceExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "한글\n둘째"));
  ASSERT_TRUE(add.execute(doc));
  const auto ids = add.object_ids();
  // 내용: 2줄 → 3줄 (id 2개 재사용 + 새 id)
  ReplaceTextBoxCommand replace(0, add.box_id(), test_font(), std::string("첫째\n둘째\n셋째"),
                                std::nullopt, std::nullopt);
  EXPECT_EQ(replace.id(), "replace_text");
  ASSERT_TRUE(replace.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 3u);
  EXPECT_EQ(doc.text_objects_on(0)[0].id, ids[0]);
  EXPECT_EQ(doc.text_objects_on(0)[1].id, ids[1]);
  EXPECT_NE(doc.text_objects_on(0)[2].id, ids[0]);
  EXPECT_EQ(doc.text_objects_on(0)[2].box, add.box_id());
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "첫째");
  const auto after_ids = replace.after_ids();
  ASSERT_TRUE(replace.undo(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 2u);
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "한글");
  EXPECT_EQ(doc.text_objects_on(0)[0].id, ids[0]);
  ASSERT_TRUE(replace.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 3u);
  EXPECT_EQ(doc.text_objects_on(0)[2].id, after_ids[2]) << "재실행은 같은 id";
  // 크기만: 원점·내용 유지
  ReplaceTextBoxCommand bigger(0, add.box_id(), test_font(), std::nullopt, 36.0, std::nullopt);
  ASSERT_TRUE(bigger.execute(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.font_size, 36.0);
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "첫째");
  ASSERT_TRUE(bigger.undo(doc));
  EXPECT_DOUBLE_EQ(doc.text_objects_on(0)[0].line.font_size, 24.0);
  // 색만
  ReplaceTextBoxCommand red(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                            engine::Color{0, 0, 255, 255});
  ASSERT_TRUE(red.execute(doc));
  EXPECT_EQ(doc.text_objects_on(0)[1].line.color, (engine::Color{0, 0, 255, 255}));
  // 아무것도 안 바꾸면 거절
  ReplaceTextBoxCommand nothing(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                                std::nullopt);
  EXPECT_FALSE(nothing.execute(doc));
  // add 실패 → 보상: 이전 내용 복원
  doc.fail_next_add_text = 1;
  ReplaceTextBoxCommand failing(0, add.box_id(), test_font(), std::string("둘째"), std::nullopt,
                                std::nullopt);
  EXPECT_FALSE(failing.execute(doc));
  ASSERT_EQ(doc.text_objects_on(0).size(), 3u) << "보상으로 되살아난다";
  EXPECT_EQ(doc.text_objects_on(0)[0].line.text, "첫째");
}

// 실제 PDFium: 이동·삭제·수정 실행→취소→재실행, 폰트 캐시, 추출
TEST(TextBoxCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AddTextCommand add(box(0, "한글 텍스트\n둘째 줄", {72, 300}));
  ASSERT_TRUE(add.execute(*doc));
  const auto ids = add.object_ids();
  const std::string box_id = add.box_id();
  ASSERT_EQ(doc->font_cache_size(), 1);
  engine::RenderOptions render;
  render.scale = 1.0f;
  auto original = doc->render_page(0, render);
  ASSERT_TRUE(original);
  // 이동
  MoveObjectsCommand move(0, ids, {50, 30});
  ASSERT_TRUE(move.execute(*doc));
  auto list = doc->text_objects(0);
  ASSERT_EQ(list->size(), 2u);
  EXPECT_NEAR((*list)[0].bbox.x, 72 + 50, 2.0);
  ASSERT_TRUE(move.undo(*doc));
  EXPECT_NEAR((*doc->text_objects(0))[0].bbox.x, 72, 2.0);
  auto back = doc->render_page(0, render);
  int diff = 0;
  for (std::size_t i = 0; i < original->pixels.size(); ++i)
    diff += original->pixels[i] != back->pixels[i];
  EXPECT_EQ(diff, 0) << "이동 취소 뒤 렌더가 같다";
  ASSERT_TRUE(move.execute(*doc));
  ASSERT_TRUE(move.undo(*doc));
  // 삭제 → 취소: 같은 id·상자, 폰트 캐시 재사용, 렌더 동일
  RemoveTextBoxCommand remove(0, box_id, test_font());
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_TRUE(doc->text_objects(0)->empty());
  ASSERT_TRUE(remove.undo(*doc));
  list = doc->text_objects(0);
  ASSERT_EQ(list->size(), 2u);
  EXPECT_EQ((*list)[0].id, ids[0]);
  EXPECT_EQ((*list)[0].box, box_id);
  EXPECT_EQ((*list)[0].text, "한글 텍스트");
  EXPECT_EQ(doc->font_cache_size(), 1) << "같은 서브셋 key";
  auto restored = doc->render_page(0, render);
  diff = 0;
  for (std::size_t i = 0; i < original->pixels.size(); ++i)
    diff += original->pixels[i] != restored->pixels[i];
  EXPECT_EQ(diff, 0) << "삭제 취소 뒤 렌더가 같다";
  ASSERT_TRUE(remove.execute(*doc));
  ASSERT_TRUE(remove.undo(*doc));
  // 수정: 내용 + 크기
  ReplaceTextBoxCommand replace(0, box_id, test_font(), std::string("저장 줄"), 36.0, std::nullopt);
  ASSERT_TRUE(replace.execute(*doc));
  list = doc->text_objects(0);
  ASSERT_EQ(list->size(), 1u);
  EXPECT_EQ((*list)[0].id, ids[0]) << "첫 줄 id 재사용";
  EXPECT_EQ((*list)[0].text, "저장 줄");
  EXPECT_FLOAT_EQ(static_cast<float>((*list)[0].font_size), 36.0f);
  EXPECT_NE(doc->load_text(0)->all_text().find("저장 줄"), std::string::npos);
  EXPECT_EQ(doc->load_text(0)->all_text().find("둘째 줄"), std::string::npos);
  ASSERT_TRUE(replace.undo(*doc));
  list = doc->text_objects(0);
  ASSERT_EQ(list->size(), 2u);
  EXPECT_EQ((*list)[1].text, "둘째 줄");
  ASSERT_TRUE(replace.execute(*doc));
  EXPECT_EQ(doc->text_objects(0)->size(), 1u);
  // 빈 줄이 든 상자도 PDFium 에서 삭제 → 취소 뒤 줄 자리가 같다 (리뷰 W1)
  AddTextCommand blank(box(0, "첫째\n\n셋째", {72, 600}));
  ASSERT_TRUE(blank.execute(*doc));
  auto before_blank = *doc->text_objects(0);
  const auto third =
      std::find_if(before_blank.begin(), before_blank.end(),
                   [&](const engine::TextObjectInfo& t) { return t.text == "셋째"; });
  ASSERT_NE(third, before_blank.end());
  const double third_y = third->baseline_origin.y;
  EXPECT_EQ(before_blank.back().box_text.empty() ? std::string("x") : std::string("ok"), "x")
      << "box_text 는 첫 줄에만";
  RemoveTextBoxCommand remove_blank(0, blank.box_id(), test_font());
  ASSERT_TRUE(remove_blank.execute(*doc));
  ASSERT_TRUE(remove_blank.undo(*doc));
  auto after_blank = *doc->text_objects(0);
  const auto third_again =
      std::find_if(after_blank.begin(), after_blank.end(),
                   [&](const engine::TextObjectInfo& t) { return t.text == "셋째"; });
  ASSERT_NE(third_again, after_blank.end());
  EXPECT_NEAR(third_again->baseline_origin.y, third_y, 0.01);
  // 옛 객체(블롭 없음)는 삭제 전에 복원 가능성을 확인한다 (리뷰 W2): 복원 가능한 글자면 삭제·취소
  // OK
  engine::TextObjectsSpec legacy = *build_text_objects_spec(box(0, "회전 쪽", {72, 700}), "", {});
  legacy.write_box = false;
  auto legacy_added = doc->add_text_objects(0, legacy);
  ASSERT_TRUE(legacy_added);
  RemoveTextBoxCommand remove_legacy(0, legacy_added->ids.front(), test_font());
  ASSERT_TRUE(remove_legacy.execute(*doc)) << "옛 객체(줄 = 상자)도 지운다";
  ASSERT_TRUE(remove_legacy.undo(*doc));
  bool legacy_back = false;
  for (const auto& t : *doc->text_objects(0)) legacy_back = legacy_back || t.text == "회전 쪽";
  EXPECT_TRUE(legacy_back);
}

// ---------------------------------------------------------------- 글꼴·정렬 (#331)

std::shared_ptr<const FontFace> other_font() {
  auto face = FontFace::load(testdata("fonts") / "NotoSansCJKkr-subset.otf");
  EXPECT_TRUE(face);
  return face ? *face : nullptr;
}

TextRestyle aligned(engine::ParagraphAlign align) {
  TextRestyle r;
  r.align = align;
  return r;
}

TEST(TextBoxCommands, AlignedBoxStaysPutAcrossEdits) {
  for (const bool real : {false, true}) {
    SCOPED_TRACE(real ? "PDFium" : "fake");
    FakeDocument fake({{612, 792}});
    auto pdf = engine::PdfiumDocument::open(testdata("empty-page.pdf"));
    ASSERT_TRUE(pdf);
    engine::EditableDocument& doc = real ? static_cast<engine::EditableDocument&>(*pdf) : fake;
    TextBoxSpec spec = box(0, "한글 텍스트\n한글", {72, 100}, 20);
    spec.width = 300;
    AddTextCommand add(spec);
    ASSERT_TRUE(add.execute(doc));
    ReplaceTextBoxCommand center(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                                 std::nullopt, std::nullopt, std::nullopt,
                                 aligned(engine::ParagraphAlign::kCenter));
    EXPECT_EQ(center.id(), "format_line");
    ASSERT_TRUE(center.execute(doc));
    auto objects = doc.text_objects(0);
    ASSERT_TRUE(objects);
    ASSERT_EQ(objects->size(), 2u);
    EXPECT_EQ((*objects)[0].align, engine::ParagraphAlign::kCenter);
    const double first = (*objects)[0].baseline_origin.x, second = (*objects)[1].baseline_origin.x;
    EXPECT_GT(first, 72.0 + 50);
    EXPECT_GT(second, first) << "짧은 줄이 더 안쪽";
    // 다시 고쳐도 자리가 밀리지 않는다 (상자 왼쪽 끝 = 기준선 − px)
    for (int i = 0; i < 2; ++i) {
      ReplaceTextBoxCommand color(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                                  engine::Color{0, 0, 200, 255});
      ASSERT_TRUE(color.execute(doc));
      objects = doc.text_objects(0);
      EXPECT_NEAR((*objects)[0].baseline_origin.x, first, 0.01);
      EXPECT_EQ((*objects)[0].align, engine::ParagraphAlign::kCenter) << "정렬 유지";
      ASSERT_TRUE(color.undo(doc));
    }
    ReplaceTextBoxCommand right(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                                std::nullopt, std::nullopt, std::nullopt,
                                aligned(engine::ParagraphAlign::kRight));
    ASSERT_TRUE(right.execute(doc));
    objects = doc.text_objects(0);
    EXPECT_NEAR((*objects)[0].baseline_origin.x - 72.0, (first - 72.0) * 2.0, 0.02);
    ASSERT_TRUE(right.undo(doc));
    ASSERT_TRUE(center.undo(doc));
    objects = doc.text_objects(0);
    EXPECT_NEAR((*objects)[0].baseline_origin.x, 72.0, 0.01);
    EXPECT_EQ((*objects)[0].align, engine::ParagraphAlign::kLeft);
    ASSERT_TRUE(center.execute(doc));
    EXPECT_NEAR((*doc.text_objects(0))[0].baseline_origin.x, first, 0.01);
  }
}

TEST(TextBoxCommands, NewFontKeepsBaselineAndUndoRestoresTheOldObjects) {
  auto pdf = engine::PdfiumDocument::open(testdata("empty-page.pdf"));
  ASSERT_TRUE(pdf);
  AddTextCommand add(box(0, "한글 텍스트"));
  ASSERT_TRUE(add.execute(*pdf));
  const auto render = [&] {
    auto bmp = pdf->render_page(0, {});
    EXPECT_TRUE(bmp);
    return bmp->pixels;
  };
  const auto before = render();
  const auto old = pdf->text_objects(0)->front();
  TextRestyle restyle;
  restyle.face = other_font();
  // 앱이 옛 글꼴을 찾지 못했어도(여기서는 새 글꼴을 옛 글꼴로 넘긴다) 취소는 원래 객체다
  ReplaceTextBoxCommand change(0, add.box_id(), test_font(), std::nullopt, 30.0, std::nullopt,
                               std::nullopt, std::nullopt, restyle);
  ASSERT_TRUE(change.execute(*pdf));
  auto objects = pdf->text_objects(0);
  ASSERT_EQ(objects->size(), 1u);
  EXPECT_NE((*objects)[0].font_name, old.font_name);
  EXPECT_NE((*objects)[0].id, old.id);
  EXPECT_EQ((*objects)[0].box, old.box);
  EXPECT_EQ((*objects)[0].text, "한글 텍스트");
  EXPECT_NEAR((*objects)[0].font_size, 30.0, 0.01);
  EXPECT_NEAR((*objects)[0].baseline_origin.y, old.baseline_origin.y, 0.01) << "기준선 유지";
  const auto after = render();
  ASSERT_TRUE(change.undo(*pdf));
  EXPECT_EQ(render(), before);
  EXPECT_EQ(pdf->text_objects(0)->front().id, old.id);
  ASSERT_TRUE(change.execute(*pdf));
  EXPECT_EQ(render(), after);
  change.discard(*pdf);
}

// 옛 글을 다시 붙이지 못한 취소는 새 글을 되살린다: 두 글이 겹치거나 둘 다 사라지지 않는다 (리뷰
// W2)
TEST(TextBoxCommands, NewFontUndoFailureKeepsTheNewText) {
  FakeDocument doc({{612, 792}});
  AddTextCommand add(box(0, "한글 텍스트"));
  ASSERT_TRUE(add.execute(doc));
  const std::string old_id = doc.text_objects(0)->front().id;
  TextRestyle restyle;
  restyle.face = other_font();
  ReplaceTextBoxCommand change(0, add.box_id(), test_font(), std::nullopt, std::nullopt,
                               std::nullopt, std::nullopt, std::nullopt, restyle);
  ASSERT_TRUE(change.execute(doc));
  const auto changed = *doc.text_objects(0);
  ASSERT_EQ(changed.size(), 1u);
  doc.fail_next_reattach = 1;
  EXPECT_FALSE(change.undo(doc));
  ASSERT_EQ(doc.text_objects(0)->size(), 1u);
  EXPECT_EQ(doc.text_objects(0)->front().id, changed.front().id);
  ASSERT_TRUE(change.undo(doc)) << "다시 시도하면 된다";
  ASSERT_EQ(doc.text_objects(0)->size(), 1u);
  EXPECT_EQ(doc.text_objects(0)->front().id, old_id);
  change.discard(doc);
}

}  // namespace
}  // namespace onpdf::edit

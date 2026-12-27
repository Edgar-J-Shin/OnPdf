// 주석 Command 7종: 실행 → 취소 → 재실행 (가짜 + PDFium), 다중 쪽 보상, "#index" id (#35)
#include "onpdf/edit/annotation_commands.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/edit/line_appearance.h"
#include "onpdf/edit/stamp_appearance.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf::edit {
namespace {

using engine::AnnotationKind;
using engine::AnnotationSpec;
using onpdf::test::FakeDocument;
using onpdf::test::testdata;

AnnotationSpec highlight(onpdf::Rect quad) {
  AnnotationSpec s;
  s.kind = AnnotationKind::kHighlight;
  s.quads = {quad};
  return s;
}

TEST(AddAnnotationsCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}, {612, 792}});
  AddAnnotationsCommand cmd({{0, highlight({10, 10, 100, 12})}, {1, highlight({10, 30, 100, 12})}});
  EXPECT_EQ(cmd.id(), "add_highlight");
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(change->pages, (std::vector<int>{0, 1}));
  EXPECT_FALSE(change->structural);
  EXPECT_EQ(doc.annotation_count(0), 1);
  EXPECT_EQ(doc.annotation_count(1), 1);
  const std::string id0 = cmd.items()[0].second.id;
  EXPECT_FALSE(id0.empty());
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 0);
  EXPECT_EQ(doc.annotation_count(1), 0);
  ASSERT_TRUE(cmd.execute(doc));  // 재실행: 같은 NM
  EXPECT_EQ(cmd.items()[0].second.id, id0);
  EXPECT_NE(doc.annotation(0, id0), nullptr);
}

TEST(AddAnnotationsCommand, FailureOnSecondPageCompensatesFirst) {
  FakeDocument doc({{612, 792}, {612, 792}});
  doc.fail_add_on_page = 1;
  AddAnnotationsCommand cmd({{0, highlight({10, 10, 100, 12})}, {1, highlight({10, 30, 100, 12})}});
  EXPECT_FALSE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation_count(0), 0) << "first page annotation must be rolled back";
  EXPECT_FALSE(cmd.undo(doc));  // 실행 전 undo
  AddAnnotationsCommand empty({});
  EXPECT_FALSE(empty.execute(doc));
}

TEST(RemoveAnnotationCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  note.contents = "메모";
  ASSERT_TRUE(doc.add_annotation(0, note));
  RemoveAnnotationCommand cmd(0, "#0");  // NM 없는 것처럼 index 로 지정
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(doc.annotation_count(0), 0);
  EXPECT_NE(cmd.annotation_id(), "#0");  // 스냅샷이 NM 을 부여했다
  ASSERT_TRUE(cmd.undo(doc));
  ASSERT_EQ(doc.annotation_count(0), 1);
  EXPECT_EQ(doc.annotation(0, cmd.annotation_id())->snap.contents, "메모");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation_count(0), 0);
  RemoveAnnotationCommand missing(0, "nope");
  EXPECT_FALSE(missing.execute(doc));
  EXPECT_FALSE(missing.undo(doc));
}

TEST(SetAnnotationColorCommand, UndoRestoresAppearance) {
  FakeDocument doc({{612, 792}});
  auto id = doc.add_annotation(0, highlight({10, 10, 100, 12}));
  ASSERT_TRUE(id);
  doc.fake_render(0);  // AP 생성
  ASSERT_TRUE(doc.annotation(0, *id)->has_ap);
  SetAnnotationColorCommand cmd(0, *id, {0, 255, 0, 255});
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_FALSE(doc.annotation(0, *id)->has_ap) << "AP 를 지우고 색을 쓴다";
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{0, 255, 0, 255}));
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{255, 255, 0, 255}))
      << "이전 색으로 (모양은 재생성)";
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{0, 255, 0, 255}));
}

TEST(SetAnnotationContentsCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  note.contents = "처음";
  auto id = doc.add_annotation(0, note);
  ASSERT_TRUE(id);
  SetAnnotationContentsCommand cmd(0, *id, "바뀜");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.contents, "바뀜");
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.contents, "처음");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.contents, "바뀜");
}

AnnotationSpec square(onpdf::Rect rect, double width = 2.0) {
  AnnotationSpec s;
  s.kind = AnnotationKind::kSquare;
  s.rect = rect;
  s.border_width = width;
  s.color = {255, 0, 0, 255};
  return s;
}

TEST(SetAnnotationBorderWidthCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  auto id = doc.add_annotation(0, square({10, 10, 100, 50}));
  ASSERT_TRUE(id);
  doc.fake_render(0);
  SetAnnotationBorderWidthCommand cmd(0, *id, 6.0);
  EXPECT_EQ(cmd.id(), "set_annotation_border_width");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_FALSE(doc.annotation(0, *id)->has_ap) << "AP 를 지우고 폭을 쓴다";
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 6.0f);
  EXPECT_FALSE(cmd.recreated());
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 2.0f);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 6.0f);
  // 폭이 없던 주석은 취소 때 PDF 기본 1pt
  auto plain = doc.add_annotation(0, square({10, 100, 100, 50}, 0.0));
  ASSERT_TRUE(plain);
  SetAnnotationBorderWidthCommand from_default(0, *plain, 3.0);
  ASSERT_TRUE(from_default.execute(doc));
  ASSERT_TRUE(from_default.undo(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, *plain)->snap.border_width, 1.0f);
  // 도형·펜이 아니면 거절, 문서 불변
  auto hl = doc.add_annotation(0, highlight({10, 200, 100, 12}));
  ASSERT_TRUE(hl);
  SetAnnotationBorderWidthCommand wrong_kind(0, *hl, 3.0);
  EXPECT_FALSE(wrong_kind.execute(doc));
  EXPECT_FALSE(doc.annotation(0, *hl)->snap.has_border);
  SetAnnotationBorderWidthCommand zero(0, *id, 0.0);
  EXPECT_FALSE(zero.execute(doc));
}

TEST(SetAnnotationBorderWidthCommand, BsAnnotationIsRecreatedOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec filled = square({10, 10, 100, 50});
  filled.interior = engine::Color{1, 2, 3, 255};
  filled.contents = "메모";
  auto id = doc.add_annotation(0, filled);
  ASSERT_TRUE(id);
  auto other =
      doc.add_annotation(0, highlight({10, 200, 100, 12}));  // 뒤에 있는 주석 — 순서 변화 관찰용
  ASSERT_TRUE(other);
  doc.set_bs(0, *id);
  SetAnnotationBorderWidthCommand cmd(0, *id, 4.0);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_TRUE(cmd.recreated());
  EXPECT_EQ(doc.annotation_count(0), 2);
  const auto* a = doc.annotation(0, *id);
  ASSERT_NE(a, nullptr) << "같은 NM 으로 다시 만들어진다";
  EXPECT_FALSE(a->snap.has_bs);
  EXPECT_TRUE(a->snap.has_border);
  EXPECT_FLOAT_EQ(a->snap.border_width, 4.0f);
  EXPECT_EQ(a->snap.contents, "메모");
  EXPECT_TRUE(a->snap.has_interior);
  EXPECT_EQ(a->snap.color, (engine::Color{255, 0, 0, 255}));
  ASSERT_TRUE(cmd.undo(doc));
  a = doc.annotation(0, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_FALSE(a->snap.has_border) << "원래 /BS 는 되살릴 수 없다 (한계) — 폭 없음";
  EXPECT_EQ(a->snap.contents, "메모");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 4.0f);
}

// 서식 붙여넣기 (#319): 두께와 색(알파 포함)을 한 단계로, 취소도 한 번에
TEST(SetAnnotationStyleCommand, AppliesWidthAndColorAsOneStep) {
  FakeDocument doc({{612, 792}});
  auto id = doc.add_annotation(0, square({10, 10, 100, 50}, 2.0));
  ASSERT_TRUE(id);
  const engine::Color before = doc.annotation(0, *id)->snap.color;
  SetAnnotationStyleCommand cmd(0, *id, engine::Color{0, 0, 255, 255}, std::uint8_t{128}, 8.0);
  EXPECT_EQ(cmd.id(), "set_annotation_style");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{0, 0, 255, 128}));
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 8.0f);
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, before);
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 2.0f);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color.b, 255);
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 8.0f);
  // 색만 (마크업은 두께가 없다)
  auto mark = doc.add_annotation(0, highlight({10, 100, 100, 12}));
  ASSERT_TRUE(mark);
  SetAnnotationStyleCommand color_only(0, *mark, engine::Color{0, 255, 0, 64}, std::nullopt,
                                       std::nullopt);
  ASSERT_TRUE(color_only.execute(doc));
  EXPECT_EQ(doc.annotation(0, *mark)->snap.color, (engine::Color{0, 255, 0, 64}));
  // 색을 모르는 원본: 불투명도만 (RGB 는 그대로)
  SetAnnotationStyleCommand alpha_only(0, *mark, std::nullopt, std::uint8_t{200}, std::nullopt);
  ASSERT_TRUE(alpha_only.execute(doc));
  EXPECT_EQ(doc.annotation(0, *mark)->snap.color, (engine::Color{0, 255, 0, 200}));
  ASSERT_TRUE(alpha_only.undo(doc));
  EXPECT_EQ(doc.annotation(0, *mark)->snap.color.a, 64);
  SetAnnotationStyleCommand nothing(0, *mark, std::nullopt, std::nullopt, std::nullopt);
  EXPECT_FALSE(nothing.execute(doc));
}

TEST(SetAnnotationOpacityCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  auto id = doc.add_annotation(0, highlight({10, 10, 100, 12}));
  ASSERT_TRUE(id);
  doc.fake_render(0);
  SetAnnotationOpacityCommand cmd(0, *id, 128);
  EXPECT_EQ(cmd.id(), "set_annotation_opacity");
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_FALSE(doc.annotation(0, *id)->has_ap);
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{255, 255, 0, 128}))
      << "RGB 는 그대로, 알파만";
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color, (engine::Color{255, 255, 0, 255}));
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.annotation(0, *id)->snap.color.a, 128);
}

TEST(ShapeCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AddAnnotationsCommand add({{0, square({100, 100, 150, 80}, 2.0)}});
  EXPECT_EQ(add.id(), "add_square");
  ASSERT_TRUE(add.execute(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  const std::string id = (*doc->annotations(0))[0].id;
  ASSERT_TRUE(add.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(add.execute(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_EQ((*doc->annotations(0))[0].id, id) << "재실행은 같은 NM";
  engine::RenderOptions render;
  render.scale = 0.5f;
  ASSERT_TRUE(doc->render_page(0, render));  // AP 생성
  // 두께
  SetAnnotationBorderWidthCommand width(0, id, 6.0);
  ASSERT_TRUE(width.execute(*doc));
  EXPECT_FLOAT_EQ((*doc->annotations(0))[0].border_width, 6.0f);
  ASSERT_TRUE(width.undo(*doc));
  EXPECT_FLOAT_EQ((*doc->annotations(0))[0].border_width, 2.0f);
  ASSERT_TRUE(width.execute(*doc));
  EXPECT_FLOAT_EQ((*doc->annotations(0))[0].border_width, 6.0f);
  // 불투명도
  ASSERT_TRUE(doc->render_page(0, render));
  SetAnnotationOpacityCommand opacity(0, id, 64);
  ASSERT_TRUE(opacity.execute(*doc));
  EXPECT_NEAR((*doc->annotations(0))[0].opacity, 64.0 / 255.0, 0.01);
  EXPECT_EQ(doc->snapshot_annotation(0, id)->color, (engine::Color{255, 0, 0, 64}));
  ASSERT_TRUE(opacity.undo(*doc));
  EXPECT_NEAR((*doc->annotations(0))[0].opacity, 1.0, 0.01);
  ASSERT_TRUE(opacity.execute(*doc));
  EXPECT_NEAR((*doc->annotations(0))[0].opacity, 64.0 / 255.0, 0.01);
  // 다른 프로그램의 /BS 사각형(annotations.pdf): 삭제·재생성 경로
  auto other = engine::PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(other);
  ASSERT_EQ(other->annotations(0)->size(), 6u);
  auto before = other->snapshot_annotation(0, "#1");
  ASSERT_TRUE(before);
  ASSERT_TRUE(before->has_bs);
  SetAnnotationBorderWidthCommand bs(0, before->id, 4.0);
  ASSERT_TRUE(bs.execute(*other));
  EXPECT_TRUE(bs.recreated());
  auto list = other->annotations(0);
  ASSERT_EQ(list->size(), 6u);
  const engine::AnnotationInfo* back = nullptr;
  for (const auto& a : *list)
    if (a.id == before->id) back = &a;
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(back->kind, AnnotationKind::kSquare);
  EXPECT_FALSE(back->has_bs);
  EXPECT_FLOAT_EQ(back->border_width, 4.0f);
  EXPECT_NEAR(back->opacity, 0.8, 0.001);
  auto after = other->snapshot_annotation(0, before->id);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->interior, before->interior);
  EXPECT_EQ(after->color, before->color);
  ASSERT_TRUE(bs.undo(*other));
  EXPECT_EQ(other->annotations(0)->size(), 6u);
  {
    // 취소 뒤: 같은 NM 으로 존재, 색·채움·내용 보존 (원래 /BS /W 3 은 복원 불가 — 폭 없음)
    auto undone = other->snapshot_annotation(0, before->id);
    ASSERT_TRUE(undone) << undone.error().message;
    EXPECT_EQ(undone->kind, AnnotationKind::kSquare);
    EXPECT_EQ(undone->color, before->color);
    EXPECT_EQ(undone->interior, before->interior);
    EXPECT_EQ(undone->contents, before->contents);
    EXPECT_FALSE(undone->has_bs);
    EXPECT_FALSE(undone->has_border);
  }
  ASSERT_TRUE(bs.execute(*other));
  EXPECT_EQ(other->annotations(0)->size(), 6u);
}

// 마크업 불투명도: 검정 하이라이트 /CA 50% → PDFium 이 만든 AP 로 글자 영역에 흰 배경이 비친다
TEST(SetAnnotationOpacityCommand, MarkupOpacityAffectsRenderOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  AnnotationSpec hl;
  hl.kind = AnnotationKind::kHighlight;
  hl.quads = text->selection_rects({0, std::min(8, text->char_count())});
  hl.color = {0, 0, 0, 255};  // 100% 면 글자가 완전히 덮인다
  auto id = doc->add_annotation(0, hl);
  ASSERT_TRUE(id);
  const Rect box = hl.quads.front();
  auto light_pixels = [&] {
    engine::RenderOptions o;
    o.scale = 1.0f;
    auto bmp = doc->render_page(0, o);
    if (!bmp) return -1;
    int light = 0;
    for (int y = static_cast<int>(box.y); y < static_cast<int>(box.bottom()); ++y) {
      for (int x = static_cast<int>(box.x); x < static_cast<int>(box.right()); ++x) {
        const auto* p = bmp->pixels.data() +
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(bmp->stride) +
                        static_cast<std::size_t>(x) * 4;
        if (p[0] > 100) ++light;
      }
    }
    return light;
  };
  const int opaque = light_pixels();
  ASSERT_GE(opaque, 0);
  SetAnnotationOpacityCommand half(0, *id, 128);
  ASSERT_TRUE(half.execute(*doc));
  EXPECT_GT(light_pixels(), opaque);
  ASSERT_TRUE(half.undo(*doc));
  EXPECT_EQ(light_pixels(), opaque);
}

TEST(SetAnnotationBorderWidthCommand, RestoreFailureIsCompensatedOnFake) {
  FakeDocument doc({{612, 792}});
  auto id = doc.add_annotation(0, square({10, 10, 100, 50}));
  ASSERT_TRUE(id);
  doc.set_bs(0, *id);
  doc.fail_restores = 1;  // remove 는 성공, restore 는 실패 → 보상으로 원래 스냅샷 복원
  SetAnnotationBorderWidthCommand cmd(0, *id, 4.0);
  EXPECT_FALSE(cmd.execute(doc));
  ASSERT_NE(doc.annotation(0, *id), nullptr) << "주석이 사라지지 않는다";
  EXPECT_TRUE(doc.annotation(0, *id)->snap.has_bs);
  EXPECT_FALSE(doc.annotation(0, *id)->snap.has_border);
  // 취소 중 실패도 보상 (실행 뒤 상태로라도 남긴다)
  ASSERT_TRUE(cmd.execute(doc));
  doc.fail_restores = 1;
  EXPECT_FALSE(cmd.undo(doc));
  ASSERT_NE(doc.annotation(0, *id), nullptr);
  EXPECT_FLOAT_EQ(doc.annotation(0, *id)->snap.border_width, 4.0f);
}

// CLAUDE.md: 실제 PDFium 에서도 실행 → 취소 → 재실행
TEST(AnnotationCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_EQ(doc->annotations(0)->size(), 6u);
  // 추가
  AddAnnotationsCommand add(
      {{0, highlight({72, 100, 200, 14})}, {1, highlight({72, 100, 200, 14})}});
  ASSERT_TRUE(add.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 7u);
  EXPECT_EQ(doc->annotations(1)->size(), 1u);
  ASSERT_TRUE(add.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 6u);
  EXPECT_EQ(doc->annotations(1)->size(), 0u);
  ASSERT_TRUE(add.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 7u);
  // 기존 Square 삭제 (index id) → 취소 → 재실행
  RemoveAnnotationCommand remove(0, "#1");
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 6u);
  ASSERT_TRUE(remove.undo(*doc));
  auto list = doc->annotations(0);
  ASSERT_EQ(list->size(), 7u);
  bool square_back = false;
  for (const auto& a : *list)
    square_back =
        square_back || (a.kind == AnnotationKind::kSquare && a.id == remove.annotation_id());
  EXPECT_TRUE(square_back);
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 6u);
  // 기존 하이라이트(AP 있음) 색 변경 → 취소하면 AP 그대로
  auto before = doc->snapshot_annotation(0, "#0");
  ASSERT_TRUE(before);
  SetAnnotationColorCommand color(0, before->id, {0, 255, 0, 255});
  ASSERT_TRUE(color.execute(*doc));
  auto mid = doc->snapshot_annotation(0, before->id);
  EXPECT_EQ(mid->color, (engine::Color{0, 255, 0, 255}));
  ASSERT_TRUE(color.undo(*doc));
  EXPECT_EQ(doc->snapshot_annotation(0, before->id)->color, before->color);
  ASSERT_TRUE(color.execute(*doc));
  // 메모 내용
  SetAnnotationContentsCommand contents(0, "#2", "새 내용");
  ASSERT_TRUE(contents.execute(*doc));
  ASSERT_TRUE(contents.undo(*doc));
  ASSERT_TRUE(contents.execute(*doc));
  bool found = false;
  for (const auto& a : *doc->annotations(0)) found = found || a.contents == "새 내용";
  EXPECT_TRUE(found);
}

// 이동 (#217): 실행 → 취소 → 재실행, "#index" 는 첫 실행에서 NM 으로 바뀐다
TEST(MoveAnnotationCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec sq;
  sq.kind = AnnotationKind::kSquare;
  sq.rect = {100, 100, 50, 40};
  ASSERT_TRUE(doc.add_annotation(0, sq));
  MoveAnnotationCommand cmd(0, "#0", {20, -10});
  EXPECT_EQ(cmd.id(), "move_annotation");
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(change->pages, std::vector<int>{0});
  EXPECT_FALSE(change->structural);
  const std::string id = cmd.annotation_id();
  ASSERT_NE(id, "#0");
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 120);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.y, 90);
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 100);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.y, 100);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 120);
  EXPECT_EQ(cmd.annotation_id(), id);
  // 마크업은 옮기지 않는다
  ASSERT_TRUE(doc.add_annotation(0, highlight({10, 10, 100, 12})));
  MoveAnnotationCommand markup(0, "#1", {5, 5});
  auto refused = markup.execute(doc);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
}

// 화살표 연타는 같은 주석이면 한 단계, 끌기·다른 주석은 합치지 않는다
TEST(MoveAnnotationCommand, KeyboardNudgesMerge) {
  MoveAnnotationCommand a(0, "onpdf-1", {1, 0}, true);
  MoveAnnotationCommand b(0, "onpdf-1", {0, 10}, true);
  MoveAnnotationCommand other(0, "onpdf-2", {1, 0}, true);
  MoveAnnotationCommand drag(0, "onpdf-1", {5, 5});
  EXPECT_TRUE(a.merge_with(b));
  EXPECT_DOUBLE_EQ(a.delta().x, 1);
  EXPECT_DOUBLE_EQ(a.delta().y, 10);
  EXPECT_FALSE(a.merge_with(other));
  EXPECT_FALSE(a.merge_with(drag));
  EXPECT_FALSE(drag.merge_with(a));
}

// 실제 PDFium: 펜 획 좌표가 정확히 돌아오고, 여러 번 옮겨도 /Rect 가 흐르지 않는다
TEST(MoveAnnotationCommand, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AnnotationSpec ink;
  ink.kind = AnnotationKind::kInk;
  ink.ink = {{{100, 400}, {150, 380}, {200, 400}}, {{120, 420}, {180, 420}}};
  ink.rect = {98, 378, 104, 44};
  ink.border_width = 3;
  auto id = doc->add_annotation(0, ink);
  ASSERT_TRUE(id);
  const auto ink_points = [&] {
    auto snap = doc->snapshot_annotation(0, *id);
    EXPECT_TRUE(snap);
    return snap ? snap->ink : std::vector<std::vector<Point>>{};
  };
  const auto rect_of = [&] {
    for (const auto& a : *doc->annotations(0))
      if (a.id == *id) return a.rect;
    return Rect{};
  };
  ASSERT_TRUE(doc->move_annotation(0, *id, {0, 0}));  // 모양을 한 번 만들어 /Rect 를 고정
  const auto ink0 = ink_points();
  const Rect rect0 = rect_of();
  MoveAnnotationCommand cmd(0, *id, {40, -60});
  ASSERT_TRUE(cmd.execute(*doc));
  const auto ink1 = ink_points();
  ASSERT_EQ(ink1.size(), 2u);
  EXPECT_NEAR(ink1[0][0].x, ink0[0][0].x + 40, 0.01);
  EXPECT_NEAR(ink1[0][0].y, ink0[0][0].y + 60, 0.01) << "쪽 포인트 -60 = 사용자 +60";
  EXPECT_NEAR(rect_of().x, rect0.x + 40, 0.01);
  for (int round = 0; round < 3; ++round) {
    ASSERT_TRUE(cmd.undo(*doc));
    ASSERT_TRUE(cmd.execute(*doc));
  }
  ASSERT_TRUE(cmd.undo(*doc));
  const auto back = ink_points();
  ASSERT_EQ(back.size(), ink0.size());
  for (std::size_t s = 0; s < back.size(); ++s)
    for (std::size_t k = 0; k < back[s].size(); ++k) {
      EXPECT_NEAR(back[s][k].x, ink0[s][k].x, 0.01);
      EXPECT_NEAR(back[s][k].y, ink0[s][k].y, 0.01);
    }
  const Rect r = rect_of();
  EXPECT_NEAR(r.x, rect0.x, 0.01);
  EXPECT_NEAR(r.y, rect0.y, 0.01);
  EXPECT_NEAR(r.w, rect0.w, 0.01);
  EXPECT_NEAR(r.h, rect0.h, 0.01);
}

// ---------------------------------------------------------------- 답글·검토 상태 (#389)

TEST(AddReplyCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  note.contents = "메모";
  ASSERT_TRUE(doc.add_annotation(0, note));
  AddReplyCommand cmd(0, "#0", "답글", "나");  // NM 없는 부모
  EXPECT_EQ(cmd.id(), "add_reply");
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(change->pages, std::vector<int>{0});
  EXPECT_FALSE(change->structural);
  EXPECT_EQ(doc.annotation_count(0), 2);
  EXPECT_NE(cmd.parent_id(), "#0") << "부모가 NM 을 받았다";
  const std::string reply_id = cmd.reply_id();
  EXPECT_FALSE(reply_id.empty());
  const auto* reply = doc.annotation(0, reply_id);
  ASSERT_NE(reply, nullptr);
  EXPECT_EQ(reply->snap.in_reply_to, cmd.parent_id());
  EXPECT_EQ(reply->snap.contents, "답글");
  EXPECT_EQ(reply->snap.author, "나");
  EXPECT_EQ(reply->snap.flags, engine::kReplyFlags);
  EXPECT_TRUE(reply->has_ap) << "빈 AP";
  EXPECT_EQ(doc.reply_links().at(reply_id), cmd.parent_id());
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 1);
  EXPECT_TRUE(doc.reply_links().empty());
  ASSERT_TRUE(cmd.execute(doc));  // 다시 실행: 같은 NM
  EXPECT_EQ(cmd.reply_id(), reply_id);
  EXPECT_NE(doc.annotation(0, reply_id), nullptr);
  AddReplyCommand empty(0, "#0", "", "나");
  EXPECT_FALSE(empty.execute(doc));
  AddReplyCommand missing(0, "nope", "답글", "나");
  EXPECT_FALSE(missing.execute(doc));
}

TEST(SetReviewStateCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  ASSERT_TRUE(doc.add_annotation(0, note));
  SetReviewStateCommand cmd(0, "#0", engine::ReviewState::kAccepted, "검토자");
  EXPECT_EQ(cmd.id(), "set_review_state");
  EXPECT_EQ(cmd.state(), engine::ReviewState::kAccepted);
  ASSERT_TRUE(cmd.execute(doc));
  const auto* state = doc.annotation(0, cmd.reply_id());
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->snap.state, "Accepted");
  EXPECT_EQ(state->snap.state_model, "Review");
  EXPECT_EQ(state->snap.contents, "Accepted set by 검토자");
  EXPECT_EQ(state->snap.in_reply_to, cmd.parent_id());
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 1);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_NE(doc.annotation(0, cmd.reply_id()), nullptr);
  SetReviewStateCommand anonymous(0, cmd.parent_id(), engine::ReviewState::kRejected, "");
  ASSERT_TRUE(anonymous.execute(doc));
  EXPECT_EQ(doc.annotation(0, anonymous.reply_id())->snap.contents, "Rejected");
}

TEST(RemoveAnnotationCommand, ParentUndoRestoresRepliesOnFake) {
  FakeDocument doc({{612, 792}});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  ASSERT_TRUE(doc.add_annotation(0, note));
  AddReplyCommand reply(0, "#0", "답글", "나");
  ASSERT_TRUE(reply.execute(doc));
  AddReplyCommand nested(0, reply.reply_id(), "답글의 답글", "너");
  ASSERT_TRUE(nested.execute(doc));
  ASSERT_EQ(doc.annotation_count(0), 3);
  RemoveAnnotationCommand remove(0, reply.parent_id());
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_EQ(doc.annotation_count(0), 0) << "후손이 함께 지워진다";
  ASSERT_TRUE(remove.undo(doc));
  ASSERT_EQ(doc.annotation_count(0), 3);
  EXPECT_EQ(doc.annotation(0, reply.reply_id())->snap.in_reply_to, reply.parent_id());
  EXPECT_EQ(doc.annotation(0, nested.reply_id())->snap.in_reply_to, reply.reply_id());
}

TEST(AddReplyCommand, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  const std::size_t before = doc->annotations(0)->size();
  AddReplyCommand cmd(0, "#3", "새 답글", "나");  // NM 없는 메모
  ASSERT_TRUE(cmd.execute(*doc));
  EXPECT_EQ(cmd.parent_id().rfind("onpdf-", 0), 0u);
  EXPECT_EQ(doc->annotations(0)->size(), before + 1);
  SetReviewStateCommand state(0, cmd.parent_id(), engine::ReviewState::kCompleted, "나");
  ASSERT_TRUE(state.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), before + 2);
  ASSERT_TRUE(state.undo(*doc));
  ASSERT_TRUE(cmd.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), before);
  ASSERT_TRUE(cmd.execute(*doc));
  ASSERT_TRUE(state.execute(*doc));
  const auto list = *doc->annotations(0);
  bool found_reply = false, found_state = false;
  for (const auto& a : list) {
    if (a.id == cmd.reply_id()) {
      found_reply = true;
      EXPECT_EQ(a.in_reply_to, cmd.parent_id());
      EXPECT_EQ(a.contents, "새 답글");
    }
    if (a.id == state.reply_id()) {
      found_state = true;
      EXPECT_EQ(a.state, "Completed");
      EXPECT_EQ(a.state_model, "Review");
      EXPECT_EQ(a.contents, "Completed set by 나");
    }
  }
  EXPECT_TRUE(found_reply);
  EXPECT_TRUE(found_state);
  // 부모 삭제 취소가 답글·상태를 되살린다
  RemoveAnnotationCommand remove(0, cmd.parent_id());
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 3u)
      << "메모 + 픽스처 답글 3 + Popup + 새 답글 2 가 사라진다";
  ASSERT_TRUE(remove.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), before + 1) << "Popup 은 되살리지 않는다";
  const auto restored = *doc->annotations(0);
  bool nested_ok = false;
  for (const auto& a : restored)
    if (a.id == cmd.reply_id()) nested_ok = a.in_reply_to == cmd.parent_id();
  EXPECT_TRUE(nested_ok);
}


// ---------------------------------------------------------------- 텍스트 상자 (#390)

std::shared_ptr<const FontFace> box_font() {
  static const auto face = [] {
    auto loaded = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    EXPECT_TRUE(loaded);
    return loaded ? *loaded : nullptr;
  }();
  return face;
}

engine::FreeTextStyle box_style() {
  engine::FreeTextStyle s;
  s.text_color = {255, 0, 0, 255};
  s.font_size = 14.0;
  s.fill = engine::Color{255, 255, 0, 255};
  s.border_width = 2.0;
  return s;
}

AnnotationSpec freetext(onpdf::Rect rect, std::string text) {
  AnnotationSpec s;
  s.kind = AnnotationKind::kFreeText;
  s.rect = rect;
  s.contents = std::move(text);
  s.flags = engine::kAnnotFlagPrint;
  s.freetext = box_style();
  return s;
}

TEST(FreeTextCommands, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AddAnnotationsCommand no_face({{0, freetext({100, 100, 200, 60}, "Hello")}});
  EXPECT_FALSE(no_face.execute(doc)) << "글꼴 없이는 AP 를 못 만든다";
  EXPECT_EQ(doc.annotation_count(0), 0);
  AddAnnotationsCommand add({{0, freetext({100, 100, 200, 60}, "Hello")}}, box_font());
  EXPECT_EQ(add.id(), "add_freetext");
  ASSERT_TRUE(add.execute(doc));
  const std::string id = add.items()[0].second.id;
  const std::string appearance = doc.annotation(0, id)->snap.appearance;
  EXPECT_FALSE(appearance.empty());
  EXPECT_TRUE(doc.annotation(0, id)->has_ap);
  ASSERT_TRUE(add.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 0);
  ASSERT_TRUE(add.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, appearance) << "다시 실행은 같은 본문";

  // 글 바꾸기 → 취소는 글·AP 둘 다 원래대로 (빌더가 결정적이라 바이트가 같다)
  engine::FreeTextUpdate text_update;
  text_update.text = "Changed";
  SetFreeTextCommand set_text(0, id, text_update, box_font());
  EXPECT_EQ(set_text.id(), "set_freetext");
  ASSERT_TRUE(set_text.execute(doc));
  EXPECT_EQ(set_text.annotation_id(), id);
  EXPECT_EQ(doc.annotation(0, id)->snap.contents, "Changed");
  EXPECT_NE(doc.annotation(0, id)->snap.appearance, appearance);
  ASSERT_TRUE(set_text.undo(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.contents, "Hello");
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, appearance);
  ASSERT_TRUE(set_text.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.contents, "Changed");

  // 스타일 연타는 한 단계로 합쳐지고 취소는 처음 값으로
  engine::FreeTextUpdate bigger;
  bigger.style = box_style();
  bigger.style->font_size = 20.0;
  SetFreeTextCommand set_style(0, id, bigger, box_font());
  ASSERT_TRUE(set_style.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.freetext->font_size, 20.0);
  engine::FreeTextUpdate biggest = bigger;
  biggest.style->font_size = 24.0;
  SetFreeTextCommand next(0, id, biggest, box_font());
  ASSERT_TRUE(next.execute(doc));
  EXPECT_TRUE(set_style.merge_with(next));
  EXPECT_FALSE(set_style.merge_with(set_text)) << "글 변경과는 합치지 않는다";
  ASSERT_TRUE(set_style.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.freetext->font_size, 14.0);
  ASSERT_TRUE(set_style.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.freetext->font_size, 24.0);
  engine::FreeTextUpdate nothing;
  EXPECT_FALSE(SetFreeTextCommand(0, id, nothing, box_font()).execute(doc));

  // 크기
  ResizeAnnotationCommand resize(0, id, {100, 100, 80, 30}, box_font());
  EXPECT_EQ(resize.id(), "resize_annotation");
  ASSERT_TRUE(resize.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.w, 80.0);
  ASSERT_TRUE(resize.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.w, 200.0);
  ASSERT_TRUE(resize.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.w, 80.0);
  EXPECT_FALSE(ResizeAnnotationCommand(0, id, {0, 0, 0, 0}, box_font()).execute(doc));

  // 이동: 글꼴이 있어야 AP 를 다시 만든다
  EXPECT_FALSE(MoveAnnotationCommand(0, id, {5, 5}).execute(doc));
  MoveAnnotationCommand move(0, id, {5, 7}, false, box_font());
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 105.0);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.y, 107.0);
  EXPECT_TRUE(doc.annotation(0, id)->has_ap);
  ASSERT_TRUE(move.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 100.0);
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->rect.x, 105.0);
  // 다른 종류의 이동은 글꼴과 무관
  auto note_id = doc.add_annotation(0, [] {
    AnnotationSpec n;
    n.kind = AnnotationKind::kText;
    n.rect = {10, 10, 20, 20};
    return n;
  }());
  ASSERT_TRUE(note_id);
  EXPECT_TRUE(MoveAnnotationCommand(0, *note_id, {5, 5}, false, box_font()).execute(doc));
  EXPECT_FALSE(ResizeAnnotationCommand(0, *note_id, {0, 0, 10, 10}, box_font()).execute(doc));
}

TEST(FreeTextCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AddAnnotationsCommand add({{0, freetext({100, 100, 200, 60}, "Hello box")}}, box_font());
  ASSERT_TRUE(add.execute(*doc));
  const std::string id = add.items()[0].second.id;
  ASSERT_TRUE(add.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(add.execute(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_EQ((*doc->annotations(0))[0].id, id);
  auto before = doc->freetext_info(0, id);
  ASSERT_TRUE(before);
  engine::FreeTextUpdate update;
  update.text = "파랑 글";
  update.style = box_style();
  update.style->text_color = {0, 0, 255, 255};
  update.style->fill.reset();  // 채움 끄기 → 엔진이 같은 NM 으로 다시 만든다
  SetFreeTextCommand set(0, id, update, box_font());
  ASSERT_TRUE(set.execute(*doc));
  auto after = doc->freetext_info(0, id);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->text, "파랑 글");
  EXPECT_EQ(after->info.text_color, (engine::Color{0, 0, 255, 255}));
  EXPECT_FALSE(after->info.fill.has_value());
  for (int round = 0; round < 2; ++round) {
    ASSERT_TRUE(set.undo(*doc));
    auto undone = doc->freetext_info(0, id);
    ASSERT_TRUE(undone);
    EXPECT_EQ(undone->text, before->text);
    EXPECT_EQ(static_cast<const engine::FreeTextStyle&>(undone->info),
              static_cast<const engine::FreeTextStyle&>(before->info));
    EXPECT_NEAR(undone->rect.x, before->rect.x, 0.01);
    ASSERT_TRUE(set.execute(*doc));
  }
  ResizeAnnotationCommand resize(0, id, {100, 100, 120, 40}, box_font());
  ASSERT_TRUE(resize.execute(*doc));
  EXPECT_NEAR(doc->freetext_info(0, id)->rect.w, 120, 0.01);
  ASSERT_TRUE(resize.undo(*doc));
  EXPECT_NEAR(doc->freetext_info(0, id)->rect.w, 200, 0.01);
  ASSERT_TRUE(resize.execute(*doc));
  MoveAnnotationCommand move(0, id, {30, -20}, false, box_font());
  ASSERT_TRUE(move.execute(*doc));
  EXPECT_NEAR(doc->freetext_info(0, id)->rect.x, 130, 0.01);
  EXPECT_NEAR(doc->freetext_info(0, id)->rect.y, 80, 0.01);
  ASSERT_TRUE(move.undo(*doc));
  EXPECT_NEAR(doc->freetext_info(0, id)->rect.x, 100, 0.01);
  // 다른 프로그램 상자: 말풍선은 수정 거절, 보통 상자는 수정된다
  auto other = engine::PdfiumDocument::open(testdata("annotation-freetext.pdf"));
  ASSERT_TRUE(other);
  engine::FreeTextUpdate text_only;
  text_only.text = "edited";
  SetFreeTextCommand callout(0, "ft-callout", text_only, box_font());
  auto refused = callout.execute(*other);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  SetFreeTextCommand plain(0, "ft-plain", text_only, box_font());
  ASSERT_TRUE(plain.execute(*other));
  EXPECT_EQ(other->freetext_info(0, "ft-plain")->text, "edited");
  EXPECT_EQ(other->freetext_info(0, "ft-plain")->info.fill, engine::Color({255, 255, 0, 255}))
      << "/C 는 그대로";
  ASSERT_TRUE(plain.undo(*other));
  EXPECT_EQ(other->freetext_info(0, "ft-plain")->text, "Plain text box");
}

// ---------------------------------------------------------------- 선·화살표 (#391)

engine::LineStyle arrow() {
  engine::LineStyle s;
  s.end = engine::LineEnding::kOpenArrow;
  return s;
}

AnnotationSpec line(std::vector<Point> points, engine::LineStyle style = arrow(),
                    engine::Color color = {255, 0, 0, 255}, double width = 2.0) {
  AnnotationSpec s;
  s.kind = points.size() > 2 ? AnnotationKind::kPolyLine : AnnotationKind::kLine;
  s.line_points = std::move(points);
  s.line_style = style;
  s.color = color;
  s.border_width = width;
  s.flags = engine::kAnnotFlagPrint;
  return s;
}

TEST(LineCommands, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  AddAnnotationsCommand add({{0, line({{100, 100}, {300, 150}})}});
  EXPECT_EQ(add.id(), "add_line");
  ASSERT_TRUE(add.execute(doc));
  const std::string id = add.items()[0].second.id;
  const auto* a = doc.annotation(0, id);
  ASSERT_NE(a, nullptr);
  const std::string appearance = a->snap.appearance;
  EXPECT_FALSE(appearance.empty()) << "Command 가 상자·본문을 채운다";
  EXPECT_EQ(a->rect.w, line_rect(std::vector<Point>{{100, 100}, {300, 150}}, 2.0, arrow()).w);
  ASSERT_TRUE(a->snap.line);
  EXPECT_EQ(a->snap.line->end, engine::LineEnding::kOpenArrow);
  ASSERT_TRUE(add.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 0);
  ASSERT_TRUE(add.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, appearance) << "다시 실행은 같은 본문";
  AddAnnotationsCommand one_point({{0, line({{1, 1}})}});
  EXPECT_FALSE(one_point.execute(doc));
  AddAnnotationsCommand poly({{0, line({{10, 10}, {20, 30}, {30, 10}})}});
  EXPECT_EQ(poly.id(), "add_polyline");
  ASSERT_TRUE(poly.execute(doc));

  // 끝점: id set_line_endpoints, 연타 병합, 취소는 처음 점으로
  engine::LineUpdate p1;
  p1.points = std::vector<Point>{{100, 100}, {320, 170}};
  SetLineCommand endpoints(0, id, p1);
  EXPECT_EQ(endpoints.id(), "set_line_endpoints");
  ASSERT_TRUE(endpoints.execute(doc));
  EXPECT_EQ(endpoints.annotation_id(), id);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[1].x, 320);
  EXPECT_NE(doc.annotation(0, id)->snap.appearance, appearance);
  engine::LineUpdate p2;
  p2.points = std::vector<Point>{{100, 100}, {340, 190}};
  SetLineCommand next(0, id, p2);
  ASSERT_TRUE(next.execute(doc));
  EXPECT_TRUE(endpoints.merge_with(next));
  ASSERT_TRUE(endpoints.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[1].x, 300);
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, appearance) << "빌더가 결정적";
  ASSERT_TRUE(endpoints.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[1].x, 340);
  engine::LineUpdate wrong_count;
  wrong_count.points = std::vector<Point>{{1, 1}, {2, 2}, {3, 3}};
  EXPECT_FALSE(SetLineCommand(0, id, wrong_count).execute(doc)) << "점 수가 다르다";

  // 스타일·색·굵기: id set_line_style, 끝점 Command 와 섞이지 않는다
  engine::LineUpdate restyle;
  restyle.style = arrow();
  restyle.style->start = engine::LineEnding::kCircle;
  restyle.style->dash = {4, 2};
  restyle.color = engine::Color{0, 0, 255, 128};
  restyle.border_width = 4.0;
  SetLineCommand style(0, id, restyle);
  EXPECT_EQ(style.id(), "set_line_style");
  ASSERT_TRUE(style.execute(doc));
  EXPECT_FALSE(endpoints.merge_with(style));
  EXPECT_FALSE(style.merge_with(endpoints));
  {
    const auto* b = doc.annotation(0, id);
    EXPECT_EQ(b->snap.line->start, engine::LineEnding::kCircle);
    EXPECT_EQ(b->snap.color, (engine::Color{0, 0, 255, 128}));
    EXPECT_FLOAT_EQ(b->snap.border_width, 4.0f);
  }
  ASSERT_TRUE(style.undo(doc));
  {
    const auto* b = doc.annotation(0, id);
    EXPECT_EQ(b->snap.line->start, engine::LineEnding::kNone);
    EXPECT_EQ(b->snap.color, (engine::Color{255, 0, 0, 255}));
    EXPECT_FLOAT_EQ(b->snap.border_width, 2.0f);
    EXPECT_DOUBLE_EQ(b->snap.line->points[1].x, 340) << "끝점은 그대로";
  }
  ASSERT_TRUE(style.execute(doc));
  engine::LineUpdate nothing;
  EXPECT_FALSE(SetLineCommand(0, id, nothing).execute(doc));
  engine::LineUpdate zero;
  zero.border_width = 0.0;
  EXPECT_FALSE(SetLineCommand(0, id, zero).execute(doc));

  // 서식 붙여넣기는 선이면 SetLineCommand 하나로
  SetAnnotationStyleCommand paste(0, id, engine::Color{0, 128, 0, 255}, std::nullopt, 1.0);
  ASSERT_TRUE(paste.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.color, (engine::Color{0, 128, 0, 255}));
  EXPECT_FLOAT_EQ(doc.annotation(0, id)->snap.border_width, 1.0f);
  ASSERT_TRUE(paste.undo(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.color, (engine::Color{0, 0, 255, 128}));
  EXPECT_FLOAT_EQ(doc.annotation(0, id)->snap.border_width, 4.0f);
  // 옛 색·굵기 Command 는 선에 실패한다 (앱은 쓰지 않는다)
  EXPECT_FALSE(SetAnnotationColorCommand(0, id, {1, 2, 3, 255}).execute(doc));
  EXPECT_FALSE(SetAnnotationBorderWidthCommand(0, id, 3.0).execute(doc));

  // 이동: 점 전체 Δ (set_line 경로), 취소는 반대, 키보드 연타 병합
  MoveAnnotationCommand move(0, id, {10, -20}, true);
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[0].x, 110);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[1].y, 170);
  MoveAnnotationCommand more(0, id, {5, 0}, true);
  ASSERT_TRUE(more.execute(doc));
  EXPECT_TRUE(move.merge_with(more));
  ASSERT_TRUE(move.undo(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[0].x, 100);
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[1].y, 190);
  ASSERT_TRUE(move.execute(doc));
  EXPECT_DOUBLE_EQ(doc.annotation(0, id)->snap.line->points[0].x, 115);

  // 삭제: 스냅샷에 본문·상자를 채워 복원
  RemoveAnnotationCommand remove(0, id);
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_EQ(doc.annotation(0, id), nullptr);
  ASSERT_TRUE(remove.undo(doc));
  {
    const auto* b = doc.annotation(0, id);
    ASSERT_NE(b, nullptr);
    EXPECT_FALSE(b->snap.appearance.empty());
    EXPECT_TRUE(b->has_ap);
    EXPECT_DOUBLE_EQ(b->snap.line->points[0].x, 115);
    EXPECT_EQ(b->snap.line->start, engine::LineEnding::kCircle);
  }
  ASSERT_TRUE(remove.execute(doc));
  ASSERT_TRUE(remove.undo(doc));
}

TEST(LineCommands, ForeignLinesOnFake) {
  FakeDocument doc({{612, 792}});
  engine::LineStyle closed;
  closed.end = engine::LineEnding::kClosedArrow;
  const std::string plain = doc.add_foreign_line(0, {{72, 142}, {300, 92}}, closed, {255, 0, 0, 255}, 3.0);
  const std::string leader = doc.add_foreign_line(0, {{72, 242}, {300, 242}}, {}, {0, 0, 0, 255}, 1.0, true);
  // 다른 프로그램 선 삭제 → 복원: AP 가 없던 스냅샷에 빌더 본문을 채운다
  RemoveAnnotationCommand remove(0, plain);
  ASSERT_TRUE(remove.execute(doc));
  ASSERT_TRUE(remove.undo(doc));
  {
    const auto* b = doc.annotation(0, plain);
    ASSERT_NE(b, nullptr);
    EXPECT_FALSE(b->snap.appearance.empty());
    EXPECT_TRUE(b->line_ours);
    EXPECT_EQ(b->snap.line->end, engine::LineEnding::kClosedArrow);
    EXPECT_FLOAT_EQ(b->snap.border_width, 3.0f);
  }
  // 치수선: 끝점·이동 거절(kUnsupported), 삭제·복원은 된다
  engine::LineUpdate p;
  p.points = std::vector<Point>{{72, 242}, {300, 262}};
  auto refused = SetLineCommand(0, leader, p).execute(doc);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  auto move_refused = MoveAnnotationCommand(0, leader, {0, 10}).execute(doc);
  ASSERT_FALSE(move_refused);
  EXPECT_EQ(move_refused.error().code, ErrorCode::kUnsupported);
  RemoveAnnotationCommand remove_leader(0, leader);
  ASSERT_TRUE(remove_leader.execute(doc));
  ASSERT_TRUE(remove_leader.undo(doc));
  EXPECT_TRUE(doc.annotation(0, leader)->snap.line->has_leader);
}

// 폭 0 으로 읽히는 다른 프로그램 선(/BS /W 0·/Border [0 0 0]): 옮기기·서식 변경·그 취소가 모두
// 된다 — Command 가 폭을 1 로 정규화해 엔진(양수만)에 넘긴다 (리뷰 W2)
TEST(LineCommands, ZeroWidthForeignLineMovesAndUndoes) {
  FakeDocument doc({{612, 792}});
  const std::string id = doc.add_foreign_line(0, {{72, 142}, {300, 92}}, {}, {0, 0, 0, 255}, 0.0);
  MoveAnnotationCommand move(0, id, {10, 0});
  ASSERT_TRUE(move.execute(doc));
  {
    const auto* a = doc.annotation(0, id);
    ASSERT_NE(a, nullptr);
    EXPECT_NEAR(a->snap.line->points[0].x, 82.0, 1e-9);
    EXPECT_FLOAT_EQ(a->snap.border_width, 1.0f) << "그린 폭과 같은 1";
  }
  ASSERT_TRUE(move.undo(doc));
  EXPECT_NEAR(doc.annotation(0, id)->snap.line->points[0].x, 72.0, 1e-9);
  engine::LineUpdate thicker;
  thicker.border_width = 2.0;
  SetLineCommand style(0, id, thicker);
  ASSERT_TRUE(style.execute(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, id)->snap.border_width, 2.0f);
  ASSERT_TRUE(style.undo(doc)) << "이전 폭 0 을 되돌리는 set_line 이 거절되면 이력이 비워진다";
  EXPECT_FLOAT_EQ(doc.annotation(0, id)->snap.border_width, 1.0f);
  ASSERT_TRUE(style.execute(doc));
  EXPECT_FLOAT_EQ(doc.annotation(0, id)->snap.border_width, 2.0f);
}

TEST(LineCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AddAnnotationsCommand add({{0, line({{100, 100}, {300, 150}})}});
  ASSERT_TRUE(add.execute(*doc));
  const std::string id = add.items()[0].second.id;
  ASSERT_TRUE(add.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(add.execute(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_EQ((*doc->annotations(0))[0].kind, AnnotationKind::kLine);
  auto before = doc->line_info(0, id);
  ASSERT_TRUE(before);
  engine::LineUpdate restyle;
  restyle.points = std::vector<Point>{{100, 100}, {320, 200}};
  restyle.style = arrow();
  restyle.style->start = engine::LineEnding::kSquare;
  restyle.style->dash = {6, 3};
  restyle.color = engine::Color{0, 0, 255, 255};
  restyle.border_width = 3.0;
  SetLineCommand set(0, id, restyle);
  ASSERT_TRUE(set.execute(*doc));
  auto after = doc->line_info(0, id);
  ASSERT_TRUE(after);
  EXPECT_NEAR(after->info.points[1].y, 200, 0.01);
  EXPECT_EQ(after->info.start, engine::LineEnding::kSquare);
  EXPECT_EQ(after->color, (engine::Color{0, 0, 255, 255}));
  for (int round = 0; round < 2; ++round) {
    ASSERT_TRUE(set.undo(*doc));
    auto undone = doc->line_info(0, id);
    ASSERT_TRUE(undone);
    EXPECT_NEAR(undone->info.points[1].y, before->info.points[1].y, 0.01);
    EXPECT_EQ(static_cast<const engine::LineStyle&>(undone->info),
              static_cast<const engine::LineStyle&>(before->info));
    EXPECT_EQ(undone->color, before->color);
    EXPECT_DOUBLE_EQ(undone->border_width, before->border_width);
    ASSERT_TRUE(set.execute(*doc));
  }
  MoveAnnotationCommand move(0, id, {30, -20});
  ASSERT_TRUE(move.execute(*doc));
  EXPECT_NEAR(doc->line_info(0, id)->info.points[0].x, 130, 0.01);
  EXPECT_NEAR(doc->line_info(0, id)->info.points[0].y, 80, 0.01);
  ASSERT_TRUE(move.undo(*doc));
  EXPECT_NEAR(doc->line_info(0, id)->info.points[0].x, 100, 0.01);
  RemoveAnnotationCommand remove(0, id);
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(remove.undo(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_TRUE((*doc->annotations(0))[0].has_appearance);
  EXPECT_EQ(doc->line_info(0, id)->info.start, engine::LineEnding::kSquare);
  // 다른 프로그램 선: 치수선은 거절, 화살표는 끝점이 옮겨지고 삭제 복원이 된다
  auto other = engine::PdfiumDocument::open(testdata("annotation-lines.pdf"));
  ASSERT_TRUE(other);
  engine::LineUpdate p;
  p.points = std::vector<Point>{{72, 242}, {300, 262}};
  auto refused = SetLineCommand(0, "ln-leader", p).execute(*other);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  auto plain_before = other->line_info(0, "ln-plain");
  ASSERT_TRUE(plain_before);
  engine::LineUpdate q;
  q.points = plain_before->info.points;
  (*q.points)[1].y += 50;
  SetLineCommand plain(0, "ln-plain", q);
  ASSERT_TRUE(plain.execute(*other));
  EXPECT_NEAR(other->line_info(0, "ln-plain")->info.points[1].y, plain_before->info.points[1].y + 50, 0.01);
  ASSERT_TRUE(plain.undo(*other));
  EXPECT_NEAR(other->line_info(0, "ln-plain")->info.points[1].y, plain_before->info.points[1].y, 0.01);
  RemoveAnnotationCommand remove_foreign(0, "ln-dash");
  ASSERT_TRUE(remove_foreign.execute(*other));
  ASSERT_TRUE(remove_foreign.undo(*other));
  const auto list = *other->annotations(0);
  bool found = false;
  for (const auto& a : list) {
    if (a.id != "ln-dash") continue;
    found = true;
    EXPECT_TRUE(a.has_appearance);
    ASSERT_TRUE(a.line);
    EXPECT_EQ(a.line->dash, (std::vector<double>{6, 3}));
    EXPECT_EQ(a.line->start, engine::LineEnding::kCircle);
  }
  EXPECT_TRUE(found);
}

// ---------------------------------------------------------------- 도장 (#392)

engine::StampTextStyle stamp_style() {
  engine::StampTextStyle s;
  s.label = "APPROVED";
  s.subtitle = "reviewer";
  s.color = {0x2E, 0x7D, 0x32, 255};
  s.name = "Approved";
  return s;
}

// 텍스트 도장 스펙: rect 가운데에 회전 전 w×h (0 이면 rect 크기), 각도 — 상자·본문은 Command 가 채운다
AnnotationSpec text_stamp(onpdf::Rect rect, double angle = 0.0, double base_w = 0.0,
                          double base_h = 0.0, std::uint8_t opacity = 255) {
  AnnotationSpec s;
  s.kind = AnnotationKind::kStamp;
  s.rect = rect;
  s.stamp_text = stamp_style();
  s.stamp_angle = angle;
  s.stamp_base_width = base_w;
  s.stamp_base_height = base_h;
  s.color = stamp_style().color;
  s.color.a = opacity;
  s.flags = engine::kAnnotFlagPrint;
  s.contents = "APPROVED";
  return s;
}

std::shared_ptr<const engine::ImageSource> stamp_pixels() {
  engine::ImagePixels p;
  p.width = 8;
  p.height = 4;
  p.bgra.assign(8 * 4 * 4, 200);
  return std::make_shared<const engine::ImageSource>(std::move(p));
}

AnnotationSpec image_stamp(onpdf::Rect rect, double angle = 0.0) {
  AnnotationSpec s;
  s.kind = AnnotationKind::kStamp;
  s.rect = rect;
  s.stamp_image = stamp_pixels();
  s.stamp_image_px[0] = 8;
  s.stamp_image_px[1] = 4;
  s.stamp_angle = angle;
  s.color = {0, 0, 0, 255};
  s.flags = engine::kAnnotFlagPrint;
  return s;
}

TEST(StampCommands, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  // 추가: 회전 전 160×40 을 15° 로 — rect 는 가운데를 지키는 경계 상자로 바뀌고 본문이 생긴다
  AddAnnotationsCommand add({{0, text_stamp({220, 380, 160, 40}, 15, 160, 40, 200)}}, box_font());
  EXPECT_EQ(add.id(), "add_stamp");
  ASSERT_TRUE(add.execute(doc)) << add.execute(doc).error().message;
  const std::string id = add.items()[0].second.id;
  const auto* a = doc.annotation(0, id);
  ASSERT_NE(a, nullptr);
  ASSERT_TRUE(a->snap.stamp);
  EXPECT_TRUE(a->snap.stamp->ours);
  EXPECT_EQ(a->snap.stamp->kind, engine::StampKind::kText);
  EXPECT_NEAR(a->snap.stamp->angle, 15, 1e-9);
  EXPECT_EQ(a->snap.stamp->opacity, 200);
  EXPECT_FALSE(a->snap.appearance.empty()) << "Command 가 본문을 채운다";
  const std::string appearance = a->snap.appearance;
  const auto [bw, bh] = stamp_bounds(160, 40, 15);
  EXPECT_NEAR(a->rect.w, bw, 1e-9);
  EXPECT_NEAR(a->rect.x + a->rect.w / 2, 300, 1e-9) << "가운데 유지";
  EXPECT_NEAR(a->rect.y + a->rect.h / 2, 400, 1e-9);
  ASSERT_TRUE(add.undo(doc));
  EXPECT_EQ(doc.annotation_count(0), 0);
  ASSERT_TRUE(add.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, appearance) << "다시 실행은 같은 본문";
  EXPECT_NEAR(doc.annotation(0, id)->rect.w, bw, 1e-9);
  // 글꼴 없이 텍스트 도장은 실패, 글도 이미지도 없으면 실패, 크기 0 이면 rect 크기
  AddAnnotationsCommand no_font({{0, text_stamp({10, 10, 100, 40})}});
  EXPECT_FALSE(no_font.execute(doc));
  AnnotationSpec empty;
  empty.kind = AnnotationKind::kStamp;
  empty.rect = {10, 10, 100, 40};
  EXPECT_FALSE(AddAnnotationsCommand({{0, empty}}, box_font()).execute(doc));
  AddAnnotationsCommand plain({{0, text_stamp({10, 10, 100, 40})}}, box_font());
  ASSERT_TRUE(plain.execute(doc));
  EXPECT_NEAR(doc.annotation(0, plain.items()[0].second.id)->snap.stamp->base_width, 100, 1e-9);
  // 이미지 도장: 글꼴 불필요, 소스를 쥔다
  AddAnnotationsCommand image({{0, image_stamp({400, 100, 80, 40}, 30)}});
  ASSERT_TRUE(image.execute(doc));
  const std::string image_id = image.items()[0].second.id;
  ASSERT_TRUE(doc.annotation(0, image_id)->snap.stamp_image);
  EXPECT_EQ(doc.annotation(0, image_id)->snap.stamp->kind, engine::StampKind::kImage);

  // 회전: id rotate_stamp, 가운데 유지, 연타 병합, 취소는 처음 각도·상자로
  engine::StampUpdate r1;
  r1.angle = 30;
  SetStampCommand rotate(0, id, r1, box_font());
  EXPECT_EQ(rotate.id(), "rotate_stamp");
  EXPECT_TRUE(rotate.angle_only());
  ASSERT_TRUE(rotate.execute(doc));
  EXPECT_EQ(rotate.annotation_id(), id);
  {
    const auto* b = doc.annotation(0, id);
    EXPECT_NEAR(b->snap.stamp->angle, 30, 1e-9);
    EXPECT_NEAR(b->rect.w, stamp_bounds(160, 40, 30).first, 1e-9);
    EXPECT_NEAR(b->rect.x + b->rect.w / 2, 300, 1e-9);
    EXPECT_NE(b->snap.appearance, appearance);
  }
  engine::StampUpdate r2;
  r2.angle = 45;
  SetStampCommand more(0, id, r2, box_font());
  ASSERT_TRUE(more.execute(doc));
  EXPECT_TRUE(rotate.merge_with(more));
  ASSERT_TRUE(rotate.undo(doc));
  {
    const auto* b = doc.annotation(0, id);
    EXPECT_NEAR(b->snap.stamp->angle, 15, 1e-9);
    EXPECT_NEAR(b->rect.w, bw, 1e-9);
    EXPECT_EQ(b->snap.appearance, appearance) << "빌더가 결정적";
  }
  ASSERT_TRUE(rotate.execute(doc));
  EXPECT_NEAR(doc.annotation(0, id)->snap.stamp->angle, 45, 1e-9);

  // 불투명도·색: id set_stamp_style, 회전과 섞이지 않는다, 취소는 이전 값
  engine::StampUpdate style;
  style.opacity = 120;
  style.color = engine::Color{0xC6, 0x28, 0x28, 255};
  SetStampCommand restyle(0, id, style, box_font());
  EXPECT_EQ(restyle.id(), "set_stamp_style");
  ASSERT_TRUE(restyle.execute(doc));
  EXPECT_FALSE(rotate.merge_with(restyle));
  EXPECT_FALSE(restyle.merge_with(rotate));
  {
    const auto* b = doc.annotation(0, id);
    EXPECT_EQ(b->snap.stamp->opacity, 120);
    EXPECT_EQ(b->snap.stamp->text->color, (engine::Color{0xC6, 0x28, 0x28, 255}));
    EXPECT_NEAR(b->snap.stamp->angle, 45, 1e-9) << "각도는 그대로";
  }
  ASSERT_TRUE(restyle.undo(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->opacity, 200);
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->text->color, stamp_style().color);
  ASSERT_TRUE(restyle.execute(doc));
  engine::StampUpdate nothing;
  EXPECT_FALSE(SetStampCommand(0, id, nothing, box_font()).execute(doc));
  EXPECT_FALSE(SetStampCommand(0, id, r1).execute(doc)) << "텍스트 도장은 글꼴이 필요하다";
  engine::StampUpdate image_color;
  image_color.color = engine::Color{1, 2, 3, 255};
  EXPECT_FALSE(SetStampCommand(0, image_id, image_color).execute(doc)) << "이미지에 색은 없다";
  engine::StampUpdate image_turn;
  image_turn.angle = -30;
  SetStampCommand turn_image(0, image_id, image_turn);
  ASSERT_TRUE(turn_image.execute(doc)) << "이미지 회전은 글꼴 없이 (엔진 소스)";
  ASSERT_TRUE(turn_image.undo(doc));
  EXPECT_NEAR(doc.annotation(0, image_id)->snap.stamp->angle, 30, 1e-9);

  // 옛 불투명도·서식 Command 는 도장이면 SetStampCommand 로 위임
  SetAnnotationOpacityCommand opacity(0, id, 60, box_font());
  ASSERT_TRUE(opacity.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->opacity, 60);
  ASSERT_TRUE(opacity.undo(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->opacity, 120);
  SetAnnotationStyleCommand paste(0, id, engine::Color{0, 0, 255, 255}, 90, 3.0, box_font());
  ASSERT_TRUE(paste.execute(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->text->color, (engine::Color{0, 0, 255, 255}));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->opacity, 90);
  ASSERT_TRUE(paste.undo(doc));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->text->color, (engine::Color{0xC6, 0x28, 0x28, 255}));
  EXPECT_EQ(doc.annotation(0, id)->snap.stamp->opacity, 120);
  SetAnnotationStyleCommand image_paste(0, image_id, engine::Color{0, 0, 255, 255}, std::nullopt,
                                        3.0);
  ASSERT_TRUE(image_paste.execute(doc)) << "이미지 도장은 불투명도만 받는다";
  EXPECT_EQ(doc.annotation(0, image_id)->snap.stamp->opacity, 255);
  ASSERT_TRUE(image_paste.undo(doc));
  EXPECT_FALSE(SetAnnotationColorCommand(0, id, {1, 2, 3, 255}).execute(doc));
  EXPECT_FALSE(SetAnnotationBorderWidthCommand(0, id, 3.0).execute(doc));

  // 크기: 비율 고정 /Rect — 취소는 이전 상자, 어긋난 비율은 거절
  const onpdf::Rect before_rect = doc.annotation(0, id)->rect;
  ResizeAnnotationCommand resize(
      0, id, {before_rect.x, before_rect.y, before_rect.w * 1.5, before_rect.h * 1.5}, nullptr);
  ASSERT_TRUE(resize.execute(doc));
  EXPECT_NEAR(doc.annotation(0, id)->snap.stamp->base_width, 240, 1e-6);
  EXPECT_NEAR(doc.annotation(0, id)->rect.w, before_rect.w * 1.5, 1e-9);
  ASSERT_TRUE(resize.undo(doc));
  EXPECT_NEAR(doc.annotation(0, id)->snap.stamp->base_width, 160, 1e-6);
  EXPECT_NEAR(doc.annotation(0, id)->rect.w, before_rect.w, 1e-9);
  ASSERT_TRUE(resize.execute(doc));
  ASSERT_TRUE(resize.undo(doc));
  ResizeAnnotationCommand skew(
      0, id, {before_rect.x, before_rect.y, before_rect.w, before_rect.h * 2}, nullptr);
  EXPECT_FALSE(skew.execute(doc));

  // 이동: /Rect 만 — 본문 불변
  const std::string body_before_move = doc.annotation(0, id)->snap.appearance;
  MoveAnnotationCommand move(0, id, {10, -20});
  ASSERT_TRUE(move.execute(doc));
  EXPECT_NEAR(doc.annotation(0, id)->rect.x, before_rect.x + 10, 1e-9);
  EXPECT_EQ(doc.annotation(0, id)->snap.appearance, body_before_move);
  EXPECT_TRUE(doc.annotation(0, id)->has_ap);
  ASSERT_TRUE(move.undo(doc));
  EXPECT_NEAR(doc.annotation(0, id)->rect.x, before_rect.x, 1e-9);

  // 삭제: 우리 도장은 스냅샷으로 되살아난다 (토큰 없음)
  RemoveAnnotationCommand remove(0, id);
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_FALSE(remove.uses_state_token());
  EXPECT_EQ(doc.annotation(0, id), nullptr);
  ASSERT_TRUE(remove.undo(doc));
  {
    const auto* b = doc.annotation(0, id);
    ASSERT_NE(b, nullptr);
    ASSERT_TRUE(b->snap.stamp);
    EXPECT_EQ(b->snap.stamp->opacity, 120);
    EXPECT_NEAR(b->snap.stamp->angle, 45, 1e-9);
    EXPECT_FALSE(b->snap.appearance.empty());
    EXPECT_TRUE(b->has_ap);
  }
  ASSERT_TRUE(remove.execute(doc));
  ASSERT_TRUE(remove.undo(doc));
  RemoveAnnotationCommand remove_image(0, image_id);
  ASSERT_TRUE(remove_image.execute(doc));
  EXPECT_FALSE(remove_image.uses_state_token()) << "소스를 쥔 이미지 도장도 스냅샷";
  ASSERT_TRUE(remove_image.undo(doc));
  ASSERT_TRUE(doc.annotation(0, image_id)->snap.stamp_image);
}

TEST(StampCommands, ForeignStampsOnFake) {
  FakeDocument doc({{612, 792}});
  const std::string image = doc.add_foreign_stamp(0, {72, 108, 128, 64}, "Approved");
  const std::string name_only = doc.add_foreign_stamp(0, {450, 108, 90, 64}, "Confidential", false);
  // 회전·불투명도·색은 거절, 이름만 도장은 이동·크기도 거절
  engine::StampUpdate turn;
  turn.angle = 15;
  auto refused = SetStampCommand(0, image, turn).execute(doc);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_FALSE(SetAnnotationOpacityCommand(0, image, 100).execute(doc));
  EXPECT_FALSE(MoveAnnotationCommand(0, name_only, {10, 10}).execute(doc));
  EXPECT_FALSE(ResizeAnnotationCommand(0, name_only, {10, 10, 90, 64}, nullptr).execute(doc));
  // 이동·크기는 된다 (크기 = 지금 /Rect 기준 비율)
  MoveAnnotationCommand move(0, image, {0, 200});
  ASSERT_TRUE(move.execute(doc));
  EXPECT_NEAR(doc.annotation(0, image)->rect.y, 308, 1e-9);
  ASSERT_TRUE(move.undo(doc));
  ResizeAnnotationCommand resize(0, image, {72, 108, 64, 32}, nullptr);
  ASSERT_TRUE(resize.execute(doc));
  EXPECT_NEAR(doc.annotation(0, image)->rect.w, 64, 1e-9);
  ASSERT_TRUE(resize.undo(doc));
  EXPECT_NEAR(doc.annotation(0, image)->rect.w, 128, 1e-9);
  // 삭제 = 상태 토큰 (스냅샷은 /Resources 를 잃는다), 취소는 문서 복원, discard 가 토큰을 놓는다
  RemoveAnnotationCommand remove(0, image);
  ASSERT_TRUE(remove.execute(doc));
  EXPECT_TRUE(remove.uses_state_token());
  EXPECT_EQ(doc.annotation(0, image), nullptr);
  EXPECT_EQ(doc.document_state_count(), 1);
  ASSERT_TRUE(remove.undo(doc));
  ASSERT_NE(doc.annotation(0, image), nullptr);
  EXPECT_EQ(doc.annotation(0, image)->snap.stamp->name, "Approved");
  ASSERT_TRUE(remove.execute(doc)) << "다시 실행은 새 토큰";
  EXPECT_EQ(doc.document_state_count(), 1) << "옛 토큰은 놓는다";
  remove.discard(doc);
  EXPECT_EQ(doc.document_state_count(), 0);
  EXPECT_FALSE(remove.undo(doc)) << "토큰을 놓은 뒤 취소는 실패";
  // 서명 문서 흉내: 토큰 거절 → 삭제 실패 (문서 불변)
  doc.refuse_state_tokens = true;
  RemoveAnnotationCommand blocked(0, name_only);
  EXPECT_FALSE(blocked.execute(doc));
  EXPECT_NE(doc.annotation(0, name_only), nullptr);
  // 이름만 도장도 삭제(토큰)는 된다
  doc.refuse_state_tokens = false;
  RemoveAnnotationCommand remove_name_only(0, name_only);
  ASSERT_TRUE(remove_name_only.execute(doc));
  ASSERT_TRUE(remove_name_only.undo(doc));
  EXPECT_NE(doc.annotation(0, name_only), nullptr);
}

TEST(StampCommands, ExecuteUndoRedoOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  AddAnnotationsCommand add({{0, text_stamp({220, 380, 160, 40}, 15, 160, 40, 200)}}, box_font());
  ASSERT_TRUE(add.execute(*doc)) << add.execute(*doc).error().message;
  const std::string id = add.items()[0].second.id;
  ASSERT_TRUE(add.undo(*doc));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(add.execute(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_EQ((*doc->annotations(0))[0].kind, AnnotationKind::kStamp);
  auto before = doc->stamp_info(0, id);
  ASSERT_TRUE(before);
  EXPECT_NEAR(before->info.angle, 15, 1e-6);
  // 회전 → 취소 → 다시 실행
  engine::StampUpdate turn;
  turn.angle = -30;
  SetStampCommand rotate(0, id, turn, box_font());
  ASSERT_TRUE(rotate.execute(*doc)) << rotate.execute(*doc).error().message;
  auto turned = doc->stamp_info(0, id);
  ASSERT_TRUE(turned);
  EXPECT_NEAR(turned->info.angle, -30, 1e-6);
  EXPECT_NEAR(turned->rect.x + turned->rect.w / 2, before->rect.x + before->rect.w / 2, 0.05);
  ASSERT_TRUE(rotate.undo(*doc));
  auto back = doc->stamp_info(0, id);
  ASSERT_TRUE(back);
  EXPECT_NEAR(back->info.angle, 15, 1e-6);
  EXPECT_NEAR(back->rect.w, before->rect.w, 0.05);
  ASSERT_TRUE(rotate.execute(*doc));
  // 불투명도·색 → 취소
  SetAnnotationStyleCommand paste(0, id, engine::Color{0xC6, 0x28, 0x28, 255}, 90, std::nullopt,
                                  box_font());
  ASSERT_TRUE(paste.execute(*doc));
  EXPECT_EQ(doc->stamp_info(0, id)->info.opacity, 90);
  EXPECT_EQ(doc->stamp_info(0, id)->info.text->color, (engine::Color{0xC6, 0x28, 0x28, 255}));
  ASSERT_TRUE(paste.undo(*doc));
  EXPECT_EQ(doc->stamp_info(0, id)->info.opacity, 200);
  EXPECT_EQ(doc->stamp_info(0, id)->info.text->color, stamp_style().color);
  // 크기·이동 → 취소
  const onpdf::Rect r = doc->stamp_info(0, id)->rect;
  ResizeAnnotationCommand resize(0, id, {r.x, r.y, r.w * 2, r.h * 2}, nullptr);
  ASSERT_TRUE(resize.execute(*doc));
  EXPECT_NEAR(doc->stamp_info(0, id)->info.base_width, 320, 0.05);
  ASSERT_TRUE(resize.undo(*doc));
  EXPECT_NEAR(doc->stamp_info(0, id)->info.base_width, 160, 0.05);
  MoveAnnotationCommand move(0, id, {25, -40});
  ASSERT_TRUE(move.execute(*doc));
  EXPECT_NEAR(doc->stamp_info(0, id)->rect.x, r.x + 25, 0.05);
  ASSERT_TRUE(move.undo(*doc));
  EXPECT_NEAR(doc->stamp_info(0, id)->rect.x, r.x, 0.05);
  // 삭제(스냅샷) → 취소 → 다시 실행
  RemoveAnnotationCommand remove(0, id);
  ASSERT_TRUE(remove.execute(*doc));
  EXPECT_FALSE(remove.uses_state_token());
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(remove.undo(*doc));
  ASSERT_EQ(doc->annotations(0)->size(), 1u);
  EXPECT_NEAR(doc->stamp_info(0, id)->info.angle, -30, 1e-6);
  ASSERT_TRUE(remove.execute(*doc));
  ASSERT_TRUE(remove.undo(*doc));
  // 다른 프로그램 도장(픽스처): 삭제는 토큰, 취소는 문서 복원
  auto foreign = engine::PdfiumDocument::open(testdata("annotation-stamps.pdf"));
  ASSERT_TRUE(foreign);
  RemoveAnnotationCommand remove_foreign(0, "st-image");
  ASSERT_TRUE(remove_foreign.execute(*foreign));
  EXPECT_TRUE(remove_foreign.uses_state_token());
  EXPECT_EQ(foreign->annotations(0)->size(), 2u);
  ASSERT_TRUE(remove_foreign.undo(*foreign));
  EXPECT_EQ(foreign->annotations(0)->size(), 3u);
  ASSERT_TRUE(remove_foreign.execute(*foreign));
  remove_foreign.discard(*foreign);
  EXPECT_FALSE(remove_foreign.undo(*foreign));
  // 이미지 도장 Command (글꼴 없이)
  AddAnnotationsCommand image({{0, image_stamp({400, 100, 80, 40}, 30)}});
  ASSERT_TRUE(image.execute(*doc)) << image.execute(*doc).error().message;
  const std::string image_id = image.items()[0].second.id;
  engine::StampUpdate turn_image;
  turn_image.angle = 0;
  SetStampCommand rotate_image(0, image_id, turn_image);
  ASSERT_TRUE(rotate_image.execute(*doc)) << rotate_image.execute(*doc).error().message;
  EXPECT_NEAR(doc->stamp_info(0, image_id)->info.angle, 0, 1e-6);
  ASSERT_TRUE(rotate_image.undo(*doc));
  EXPECT_NEAR(doc->stamp_info(0, image_id)->info.angle, 30, 1e-6);
  ASSERT_TRUE(image.undo(*doc));
  ASSERT_TRUE(image.execute(*doc));
}

// 잉크 지우개 (#395): 획 교체 실행 → 취소 → 다시 실행, 이전 획은 annotations() 에서 읽는다
TEST(SetInkStrokesCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}});
  engine::AnnotationSpec ink;
  ink.kind = engine::AnnotationKind::kInk;
  ink.ink = {{{100, 400}, {150, 380}, {200, 400}}};
  ink.rect = {98, 378, 104, 24};
  ink.border_width = 4.0;
  AddAnnotationsCommand add({{0, ink}});
  ASSERT_TRUE(add.execute(doc));
  const std::string id = add.items()[0].second.id;
  const auto listed = doc.annotations(0);
  ASSERT_TRUE(listed);
  ASSERT_EQ(listed->size(), 1u);
  EXPECT_EQ((*listed)[0].ink, ink.ink) << "가짜 문서도 획을 돌려준다";
  const std::vector<std::vector<Point>> cut = {{{100, 400}, {120, 392}}, {{180, 392}, {200, 400}}};
  SetInkStrokesCommand erase(0, id, cut);
  EXPECT_EQ(erase.id(), "erase_ink");
  ASSERT_TRUE(erase.execute(doc));
  EXPECT_EQ(erase.annotation_id(), id);
  {
    const auto after = doc.annotations(0);
    ASSERT_TRUE(after);
    EXPECT_EQ((*after)[0].ink, cut);
    EXPECT_NEAR((*after)[0].rect.x, 98, 1e-9) << "/Rect = 획 경계 + 굵기/2";
    EXPECT_NEAR((*after)[0].rect.h, 8 + 4, 1e-9);
  }
  ASSERT_TRUE(erase.undo(doc));
  {
    const auto back = doc.annotations(0);
    ASSERT_TRUE(back);
    EXPECT_EQ((*back)[0].ink, ink.ink);
  }
  ASSERT_TRUE(erase.execute(doc));
  {
    const auto again = doc.annotations(0);
    ASSERT_TRUE(again);
    EXPECT_EQ((*again)[0].ink, cut);
  }
  // 거절: 빈 목록, 점 하나짜리 획, 없는 주석, 펜 아닌 주석
  SetInkStrokesCommand empty(0, id, {});
  EXPECT_EQ(empty.execute(doc).error().code, ErrorCode::kInvalidArgument);
  SetInkStrokesCommand dot(0, id, {{{1, 1}}});
  EXPECT_EQ(dot.execute(doc).error().code, ErrorCode::kInvalidArgument);
  SetInkStrokesCommand missing(0, "nope", cut);
  EXPECT_EQ(missing.execute(doc).error().code, ErrorCode::kInvalidArgument);
  engine::AnnotationSpec square;
  square.kind = engine::AnnotationKind::kSquare;
  square.rect = {10, 10, 50, 50};
  AddAnnotationsCommand add_square({{0, square}});
  ASSERT_TRUE(add_square.execute(doc));
  SetInkStrokesCommand not_ink(0, add_square.items()[0].second.id, cut);
  EXPECT_EQ(not_ink.execute(doc).error().code, ErrorCode::kUnsupported);
  SetInkStrokesCommand never(0, id, cut);
  EXPECT_EQ(never.undo(doc).error().code, ErrorCode::kInvalidState) << "실행 전 취소";
}

// "#index" 펜은 첫 실행에서 NM 을 받고 annotation_id() 가 그것을 돌려준다 (실제 PDFium)
TEST(SetInkStrokesCommand, UnnamedInkReceivesAnNmOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  engine::AnnotationSpec ink;
  ink.kind = engine::AnnotationKind::kInk;
  ink.ink = {{{100, 400}, {150, 380}, {200, 400}}};
  ink.rect = {98, 378, 104, 24};
  ink.border_width = 4.0;
  ink.color = {255, 0, 0, 255};
  ink.id = "";  // 엔진이 NM 을 붙이지 않게 비운다 — 아래에서 "#index" 로 가리킨다
  auto added = doc->add_annotation(0, ink);
  ASSERT_TRUE(added) << added.error().message;
  const auto listed = doc->annotations(0);
  ASSERT_TRUE(listed);
  ASSERT_FALSE(listed->empty());
  const std::string index_id = "#" + std::to_string(listed->size() - 1);
  const bool unnamed = listed->back().id == index_id;
  const std::vector<std::vector<Point>> cut = {{{100, 400}, {120, 392}}, {{180, 392}, {200, 400}}};
  SetInkStrokesCommand erase(0, unnamed ? index_id : listed->back().id, cut);
  ASSERT_TRUE(erase.execute(*doc)) << erase.execute(*doc).error().message;
  EXPECT_EQ(erase.annotation_id().rfind("onpdf-", 0), 0u) << erase.annotation_id();
  const auto after = doc->annotations(0);
  ASSERT_TRUE(after);
  const engine::AnnotationInfo* a = nullptr;
  for (const auto& info : *after)
    if (info.id == erase.annotation_id()) a = &info;
  ASSERT_NE(a, nullptr);
  ASSERT_EQ(a->ink.size(), 2u);
  EXPECT_NEAR(a->ink[1][0].x, 180, 0.01);
  ASSERT_TRUE(erase.undo(*doc));
  const auto back = doc->annotations(0);
  ASSERT_TRUE(back);
  for (const auto& info : *back)
    if (info.id == erase.annotation_id()) ASSERT_EQ(info.ink.size(), 1u);
  ASSERT_TRUE(erase.execute(*doc));
}
}  // namespace
}  // namespace onpdf::edit

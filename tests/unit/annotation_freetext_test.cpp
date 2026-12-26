// FreeText(텍스트 상자) 엔진 (#390, 실제 PDFium): 만들기·조회 왕복·렌더 픽셀·이동·크기·삭제 복원·수정·
// 저장(정리 재작성·검증·다시 열기 같은 모양)·다른 프로그램 상자 4종·서명 문서 증분 저장
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/freetext_appearance.h"

#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::block_mean_diff;
using onpdf::test::count_pixels_near;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

std::shared_ptr<const edit::FontFace> test_font() {
  static const auto face = [] {
    auto loaded = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    EXPECT_TRUE(loaded);
    return loaded ? *loaded : nullptr;
  }();
  return face;
}

const AnnotationInfo* find_id(const std::vector<AnnotationInfo>& list, const std::string& id) {
  for (const auto& a : list)
    if (a.id == id) return &a;
  return nullptr;
}

double fraction_in(const Bitmap& bmp, const Rect& rect_pt, bool (*pred)(int r, int g, int b)) {
  const int x0 = std::max(0, static_cast<int>(rect_pt.x)),
            y0 = std::max(0, static_cast<int>(rect_pt.y));
  const int x1 = std::min(bmp.width, static_cast<int>(rect_pt.right()));
  const int y1 = std::min(bmp.height, static_cast<int>(rect_pt.bottom()));
  int hit = 0, total = 0;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) {
      const auto* p = bmp.row(y) + static_cast<std::size_t>(x) * 4;
      ++total;
      if (pred(p[2], p[1], p[0])) ++hit;
    }
  }
  return total == 0 ? 0.0 : static_cast<double>(hit) / total;
}
bool yellowish(int r, int g, int b) {
  return r > 200 && g > 200 && b < 80;
}
bool reddish(int r, int g, int b) {
  return r > 150 && g < 100 && b < 100;
}
bool bluish(int r, int g, int b) {
  return b > 150 && r < 100 && g < 100;
}

FreeTextStyle box_style() {
  FreeTextStyle s;
  s.text_color = {255, 0, 0, 255};
  s.font_size = 14.0;
  s.fill = Color{255, 255, 0, 255};
  s.border_width = 2.0;
  s.align = TextAlign::kCenter;
  return s;
}

std::string body_for(const FreeTextStyle& style, const Rect& rect, std::string_view text) {
  auto body = edit::build_freetext_appearance(style, rect.w, rect.h, text, *test_font());
  EXPECT_TRUE(body) << (body ? "" : body.error().message);
  return body ? *body : std::string{};
}

Result<std::string> add_box(PdfiumDocument& doc, int page, const Rect& rect,
                            const FreeTextStyle& style, std::string text) {
  AnnotationSpec spec;
  spec.kind = AnnotationKind::kFreeText;
  spec.rect = rect;
  spec.contents = std::move(text);
  spec.author = "나";
  spec.flags = kAnnotFlagPrint;
  spec.freetext = style;
  spec.appearance = body_for(style, rect, spec.contents);
  return doc.add_annotation(page, spec);
}

FreeTextUpdate update_for(const FreeTextState& cur, std::optional<std::string> text,
                          std::optional<FreeTextStyle> style, std::optional<Rect> rect) {
  FreeTextUpdate u;
  u.text = text;
  u.style = style;
  u.rect = rect;
  const FreeTextStyle& effective = style ? *style : static_cast<const FreeTextStyle&>(cur.info);
  u.appearance = body_for(effective, rect ? *rect : cur.rect, text ? *text : cur.text);
  return u;
}

Bitmap render(const PdfiumDocument& doc, int page = 0) {
  RenderOptions o;
  o.scale = 1.0f;
  auto bmp = doc.render_page(page, o);
  EXPECT_TRUE(bmp);
  return bmp ? std::move(*bmp) : Bitmap{};
}

TEST(FreeText, CreateRoundTripsInfoAndRenders) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "Hello box");
  ASSERT_TRUE(id) << id.error().message;
  EXPECT_EQ(id->rfind("onpdf-", 0), 0u);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* a = find_id(*list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kFreeText);
  EXPECT_TRUE(a->editable);
  EXPECT_TRUE(a->has_appearance);
  EXPECT_EQ(a->contents, "Hello box");
  EXPECT_NEAR(a->rect.x, rect.x, 0.01);
  EXPECT_NEAR(a->rect.h, rect.h, 0.01);
  EXPECT_EQ(a->color, (Color{255, 0, 0, 255}));
  EXPECT_FLOAT_EQ(a->border_width, 2.0f);
  ASSERT_TRUE(a->freetext);
  EXPECT_EQ(static_cast<const FreeTextStyle&>(*a->freetext), box_style());
  EXPECT_FALSE(a->freetext->has_callout);
  EXPECT_FALSE(a->freetext->has_rich_text);
  EXPECT_NE(a->freetext->ds.find("text-align:center"), std::string::npos);
  auto state = doc->freetext_info(0, *id);
  ASSERT_TRUE(state);
  EXPECT_EQ(state->text, "Hello box");
  EXPECT_EQ(static_cast<const FreeTextStyle&>(state->info), box_style());
  const Bitmap bmp = render(*doc);
  EXPECT_GT(fraction_in(bmp, rect, yellowish), 0.5) << "채움";
  EXPECT_GT(fraction_in(bmp, rect, reddish), 0.01) << "글자·테두리";
  // 50% 노랑 채움, 글 없음: 흰 종이 위 (255,255,127)
  FreeTextStyle half = box_style();
  half.opacity = 128;
  half.border_width = 0.0;
  const Rect rect2{100, 300, 100, 40};
  ASSERT_TRUE(add_box(*doc, 0, rect2, half, ""));
  const Bitmap bmp2 = render(*doc);
  EXPECT_GT(count_pixels_near(bmp2, 255, 255, 127, 4), 3000);
  // 채움 없는 상자의 불투명도는 255 로 정규화된다 (/CA 는 /C 와 함께만 — 리뷰 W1)
  FreeTextStyle no_fill = box_style();
  no_fill.fill.reset();
  no_fill.opacity = 128;
  const Rect rect3{100, 400, 100, 40};
  auto plain_id = add_box(*doc, 0, rect3, no_fill, "Solid");
  ASSERT_TRUE(plain_id);
  {
    const auto plain_list = *doc->annotations(0);
    const AnnotationInfo* p = find_id(plain_list, *plain_id);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->freetext->opacity, 255);
    EXPECT_EQ(p->opacity, 1.0f);
  }
  // 글 없는 상자도 AP 가 있다 (저장 전 AP 생성 대상이 아니다)
  EXPECT_TRUE(doc->annotations(0)->back().has_appearance);
  // FreeText 에는 옛 setter 를 쓰지 않는다
  EXPECT_EQ(doc->set_annotation_color(0, *id, {0, 0, 255, 255}).error().code,
            ErrorCode::kUnsupported);
  EXPECT_EQ(doc->set_annotation_contents(0, *id, "x").error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(doc->set_annotation_border_width(0, *id, 3).error().code, ErrorCode::kUnsupported);
  // 종류·상자·AP 가 빠진 스펙은 거절
  AnnotationSpec bad;
  bad.kind = AnnotationKind::kFreeText;
  bad.rect = rect;
  EXPECT_FALSE(doc->add_annotation(0, bad));
}

TEST(FreeText, MoveShiftsRectAndPixels) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "Move me");
  ASSERT_TRUE(id);
  const Bitmap before = render(*doc);
  EXPECT_GT(fraction_in(before, rect, yellowish), 0.5);
  // 본문 없이 옮기면 거절 (AP 를 다시 만들어야 한다)
  auto refused = doc->move_annotation(0, *id, {30, 200});
  ASSERT_FALSE(refused);
  auto moved = doc->move_annotation(0, *id, {30, 200}, body_for(box_style(), rect, "Move me"));
  ASSERT_TRUE(moved) << moved.error().message;
  EXPECT_EQ(*moved, *id);
  const Rect shifted{rect.x + 30, rect.y + 200, rect.w, rect.h};
  const auto list = *doc->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_NEAR(a->rect.x, shifted.x, 0.01);
  EXPECT_NEAR(a->rect.y, shifted.y, 0.01);
  EXPECT_TRUE(a->has_appearance);
  const Bitmap after = render(*doc);
  EXPECT_LT(fraction_in(after, rect, yellowish), 0.001) << "옛 자리는 빈다";
  EXPECT_GT(fraction_in(after, shifted, yellowish), 0.5);
  // 글자 픽셀도 같이 옮겨졌다: 옛 그림을 Δ 만큼 옮긴 것과 새 그림이 새 자리에서 같다
  int differ = 0, total = 0;
  for (int y = static_cast<int>(shifted.y) + 1; y < static_cast<int>(shifted.bottom()) - 1; ++y)
    for (int x = static_cast<int>(shifted.x) + 1; x < static_cast<int>(shifted.right()) - 1;
         ++x, ++total) {
      const auto* p = after.row(y) + static_cast<std::size_t>(x) * 4;
      const auto* q = before.row(y - 200) + static_cast<std::size_t>(x - 30) * 4;
      if (std::abs(int(p[0]) - int(q[0])) > 8 || std::abs(int(p[1]) - int(q[1])) > 8 ||
          std::abs(int(p[2]) - int(q[2])) > 8)
        ++differ;
    }
  EXPECT_LT(static_cast<double>(differ) / total, 0.002);
}

TEST(FreeText, ResizeClipsAndRemoveRestoreKeepsAppearance) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "Resize me please");
  ASSERT_TRUE(id);
  auto cur = doc->freetext_info(0, *id);
  ASSERT_TRUE(cur);
  const Rect smaller{100, 100, 80, 30};
  auto nm = doc->set_freetext(0, *id, update_for(*cur, {}, {}, smaller));
  ASSERT_TRUE(nm) << nm.error().message;
  EXPECT_EQ(*nm, *id);
  const auto list = *doc->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_NEAR(a->rect.w, 80, 0.01);
  EXPECT_NEAR(a->rect.h, 30, 0.01);
  const Bitmap bmp = render(*doc);
  EXPECT_GT(fraction_in(bmp, smaller, yellowish), 0.5);
  EXPECT_LT(fraction_in(bmp, {181, 100, 119, 60}, yellowish), 0.001) << "옛 영역 밖은 비어 있다";
  // 삭제 → 복원: AP 본문 그대로
  auto snap = doc->snapshot_annotation(0, *id);
  ASSERT_TRUE(snap);
  EXPECT_FALSE(snap->appearance.empty());
  ASSERT_TRUE(snap->freetext);
  ASSERT_TRUE(doc->remove_annotation(0, *id));
  EXPECT_EQ(doc->annotations(0)->size(), 0u);
  ASSERT_TRUE(doc->restore_annotation(0, *snap));
  auto again = doc->snapshot_annotation(0, *id);
  ASSERT_TRUE(again);
  EXPECT_EQ(again->appearance, snap->appearance);
  EXPECT_EQ(again->freetext, snap->freetext);
  EXPECT_EQ(again->contents, snap->contents);
  const Bitmap restored = render(*doc);
  const auto d = block_mean_diff(bmp, restored);
  EXPECT_LT(d.max, 1.0) << "복원 뒤 같은 그림";
}

TEST(FreeText, SetFreeTextRewritesDaAndRecreatesWhenFillIsRemoved) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "Style me");
  ASSERT_TRUE(id);
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {400, 100, 20, 20};
  ASSERT_TRUE(doc->add_annotation(0, note));  // 상자 뒤에 하나 더 — 재생성이면 상자가 끝으로 간다
  // 글자색·크기만: 제자리
  FreeTextStyle blue = box_style();
  blue.text_color = {0, 0, 255, 255};
  blue.font_size = 20.0;
  auto cur = doc->freetext_info(0, *id);
  ASSERT_TRUE(cur);
  ASSERT_TRUE(doc->set_freetext(0, *id, update_for(*cur, std::string("Blue"), blue, {})));
  EXPECT_EQ(doc->annotations(0)->front().id, *id) << "제자리";
  auto state = doc->freetext_info(0, *id);
  ASSERT_TRUE(state);
  EXPECT_EQ(state->text, "Blue");
  EXPECT_EQ(state->info.text_color, (Color{0, 0, 255, 255}));
  EXPECT_DOUBLE_EQ(state->info.font_size, 20.0);
  EXPECT_GT(fraction_in(render(*doc), rect, bluish), 0.01);
  // 채움 끄기: /C 를 지울 수 없어 같은 NM 으로 다시 만든다 (/Annots 끝)
  FreeTextStyle clear = blue;
  clear.fill.reset();
  ASSERT_TRUE(doc->set_freetext(0, *id, update_for(*state, {}, clear, {})));
  auto list = doc->annotations(0);
  ASSERT_EQ(list->size(), 2u);
  EXPECT_EQ(list->back().id, *id) << "재생성";
  ASSERT_TRUE(list->back().freetext);
  EXPECT_FALSE(list->back().freetext->fill.has_value());
  EXPECT_EQ(list->back().contents, "Blue");
  EXPECT_LT(fraction_in(render(*doc), rect, yellowish), 0.001);
  EXPECT_GT(fraction_in(render(*doc), rect, bluish), 0.01);
}

TEST(FreeText, SaveCleansOrphanStreamsAndReopensTheSame) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "한글 텍스트 Save");
  ASSERT_TRUE(id) << id.error().message;
  for (int i = 0; i < 4; ++i) {  // SetAP 마다 옛 스트림이 고아로 남는다
    auto cur = doc->freetext_info(0, *id);
    ASSERT_TRUE(cur);
    FreeTextStyle s = cur->info;
    s.font_size = 12.0 + i;
    ASSERT_TRUE(doc->set_freetext(0, *id, update_for(*cur, {}, s, {})));
  }
  EXPECT_GT(doc->appearance_rewrites(), 0);
  EXPECT_TRUE(doc->needs_cleanup_rewrite());
  const Bitmap before = render(*doc);
  ScopedTempDir dir;
  SaveOptions raw;
  raw.clean_unreferenced_fonts = false;
  auto kept = save_document_safely(*doc, dir / "raw.pdf", raw);
  ASSERT_TRUE(kept) << kept.error().message;
  auto cleaned = save_document_safely(*doc, dir / "clean.pdf", {});
  ASSERT_TRUE(cleaned) << cleaned.error().message;
  EXPECT_TRUE(cleaned->fonts_cleaned) << "정리 재작성이 돌았다";
  EXPECT_LT(cleaned->bytes, kept->bytes) << "고아 AP 스트림이 빠진다";
  auto reopened = PdfiumDocument::open(dir / "clean.pdf");
  ASSERT_TRUE(reopened);
  const auto list = *reopened->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(a->has_appearance);
  ASSERT_TRUE(a->freetext);
  EXPECT_DOUBLE_EQ(a->freetext->font_size, 15.0);
  EXPECT_EQ(a->freetext->fill, box_style().fill);
  EXPECT_FLOAT_EQ(a->border_width, 2.0f);
  EXPECT_EQ(a->contents, "한글 텍스트 Save");
  const Bitmap after = render(*reopened);
  const auto d = block_mean_diff(before, after);
  EXPECT_LE(d.mean, 0.5) << "오버레이 ↔ 저장본";
  EXPECT_LE(d.max, 8.0);
  // 글꼴 자원 없이 그렸으므로 저장본에 새 글꼴이 없다
  const auto bytes = onpdf::test::read_bytes(dir / "clean.pdf");
  const std::string text(bytes.begin(), bytes.end());
  EXPECT_EQ(text.find("FontFile2"), std::string::npos);
}

TEST(FreeText, FixtureForeignBoxes) {
  auto doc = PdfiumDocument::open(testdata("annotation-freetext.pdf"));
  ASSERT_TRUE(doc);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 4u);
  for (const auto& a : *list) {
    EXPECT_EQ(a.kind, AnnotationKind::kFreeText) << a.id;
    EXPECT_TRUE(a.editable) << a.id;
    ASSERT_TRUE(a.freetext) << a.id;
  }
  const AnnotationInfo* plain = find_id(*list, "ft-plain");
  ASSERT_NE(plain, nullptr);
  EXPECT_FALSE(plain->has_appearance);
  EXPECT_EQ(plain->freetext->text_color, (Color{255, 0, 0, 255}));
  EXPECT_DOUBLE_EQ(plain->freetext->font_size, 12.0);
  EXPECT_EQ(plain->freetext->fill, Color({255, 255, 0, 255}));
  EXPECT_DOUBLE_EQ(plain->freetext->border_width, 2.0);
  EXPECT_TRUE(plain->freetext->has_bs);
  EXPECT_EQ(plain->freetext->align, TextAlign::kCenter);
  EXPECT_EQ(plain->contents, "Plain text box");
  const AnnotationInfo* callout = find_id(*list, "ft-callout");
  ASSERT_NE(callout, nullptr);
  EXPECT_TRUE(callout->freetext->has_callout);
  const AnnotationInfo* rich = find_id(*list, "ft-rich");
  ASSERT_NE(rich, nullptr);
  EXPECT_TRUE(rich->freetext->has_rich_text);
  EXPECT_NE(rich->freetext->ds.find("Helvetica"), std::string::npos);
  const AnnotationInfo* with_ap = find_id(*list, "ft-ap");
  ASSERT_NE(with_ap, nullptr);
  EXPECT_TRUE(with_ap->has_appearance);
  EXPECT_EQ(with_ap->freetext->fill, Color({217, 255, 217, 255})) << "AP 가 있어도 /C 는 qpdf 로";
  EXPECT_EQ(with_ap->freetext->text_color, (Color{0, 102, 0, 255}));
  // 편집 없는 저장 → AP 없는 외부 상자는 그대로 (ensure_annotation_appearances 가 FreeText 를
  // 건너뛴다). 아래 편집 전에 본다 — 옛 경로의 이동이 쪽을 1×1 렌더하면 PDFium 이 그 쪽의 AP 없는
  // 주석 전부에 /Helv 자동 AP 를 넣는다(스파이크 E1)
  ScopedTempDir dir;
  {
    auto saved = save_document_safely(*doc, dir / "untouched.pdf", {});
    ASSERT_TRUE(saved) << saved.error().message;
    auto reopened = PdfiumDocument::open(dir / "untouched.pdf");
    ASSERT_TRUE(reopened);
    const auto back = *reopened->annotations(0);
    EXPECT_FALSE(find_id(back, "ft-plain")->has_appearance);
    EXPECT_FALSE(find_id(back, "ft-callout")->has_appearance);
    EXPECT_TRUE(find_id(back, "ft-ap")->has_appearance);
    EXPECT_EQ(find_id(back, "ft-plain")->freetext->fill, Color({255, 255, 0, 255}));
  }
  // 말풍선: 글·스타일 수정도, 이동도 거절 (/CL 좌표를 옮길 수 없다 — 리뷰 W2). 삭제는 된다
  auto cl = doc->freetext_info(0, "ft-callout");
  ASSERT_TRUE(cl);
  auto refused = doc->set_freetext(0, "ft-callout", update_for(*cl, std::string("x"), {}, {}));
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  auto move_refused = doc->move_annotation(0, "ft-callout", {10, -10},
                                           body_for(cl->info, cl->rect, cl->text));
  ASSERT_FALSE(move_refused);
  EXPECT_EQ(move_refused.error().code, ErrorCode::kUnsupported);
  EXPECT_FALSE(annotation_movable(*callout));
  {
    const auto now = *doc->annotations(0);
    EXPECT_NEAR(find_id(now, "ft-callout")->rect.x, callout->rect.x, 0.01);
  }
  // /BS 상자(ft-plain, W 2)의 두께를 바꾸면 같은 NM 으로 /BS 없이 다시 만든다 (리뷰 W3)
  {
    auto st = doc->freetext_info(0, "ft-plain");
    ASSERT_TRUE(st);
    FreeTextStyle thick = st->info;
    thick.border_width = 4.0;
    ASSERT_TRUE(doc->set_freetext(0, "ft-plain", update_for(*st, {}, thick, {})));
    const auto now = *doc->annotations(0);
    const AnnotationInfo* re = find_id(now, "ft-plain");
    ASSERT_NE(re, nullptr);
    EXPECT_EQ(now.back().id, "ft-plain");
    EXPECT_FALSE(re->freetext->has_bs);
    EXPECT_DOUBLE_EQ(re->freetext->border_width, 4.0);
    EXPECT_EQ(re->freetext->fill, Color({255, 255, 0, 255}));  // 채움은 그대로
  }
  // AP 있는 Reader 식 상자를 우리 AP 로 옮긴다 — 그 뒤 채움·글자색이 유지된다
  auto ap_state = doc->freetext_info(0, "ft-ap");
  ASSERT_TRUE(ap_state);
  ASSERT_TRUE(doc->move_annotation(0, "ft-ap", {0, 100},
                                   body_for(ap_state->info, ap_state->rect, ap_state->text)));
  const auto after_move = *doc->annotations(0);
  const AnnotationInfo* moved = find_id(after_move, "ft-ap");
  ASSERT_NE(moved, nullptr);
  EXPECT_NEAR(moved->rect.y, with_ap->rect.y + 100, 0.01);
  EXPECT_TRUE(moved->has_appearance);
  EXPECT_EQ(moved->freetext->fill, with_ap->freetext->fill);
  // 리치 텍스트 상자의 글을 바꾸면 같은 NM 으로 다시 만들어 /RC 를 뗀다
  auto rc = doc->freetext_info(0, "ft-rich");
  ASSERT_TRUE(rc);
  ASSERT_TRUE(doc->set_freetext(0, "ft-rich", update_for(*rc, std::string("Plain now"), {}, {})));
  list = doc->annotations(0);
  EXPECT_EQ(list->back().id, "ft-rich");
  EXPECT_FALSE(list->back().freetext->has_rich_text);
  EXPECT_EQ(list->back().contents, "Plain now");
  // 편집 뒤 저장 → 우리가 만든 AP·외부 상자의 /C 가 저장본에 남는다
  auto saved = save_document_safely(*doc, dir / "ft.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(dir / "ft.pdf");
  ASSERT_TRUE(reopened);
  auto back = reopened->annotations(0);
  ASSERT_TRUE(back);
  EXPECT_TRUE(find_id(*back, "ft-ap")->has_appearance);
  EXPECT_TRUE(find_id(*back, "ft-rich")->has_appearance);
  EXPECT_EQ(find_id(*back, "ft-rich")->contents, "Plain now");
  EXPECT_EQ(find_id(*back, "ft-plain")->freetext->fill, Color({255, 255, 0, 255}));
  const Bitmap bmp = render(*doc);
  EXPECT_GT(fraction_in(bmp, moved->rect,
                        [](int r, int g, int b) { return r > 200 && g > 240 && b > 200 && r < 235; }),
            0.5)
      << "연두 채움이 새 자리에";
}

TEST(FreeText, SignedDocumentSavesIncrementally) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_GT(doc->signature_count(), 0);
  const Rect rect{100, 100, 200, 60};
  auto id = add_box(*doc, 0, rect, box_style(), "Signed");
  ASSERT_TRUE(id) << id.error().message;
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;
  auto saved = save_document_safely(*doc, dir / "signed.pdf", incremental);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->incremental);
  EXPECT_FALSE(saved->fonts_cleaned);
  auto reopened = PdfiumDocument::open(dir / "signed.pdf");
  ASSERT_TRUE(reopened);
  EXPECT_GT(reopened->signature_count(), 0);
  const auto list = *reopened->annotations(0);
  const AnnotationInfo* a = find_id(list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(a->has_appearance);
  EXPECT_EQ(a->contents, "Signed");
}

}  // namespace
}  // namespace onpdf::engine

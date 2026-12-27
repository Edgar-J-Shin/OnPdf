// 도장 엔진 (#392, 실제 PDFium): 텍스트·이미지 도장 만들기·조회·렌더·저장(마크로 되읽기·/Name)·
// 이동·크기(/Rect 만, 비율)·회전(같은 NM, 새로 만든 것과 같은 그림)·삭제 복원(스냅샷·상태 토큰)·
// JPEG 되읽기 vs PNG(stamp-source)·다른 프로그램 도장 3종·서명 문서 증분 저장·고아 정리 재작성
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/edit/stamp_appearance.h"

#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::block_mean_diff;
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

Bitmap render(const PdfiumDocument& doc, int page = 0) {
  RenderOptions o;
  o.scale = 1.0f;
  auto bmp = doc.render_page(page, o);
  EXPECT_TRUE(bmp);
  return bmp ? std::move(*bmp) : Bitmap{};
}

bool greenish(const std::uint8_t* bgra) {
  return bgra[1] > 120 && bgra[2] < 130 && bgra[0] < 130 && bgra[1] > bgra[2] + 30;
}
bool bluish(const std::uint8_t* bgra) { return bgra[0] > 150 && bgra[2] < 100 && bgra[1] < 100; }
bool not_white(const std::uint8_t* bgra) { return bgra[0] < 240 || bgra[1] < 240 || bgra[2] < 240; }

// 쪽 포인트 (x, y) 둘레 ±r 안에 pred 픽셀이 있나
bool has_pixel_near(const Bitmap& bmp, Point p, int r, bool (*pred)(const std::uint8_t*)) {
  for (int y = static_cast<int>(p.y) - r; y <= static_cast<int>(p.y) + r; ++y)
    for (int x = static_cast<int>(p.x) - r; x <= static_cast<int>(p.x) + r; ++x) {
      if (x < 0 || y < 0 || x >= bmp.width || y >= bmp.height) continue;
      if (pred(bmp.row(y) + static_cast<std::size_t>(x) * 4)) return true;
    }
  return false;
}

// 쪽 포인트 사각형 안의 pred 픽셀 수
int count_in(const Bitmap& bmp, const Rect& r, bool (*pred)(const std::uint8_t*)) {
  int n = 0;
  const int y0 = std::max(0, static_cast<int>(r.y));
  const int y1 = std::min(bmp.height, static_cast<int>(r.bottom()));
  const int x0 = std::max(0, static_cast<int>(r.x));
  const int x1 = std::min(bmp.width, static_cast<int>(r.right()));
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x)
      if (pred(bmp.row(y) + static_cast<std::size_t>(x) * 4)) ++n;
  return n;
}

StampTextStyle approved() {
  StampTextStyle s;
  s.label = "APPROVED";
  s.subtitle = "reviewer 2026-12-27";
  s.color = {0x2E, 0x7D, 0x32, 255};
  s.name = "Approved";
  return s;
}

// 텍스트 도장 스펙: center 가운데, 회전 전 w×h, angle, opacity (Command 와 같은 규칙)
Result<AnnotationSpec> text_spec(Point center, double w, double h, double angle,
                                 std::uint8_t opacity, StampTextStyle style = approved()) {
  auto face = test_font();
  if (!face) return make_error(ErrorCode::kInvalidState, "font");
  auto body = edit::build_text_stamp_appearance(style, w, h, angle, opacity, *face);
  if (!body) return std::unexpected(body.error());
  AnnotationSpec spec;
  spec.kind = AnnotationKind::kStamp;
  spec.stamp_text = style;
  spec.stamp_angle = angle;
  spec.stamp_base_width = w;
  spec.stamp_base_height = h;
  const auto [bw, bh] = edit::stamp_bounds(w, h, angle);
  spec.rect = {center.x - bw / 2.0, center.y - bh / 2.0, bw, bh};
  spec.color = style.color;
  spec.color.a = opacity;
  spec.flags = kAnnotFlagPrint;
  spec.author = "reviewer";
  spec.contents = "APPROVED";
  spec.appearance = std::move(*body);
  return spec;
}

// 80×60 초록 JPEG / 64×32 파랑(왼쪽)·투명(오른쪽) 픽셀
std::shared_ptr<const ImageSource> test_jpeg() {
  Bitmap bmp;
  bmp.width = 80;
  bmp.height = 60;
  bmp.stride = 80 * 4;
  bmp.pixels.resize(80 * 60 * 4);
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 80; ++x) {
      std::uint8_t* px = bmp.pixels.data() + (y * 80 + x) * 4;
      px[0] = 40;
      px[1] = 160;
      px[2] = 40;
      px[3] = 255;
    }
  auto bytes = image::encode_jpeg(bmp);
  EXPECT_TRUE(bytes);
  return std::make_shared<const ImageSource>(JpegBytes{*bytes, 80, 60});
}

std::shared_ptr<const ImageSource> test_pixels() {
  ImagePixels p;
  p.width = 64;
  p.height = 32;
  p.bgra.resize(64 * 32 * 4);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 64; ++x) {
      std::uint8_t* px = p.bgra.data() + (y * 64 + x) * 4;
      if (x < 32) {
        px[0] = 220;
        px[1] = 0;
        px[2] = 0;
        px[3] = 255;
      } else {
        px[0] = px[1] = px[2] = px[3] = 0;
      }
    }
  return std::make_shared<const ImageSource>(std::move(p));
}

AnnotationSpec image_spec(Point center, double w, double h, double angle, std::uint8_t opacity,
                          std::shared_ptr<const ImageSource> source, int px_w, int px_h) {
  AnnotationSpec spec;
  spec.kind = AnnotationKind::kStamp;
  spec.stamp_image = std::move(source);
  spec.stamp_image_px[0] = px_w;
  spec.stamp_image_px[1] = px_h;
  spec.stamp_angle = angle;
  spec.stamp_base_width = w;
  spec.stamp_base_height = h;
  const auto [bw, bh] = edit::stamp_bounds(w, h, angle);
  spec.rect = {center.x - bw / 2.0, center.y - bh / 2.0, bw, bh};
  spec.color = {0, 0, 0, opacity};
  spec.flags = kAnnotFlagPrint;
  spec.contents = "image stamp";
  return spec;
}

StampUpdate rotate_update(const StampState& cur, double angle) {
  StampUpdate u;
  u.angle = angle;
  if (cur.info.kind == StampKind::kText) {
    auto face = test_font();
    auto body = edit::build_text_stamp_appearance(*cur.info.text, cur.info.base_width,
                                                  cur.info.base_height, angle, cur.info.opacity,
                                                  *face);
    EXPECT_TRUE(body);
    if (body) u.appearance = *body;
  }
  return u;
}

TEST(StampAnnotation, TextStampCreateRoundTripsAndRenders) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto spec = text_spec({300, 400}, 160, 40, 15, 200);
  ASSERT_TRUE(spec) << spec.error().message;
  auto id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(id) << id.error().message;
  EXPECT_EQ(id->rfind("onpdf-", 0), 0u);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* a = find_id(*list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->kind, AnnotationKind::kStamp);
  EXPECT_TRUE(a->editable);
  EXPECT_TRUE(a->has_appearance);
  EXPECT_TRUE(annotation_movable(*a));
  EXPECT_TRUE(annotation_resizable(*a));
  ASSERT_TRUE(a->stamp);
  EXPECT_EQ(a->stamp->kind, StampKind::kText);
  EXPECT_TRUE(a->stamp->ours);
  EXPECT_NEAR(a->stamp->angle, 15, 1e-6);
  EXPECT_NEAR(a->stamp->base_width, 160, 1e-6);
  EXPECT_NEAR(a->stamp->base_height, 40, 1e-6);
  EXPECT_EQ(a->stamp->opacity, 200);
  EXPECT_EQ(a->stamp->name, "Approved");
  ASSERT_TRUE(a->stamp->text);
  EXPECT_EQ(a->stamp->text->label, "APPROVED");
  EXPECT_EQ(a->stamp->text->subtitle, "reviewer 2026-12-27");
  EXPECT_EQ(a->color, (Color{0x2E, 0x7D, 0x32, 255}));
  EXPECT_NEAR(a->opacity, 200 / 255.0f, 0.01f);
  EXPECT_EQ(a->author, "reviewer");
  auto state = doc->stamp_info(0, *id);
  ASSERT_TRUE(state);
  const auto [bw, bh] = stamp_rotated_size(160, 40, 15);
  EXPECT_NEAR(state->rect.w, bw, 0.05);
  EXPECT_NEAR(state->rect.h, bh, 0.05);
  EXPECT_NEAR(state->rect.x + state->rect.w / 2, 300, 0.05);
  EXPECT_NEAR(state->rect.y + state->rect.h / 2, 400, 0.05);
  // 그림: 테두리 초록이 상자 안에, 상자 밖은 희다. 저장 전 AP 생성은 도장을 건드리지 않는다
  const Bitmap before = render(*doc);
  EXPECT_GT(count_in(before, state->rect, greenish), 200);
  EXPECT_EQ(count_in(before, {0, 0, 612, state->rect.y - 2}, greenish), 0);
  const int rewrites = doc->appearance_rewrites();
  EXPECT_EQ(*doc->ensure_annotation_appearances(), 0);
  EXPECT_EQ(doc->appearance_rewrites(), rewrites);
  // 저장: /Name 이 써지고 다시 열면 마크에서 각도·크기·글·색을 되읽는다
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "stamp.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->stamps_named, 1);
  const auto bytes = onpdf::test::read_bytes(dir / "stamp.pdf");
  const std::string text(bytes.begin(), bytes.end());
  EXPECT_NE(text.find("/Name /Approved"), std::string::npos);
  EXPECT_EQ(text.find("FontFile"), std::string::npos) << "글리프 외곽선이라 글꼴 자원 없음";
  auto check = QpdfTools::check(dir / "stamp.pdf");
  ASSERT_TRUE(check) << check.error().message;
  EXPECT_TRUE(check->warnings.empty());
  auto reopened = PdfiumDocument::open(dir / "stamp.pdf");
  ASSERT_TRUE(reopened);
  const auto back = *reopened->annotations(0);
  const AnnotationInfo* b = find_id(back, *id);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->kind, AnnotationKind::kStamp);
  ASSERT_TRUE(b->stamp);
  EXPECT_TRUE(b->stamp->ours) << "마크가 있으면 다시 열어도 우리 것";
  EXPECT_EQ(b->stamp->kind, StampKind::kText);
  EXPECT_NEAR(b->stamp->angle, 15, 0.01);
  EXPECT_NEAR(b->stamp->base_width, 160, 0.05);
  EXPECT_NEAR(b->stamp->base_height, 40, 0.05);
  EXPECT_EQ(b->stamp->opacity, 200);
  EXPECT_EQ(b->stamp->name, "Approved");
  ASSERT_TRUE(b->stamp->text);
  EXPECT_EQ(b->stamp->text->label, "APPROVED");
  EXPECT_EQ(b->stamp->text->subtitle, "reviewer 2026-12-27");
  EXPECT_EQ(b->stamp->text->color, (Color{0x2E, 0x7D, 0x32, 255}));
  const auto d = block_mean_diff(before, render(*reopened));
  EXPECT_LE(d.mean, 0.5);
  EXPECT_LE(d.max, 8.0);
  // 다시 연 도장도 돌릴 수 있다 (마크의 글·색으로 본문을 다시 만든다)
  auto cur = reopened->stamp_info(0, *id);
  ASSERT_TRUE(cur);
  auto nm = reopened->set_stamp(0, *id, rotate_update(*cur, -30));
  ASSERT_TRUE(nm) << nm.error().message;
  EXPECT_EQ(*nm, *id);
  EXPECT_NEAR(reopened->stamp_info(0, *id)->info.angle, -30, 1e-6);
  EXPECT_TRUE(reopened->stamp_plan().has_value()) << "편집한 도장은 다시 계획에 든다";
  EXPECT_FALSE(PdfiumDocument::open(dir / "stamp.pdf")->stamp_plan().has_value())
      << "편집하지 않은 저장은 재작성하지 않는다";
}

TEST(StampAnnotation, MoveAndResizeChangeRectOnly) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto spec = text_spec({200, 300}, 120, 40, 0, 255);
  ASSERT_TRUE(spec);
  auto id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(id);
  const int rewrites = doc->appearance_rewrites();
  const Bitmap before = render(*doc);
  // 이동: /Rect 만 — AP 재작성 없음, 그림은 그대로 옮겨진다
  auto moved = doc->move_annotation(0, *id, {50, -60});
  ASSERT_TRUE(moved) << moved.error().message;
  EXPECT_EQ(doc->appearance_rewrites(), rewrites);
  auto st = doc->stamp_info(0, *id);
  ASSERT_TRUE(st);
  EXPECT_NEAR(st->rect.x + st->rect.w / 2, 250, 0.05);
  EXPECT_NEAR(st->rect.y + st->rect.h / 2, 240, 0.05);
  const Bitmap after_move = render(*doc);
  EXPECT_GT(count_in(after_move, st->rect, greenish), 100);
  EXPECT_EQ(count_in(after_move, {140, 280, 120, 40}, greenish), 0) << "옛 자리는 비었다";
  // 크기: 비율이 맞으면 /Rect 만 바뀌고 회전 전 크기가 비례한다
  StampUpdate grow;
  grow.rect = Rect{st->rect.x, st->rect.y, st->rect.w * 1.5, st->rect.h * 1.5};
  auto resized = doc->set_stamp(0, *id, grow);
  ASSERT_TRUE(resized) << resized.error().message;
  EXPECT_EQ(doc->appearance_rewrites(), rewrites);
  st = doc->stamp_info(0, *id);
  ASSERT_TRUE(st);
  EXPECT_NEAR(st->info.base_width, 180, 0.05);
  EXPECT_NEAR(st->info.base_height, 60, 0.05);
  EXPECT_NEAR(st->rect.w, 180, 0.05);
  EXPECT_GT(count_in(render(*doc), st->rect, greenish), count_in(after_move, st->rect, greenish));
  // 비율이 어긋나면 거절 (상태 불변)
  StampUpdate skew;
  skew.rect = Rect{st->rect.x, st->rect.y, st->rect.w, st->rect.h * 1.2};
  auto refused = doc->set_stamp(0, *id, skew);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kInvalidArgument);
  EXPECT_EQ(refused.error().message, "stamp-aspect");
  EXPECT_NEAR(doc->stamp_info(0, *id)->rect.w, 180, 0.05);
  // 옛 색·두께 setter 는 도장에 kUnsupported
  auto color = doc->set_annotation_color(0, *id, {1, 2, 3, 255});
  ASSERT_FALSE(color);
  EXPECT_EQ(color.error().code, ErrorCode::kUnsupported);
  EXPECT_FALSE(doc->set_annotation_border_width(0, *id, 3.0));
  // 저장해 다시 열어도 /Rect 가 큰 쪽이고 마크의 옛 W·H 는 지금 폭에 맞춰 비례 조정된다
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "resized.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(dir / "resized.pdf");
  ASSERT_TRUE(reopened);
  auto again = reopened->stamp_info(0, *id);
  ASSERT_TRUE(again);
  EXPECT_NEAR(again->info.base_width, 180, 0.1);
  EXPECT_NEAR(again->info.base_height, 60, 0.1);
  auto cur = reopened->stamp_info(0, *id);
  ASSERT_TRUE(reopened->set_stamp(0, *id, rotate_update(*cur, 20)));
  const auto [bw, bh] = stamp_rotated_size(180, 60, 20);
  EXPECT_NEAR(reopened->stamp_info(0, *id)->rect.w, bw, 0.1) << "회전해도 크기를 잃지 않는다";
  EXPECT_NEAR(reopened->stamp_info(0, *id)->rect.h, bh, 0.1);
}

TEST(StampAnnotation, RotateKeepsNmAndMatchesFreshStamp) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto spec = text_spec({300, 400}, 160, 40, 0, 180);
  ASSERT_TRUE(spec);
  auto id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(id);
  const int count_before = static_cast<int>(doc->annotations(0)->size());
  auto cur = doc->stamp_info(0, *id);
  ASSERT_TRUE(cur);
  auto nm = doc->set_stamp(0, *id, rotate_update(*cur, 30));
  ASSERT_TRUE(nm) << nm.error().message;
  EXPECT_EQ(*nm, *id);
  EXPECT_EQ(static_cast<int>(doc->annotations(0)->size()), count_before) << "같은 주석";
  EXPECT_GT(doc->appearance_rewrites(), 0) << "텍스트 회전은 AP 재작성";
  auto st = doc->stamp_info(0, *id);
  ASSERT_TRUE(st);
  const auto [bw, bh] = stamp_rotated_size(160, 40, 30);
  EXPECT_NEAR(st->rect.w, bw, 0.05);
  EXPECT_NEAR(st->rect.h, bh, 0.05);
  EXPECT_NEAR(st->rect.x + st->rect.w / 2, 300, 0.05) << "가운데 유지";
  EXPECT_NEAR(st->rect.y + st->rect.h / 2, 400, 0.05);
  // 처음부터 30° 로 만든 도장과 같은 그림
  auto fresh = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(fresh);
  auto fresh_spec = text_spec({300, 400}, 160, 40, 30, 180);
  ASSERT_TRUE(fresh_spec);
  ASSERT_TRUE(fresh->add_annotation(0, *fresh_spec));
  const auto d = block_mean_diff(render(*doc), render(*fresh));
  EXPECT_LE(d.mean, 0.1);
  EXPECT_LE(d.max, 2.0);
  // 불투명도·색만 바꾸기 (각도 그대로)
  StampUpdate restyle;
  restyle.opacity = 255;
  restyle.color = Color{0xC6, 0x28, 0x28, 255};
  StampTextStyle red = approved();
  red.color = *restyle.color;
  restyle.appearance = *edit::build_text_stamp_appearance(red, 160, 40, 30, 255, *test_font());
  ASSERT_TRUE(doc->set_stamp(0, *id, restyle));
  const auto now = *doc->annotations(0);
  const AnnotationInfo* a = find_id(now, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->stamp->opacity, 255);
  EXPECT_EQ(a->color, (Color{0xC6, 0x28, 0x28, 255}));
  EXPECT_EQ(count_in(render(*doc), st->rect, greenish), 0) << "이제 빨강";
  // 각도 없는 색 변경은 이미지 도장에 kInvalidArgument, 본문 없는 텍스트 재스타일은 거절
  StampUpdate no_body;
  no_body.angle = 45;
  auto refused = doc->set_stamp(0, *id, no_body);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kInvalidArgument);
}

TEST(StampAnnotation, ImageStampsJpegReextractsButPixelsDoNot) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto jpeg = doc->add_annotation(0, image_spec({150, 200}, 120, 90, 0, 255, test_jpeg(), 80, 60));
  ASSERT_TRUE(jpeg) << jpeg.error().message;
  auto png =
      doc->add_annotation(0, image_spec({400, 200}, 128, 64, 20, 160, test_pixels(), 64, 32));
  ASSERT_TRUE(png) << png.error().message;
  const auto list = *doc->annotations(0);
  const AnnotationInfo* j = find_id(list, *jpeg);
  ASSERT_NE(j, nullptr);
  ASSERT_TRUE(j->stamp);
  EXPECT_EQ(j->stamp->kind, StampKind::kImage);
  EXPECT_TRUE(j->stamp->ours);
  EXPECT_TRUE(j->stamp->has_source);
  EXPECT_EQ(j->stamp->image_width_px, 80);
  EXPECT_EQ(j->stamp->image_height_px, 60);
  EXPECT_FALSE(j->has_color) << "이미지 도장은 /C 가 없다";
  const AnnotationInfo* p = find_id(list, *png);
  ASSERT_NE(p, nullptr);
  EXPECT_TRUE(p->stamp->has_source);
  EXPECT_EQ(p->stamp->opacity, 160);
  EXPECT_NEAR(p->stamp->angle, 20, 1e-6);
  const Bitmap before = render(*doc);
  EXPECT_TRUE(has_pixel_near(before, {150, 200}, 3, greenish));
  EXPECT_TRUE(has_pixel_near(before, {400 - 25, 200}, 12, bluish)) << "픽셀 도장 왼쪽 파랑 (돌림)";
  // 세션 안에서는 둘 다 돌릴 수 있다 (표의 소스)
  auto pc = doc->stamp_info(0, *png);
  ASSERT_TRUE(pc);
  ASSERT_TRUE(doc->set_stamp(0, *png, rotate_update(*pc, -20)));
  EXPECT_TRUE(has_pixel_near(render(*doc), {400 - 25, 200}, 12, bluish));
  // 저장 → 다시 열기: JPEG 은 /DCTDecode 바이트를 되읽어 돌릴 수 있고, PNG 는 소스가 없다
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "images.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->stamps_named, 0) << "이름 없는 도장";
  const auto bytes = onpdf::test::read_bytes(dir / "images.pdf");
  const std::string text(bytes.begin(), bytes.end());
  EXPECT_NE(text.find("/DCTDecode"), std::string::npos);
  EXPECT_NE(text.find("/SMask"), std::string::npos) << "PNG 알파";
  auto reopened = PdfiumDocument::open(dir / "images.pdf");
  ASSERT_TRUE(reopened);
  const auto back = *reopened->annotations(0);
  const AnnotationInfo* j2 = find_id(back, *jpeg);
  ASSERT_NE(j2, nullptr);
  ASSERT_TRUE(j2->stamp);
  EXPECT_TRUE(j2->stamp->ours);
  EXPECT_TRUE(j2->stamp->has_source);
  EXPECT_EQ(j2->stamp->image_width_px, 80);
  EXPECT_NEAR(j2->stamp->base_width, 120, 0.05);
  const AnnotationInfo* p2 = find_id(back, *png);
  ASSERT_NE(p2, nullptr);
  ASSERT_TRUE(p2->stamp);
  EXPECT_TRUE(p2->stamp->ours);
  EXPECT_FALSE(p2->stamp->has_source);
  EXPECT_EQ(p2->stamp->opacity, 160);
  EXPECT_NEAR(p2->stamp->angle, -20, 0.01);
  const auto d = block_mean_diff(render(*doc), render(*reopened));
  EXPECT_LE(d.mean, 0.5);
  EXPECT_LE(d.max, 8.0);
  auto jc = reopened->stamp_info(0, *jpeg);
  ASSERT_TRUE(jc);
  auto turned = reopened->set_stamp(0, *jpeg, rotate_update(*jc, 45));
  ASSERT_TRUE(turned) << turned.error().message;
  EXPECT_NEAR(reopened->stamp_info(0, *jpeg)->info.angle, 45, 1e-6);
  EXPECT_TRUE(has_pixel_near(render(*reopened), {150, 200}, 3, greenish));
  auto pcc = reopened->stamp_info(0, *png);
  ASSERT_TRUE(pcc);
  auto refused = reopened->set_stamp(0, *png, rotate_update(*pcc, 0));
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(refused.error().message, "stamp-source");
  // 소스가 없어도 옮기기·크기는 된다 (/Rect 만)
  ASSERT_TRUE(reopened->move_annotation(0, *png, {-100, 0}));
  EXPECT_TRUE(has_pixel_near(render(*reopened), {300 - 25, 200}, 12, bluish));
  // 이미지 도장에 색은 kInvalidArgument
  StampUpdate color;
  color.color = Color{255, 0, 0, 255};
  auto bad = reopened->set_stamp(0, *jpeg, color);
  ASSERT_FALSE(bad);
  EXPECT_EQ(bad.error().code, ErrorCode::kInvalidArgument);
}

TEST(StampAnnotation, RemoveRestoreTextAndImageBySnapshot) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto spec = text_spec({300, 400}, 160, 40, 10, 200);
  ASSERT_TRUE(spec);
  auto text_id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(text_id);
  auto png = doc->add_annotation(0, image_spec({150, 200}, 128, 64, 0, 255, test_pixels(), 64, 32));
  ASSERT_TRUE(png);
  const Bitmap before = render(*doc);
  for (const std::string& id : {*text_id, *png}) {
    auto snap = doc->snapshot_annotation(0, id);
    ASSERT_TRUE(snap) << snap.error().message;
    EXPECT_EQ(snap->kind, AnnotationKind::kStamp);
    ASSERT_TRUE(snap->stamp);
    EXPECT_TRUE(snap->stamp->ours);
    if (snap->stamp->kind == StampKind::kText) {
      EXPECT_FALSE(snap->appearance.empty()) << "우리 AP 원문을 보관";
    } else {
      ASSERT_TRUE(snap->stamp_image) << "표의 소스를 보관";
    }
    const auto d_same = block_mean_diff(before, render(*doc));
    EXPECT_LE(d_same.max, 0.0) << "스냅샷은 AP 를 지우지 않는다";
    ASSERT_TRUE(doc->remove_annotation(0, id));
    EXPECT_EQ(find_id(*doc->annotations(0), id), nullptr);
    ASSERT_TRUE(doc->restore_annotation(0, *snap));
    const auto restored = doc->annotations(0);  // 목록을 살려 둔다 (임시면 포인터가 댕글링)
    ASSERT_TRUE(restored);
    const AnnotationInfo* back = find_id(*restored, id);
    ASSERT_NE(back, nullptr);
    ASSERT_TRUE(back->stamp);
    EXPECT_TRUE(back->stamp->ours);
    EXPECT_EQ(back->stamp->kind, snap->stamp->kind);
    EXPECT_NEAR(back->stamp->angle, snap->stamp->angle, 1e-6);
    EXPECT_EQ(back->stamp->opacity, snap->stamp->opacity);
    EXPECT_TRUE(back->stamp->has_appearance);
  }
  const auto d = block_mean_diff(before, render(*doc));
  EXPECT_LE(d.mean, 0.1);
  EXPECT_LE(d.max, 2.0);
  // 되살린 도장도 계속 편집된다
  auto cur = doc->stamp_info(0, *text_id);
  ASSERT_TRUE(cur);
  ASSERT_TRUE(doc->set_stamp(0, *text_id, rotate_update(*cur, 0)));
  ASSERT_TRUE(doc->move_annotation(0, *png, {10, 10}));
}

TEST(StampAnnotation, FixtureForeignStampsMoveAndTokenDelete) {
  auto doc = PdfiumDocument::open(testdata("annotation-stamps.pdf"));
  ASSERT_TRUE(doc);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 3u);
  const AnnotationInfo* image = find_id(*list, "st-image");
  ASSERT_NE(image, nullptr);
  EXPECT_EQ(image->kind, AnnotationKind::kStamp);
  EXPECT_TRUE(image->editable);
  EXPECT_TRUE(image->has_appearance);
  ASSERT_TRUE(image->stamp);
  EXPECT_FALSE(image->stamp->ours);
  EXPECT_FALSE(image->stamp->has_source);
  EXPECT_EQ(image->stamp->name, "Approved");
  EXPECT_EQ(image->stamp->opacity, 255);
  EXPECT_NEAR(image->stamp->base_width, 128, 0.01);
  EXPECT_NEAR(image->stamp->base_height, 64, 0.01);
  EXPECT_EQ(image->contents, "승인 도장");
  EXPECT_EQ(image->author, "reviewer");
  EXPECT_TRUE(annotation_movable(*image));
  EXPECT_TRUE(annotation_resizable(*image));
  const AnnotationInfo* vector = find_id(*list, "st-vector");
  ASSERT_NE(vector, nullptr);
  EXPECT_EQ(vector->stamp->name, "Draft");
  EXPECT_EQ(vector->stamp->opacity, 153) << "/CA 0.6";
  EXPECT_NEAR(vector->opacity, 0.6f, 0.01f);
  const AnnotationInfo* name_only = find_id(*list, "st-name-only");
  ASSERT_NE(name_only, nullptr);
  EXPECT_FALSE(name_only->has_appearance);
  EXPECT_FALSE(name_only->editable);
  EXPECT_EQ(name_only->stamp->name, "Confidential");
  EXPECT_FALSE(annotation_movable(*name_only));
  EXPECT_FALSE(annotation_resizable(*name_only));
  // 그림: 이미지 도장 왼쪽 초록·오른쪽 파랑, 이름만 도장 자리는 희다
  const Bitmap before = render(*doc);
  EXPECT_TRUE(has_pixel_near(before, {72 + 32, 792 - 652}, 4, greenish));
  EXPECT_TRUE(has_pixel_near(before, {72 + 96, 792 - 652}, 4, bluish));
  EXPECT_EQ(count_in(before, {450, 792 - 684, 90, 64}, not_white), 0);
  // 편집 없는 저장: 재작성 없음, 다른 프로그램 도장은 그대로 (AP 생성도 건너뛴다)
  EXPECT_FALSE(doc->stamp_plan().has_value());
  EXPECT_EQ(*doc->ensure_annotation_appearances(), 0);
  // 회전·불투명도는 거절, 이름만 도장은 옮기기도 거절
  auto cur = doc->stamp_info(0, "st-image");
  ASSERT_TRUE(cur);
  StampUpdate turn;
  turn.angle = 15;
  auto refused = doc->set_stamp(0, "st-image", turn);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(refused.error().message, "foreign-stamp");
  StampUpdate fade;
  fade.opacity = 100;
  EXPECT_FALSE(doc->set_stamp(0, "st-vector", fade));
  auto no_ap = doc->move_annotation(0, "st-name-only", {10, 10});
  ASSERT_FALSE(no_ap);
  EXPECT_EQ(no_ap.error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(no_ap.error().message, "stamp-no-appearance");
  EXPECT_FALSE(doc->set_stamp(0, "st-name-only", StampUpdate{.rect = Rect{10, 10, 90, 64}}));
  // 옮기기·크기(/Rect 만): 그림이 그대로 따라온다, AP 재작성 없음
  const int rewrites = doc->appearance_rewrites();
  ASSERT_TRUE(doc->move_annotation(0, "st-image", {0, 200}));
  StampUpdate shrink;
  shrink.rect = Rect{250, 792 - 684, 80, 32};
  ASSERT_TRUE(doc->set_stamp(0, "st-vector", shrink));
  EXPECT_EQ(doc->appearance_rewrites(), rewrites);
  const Bitmap moved = render(*doc);
  EXPECT_TRUE(has_pixel_near(moved, {72 + 32, 792 - 652 + 200}, 4, greenish));
  EXPECT_FALSE(has_pixel_near(moved, {72 + 32, 792 - 652}, 4, greenish));
  auto vs = doc->stamp_info(0, "st-vector");
  ASSERT_TRUE(vs);
  EXPECT_NEAR(vs->info.base_width, 80, 0.01) << "다른 프로그램 도장의 크기 = 지금 /Rect";
  // 저장 → 다시 열기: 같은 그림, /Name 그대로, ours 아님
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "moved.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->stamps_named, 0);
  auto reopened = PdfiumDocument::open(dir / "moved.pdf");
  ASSERT_TRUE(reopened);
  const auto back = *reopened->annotations(0);
  EXPECT_EQ(find_id(back, "st-image")->stamp->name, "Approved");
  EXPECT_FALSE(find_id(back, "st-image")->stamp->ours);
  EXPECT_EQ(find_id(back, "st-name-only")->has_appearance, false);
  const auto d = block_mean_diff(moved, render(*reopened));
  EXPECT_LE(d.mean, 0.5);
  EXPECT_LE(d.max, 8.0);
  // 다른 프로그램 도장 삭제 = 상태 토큰: 되돌리면 /Resources 까지 그대로 (그림 같음)
  auto token = doc->remove_annotation_keeping_state(0, "st-image");
  ASSERT_TRUE(token) << token.error().message;
  EXPECT_EQ(find_id(*doc->annotations(0), "st-image"), nullptr);
  EXPECT_FALSE(has_pixel_near(render(*doc), {72 + 32, 792 - 652 + 200}, 4, greenish));
  ASSERT_TRUE(doc->restore_document_state(*token));
  doc->drop_document_state(*token);
  const auto after_restore = doc->annotations(0);
  ASSERT_TRUE(after_restore);
  const AnnotationInfo* again = find_id(*after_restore, "st-image");
  ASSERT_NE(again, nullptr);
  EXPECT_TRUE(again->has_appearance);
  const auto d2 = block_mean_diff(moved, render(*doc));
  EXPECT_LE(d2.max, 0.0);
  EXPECT_FALSE(doc->remove_annotation_keeping_state(0, "nope").has_value());
}

TEST(StampAnnotation, SignedDocumentSavesIncrementallyAndRefusesTokens) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_GT(doc->signature_count(), 0);
  auto spec = text_spec({300, 400}, 160, 40, 0, 255);
  ASSERT_TRUE(spec);
  auto id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(id) << id.error().message;
  auto refused = doc->remove_annotation_keeping_state(0, *id);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_NE(find_id(*doc->annotations(0), *id), nullptr) << "거절이면 지우지 않는다";
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;
  auto saved = save_document_safely(*doc, dir / "signed.pdf", incremental);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->incremental);
  EXPECT_EQ(saved->stamps_named, 0) << "증분 저장은 /Name 을 쓰지 않는다 (최선 노력)";
  auto reopened = PdfiumDocument::open(dir / "signed.pdf");
  ASSERT_TRUE(reopened);
  EXPECT_GT(reopened->signature_count(), 0);
  const auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* a = find_id(*list, *id);
  ASSERT_NE(a, nullptr);
  EXPECT_TRUE(a->has_appearance);
  ASSERT_TRUE(a->stamp);
  EXPECT_TRUE(a->stamp->ours) << "마크는 증분 저장에도 남는다";
  EXPECT_EQ(a->stamp->text->label, "APPROVED");
}

TEST(StampAnnotation, SaveCleansOrphanStreamsAfterRotations) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  // 이름 없는 도장: /Name 계획이 없어야 "정리 끔" 저장이 PDFium 산출물 그대로다 (계획이 있으면
  // 같은 qpdf 재작성이 돌아 미참조 객체가 어차피 빠진다)
  StampTextStyle unnamed = approved();
  unnamed.name.clear();
  auto spec = text_spec({300, 400}, 160, 40, 0, 255, unnamed);
  ASSERT_TRUE(spec);
  auto id = doc->add_annotation(0, *spec);
  ASSERT_TRUE(id);
  auto jpeg = doc->add_annotation(0, image_spec({150, 200}, 120, 90, 0, 255, test_jpeg(), 80, 60));
  ASSERT_TRUE(jpeg);
  for (int i = 1; i <= 4; ++i) {
    auto t = doc->stamp_info(0, *id);
    ASSERT_TRUE(t);
    ASSERT_TRUE(doc->set_stamp(0, *id, rotate_update(*t, 10.0 * i)));
    auto j = doc->stamp_info(0, *jpeg);
    ASSERT_TRUE(j);
    ASSERT_TRUE(doc->set_stamp(0, *jpeg, rotate_update(*j, -10.0 * i)));
  }
  EXPECT_TRUE(doc->needs_cleanup_rewrite());
  EXPECT_FALSE(doc->stamp_plan().has_value());
  const Bitmap before = render(*doc);
  ScopedTempDir dir;
  SaveOptions raw;
  raw.clean_unreferenced_fonts = false;
  auto kept = save_document_safely(*doc, dir / "raw.pdf", raw);
  ASSERT_TRUE(kept) << kept.error().message;
  auto cleaned = save_document_safely(*doc, dir / "clean.pdf", {});
  ASSERT_TRUE(cleaned) << cleaned.error().message;
  EXPECT_TRUE(cleaned->fonts_cleaned) << "정리 재작성이 돌았다";
  EXPECT_LT(cleaned->bytes, kept->bytes) << "고아 AP·이미지 XObject 가 빠진다";
  const auto image_count = [](const std::filesystem::path& file) {
    const auto bytes = onpdf::test::read_bytes(file);
    const std::string text(bytes.begin(), bytes.end());
    int images = 0;
    for (const char* needle : {"/Subtype /Image", "/Subtype/Image"})  // qpdf · PDFium 표기
      for (std::size_t pos = text.find(needle); pos != std::string::npos;
           pos = text.find(needle, pos + 1))
        ++images;
    return images;
  };
  EXPECT_GT(image_count(dir / "raw.pdf"), 1) << "PDFium 산출물에는 옛 이미지가 남는다";
  EXPECT_EQ(image_count(dir / "clean.pdf"), 1) << "이미지 도장 한 장분만 남는다";
  auto check = QpdfTools::check(dir / "clean.pdf");
  ASSERT_TRUE(check) << check.error().message;
  EXPECT_TRUE(check->warnings.empty());
  auto reopened = PdfiumDocument::open(dir / "clean.pdf");
  ASSERT_TRUE(reopened);
  const auto d = block_mean_diff(before, render(*reopened));
  EXPECT_LE(d.mean, 0.5);
  EXPECT_LE(d.max, 8.0);
  const auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* text_back = find_id(*list, *id);
  const AnnotationInfo* jpeg_back = find_id(*list, *jpeg);
  ASSERT_TRUE(text_back && text_back->stamp && jpeg_back && jpeg_back->stamp);
  EXPECT_NEAR(text_back->stamp->angle, 40, 0.01);
  EXPECT_NEAR(jpeg_back->stamp->angle, -40, 0.01);
}

}  // namespace
}  // namespace onpdf::engine

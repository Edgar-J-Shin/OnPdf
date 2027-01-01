// 어두운 종이 (#479): 휘도 반전 변환(순수)과 엔진 렌더의 그림 보존. 픽스처 dark-paper.pdf —
// 쪽 직속 그림(72,80 180×135 사용자 좌표)과 Form 안 그림(340,80 150×100), 외곽선 글 경로,
// 색 막대. 스파이크 tests/spike/dark_paper_spike.cpp 가 방식을 고른 근거다
#include "onpdf/core/image/dark_paper.h"

#include "onpdf/core/engine/pdfium_document.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace onpdf::image {
namespace {

using engine::DarkPaper;
using engine::PdfiumDocument;
using engine::RenderOptions;
using onpdf::test::read_bytes;
using onpdf::test::testdata;

const DarkPaper kColors{};  // 바탕 (30,30,28), 글 (236,235,230)

double linear(int c) {
  const double v = c / 255.0;
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
double luminance(const std::array<std::uint8_t, 3>& c) {
  return 0.2126 * linear(c[0]) + 0.7152 * linear(c[1]) + 0.0722 * linear(c[2]);
}
double contrast(const std::array<std::uint8_t, 3>& a, const std::array<std::uint8_t, 3>& b) {
  double x = luminance(a), y = luminance(b);
  if (x < y) std::swap(x, y);
  return (x + 0.05) / (y + 0.05);
}
double hue(const std::array<std::uint8_t, 3>& c) {
  const double r = c[0] / 255.0, g = c[1] / 255.0, b = c[2] / 255.0;
  const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
  if (d < 1e-6) return -1;
  double h = mx == r ? std::fmod((g - b) / d, 6.0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
  h *= 60;
  return h < 0 ? h + 360 : h;
}

Bitmap solid(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, int pad = 0) {
  Bitmap bm;
  bm.width = w;
  bm.height = h;
  bm.stride = w * 4 + pad;
  bm.pixels.assign(static_cast<std::size_t>(bm.stride) * static_cast<std::size_t>(h), 0x5A);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      std::uint8_t* p = bm.pixels.data() + y * bm.stride + x * 4;
      p[0] = b, p[1] = g, p[2] = r, p[3] = 200;
    }
  return bm;
}
std::array<std::uint8_t, 3> rgb_at(const Bitmap& bm, int x, int y) {
  const std::uint8_t* p = bm.row(y) + x * 4;
  return {p[2], p[1], p[0]};
}

TEST(DarkPaperTransform, WhiteBecomesBackgroundAndBlackBecomesText) {
  EXPECT_EQ(dark_paper_rgb(255, 255, 255, kColors), (std::array<std::uint8_t, 3>{30, 30, 28}));
  EXPECT_EQ(dark_paper_rgb(0, 0, 0, kColors), (std::array<std::uint8_t, 3>{236, 235, 230}));
  const auto mid = dark_paper_rgb(128, 128, 128, kColors);
  EXPECT_NEAR(mid[0], (30 + 236) / 2, 2);
}

TEST(DarkPaperTransform, ColoredTextStaysReadableAndKeepsHue) {
  const std::array<std::uint8_t, 3> bg{30, 30, 28};
  const auto blue = dark_paper_rgb(20, 60, 200, kColors);
  EXPECT_GE(contrast(blue, bg), 4.5);
  EXPECT_NEAR(hue(blue), hue({20, 60, 200}), 10.0);
  const auto red = dark_paper_rgb(220, 40, 40, kColors);
  EXPECT_NEAR(hue(red), 0.0, 5.0);
  const auto green = dark_paper_rgb(40, 160, 60, kColors);
  EXPECT_NEAR(hue(green), hue({40, 160, 60}), 5.0);
}

TEST(DarkPaperTransform, KeepRectsAlphaAndPaddingAreUntouched) {
  Bitmap bm = solid(10, 6, 255, 255, 255, /*pad=*/8);
  const std::vector<PixelRect> keep{{2, 1, 5, 3}, {4, 2, 7, 4}, {-5, -5, 0, 100}, {9, 5, 30, 30},
                                    {3, 3, 3, 9}};
  apply_dark_paper(bm, kColors, keep);
  const auto inside = [&](int x, int y) {
    for (const auto& k : keep)
      if (x >= k.x0 && x < k.x1 && y >= k.y0 && y < k.y1) return true;
    return false;
  };
  for (int y = 0; y < bm.height; ++y) {
    for (int x = 0; x < bm.width; ++x) {
      const auto want = inside(x, y) ? std::array<std::uint8_t, 3>{255, 255, 255}
                                     : std::array<std::uint8_t, 3>{30, 30, 28};
      EXPECT_EQ(rgb_at(bm, x, y), want) << x << "," << y;
      EXPECT_EQ(bm.row(y)[x * 4 + 3], 200);  // 알파
    }
    for (int k = 0; k < 8; ++k) EXPECT_EQ(bm.row(y)[bm.width * 4 + k], 0x5A);  // stride 여분
  }
}

TEST(DarkPaperTransform, EmptyBitmapIsANoOp) {
  Bitmap bm;
  apply_dark_paper(bm, kColors, {});
  EXPECT_TRUE(bm.pixels.empty());
}

// ---------------------------------------------------------------- 엔진
constexpr double kPageH = 792;

// 사용자 좌표 사각형 → 배율 s 비트맵 px (안쪽으로 inset)
struct Px {
  int x0, y0, x1, y1;
};
Px user_box(double l, double b, double r, double t, double s, int inset = 2) {
  return {static_cast<int>(l * s) + inset, static_cast<int>((kPageH - t) * s) + inset,
          static_cast<int>(r * s) - inset, static_cast<int>((kPageH - b) * s) - inset};
}
long differing(const Bitmap& a, const Bitmap& b, Px box) {
  long n = 0;
  for (int y = box.y0; y < box.y1; ++y)
    for (int x = box.x0; x < box.x1; ++x)
      if (std::memcmp(a.row(y) + x * 4, b.row(y) + x * 4, 3) != 0) ++n;
  return n;
}

RenderOptions dark(float scale) {
  RenderOptions o;
  o.scale = scale;
  o.dark_paper = kColors;
  return o;
}

TEST(DarkPaperRender, PicturesKeepTheirColorsAndPaperTurnsDark) {
  auto doc = PdfiumDocument::open(testdata("dark-paper.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  RenderOptions plain;
  plain.scale = 1.5f;
  auto normal = doc->render_page(0, plain);
  auto darkened = doc->render_page(0, dark(1.5f));
  ASSERT_TRUE(normal && darkened);
  ASSERT_EQ(normal->width, darkened->width);
  // 쪽 직속 그림·Form 안 그림은 원래 픽셀
  EXPECT_EQ(differing(*normal, *darkened, user_box(72, 80, 252, 215, 1.5)), 0);
  EXPECT_EQ(differing(*normal, *darkened, user_box(340, 80, 490, 180, 1.5)), 0);
  // 여백은 바탕색, 외곽선 글(검은 채움 경로)은 글 색
  EXPECT_EQ(rgb_at(*darkened, 5, 5), (std::array<std::uint8_t, 3>{30, 30, 28}));
  EXPECT_EQ(rgb_at(*darkened, static_cast<int>(74 * 1.5), static_cast<int>((kPageH - 670) * 1.5)),
            (std::array<std::uint8_t, 3>{236, 235, 230}));
  // 흰 사각형도 바탕색 (그림이 아니다)
  EXPECT_EQ(rgb_at(*darkened, static_cast<int>(520 * 1.5), static_cast<int>((kPageH - 490) * 1.5)),
            (std::array<std::uint8_t, 3>{30, 30, 28}));
}

TEST(DarkPaperRender, TilesMatchTheWholePage) {
  auto doc = PdfiumDocument::open(testdata("dark-paper.pdf"));
  ASSERT_TRUE(doc);
  const float s = 1.25f;
  auto whole = doc->render_page(0, dark(s));
  ASSERT_TRUE(whole);
  const int tile = 256;
  long diff = 0;
  for (int ty = 0; ty < whole->height; ty += tile) {
    for (int tx = 0; tx < whole->width; tx += tile) {
      const int tw = std::min(tile, whole->width - tx), th = std::min(tile, whole->height - ty);
      const Rect region{double(tx), double(ty), double(tw), double(th)};
      auto part = doc->render_region(0, dark(s), region);
      ASSERT_TRUE(part) << part.error().message;
      for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x) {
          const std::uint8_t* p = whole->row(ty + y) + (tx + x) * 4;
          const std::uint8_t* q = part->row(y) + x * 4;
          if (std::abs(p[0] - q[0]) > 8 || std::abs(p[1] - q[1]) > 8 || std::abs(p[2] - q[2]) > 8)
            ++diff;
        }
    }
  }
  // 타일 경계의 AGG 클리핑 차이(tile_stitch_test 0.1% 상한)
  EXPECT_LE(diff, whole->width * whole->height / 1000);
}

TEST(DarkPaperRender, CachedRenderPageGivesTheSameResult) {
  auto doc = PdfiumDocument::open(testdata("dark-paper.pdf"));
  ASSERT_TRUE(doc);
  doc->set_render_page_cache(2);  // 렌더 자식과 같은 설정 — 사각형을 쪽 핸들과 함께 보관
  auto first = doc->render_region(0, dark(1.0f), Rect{0, 0, 300, 300});
  auto second = doc->render_region(0, dark(1.0f), Rect{0, 0, 300, 300});
  ASSERT_TRUE(first && second);
  EXPECT_EQ(first->pixels, second->pixels);
  auto other = PdfiumDocument::open(testdata("dark-paper.pdf"));
  ASSERT_TRUE(other);
  auto uncached = other->render_region(0, dark(1.0f), Rect{0, 0, 300, 300});
  ASSERT_TRUE(uncached);
  EXPECT_EQ(first->pixels, uncached->pixels);
}

TEST(DarkPaperRender, ImageStampAndScannedPageAreUntouched) {
  {
    auto doc = PdfiumDocument::open(testdata("annotation-stamps.pdf"));
    ASSERT_TRUE(doc);
    auto list = doc->annotations(0);
    ASSERT_TRUE(list);
    const engine::AnnotationInfo* image = nullptr;
    for (const auto& a : *list)
      if (a.id == "st-image") image = &a;
    ASSERT_NE(image, nullptr);
    RenderOptions plain;
    auto normal = doc->render_page(0, plain);
    auto darkened = doc->render_page(0, dark(1.0f));
    ASSERT_TRUE(normal && darkened);
    const Px box{static_cast<int>(image->rect.x) + 1, static_cast<int>(image->rect.y) + 1,
                 static_cast<int>(image->rect.x + image->rect.w) - 1,
                 static_cast<int>(image->rect.y + image->rect.h) - 1};
    EXPECT_EQ(differing(*normal, *darkened, box), 0);
  }
  {
    auto doc = PdfiumDocument::open(testdata("scanned.pdf"));
    ASSERT_TRUE(doc);
    RenderOptions plain;
    auto normal = doc->render_page(0, plain);
    auto darkened = doc->render_page(0, dark(1.0f));
    ASSERT_TRUE(normal && darkened);
    EXPECT_EQ(normal->pixels, darkened->pixels);  // 쪽 전체가 그림 (PRD: 스캔본은 그대로)
  }
}

// 숨긴 주석은 그려지지 않으므로 그 자리도 어두운 종이 — 밝은 사각형이 남지 않는다 (리뷰 W-1)
TEST(DarkPaperRender, HiddenImageStampLeavesNoLightBox) {
  auto bytes = read_bytes(testdata("annotation-stamps.pdf"));
  const std::string from = "/F 4 /P 3 0 R /NM (st-image)";
  const std::string to = "/F 6 /P 3 0 R /NM (st-image)";  // 같은 길이 — xref 그대로 (Print|Hidden)
  auto at = std::search(bytes.begin(), bytes.end(), from.begin(), from.end());
  ASSERT_NE(at, bytes.end());
  std::copy(to.begin(), to.end(), at);
  auto doc = PdfiumDocument::open_from_memory(std::move(bytes));
  ASSERT_TRUE(doc);
  auto darkened = doc->render_page(0, dark(1.0f));
  ASSERT_TRUE(darkened);
  // st-image /Rect [72 620 200 684] — 숨겼으므로 쪽 바탕(흰색)이 어두운 종이 색이 된다
  const Px box = user_box(72, 620, 200, 684, 1.0);
  for (int y = box.y0; y < box.y1; ++y)
    for (int x = box.x0; x < box.x1; ++x)
      ASSERT_EQ(rgb_at(*darkened, x, y), (std::array<std::uint8_t, 3>{30, 30, 28})) << x << ","
                                                                                   << y;
}

TEST(DarkPaperRender, RotatedRenderIsRefused) {
  auto doc = PdfiumDocument::open(testdata("dark-paper.pdf"));
  ASSERT_TRUE(doc);
  RenderOptions o = dark(1.0f);
  o.rotation = 90;
  auto r = doc->render_page(0, o);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kInvalidArgument);
}

}  // namespace
}  // namespace onpdf::image

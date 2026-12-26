// FreeText 외형 본문 빌더 (#390, PDFium 없음): 연산자 순서·좌표 범위·줄바꿈·정렬·생략 규칙·없는
// 글자·결정성, FontFace::glyph_outline
#include "onpdf/edit/freetext_appearance.h"

#include "onpdf/edit/text_layout.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace onpdf::edit {
namespace {

using engine::Color;
using engine::FreeTextStyle;
using engine::TextAlign;
using onpdf::test::testdata;

std::shared_ptr<const FontFace> test_font() {
  static const auto face = [] {
    auto loaded = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    EXPECT_TRUE(loaded);
    return loaded ? *loaded : nullptr;
  }();
  return face;
}

FreeTextStyle styled() {
  FreeTextStyle s;
  s.text_color = {255, 0, 0, 255};
  s.font_size = 12.0;
  s.fill = Color{255, 255, 0, 255};
  s.border_width = 2.0;
  s.opacity = 128;
  return s;
}

int count(const std::string& body, const std::string& needle) {
  int n = 0;
  for (std::size_t pos = body.find(needle); pos != std::string::npos;
       pos = body.find(needle, pos + needle.size()))
    ++n;
  return n;
}

// 경로 연산자(m·l·c)의 좌표 전부
std::vector<std::pair<double, double>> path_points(const std::string& body) {
  std::vector<std::pair<double, double>> out;
  std::istringstream in(body);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    const char op = line.back();
    if (op != 'm' && op != 'l' && op != 'c') continue;
    std::istringstream nums(line.substr(0, line.size() - 1));
    std::vector<double> v;
    double d = 0;
    while (nums >> d) v.push_back(d);
    for (std::size_t i = 0; i + 1 < v.size(); i += 2) out.emplace_back(v[i], v[i + 1]);
  }
  return out;
}

int glyphs_with_ink(const FontFace& face, std::string_view text, double size) {
  int n = 0;
  for (const ShapedGlyph& g : face.shape(text, size).glyphs)
    if (!face.glyph_outline(g.gid).empty()) ++n;
  return n;
}

TEST(FreeTextAppearance, LatinLineHasFillBorderClipAndGlyphPaths) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto body = build_freetext_appearance(styled(), 200, 50, "Hello box", *face);
  ASSERT_TRUE(body) << body.error().message;
  const std::string& s = *body;
  EXPECT_EQ(s.rfind("/GS gs\n", 0), 0u) << "불투명도 < 255 면 첫 줄";
  const auto fill = s.find(" re f\n"), border = s.find(" re S\n"), clip = s.find(" re W n\n");
  ASSERT_NE(fill, std::string::npos);
  ASSERT_NE(border, std::string::npos);
  ASSERT_NE(clip, std::string::npos);
  EXPECT_LT(fill, border);
  EXPECT_LT(border, clip);
  EXPECT_NE(s.find("1 1 0 rg\n0 0 200 50 re f"), std::string::npos) << "채움은 상자 전체";
  EXPECT_NE(s.find("1 0 0 RG 2 w\n1 1 198 48 re S"), std::string::npos) << "테두리는 폭/2 안쪽";
  EXPECT_NE(s.find("4 4 192 42 re W n"), std::string::npos) << "클립 = 테두리 + 2pt 여백";
  EXPECT_TRUE(s.ends_with("f\n"));
  // 글리프 경로 수 = 잉크 있는 글리프 수, 좌표는 상자 안
  EXPECT_EQ(count(s, "f\n") - 1, glyphs_with_ink(*face, "Hello box", 12));
  const auto points = path_points(s);
  ASSERT_FALSE(points.empty());
  for (const auto& [x, y] : points) {
    EXPECT_GE(x, 3.9);
    EXPECT_LE(x, 196.1);
    EXPECT_GE(y, 3.9);
    EXPECT_LE(y, 46.1);
  }
}

TEST(FreeTextAppearance, WrapsLikeLayoutText) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  FreeTextStyle style = styled();
  style.fill.reset();
  const std::string text = "The quick brown fox jumps over the lazy dog";
  auto narrow = build_freetext_appearance(style, 120, 200, text, *face);
  auto wide = build_freetext_appearance(style, 600, 200, text, *face);
  ASSERT_TRUE(narrow && wide);
  const double inset = freetext_inset(style);
  const TextLayout layout =
      layout_text(*face, text, 12, {inset, inset}, kFreeTextLineSpacing, 120 - 2 * inset);
  EXPECT_GE(layout.lines.size(), 3u);
  // 글리프 수는 같고(공백 글리프는 경로가 없다) 기준선 y 는 줄 수만큼
  EXPECT_EQ(count(*narrow, "f\n"), count(*wide, "f\n"));
  std::vector<double> ys;
  for (const auto& [x, y] : path_points(*narrow)) ys.push_back(y);
  const double lowest = *std::min_element(ys.begin(), ys.end());
  const double highest = *std::max_element(ys.begin(), ys.end());
  EXPECT_GT(highest - lowest, 1.2 * 12 * static_cast<double>(layout.lines.size() - 1));
  std::vector<double> wide_ys;
  for (const auto& [x, y] : path_points(*wide)) wide_ys.push_back(y);
  EXPECT_LT(*std::max_element(wide_ys.begin(), wide_ys.end()) -
                *std::min_element(wide_ys.begin(), wide_ys.end()),
            1.2 * 12)
      << "넓은 상자는 한 줄";
}

TEST(FreeTextAppearance, AlignmentMovesTheFirstGlyph) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  FreeTextStyle style = styled();
  const auto first_x = [&](TextAlign align) {
    style.align = align;
    auto body = build_freetext_appearance(style, 300, 40, "Hi", *face);
    EXPECT_TRUE(body);
    const auto points = path_points(body ? *body : std::string{});
    double min_x = 1e9;
    for (const auto& [x, y] : points) min_x = std::min(min_x, x);
    return min_x;
  };
  const double left = first_x(TextAlign::kLeft), center = first_x(TextAlign::kCenter),
               right = first_x(TextAlign::kRight);
  EXPECT_LT(left, center);
  EXPECT_LT(center, right);
  EXPECT_NEAR(center - left, right - center, 0.5);
}

TEST(FreeTextAppearance, OmitsFillBorderAndAlphaWhenNotSet) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  FreeTextStyle plain;
  plain.border_width = 0.0;
  auto body = build_freetext_appearance(plain, 100, 30, "abc", *face);
  ASSERT_TRUE(body);
  EXPECT_EQ(body->find("/GS gs"), std::string::npos);
  EXPECT_EQ(body->find(" re f\n"), std::string::npos);
  // 채움 없는 상자는 불투명도가 있어도 /GS 를 쓰지 않는다 (/CA 가 써지지 않는다 — 리뷰 W1)
  FreeTextStyle half = plain;
  half.opacity = 128;
  auto half_body = build_freetext_appearance(half, 100, 30, "abc", *face);
  ASSERT_TRUE(half_body);
  EXPECT_EQ(half_body->find("/GS gs"), std::string::npos);
  EXPECT_EQ(body->find(" re S\n"), std::string::npos);
  EXPECT_NE(body->find("2 2 96 26 re W n\n0 0 0 rg\n"), std::string::npos);
  // 빈 글 + 채움: 채움만
  FreeTextStyle filled = plain;
  filled.fill = Color{0, 0, 255, 255};
  auto empty = build_freetext_appearance(filled, 100, 30, "", *face);
  ASSERT_TRUE(empty);
  EXPECT_EQ(*empty, "0 0 1 rg\n0 0 100 30 re f\n");
}

TEST(FreeTextAppearance, RejectsMissingGlyphsAndBadInput) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto missing = build_freetext_appearance(styled(), 100, 30, "Hello ★", *face);
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, ErrorCode::kInvalidArgument);
  EXPECT_NE(missing.error().message.find("★"), std::string::npos);
  EXPECT_FALSE(build_freetext_appearance(styled(), 0, 30, "a", *face));
  FreeTextStyle zero = styled();
  zero.font_size = 0;
  EXPECT_FALSE(build_freetext_appearance(zero, 100, 30, "a", *face));
}

TEST(FreeTextAppearance, IsDeterministicAndHandlesKorean) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto a = build_freetext_appearance(styled(), 200, 60, "한글 텍스트\nabc", *face);
  auto b = build_freetext_appearance(styled(), 200, 60, "한글 텍스트\nabc", *face);
  ASSERT_TRUE(a && b);
  EXPECT_EQ(*a, *b);
  EXPECT_EQ(count(*a, "f\n") - 1, glyphs_with_ink(*face, "한글 텍스트", 12) +
                                      glyphs_with_ink(*face, "abc", 12));
  // 로캘 무관 숫자 (소수점은 '.')
  EXPECT_EQ(a->find(','), std::string::npos);
}

TEST(FreeTextAppearance, TypewriterRectFitsText) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  FreeTextStyle style;
  style.border_width = 0.0;
  style.font_size = 12.0;
  const Rect one = typewriter_rect(style, {100, 200}, "Hello", *face);
  const double width = face->shape("Hello", 12).width;
  EXPECT_DOUBLE_EQ(one.x, 100);
  EXPECT_DOUBLE_EQ(one.y, 200);
  EXPECT_NEAR(one.w, width + 2 * kFreeTextPaddingPt, 0.01);
  const ShapedText metrics = face->shape("Hello", 12);
  EXPECT_NEAR(one.h, metrics.ascent + metrics.descent + 2 * kFreeTextPaddingPt, 0.01);
  const Rect two = typewriter_rect(style, {100, 200}, "Hello\nWorld", *face);
  EXPECT_NEAR(two.h - one.h, kFreeTextLineSpacing * 12, 0.01);
  const Rect empty = typewriter_rect(style, {0, 0}, "", *face);
  EXPECT_GT(empty.w, 0);
  EXPECT_GT(empty.h, 0);
}

TEST(FontFace, GlyphOutlineHasContoursAndIsCached) {
  auto face = test_font();
  ASSERT_NE(face, nullptr);
  const auto o = face->shape("o", 12).glyphs;
  ASSERT_EQ(o.size(), 1u);
  const std::vector<OutlineOp>& ops = face->glyph_outline(o[0].gid);
  int moves = 0, closes = 0, cubics = 0;
  for (const OutlineOp& op : ops) {
    moves += op.kind == OutlineOp::Kind::kMove;
    closes += op.kind == OutlineOp::Kind::kClose;
    cubics += op.kind == OutlineOp::Kind::kCubic;
  }
  EXPECT_EQ(moves, 2) << "'o' 는 바깥·안 윤곽 둘";
  EXPECT_EQ(closes, 2);
  EXPECT_GT(cubics, 0) << "2차 곡선은 3차로 온다";
  for (const OutlineOp& op : ops) {
    for (std::size_t i = 0; i < 3; ++i) {
      EXPECT_GE(op.x[i], -200.0);
      EXPECT_LE(op.x[i], 1200.0);
    }
  }
  EXPECT_EQ(&face->glyph_outline(o[0].gid), &ops) << "같은 참조 (캐시)";
  const auto space = face->shape(" ", 12).glyphs;
  ASSERT_EQ(space.size(), 1u);
  EXPECT_TRUE(face->glyph_outline(space[0].gid).empty());
  EXPECT_TRUE(face->glyph_outline(1'000'000).empty());
}

}  // namespace
}  // namespace onpdf::edit

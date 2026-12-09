// 쪽 꾸밈 (#260): 설정·쪽 선택·자리표시·배치(순수), 엔진(회전·알파·deco 마크·목록 제외), Command
// 실행→취소→재실행·교체·지우기·위험 쪽 건너뜀, 저장 왕복
#include "onpdf/edit/page_decorations.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/page_decoration_command.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf {
namespace {

using edit::DecoAnchor;
using edit::PageDecorationSpec;
using engine::PdfiumDocument;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

std::shared_ptr<const edit::FontFace> font() {
  static auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  return face ? *face : nullptr;
}

PageDecorationSpec sample() {
  PageDecorationSpec s;
  s.number = true;
  s.number_format = "- {page} -";
  s.texts[static_cast<std::size_t>(DecoAnchor::kTopLeft)] = "한글 제목";
  s.texts[static_cast<std::size_t>(DecoAnchor::kBottomRight)] = "{page} / {pages}";
  s.watermark = "DRAFT";
  return s;
}

// 쪽마다 "role" 개수 요약 (엔진)
std::vector<std::string> roles(const PdfiumDocument& doc, int page) {
  std::vector<std::string> out;
  for (const auto& d : *doc.page_decorations(page)) out.push_back(d.role);
  return out;
}

int decorated_pages(const PdfiumDocument& doc) {
  int n = 0;
  for (int p = 0; p < doc.page_count(); ++p) n += doc.page_decorations(p)->empty() ? 0 : 1;
  return n;
}

// ---------------------------------------------------------------- 순수 함수

TEST(PageDecorationSpec, SerializeRoundTrip) {
  PageDecorationSpec s = sample();
  s.ranges = "2-4";
  s.subset = edit::PageSubset::kEven;
  s.start = 7;
  s.watermark = "대외비\n줄 둘";
  s.texts[1] = "a\\b";
  s.watermark_color = {255, 0, 0, 80};
  auto parsed = edit::parse_decorations(edit::serialize_decorations(s));
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(*parsed, s);
  EXPECT_FALSE(edit::parse_decorations("number=1\n").has_value());  // 판 없음
  EXPECT_FALSE(edit::parse_decorations("v=1\nnanchor=9\n").has_value());
  EXPECT_TRUE(edit::parse_decorations("v=1\nfuture_key=x\n").has_value());  // 모르는 키는 무시
}

// 리뷰 C1: 숫자는 로캘과 무관하게 점 소수점, 음수·소수 셋째 자리까지 왕복
TEST(PageDecorationSpec, NumbersAreLocaleIndependent) {
  PageDecorationSpec s;
  s.size = 10.5;
  s.margin = 0.125;
  s.watermark_angle = -45.75;
  s.watermark_size = 0;
  const std::string text = edit::serialize_decorations(s);
  EXPECT_NE(text.find("size=10.5\n"), std::string::npos) << text;
  EXPECT_NE(text.find("wangle=-45.75\n"), std::string::npos) << text;
  auto parsed = edit::parse_decorations(text);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(*parsed, s);
  EXPECT_FALSE(edit::parse_decorations("v=1\nsize=10,5\n").has_value());
}

TEST(PageDecorationSpec, WhitespaceOnlyTextIsEmpty) {
  PageDecorationSpec s;
  s.watermark = "\n \n";
  s.texts[2] = "  ";
  EXPECT_TRUE(s.empty());
  s.texts[2] = " x ";
  EXPECT_FALSE(s.empty());
}

TEST(PageDecorationSpec, SelectsRangesAndParity) {
  PageDecorationSpec s;
  EXPECT_EQ(*edit::select_decoration_pages(s, 4), (std::vector<int>{0, 1, 2, 3}));
  s.subset = edit::PageSubset::kOdd;
  EXPECT_EQ(*edit::select_decoration_pages(s, 4), (std::vector<int>{0, 2}));
  s.subset = edit::PageSubset::kEven;
  s.ranges = "2-4";
  EXPECT_EQ(*edit::select_decoration_pages(s, 4), (std::vector<int>{1, 3}));
  s.ranges = "9";
  EXPECT_FALSE(edit::select_decoration_pages(s, 4).has_value());
}

TEST(PageDecorationSpec, ExpandsPlaceholders) {
  const edit::DecorationContext ctx{"2026-12-09", "보고서.pdf"};
  EXPECT_EQ(edit::expand_placeholders("{page} / {pages} {date} {file} {other}", 3, 9, ctx),
            "3 / 9 2026-12-09 보고서.pdf {other}");
}

TEST(PageDecorationLayout, AnchorsAndCenteredWatermark) {
  ASSERT_NE(font(), nullptr);
  PageDecorationSpec s;
  s.texts[static_cast<std::size_t>(DecoAnchor::kTopLeft)] = "ABC";
  s.number = true;  // 아래 가운데
  s.watermark = "DRAFT";
  s.watermark_angle = 0;
  const engine::PageSize page{612, 792};
  auto lines = edit::layout_page_decorations(s, page, 5, 9, {}, *font());
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[0].role, "header");
  EXPECT_NEAR(lines[0].origin.x, 36.0, 1e-9);
  EXPECT_NEAR(lines[0].origin.y, 36.0 + lines[0].shaped.ascent, 1e-9);
  EXPECT_EQ(lines[1].role, "number");
  EXPECT_EQ(lines[1].text, "5");
  EXPECT_NEAR(lines[1].origin.x + lines[1].shaped.width / 2.0, 306.0, 1e-6);  // 가운데
  EXPECT_NEAR(lines[1].origin.y, 792.0 - 36.0 - lines[1].shaped.descent, 1e-9);
  const auto& w = lines[2];
  EXPECT_EQ(w.role, "watermark");
  // 0° 면 가로 가운데 — 잉크 상자로 맞추므로 진행 폭 가운데와는 옆 여백만큼 다르다
  EXPECT_NEAR(w.origin.x + w.shaped.width / 2.0, 306.0, 0.05 * w.size);
  EXPECT_GT(w.size, 50.0);  // 자동 크기
}

// ---------------------------------------------------------------- 엔진 + Command (PDFium)

TEST(PageDecorationCommand, AppliesOnEveryPageWithOneSubsetAndRoundTrips) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  edit::ApplyPageDecorationsCommand apply(sample(), font(), {});
  auto done = apply.execute(*doc);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_EQ(done->pages, (std::vector<int>{0, 1, 2, 3}));
  EXPECT_EQ(apply.decorated_pages(), 4);
  for (int p = 0; p < 4; ++p) {
    EXPECT_EQ(roles(*doc, p), (std::vector<std::string>{"header", "number", "footer", "watermark"}))
        << p;
    EXPECT_TRUE(doc->text_objects(p)->empty()) << "decorations are not text boxes";
  }
  // 첫 객체의 설정 원문으로 설정을 되읽는다
  auto first = doc->page_decorations(2);
  ASSERT_FALSE(first->empty());
  auto parsed = edit::parse_decorations(first->front().config);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(*parsed, sample());
  // 추출: 번호·머리말·오른쪽 꼬리말
  auto text = doc->load_text(3);
  ASSERT_TRUE(text.has_value());
  const std::string all = text->all_text();
  EXPECT_NE(all.find("- 4 -"), std::string::npos) << all;
  EXPECT_NE(all.find("4 / 4"), std::string::npos) << all;
  EXPECT_NE(all.find("한글 제목"), std::string::npos) << all;

  ASSERT_TRUE(apply.undo(*doc).has_value());
  EXPECT_EQ(decorated_pages(*doc), 0);
  ASSERT_TRUE(apply.execute(*doc).has_value());
  EXPECT_EQ(decorated_pages(*doc), 4);

  // 저장: 서브셋 글꼴 하나, qpdf 경고 0, 다시 열어도 꾸밈
  ScopedTempDir dir;
  const auto out = dir / "deco.pdf";
  auto saved = engine::save_document_safely(*doc, out, {});
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  auto census = engine::QpdfTools::font_census(out);
  ASSERT_TRUE(census.has_value());
  EXPECT_EQ(census->cid_type2, 1);
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check.has_value());
  EXPECT_TRUE(check->warnings.empty());
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(decorated_pages(*reopened), 4);
  apply.discard(*doc);
}

TEST(PageDecorationCommand, WatermarkIsCenteredRotatedAndTranslucent) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  PageDecorationSpec s;
  s.watermark = "DRAFT";
  s.watermark_angle = 45;
  s.watermark_color = {255, 0, 0, 64};
  edit::ApplyPageDecorationsCommand apply(s, font(), {});
  ASSERT_TRUE(apply.execute(*doc).has_value());
  for (int p = 0; p < doc->page_count(); ++p) {
    auto text = doc->load_text(p);
    ASSERT_TRUE(text.has_value());
    // 워터마크 글자 상자들의 합집합 중심 ≈ 보이는 쪽 중심 (회전 쪽·CropBox 쪽 포함)
    double l = 1e9, t = 1e9, r = -1e9, b = -1e9;
    for (const auto& c : text->chars) {
      if (c.code != U'D' && c.code != U'R' && c.code != U'A' && c.code != U'F' && c.code != U'T')
        continue;
      l = std::min(l, c.box.x);
      t = std::min(t, c.box.y);
      r = std::max(r, c.box.x + c.box.w);
      b = std::max(b, c.box.y + c.box.h);
    }
    const auto size = doc->page_size(p);
    EXPECT_NEAR((l + r) / 2.0, size->width / 2.0, 2.0) << p;
    EXPECT_NEAR((t + b) / 2.0, size->height / 2.0, 2.0) << p;
    EXPECT_GT(b - t, 100.0) << p << ": 45° — the box is tall as well as wide";
  }
  // 저장본에 채움 알파 ExtGState
  ScopedTempDir dir;
  const auto out = dir / "wm.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, out, {}).has_value());
  auto content = engine::QpdfTools::page_content(test::read_bytes(out), {}, 0);
  ASSERT_TRUE(content.has_value());
  EXPECT_NE(content->find(" gs"), std::string::npos) << *content;
  apply.discard(*doc);
}

TEST(PageDecorationCommand, ReplaceAndClearAreOneStep) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  edit::ApplyPageDecorationsCommand first(sample(), font(), {});
  ASSERT_TRUE(first.execute(*doc).has_value());
  PageDecorationSpec numbers;
  numbers.number = true;
  numbers.ranges = "2-3";
  edit::ApplyPageDecorationsCommand replace(numbers, font(), {});
  ASSERT_TRUE(replace.execute(*doc).has_value());
  EXPECT_TRUE(roles(*doc, 0).empty());
  EXPECT_EQ(roles(*doc, 1), (std::vector<std::string>{"number"}));
  EXPECT_EQ(replace.removed_pages(), 4);
  edit::ApplyPageDecorationsCommand clear(std::nullopt, font(), {});
  ASSERT_TRUE(clear.execute(*doc).has_value());
  EXPECT_EQ(decorated_pages(*doc), 0);
  ASSERT_TRUE(clear.undo(*doc).has_value());
  EXPECT_EQ(decorated_pages(*doc), 2);
  ASSERT_TRUE(replace.undo(*doc).has_value());
  EXPECT_EQ(decorated_pages(*doc), 4);
  EXPECT_EQ(roles(*doc, 0).size(), 4u);
  ASSERT_TRUE(replace.execute(*doc).has_value());  // 다시 실행
  EXPECT_EQ(decorated_pages(*doc), 2);
  for (auto* c : {&clear, &replace, &first}) c->discard(*doc);
}

TEST(PageDecorationCommand, NothingToChangeAndMissingGlyphsFail) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  edit::ApplyPageDecorationsCommand clear(std::nullopt, font(), {});
  EXPECT_FALSE(clear.execute(*doc).has_value());  // 지울 것이 없다
  PageDecorationSpec s;
  s.watermark = "漢";  // 테스트 서브셋 글꼴에 없는 글자
  edit::ApplyPageDecorationsCommand missing(s, font(), {});
  auto r = missing.execute(*doc);
  ASSERT_FALSE(r.has_value());
  EXPECT_NE(r.error().message.find("missing"), std::string::npos);
  EXPECT_EQ(decorated_pages(*doc), 0);
}

// ---------------------------------------------------------------- 가짜 문서

TEST(PageDecorationCommandFake, SkipsRefusedPagesAndRoundTrips) {
  test::FakeDocument doc({{612, 792}, {612, 792}, {612, 792}});
  doc.refused_pages = {1};
  PageDecorationSpec s;
  s.number = true;
  edit::ApplyPageDecorationsCommand apply(s, font(), {});
  ASSERT_TRUE(apply.execute(doc).has_value());
  EXPECT_EQ(apply.skipped_pages(), 1);
  EXPECT_EQ(doc.decoration_dump(0), (std::vector<std::string>{"number:1"}));
  EXPECT_TRUE(doc.decoration_dump(1).empty());
  EXPECT_EQ(doc.decoration_dump(2), (std::vector<std::string>{"number:3"}));  // 번호는 센다
  EXPECT_EQ(doc.font_count(), 1);
  ASSERT_TRUE(apply.undo(doc).has_value());
  EXPECT_TRUE(doc.decoration_dump(0).empty());
  ASSERT_TRUE(apply.execute(doc).has_value());
  EXPECT_EQ(doc.decoration_dump(2), (std::vector<std::string>{"number:3"}));
}

}  // namespace
}  // namespace onpdf

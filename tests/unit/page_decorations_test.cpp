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

// 100×60 빨간 타원 + 바깥 투명 (직선 알파 BGRA) — 이미지 워터마크 테스트용 (#268)
std::shared_ptr<const edit::DecorationImageSource> test_image() {
  engine::ImagePixels px;
  px.width = 100;
  px.height = 60;
  px.bgra.resize(100 * 60 * 4);
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 100; ++x) {
      const double dx = (x - 49.5) / 50.0, dy = (y - 29.5) / 30.0;
      std::uint8_t* p = &px.bgra[static_cast<std::size_t>((y * 100 + x) * 4)];
      p[0] = 0;
      p[1] = 0;
      p[2] = 230;
      p[3] = dx * dx + dy * dy < 1.0 ? 255 : 0;
    }
  return std::make_shared<const edit::DecorationImageSource>(std::move(px));
}

edit::DecorationImageRef image_ref(const edit::DecorationImageSource& source, double angle = 0,
                                   int opacity = 50) {
  edit::DecorationImageRef ref;
  ref.fingerprint = edit::image_fingerprint(source);
  ref.width_px = 100;
  ref.height_px = 60;
  ref.angle = angle;
  ref.opacity = opacity;
  return ref;
}

int count_role(const PdfiumDocument& doc, int page, const char* role) {
  int n = 0;
  for (const auto& d : *doc.page_decorations(page)) n += d.role == role ? 1 : 0;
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

// ---------------------------------------------------------------- #268 로마 숫자·이미지·범위만

TEST(PageDecorationSpec, RomanNumerals) {
  EXPECT_EQ(edit::to_roman(1, false), "i");
  EXPECT_EQ(edit::to_roman(4, false), "iv");
  EXPECT_EQ(edit::to_roman(9, true), "IX");
  EXPECT_EQ(edit::to_roman(14, false), "xiv");
  EXPECT_EQ(edit::to_roman(40, true), "XL");
  EXPECT_EQ(edit::to_roman(90, true), "XC");
  EXPECT_EQ(edit::to_roman(400, true), "CD");
  EXPECT_EQ(edit::to_roman(1994, true), "MCMXCIV");
  EXPECT_EQ(edit::to_roman(3999, true), "MMMCMXCIX");
  EXPECT_EQ(edit::to_roman(0, true), "0");  // 범위 밖은 아라비아
  EXPECT_EQ(edit::to_roman(4000, true), "4000");
  EXPECT_EQ(edit::to_roman(-3, false), "-3");
  EXPECT_EQ(edit::expand_placeholders("{page:roman} / {pages:ROMAN} {page}", 4, 12, {}),
            "iv / XII 4");
}

TEST(PageDecorationSpec, ImageSettingsRoundTripAndV1StillReads) {
  PageDecorationSpec s = sample();
  auto source = test_image();
  s.image = image_ref(*source, 15, 30);
  s.image->size_percent = 40.5;
  const std::string text = edit::serialize_decorations(s);
  EXPECT_NE(text.find("v=2\n"), std::string::npos);
  EXPECT_EQ(text.find("bgra"), std::string::npos);  // 바이트·경로는 넣지 않는다
  auto parsed = edit::parse_decorations(text);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(*parsed, s);
  auto v1 = edit::parse_decorations("v=1\nnumber=1\nnfmt={page}\n");
  ASSERT_TRUE(v1.has_value());
  EXPECT_TRUE(v1->number);
  EXPECT_FALSE(v1->image.has_value());
}

TEST(PageDecorationLayout, ImageIsCenteredAndSized) {
  edit::DecorationImageRef ref;
  ref.width_px = 100;
  ref.height_px = 60;
  ref.angle = 30;
  const engine::PageSize page{612, 792};
  const auto placed = edit::layout_page_image(ref, page);
  EXPECT_NEAR(placed.width, 306.0, 1e-9);  // 자동 = 짧은 변의 50%
  EXPECT_NEAR(placed.height, 306.0 * 0.6, 1e-9);
  // 회전한 상자의 중심 = 왼쪽 아래 + 가로·위 방향 절반씩
  const double t = 30 * 3.14159265358979323846 / 180;
  const double cx =
      placed.origin.x + std::cos(t) * placed.width / 2 - std::sin(t) * placed.height / 2;
  const double cy =
      placed.origin.y - std::sin(t) * placed.width / 2 - std::cos(t) * placed.height / 2;
  EXPECT_NEAR(cx, 306.0, 1e-6);
  EXPECT_NEAR(cy, 396.0, 1e-6);
}

TEST(PageDecorationImage, OneSharedTranslucentImageOnEveryPage) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  auto source = test_image();
  PageDecorationSpec s;
  s.image = image_ref(*source, 0, 40);
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand apply(s, font(), {}, options);
  auto done = apply.execute(*doc);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  for (int p = 0; p < 4; ++p) EXPECT_EQ(count_role(*doc, p, "image"), 1) << p;
  ASSERT_TRUE(apply.undo(*doc).has_value());
  for (int p = 0; p < 4; ++p) EXPECT_EQ(count_role(*doc, p, "image"), 0) << p;
  ASSERT_TRUE(apply.execute(*doc).has_value());
  for (int p = 0; p < 4; ++p) EXPECT_EQ(count_role(*doc, p, "image"), 1) << p;
  // 쪽 가운데 픽셀은 빨강 40% (흰 바탕)
  engine::RenderOptions options1;
  options1.scale = 1.0f;
  auto bitmap = doc->render_page(0, options1);
  ASSERT_TRUE(bitmap.has_value());
  const std::uint8_t* px = bitmap->pixels.data() + 396 * bitmap->stride + 306 * 4;  // BGRA
  EXPECT_NEAR(px[2], 245, 6);
  EXPECT_NEAR(px[1], 153, 8);
  // 저장본: 이미지 스트림은 하나(+ SMask), 파일 증가는 이미지 한 장 분량
  ScopedTempDir dir;
  const auto out = dir / "image.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, out, {}).has_value());
  const auto bytes = test::read_bytes(out);
  const std::string text(bytes.begin(), bytes.end());
  std::size_t images = 0;
  for (auto at = text.find("/Subtype /Image"); at != std::string::npos;
       at = text.find("/Subtype /Image", at + 1))
    ++images;
  EXPECT_LE(images, 2u) << "the image must be shared, not copied per page";
  const auto original = std::filesystem::file_size(testdata("deco-pages.pdf"));
  EXPECT_LT(bytes.size(), original + 100 * 60 * 5 + 4 * 2048);
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened.has_value());
  for (int p = 0; p < 4; ++p) EXPECT_EQ(count_role(*reopened, p, "image"), 1) << p;
  apply.discard(*doc);
}

// 리댁션이 이미지 워터마크와 겹쳐도 거절하지 않는다 — 공유 Form 의 워터마크는 덮개 아래에 둔다
// (리뷰 #268: 모든 쪽이 공유하는 Form 이라 지우려 하면 "shared-form" 으로 표시가 건너뛰어졌다)
TEST(PageDecorationImage, RedactionOverWatermarkKeepsIt) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  auto source = test_image();
  PageDecorationSpec s;
  s.image = image_ref(*source, 0, 40);
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand apply(s, font(), {}, options);
  ASSERT_TRUE(apply.execute(*doc).has_value());
  const engine::RedactionMark mark{0, {280, 380, 50, 30}};  // 쪽 가운데 — 로고 위
  const engine::RedactionOptions redaction;                 // 이미지 지우기 켬 (기본)
  auto preview = doc->preview_redaction({mark}, redaction);
  ASSERT_TRUE(preview.has_value()) << preview.error().message;
  ASSERT_EQ(preview->marks.size(), 1u);
  EXPECT_EQ(preview->marks[0].skip, engine::RedactionSkip::kNone);
  EXPECT_EQ(preview->marks[0].images, 0);
  auto done = doc->redact({mark}, redaction);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  for (int p = 0; p < 4; ++p) EXPECT_EQ(count_role(*doc, p, "image"), 1) << p;
  apply.discard(*doc);
}

TEST(PageDecorationImage, KeepsDocumentImageWhenSourceIsMissing) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  auto source = test_image();
  PageDecorationSpec s;
  s.image = image_ref(*source, 10, 40);
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand first(s, font(), {}, options);
  ASSERT_TRUE(first.execute(*doc).has_value());
  const std::string image_id = doc->page_decorations(1)->front().id;
  // 다시 열어 글만 바꿈 (원본 이미지 없음): 이미지 객체는 그대로, 쪽 번호가 더해진다
  PageDecorationSpec again = s;
  again.number = true;
  edit::ApplyPageDecorationsCommand keep(again, font(), {});
  ASSERT_TRUE(keep.execute(*doc).has_value());
  EXPECT_EQ(count_role(*doc, 1, "image"), 1);
  EXPECT_EQ(count_role(*doc, 1, "number"), 1);
  bool same = false;
  for (const auto& d : *doc->page_decorations(1)) same = same || d.id == image_id;
  EXPECT_TRUE(same) << "the kept image is the same object";
  ASSERT_TRUE(keep.undo(*doc).has_value());
  EXPECT_EQ(count_role(*doc, 1, "number"), 0);
  EXPECT_EQ(count_role(*doc, 1, "image"), 1);
  // 이미지 설정을 바꾸려면 원본이 있어야 한다
  PageDecorationSpec turned = s;
  turned.image->angle = 45;
  edit::ApplyPageDecorationsCommand refuse(turned, font(), {});
  auto refused = refuse.execute(*doc);
  ASSERT_FALSE(refused.has_value());
  EXPECT_NE(refused.error().message.find("image source"), std::string::npos);
  EXPECT_EQ(count_role(*doc, 1, "image"), 1);  // 문서는 그대로
  for (auto* c : {&keep, &first}) c->discard(*doc);
}

TEST(PageDecorationCommand, ReplaceOnlyTargetsKeepsOtherRanges) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc.has_value());
  PageDecorationSpec front;
  front.number = true;
  front.number_format = "{page:roman}";
  front.ranges = "1-2";
  edit::ApplyPageDecorationsCommand roman(front, font(), {});
  ASSERT_TRUE(roman.execute(*doc).has_value());
  PageDecorationSpec body;
  body.number = true;
  body.number_format = "- {page} -";
  body.ranges = "3-4";
  edit::DecorationApplyOptions only;
  only.replace_only_targets = true;
  edit::ApplyPageDecorationsCommand arabic(body, font(), {}, only);
  ASSERT_TRUE(arabic.execute(*doc).has_value());
  EXPECT_NE(doc->load_text(0)->all_text().find("i"), std::string::npos);
  EXPECT_NE(doc->load_text(1)->all_text().find("ii"), std::string::npos);
  EXPECT_NE(doc->load_text(2)->all_text().find("- 1 -"), std::string::npos);
  EXPECT_NE(doc->load_text(3)->all_text().find("- 2 -"), std::string::npos);
  ASSERT_TRUE(arabic.undo(*doc).has_value());  // 두 번째만 되돌아간다
  EXPECT_EQ(count_role(*doc, 0, "number"), 1);
  EXPECT_EQ(count_role(*doc, 2, "number"), 0);
  ASSERT_TRUE(arabic.execute(*doc).has_value());
  EXPECT_EQ(count_role(*doc, 3, "number"), 1);
  // "이 범위만" 이 아니면 전체 교체 (#260 그대로)
  edit::ApplyPageDecorationsCommand whole(body, font(), {});
  ASSERT_TRUE(whole.execute(*doc).has_value());
  EXPECT_EQ(count_role(*doc, 0, "number"), 0);
  for (auto* c : {&whole, &arabic, &roman}) c->discard(*doc);
}

TEST(PageDecorationCommandFake, ImageAddsOneSharedObjectPerApply) {
  test::FakeDocument doc({{612, 792}, {612, 792}});
  auto source = test_image();
  PageDecorationSpec s;
  s.image = image_ref(*source);
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand apply(s, font(), {}, options);
  ASSERT_TRUE(apply.execute(doc).has_value());
  EXPECT_EQ(doc.image_xobjects, 1);
  EXPECT_EQ(doc.decoration_dump(0), (std::vector<std::string>{"image:<image>"}));
  ASSERT_TRUE(apply.undo(doc).has_value());
  EXPECT_TRUE(doc.decoration_dump(1).empty());
  ASSERT_TRUE(apply.execute(doc).has_value());
  EXPECT_EQ(doc.image_xobjects, 1);  // 다시 실행은 다시 붙이기
}

}  // namespace
}  // namespace onpdf

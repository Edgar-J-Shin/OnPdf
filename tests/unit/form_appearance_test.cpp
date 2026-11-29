// 폼 값 외형의 임베딩 글꼴 재작성 (#163): 배치(edit) · 빌더(서브셋·본문) · 저장 후처리(qpdf
// 수집·교체) · 시스템 글꼴 없이 그려지는지(픽셀) · 제외 경로
#include "onpdf/core/engine/form_appearance.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/form_appearance.h"

#include "../test_support.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <mutex>

namespace onpdf::engine {
namespace {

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

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

FormAppearanceRequest request(std::string value, double width = 200, double height = 24) {
  FormAppearanceRequest r;
  r.field = "f";
  r.value = std::move(value);
  r.width = width;
  r.height = height;
  r.font_size = 12;
  r.color_ops = "0 g";
  return r;
}

double nominal(const edit::detail::BodyLine& line, const edit::FontFace& face, double size) {
  double w = 0;
  for (const auto& g : line.glyphs) w += face.advance_1000(g.gid) * size / 1000.0;
  return w;
}

// 요청을 기록하고 아무것도 그리지 않는 빌더 (qpdf 수집 검사용)
class RecordingBuilder final : public FormAppearanceBuilder {
 public:
  Result<FormAppearancePlan> build(std::span<const FormAppearanceRequest> requests) const override {
    std::lock_guard lock(mutex_);
    seen_.assign(requests.begin(), requests.end());
    return FormAppearancePlan{};
  }
  std::vector<FormAppearanceRequest> seen() const {
    std::lock_guard lock(mutex_);
    return seen_;
  }

 private:
  mutable std::mutex mutex_;
  mutable std::vector<FormAppearanceRequest> seen_;
};

const FormAppearanceRequest* find(const std::vector<FormAppearanceRequest>& list,
                                  const std::string& field) {
  for (const auto& r : list)
    if (r.field == field) return &r;
  return nullptr;
}

// 쪽 포인트 사각형(좌상단 원점) 안의 어두운 픽셀 수
int dark_pixels(const Bitmap& bmp, double scale, double x0, double y0, double x1, double y1) {
  int dark = 0;
  for (int y = static_cast<int>(y0 * scale); y < static_cast<int>(y1 * scale); ++y) {
    const std::uint8_t* row = bmp.row(y);
    for (int x = static_cast<int>(x0 * scale); x < static_cast<int>(x1 * scale); ++x) {
      const std::uint8_t* p = row + x * 4;
      if (p[0] + p[1] + p[2] < 300) ++dark;
    }
  }
  return dark;
}

// form-fields.pdf 의 name 칸 안쪽 (1쪽 Rect 150 690 350 714 → 좌상단 y 78..102, 테두리 제외)
int name_field_ink(const std::filesystem::path& file) {
  auto doc = PdfiumDocument::open(file);
  EXPECT_TRUE(doc);
  if (!doc) return -1;
  RenderOptions options;
  options.scale = 2.0f;
  auto bmp = doc->render_page(0, options);
  EXPECT_TRUE(bmp);
  return bmp ? dark_pixels(*bmp, 2.0, 153, 81, 347, 99) : -1;
}

// ---------------------------------------------------------------- 배치 (edit)

TEST(FormAppearanceLayout, PdfNumberIsLocaleFreeAndTrimmed) {
  EXPECT_EQ(edit::detail::pdf_number(12.0), "12");
  EXPECT_EQ(edit::detail::pdf_number(7.8660001), "7.866");
  EXPECT_EQ(edit::detail::pdf_number(0.5), "0.5");
  EXPECT_EQ(edit::detail::pdf_number(-1.25), "-1.25");
  EXPECT_EQ(edit::detail::pdf_number(-0.0001), "0");
}

TEST(FormAppearanceLayout, SingleLineAlignsAndCentersVertically) {
  const auto face = test_font();
  ASSERT_NE(face, nullptr);
  const auto m = face->metrics({});
  const double asc = m.ascent * 12 / 1000.0;
  const double desc = -m.descent * 12 / 1000.0;
  for (int q : {0, 1, 2}) {
    auto r = request("서울특별시");
    r.quadding = q;
    const auto layout = edit::detail::layout_body(*face, r);
    ASSERT_EQ(layout.lines.size(), 1u);
    const auto& line = layout.lines[0];
    EXPECT_DOUBLE_EQ(layout.size, 12.0);
    EXPECT_DOUBLE_EQ(layout.clip_x, 1.0);
    EXPECT_DOUBLE_EQ(layout.clip_w, 198.0);
    EXPECT_NEAR(line.y, 1.0 + (22.0 - (asc + desc)) / 2.0 + desc, 1e-9) << "세로 가운데";
    const double w = nominal(line, *face, 12);
    const double x = line.glyphs.front().x;
    if (q == 0) EXPECT_NEAR(x, 1.0, 1e-9);
    if (q == 1) EXPECT_NEAR(x + w / 2.0, 100.0, 1e-9);
    if (q == 2) EXPECT_NEAR(x + w, 199.0, 1e-9);
  }
}

TEST(FormAppearanceLayout, InsetAndAutoSize) {
  const auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto r = request("한글");
  r.inset = 4;  // 비스듬 테두리 W 2 × 2
  r.font_size = 0;
  auto layout = edit::detail::layout_body(*face, r);
  EXPECT_DOUBLE_EQ(layout.clip_x, 4.0);
  EXPECT_DOUBLE_EQ(layout.clip_h, 16.0);
  // 줄 높이 = (ascent − descent)/1000 × 크기 ≤ 16 인 가장 큰 단계
  const auto m = face->metrics({});
  const double line1 = (m.ascent - m.descent) / 1000.0;
  // PDFium 크기 단계표에서 넘치지 않는 가장 큰 값 (다음 단계는 넘친다)
  constexpr double kSteps[] = {4, 6, 8, 9, 10, 12, 14, 18, 20, 25};
  const auto at = std::find(std::begin(kSteps), std::end(kSteps), layout.size);
  ASSERT_NE(at, std::end(kSteps)) << layout.size;
  ASSERT_NE(at + 1, std::end(kSteps));
  EXPECT_LE(line1 * layout.size, 16.0);
  EXPECT_GT(line1 * *(at + 1), 16.0);
  const double fitted = layout.size;
  // 긴 값은 폭에 맞춰 더 작게
  r.value = "대한민국 서울특별시 한글 제목 작성자 메모";
  r.width = 120;
  layout = edit::detail::layout_body(*face, r);
  ASSERT_EQ(layout.lines.size(), 1u);
  EXPECT_LT(layout.size, fitted);
  EXPECT_LE(nominal(layout.lines[0], *face, layout.size), layout.clip_w);
}

TEST(FormAppearanceLayout, MultilineWrapsFromTop) {
  const auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto r = request("첫째 줄\n둘째 줄 대한민국 서울특별시 한글 제목 작성자 메모", 120, 60);
  r.multiline = true;
  const auto layout = edit::detail::layout_body(*face, r);
  ASSERT_GE(layout.lines.size(), 3u) << "줄바꿈 + 폭 넘침 줄넘김";
  const auto m = face->metrics({});
  EXPECT_NEAR(layout.lines[0].y, 59.0 - m.ascent * 12 / 1000.0, 1e-9) << "위에서부터";
  const double step = (m.ascent - m.descent) * 12 / 1000.0;
  EXPECT_NEAR(layout.lines[0].y - layout.lines[1].y, step, 1e-9);
  for (const auto& line : layout.lines) EXPECT_LE(nominal(line, *face, 12), 118.0 + 1e-9);
  // 자동 크기는 앞 1/4 단계(최대 12)
  r.font_size = 0;
  r.value = "한글";
  EXPECT_LE(edit::detail::layout_body(*face, r).size, 12.0);
}

TEST(FormAppearanceLayout, CombCentersEachCharacterInItsCell) {
  const auto face = test_font();
  ASSERT_NE(face, nullptr);
  auto r = request("한글제목작성자메모", 182, 24);  // 9 글자 > MaxLen 6
  r.comb = true;
  r.max_len = 6;
  const auto layout = edit::detail::layout_body(*face, r);
  ASSERT_EQ(layout.lines.size(), 1u);
  ASSERT_EQ(layout.lines[0].glyphs.size(), 6u) << "MaxLen 개까지";
  const double cell = 180.0 / 6;
  for (std::size_t i = 0; i < 6; ++i) {
    const auto& g = layout.lines[0].glyphs[i];
    const double w = face->advance_1000(g.gid) * 12 / 1000.0;
    EXPECT_NEAR(g.x + w / 2.0, 1.0 + cell * (static_cast<double>(i) + 0.5), 1e-9);
  }
}

TEST(FormAppearanceLayout, SingleLineTurnsLineBreaksIntoSpaces) {
  const auto face = test_font();
  ASSERT_NE(face, nullptr);
  const auto layout = edit::detail::layout_body(*face, request("한글\n제목"));
  ASSERT_EQ(layout.lines.size(), 1u);
  std::u32string text;
  for (const auto& g : layout.lines[0].glyphs) text += g.text;
  EXPECT_EQ(text, U"한글 제목");
}

// ---------------------------------------------------------------- 빌더 (edit)

TEST(FormAppearanceBuilder, BuildsOneSubsetAndBodies) {
  edit::FontFormAppearanceBuilder builder(test_font());
  std::vector<FormAppearanceRequest> requests{request("서울특별시"), request("홍길동"),
                                              request("한글 제목")};
  requests[2].color_ops = "1 0 0 rg";
  auto plan = builder.build(requests);
  ASSERT_TRUE(plan) << plan.error().message;
  ASSERT_EQ(plan->bodies.size(), 2u) << "홍길동은 테스트 글꼴에 없다 → 빠짐";
  EXPECT_EQ(plan->bodies[0].request, 0u);
  EXPECT_EQ(plan->bodies[1].request, 2u);
  const std::string& body = plan->bodies[0].content;
  EXPECT_EQ(body.rfind("/Tx BMC\nq\n", 0), 0u);
  EXPECT_TRUE(body.ends_with("ET\nQ\nEMC\n"));
  EXPECT_NE(body.find("1 1 198 22 re W n"), std::string::npos) << "본문 영역 클립";
  EXPECT_NE(body.find("/OnPdfKR 12 Tf"), std::string::npos);
  EXPECT_NE(plan->bodies[1].content.find("1 0 0 rg"), std::string::npos) << "/DA 색 그대로";
  const auto open = body.find('<');
  const auto close = body.find('>', open);
  EXPECT_EQ(close - open - 1, 5u * 4) << "글자 5개 × CID 4자리";
  const auto& font = plan->font;
  EXPECT_FALSE(font.font_file.empty());
  EXPECT_TRUE(std::is_sorted(font.widths.begin(), font.widths.end()));
  EXPECT_EQ(font.base_font.size() > 7 ? font.base_font[6] : '\0', '+');
  EXPECT_TRUE(std::all_of(font.base_font.begin(), font.base_font.begin() + 6,
                          [](char c) { return c >= 'A' && c <= 'Z'; }));
  // 글꼴 파일의 PostScript 이름(name ID 6)과 /BaseFont 가 같다 (#175)
  auto embedded = edit::FontFace::load_from_memory(font.font_file);
  ASSERT_TRUE(embedded) << embedded.error().message;
  EXPECT_EQ((*embedded)->postscript_name(), font.base_font);
  EXPECT_NE(font.to_unicode.find("beginbfchar"), std::string::npos);
  EXPECT_NE(font.to_unicode.find("<C11C>"), std::string::npos) << "서 U+C11C";
  EXPECT_LT(font.descent, 0);
  // 결정적: 같은 입력 → 같은 바이트
  auto again = builder.build(requests);
  ASSERT_TRUE(again);
  EXPECT_EQ(again->font.font_file, font.font_file);
  EXPECT_EQ(again->bodies[0].content, body);
}

TEST(FormAppearanceBuilder, RejectsCffFontsAndEmptyPlans) {
  auto cff = edit::FontFace::load(testdata("fonts") / "NotoSansCJKkr-subset.otf");
  ASSERT_TRUE(cff);
  edit::FontFormAppearanceBuilder cff_builder(*cff);
  std::vector<FormAppearanceRequest> one{request("한글")};
  auto refused = cff_builder.build(one);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  edit::FontFormAppearanceBuilder builder(test_font());
  std::vector<FormAppearanceRequest> missing{request("홍길동")};
  auto empty = builder.build(missing);
  ASSERT_TRUE(empty);
  EXPECT_TRUE(empty->bodies.empty());
}

// ---------------------------------------------------------------- 저장 후처리 (engine + qpdf)

TEST(FormAppearanceSave, CollectsRequestsWithGeometryAndInheritance) {
  auto doc = PdfiumDocument::open(testdata("form-appearance.pdf"));
  ASSERT_TRUE(doc);
  for (const char* name : {"left", "center", "right", "auto", "comb", "bevel", "rotated", "secret"})
    ASSERT_TRUE(doc->set_form_text(0, {name, 0}, "한글 제목")) << name;
  ASSERT_TRUE(doc->set_form_text(0, {"memo", 0}, "첫째 줄\n둘째 줄"));
  ASSERT_TRUE(doc->set_form_selection(0, {"pick", 0}, {0}));
  auto builder = std::make_shared<RecordingBuilder>();
  SaveOptions options;
  options.form_appearances = builder;
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "out.pdf", options);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->form_appearances, 0) << "기록 빌더는 그리지 않는다";
  const auto seen = builder->seen();
  EXPECT_EQ(find(seen, "secret"), nullptr) << "비밀번호 칸은 `*` (Helv) 로 그려져 제외";
  const auto* left = find(seen, "left");
  ASSERT_NE(left, nullptr);
  EXPECT_EQ(left->value, "한글 제목");
  EXPECT_DOUBLE_EQ(left->width, 200);
  EXPECT_DOUBLE_EQ(left->height, 24);
  EXPECT_DOUBLE_EQ(left->inset, 1);
  EXPECT_DOUBLE_EQ(left->font_size, 12);
  EXPECT_EQ(left->color_ops, "0 g");
  EXPECT_EQ(left->quadding, 0);
  ASSERT_NE(find(seen, "center"), nullptr);
  EXPECT_EQ(find(seen, "center")->quadding, 1);
  ASSERT_NE(find(seen, "right"), nullptr);
  EXPECT_EQ(find(seen, "right")->quadding, 2);
  ASSERT_NE(find(seen, "auto"), nullptr);
  EXPECT_DOUBLE_EQ(find(seen, "auto")->font_size, 0);
  const auto* comb = find(seen, "comb");
  ASSERT_NE(comb, nullptr);
  EXPECT_TRUE(comb->comb);
  EXPECT_EQ(comb->max_len, 6);
  ASSERT_NE(find(seen, "bevel"), nullptr);
  EXPECT_DOUBLE_EQ(find(seen, "bevel")->inset, 4) << "W 2 × 비스듬 2";
  const auto* rotated = find(seen, "rotated");
  ASSERT_NE(rotated, nullptr);
  EXPECT_DOUBLE_EQ(rotated->width, 200) << "회전 칸의 BBox 는 가로로 긴 사각형";
  EXPECT_DOUBLE_EQ(rotated->height, 24);
  const auto* memo = find(seen, "memo");
  ASSERT_NE(memo, nullptr);
  EXPECT_TRUE(memo->multiline);
  EXPECT_EQ(memo->value, "첫째 줄\n둘째 줄");
  EXPECT_EQ(memo->color_ops, "1 0 0 rg");
  EXPECT_DOUBLE_EQ(memo->font_size, 0);
  const auto* pick = find(seen, "pick");
  ASSERT_NE(pick, nullptr);
  EXPECT_EQ(pick->value, "서울특별시") << "콤보는 /Opt 의 표시 문자열";
}

TEST(FormAppearanceSave, EmbedsSubsetAndRendersWithoutSystemFonts) {
  auto doc = PdfiumDocument::open(testdata("form-fields.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_form_text(0, {"name", 0}, "서울특별시 한글"));
  ASSERT_TRUE(doc->set_form_text(0, {"address", 0}, "대한민국\n서울특별시"));
  ASSERT_TRUE(doc->set_form_text(0, {"zip", 0}, "12345")) << "영문 값은 대상이 아니다";
  ScopedTempDir dir;
  const auto plain = dir / "plain.pdf";
  ASSERT_TRUE(save_document_safely(*doc, plain, {})) << "빌더 없음 = 지금 동작";
  SaveOptions options;
  options.form_appearances = std::make_shared<edit::FontFormAppearanceBuilder>(test_font());
  const auto embedded = dir / "embedded.pdf";
  auto saved = save_document_safely(*doc, embedded, options);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->form_appearances, 3) << "name 위젯 2 (1·2쪽) + address";
  EXPECT_TRUE(QpdfTools::check(embedded));
  auto census = QpdfTools::font_census(embedded);
  ASSERT_TRUE(census);
  EXPECT_EQ(census->cid_type2, 1) << "저장 한 번에 서브셋 하나 (비임베딩 대체는 떨어진다)";
  EXPECT_EQ(read_file(embedded).find("Korea1"), std::string::npos);
  auto reopened = PdfiumDocument::open(embedded);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(*reopened->form_values(), *doc->form_values());
  // 시스템 글꼴 없이(테스트 환경) PDFium AP 는 한글을 못 그리고, 임베딩 AP 는 그린다
  const int before = name_field_ink(plain);
  const int after = name_field_ink(embedded);
  EXPECT_GT(after, 400) << "임베딩 글꼴 글자";
  EXPECT_GT(after, before * 4) << "before " << before << " after " << after;
}

// 같은 이름 위젯 (#169): PDFium 이 이제 두 쪽 위젯 모두 비임베딩 CJK 로 다시 그리고, 저장 후처리가
// 둘 다 임베딩으로 바꾼다 (이전에는 2쪽이 옛 영문 AP 라 "단순 글꼴로 못 그리는 값" 분기가 잡았다)
TEST(FormAppearanceSave, SharedWidgetsOnEveryPageAreEmbedded) {
  auto doc = PdfiumDocument::open(testdata("form-shared.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_form_text(0, {"title", 0}, "서울특별시"));
  ScopedTempDir dir;
  SaveOptions options;
  options.form_appearances = std::make_shared<edit::FontFormAppearanceBuilder>(test_font());
  const auto out = dir / "shared.pdf";
  auto saved = save_document_safely(*doc, out, options);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->form_appearances, 2) << "1쪽·2쪽 title 위젯";
  auto census = QpdfTools::font_census(out);
  ASSERT_TRUE(census);
  EXPECT_EQ(census->cid_type2, 1);
  EXPECT_EQ(read_file(out).find("Korea1"), std::string::npos);
}

TEST(FormAppearanceSave, SecondSaveKeepsEmbeddedAppearanceAndOneFont) {
  ScopedTempDir dir;
  auto options = SaveOptions{};
  options.form_appearances = std::make_shared<edit::FontFormAppearanceBuilder>(test_font());
  const auto first = dir / "first.pdf";
  {
    auto doc = PdfiumDocument::open(testdata("form-fields.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_TRUE(doc->set_form_text(0, {"name", 0}, "서울특별시"));
    auto saved = save_document_safely(*doc, first, options);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->form_appearances, 2);
  }
  auto doc = PdfiumDocument::open(first);
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_form_text(0, {"address", 0}, "대한민국"));  // 다른 칸만
  const auto second = dir / "second.pdf";
  auto saved = save_document_safely(*doc, second, options);
  ASSERT_TRUE(saved);
  EXPECT_EQ(saved->form_appearances, 1) << "이번에 바꾼 address 만";
  auto census = QpdfTools::font_census(second);
  ASSERT_TRUE(census);
  EXPECT_EQ(census->cid_type2, 2) << "앞 저장의 서브셋(name) + 이번 서브셋(address)";
  EXPECT_GT(name_field_ink(second), 400) << "앞서 넣은 임베딩 AP 유지";
}

TEST(FormAppearanceSave, SkipsIncrementalMissingGlyphsAndAsciiValues) {
  auto builder = std::make_shared<edit::FontFormAppearanceBuilder>(test_font());
  ScopedTempDir dir;
  {
    auto doc = PdfiumDocument::open(testdata("form-fields.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_TRUE(doc->set_form_text(0, {"name", 0}, "서울특별시"));
    SaveOptions options;
    options.form_appearances = builder;
    options.incremental = true;  // 서명 문서 경로
    auto saved = save_document_safely(*doc, dir / "incremental.pdf", options);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->form_appearances, 0);
    EXPECT_NE(read_file(dir / "incremental.pdf").find("Korea1"), std::string::npos);
  }
  {
    auto doc = PdfiumDocument::open(testdata("form-fields.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_TRUE(doc->set_form_text(0, {"name", 0}, "홍길동"));  // 테스트 글꼴에 없다
    SaveOptions options;
    options.form_appearances = builder;
    auto saved = save_document_safely(*doc, dir / "missing.pdf", options);
    ASSERT_TRUE(saved) << "글리프가 없어도 저장은 성공";
    EXPECT_EQ(saved->form_appearances, 0);
    EXPECT_NE(read_file(dir / "missing.pdf").find("Korea1"), std::string::npos);
  }
  {
    auto doc = PdfiumDocument::open(testdata("form-fields.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_TRUE(doc->set_form_text(0, {"name", 0}, "Kim"));
    SaveOptions options;
    options.form_appearances = builder;
    auto saved = save_document_safely(*doc, dir / "ascii.pdf", options);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->form_appearances, 0) << "영문 값은 /Helv 로 그려져 대상이 아니다";
  }
}

}  // namespace
}  // namespace onpdf::engine

// 리댁션 엔진 (#207): 글리프 단위 수술(Tj/TJ/'/"·Tz·Tw·Tc·CID·Type3), 숨은 글, 이미지 제거·자원
// 정리·공유, 미리보기 사유, 여러 쪽 한 토큰, 암호 유지, 스트림 경계, 검증 실패 롤백, 저장
// 거절·재검증
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/font_face.h"

#include "../test_support.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

Bitmap render(const PdfiumDocument& doc, int page = 0) {
  RenderOptions o;
  o.scale = 1.0f;
  o.render_annotations = false;
  auto b = doc.render_page(page, o);
  EXPECT_TRUE(b);
  return b ? *b : Bitmap{};
}

std::u32string to_u32(std::string_view utf8) {
  std::u32string out;
  for (std::size_t i = 0; i < utf8.size();) {
    const auto c = static_cast<unsigned char>(utf8[i]);
    int n = 1;
    char32_t cp = c;
    if (c >= 0xF0) {
      n = 4;
      cp = c & 0x07;
    } else if (c >= 0xE0) {
      n = 3;
      cp = c & 0x0F;
    } else if (c >= 0xC0) {
      n = 2;
      cp = c & 0x1F;
    }
    const auto len = static_cast<std::size_t>(n);
    for (std::size_t k = 1; k < len && i + k < utf8.size(); ++k)
      cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
    out.push_back(cp);
    i += len;
  }
  return out;
}

// 추출 글자 가운데 needle 과 일치하는 연속 범위의 상자들 (첫 일치). line_needle 이 있으면 그 글이
// 든 줄 안에서만 찾는다
std::vector<Rect> boxes_of(const view::PageTextIndex& index, std::string_view needle,
                           std::string_view line_needle = {}) {
  const std::u32string want = to_u32(needle);
  const std::u32string want_line = to_u32(line_needle);
  for (const auto& line : index.lines) {
    std::u32string text;
    for (int i = line.chars.start; i < line.chars.end; ++i)
      text.push_back(index.chars[static_cast<std::size_t>(i)].code);
    if (!want_line.empty() && text.find(want_line) == std::u32string::npos) continue;
    const auto at = text.find(want);
    if (at == std::u32string::npos) continue;
    std::vector<Rect> out;
    for (std::size_t k = 0; k < want.size(); ++k) {
      const auto& ch = index.chars[static_cast<std::size_t>(line.chars.start) + at + k];
      if (!ch.box.empty()) out.push_back(ch.box);
    }
    return out;
  }
  return {};
}

Rect united(const std::vector<Rect>& boxes) {
  Rect r;
  for (const Rect& b : boxes) r = r.united(b);
  return r;
}

view::PageTextIndex text_of(const PdfiumDocument& doc, int page = 0) {
  auto t = doc.load_text(page);
  EXPECT_TRUE(t);
  return t ? *t : view::PageTextIndex{};
}

std::string all_text(const PdfiumDocument& doc, int page = 0) {
  return text_of(doc, page).all_text();
}

std::string file_bytes(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// needle 글자 상자의 합집합 (쪽 포인트). 없으면 빈 Rect
Rect rect_of(const PdfiumDocument& doc, int page, std::string_view needle,
             std::string_view line_needle = {}) {
  const Rect r = united(boxes_of(text_of(doc, page), needle, line_needle));
  EXPECT_FALSE(r.empty()) << "not found: " << needle;
  return r;
}

RedactionMark mark_of(const PdfiumDocument& doc, int page, std::string_view needle,
                      std::string_view line_needle = {}) {
  return RedactionMark{page, rect_of(doc, page, needle, line_needle)};
}

long diff_outside(const Bitmap& a, const Bitmap& b, const std::vector<Rect>& masks, double pad) {
  if (a.width != b.width || a.height != b.height) return -1;
  long n = 0;
  for (int y = 0; y < a.height; ++y) {
    for (int x = 0; x < a.width; ++x) {
      bool masked = false;
      for (const Rect& m : masks)
        if (x >= m.x - pad && x <= m.right() + pad && y >= m.y - pad && y <= m.bottom() + pad)
          masked = true;
      if (masked) continue;
      const auto* pa = a.row(y) + x * 4;
      const auto* pb = b.row(y) + x * 4;
      if (pa[0] != pb[0] || pa[1] != pb[1] || pa[2] != pb[2]) ++n;
    }
  }
  return n;
}

bool pixel_is(const Bitmap& bmp, double x, double y, std::uint8_t r, std::uint8_t g,
              std::uint8_t b) {
  const int px = static_cast<int>(x), py = static_cast<int>(y);
  if (px < 0 || py < 0 || px >= bmp.width || py >= bmp.height) return false;
  const auto* p = bmp.row(py) + px * 4;
  return p[0] == b && p[1] == g && p[2] == r;
}

int image_count(const PdfiumDocument& doc, int page) {
  auto objects = doc.page_objects(page);
  EXPECT_TRUE(objects);
  if (!objects) return -1;
  return static_cast<int>(
      std::count_if(objects->begin(), objects->end(),
                    [](const PageObjectInfo& o) { return o.kind == ObjectKind::kImage; }));
}

// 남는 글자가 움직이지 않았는가: needle 글자 상자들의 x·y 가 ±0.05
void expect_same_boxes(const std::vector<Rect>& before, const std::vector<Rect>& after,
                       const char* what) {
  ASSERT_EQ(before.size(), after.size()) << what;
  for (std::size_t i = 0; i < before.size(); ++i) {
    EXPECT_NEAR(before[i].x, after[i].x, 0.05) << what << " #" << i;
    EXPECT_NEAR(before[i].y, after[i].y, 0.05) << what << " #" << i;
    EXPECT_NEAR(before[i].w, after[i].w, 0.05) << what << " #" << i;
  }
}

TEST(Redaction, RemovesOnlyGlyphsInsideMark) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before = render(*doc);
  const auto index = text_of(*doc);
  const auto jumps_before = boxes_of(index, "jumps over the lazy dog");
  const auto quick_before = boxes_of(index, "The quick");
  const RedactionMark mark{0, united(boxes_of(index, "brown fox"))};
  ASSERT_FALSE(mark.rect.empty());
  auto preview = doc->preview_redaction({mark}, {});
  ASSERT_TRUE(preview) << preview.error().message;
  ASSERT_EQ(preview->marks.size(), 1u);
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kNone);
  EXPECT_EQ(preview->marks[0].glyphs, 9);
  EXPECT_EQ(doc->document_state_count(), 0) << "미리보기는 토큰을 만들지 않는다";
  auto result = doc->redact({mark}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_NE(result->before, 0u);
  EXPECT_EQ(result->glyphs(), 9);
  EXPECT_EQ(result->images(), 0);
  EXPECT_TRUE(doc->has_redactions());
  EXPECT_EQ(doc->document_state_count(), 1);
  const auto after_index = text_of(*doc);
  const std::string text = after_index.all_text();
  EXPECT_EQ(text.find("brown fox"), std::string::npos) << text;
  EXPECT_NE(text.find("The quick"), std::string::npos) << text;
  EXPECT_NE(text.find("jumps over the lazy dog"), std::string::npos) << text;
  expect_same_boxes(jumps_before, boxes_of(after_index, "jumps over the lazy dog"), "jumps");
  expect_same_boxes(quick_before, boxes_of(after_index, "The quick"), "quick");
  const Bitmap after = render(*doc);
  EXPECT_EQ(diff_outside(before, after, {mark.rect}, 2.0), 0) << "표시 밖은 그대로";
  EXPECT_TRUE(
      pixel_is(after, mark.rect.x + mark.rect.w / 2, mark.rect.y + mark.rect.h / 2, 0, 0, 0))
      << "표시 안은 검정 덮개";
  // 되돌리기 → 원래대로
  ASSERT_TRUE(doc->restore_document_state(result->before));
  EXPECT_FALSE(doc->has_redactions() && !doc->redacted_regions().empty())
      << "복원하면 영역 기록도 돌아간다";
  EXPECT_EQ(render(*doc).pixels, before.pixels);
  EXPECT_NE(all_text(*doc).find("brown fox"), std::string::npos);
}

TEST(Redaction, SplitsTjArrayAndQuoteOperators) {
  auto doc = PdfiumDocument::open(testdata("redact-quote.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before = render(*doc);
  const auto index = text_of(*doc);
  // 50 Tz · 2 Tw · 0.5 Tc 는 첫 줄이 켜고 되돌리지 않으므로 아래 줄 전부에 걸린다
  struct Case {
    const char* line;        // 그 줄을 찾는 글 (적용 전)
    const char* removed;     // 줄 안에서 지울 글
    const char* kept;        // 같은 줄에서 뒤에 남아 움직이지 않아야 하는 글
    const char* after_line;  // 적용 뒤 그 줄을 찾는 글
  };
  const std::vector<Case> cases = {
      {"Narrow", "spaced words", "in this line", "Narrow"},  // Tz · Tw · Tc
      // 커닝 TJ 가운데 (+250 커닝이 'r' 을 'A' 상자 안으로 당겨 함께 지워진다)
      {"Kern", "ing A", "ay", "Kern"},
      {"Quote second", "second", "", ""},      // ' 연산자 (줄 끝)
      {"Double", "Double", "quote", "quote"},  // " 연산자
      {"abcdef", "c", "def",
       "def"},  // 같은 BT 의 두 Tj — 끝 구간 tail_adjust (빈 자리에 생성 공백)
  };
  std::vector<RedactionMark> marks;
  std::vector<std::vector<Rect>> kept_before;
  for (const Case& c : cases) {
    marks.push_back({0, united(boxes_of(index, c.removed, c.line))});
    ASSERT_FALSE(marks.back().rect.empty()) << c.removed;
    kept_before.push_back(*c.kept ? boxes_of(index, c.kept, c.line) : std::vector<Rect>{});
  }
  const auto plain_before = boxes_of(index, "Plain line that stays");
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  for (const auto& mp : preview->marks)
    EXPECT_EQ(mp.skip, RedactionSkip::kNone) << redaction_skip_name(mp.skip);
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  const auto after_index = text_of(*doc);
  const std::string text = after_index.all_text();
  for (std::size_t i = 0; i < cases.size(); ++i) {
    if (*cases[i].kept) {
      EXPECT_NE(text.find(cases[i].kept), std::string::npos) << cases[i].kept << "\n" << text;
      expect_same_boxes(kept_before[i], boxes_of(after_index, cases[i].kept, cases[i].after_line),
                        cases[i].kept);
    }
  }
  EXPECT_EQ(text.find("spaced words"), std::string::npos) << text;
  EXPECT_EQ(text.find("ing A"), std::string::npos) << text;
  EXPECT_EQ(text.find("second"), std::string::npos) << text;
  EXPECT_EQ(text.find("Double"), std::string::npos) << text;
  EXPECT_EQ(text.find("abc"), std::string::npos) << text;
  EXPECT_NE(text.find("Narrow"), std::string::npos) << text;
  EXPECT_NE(text.find("Kern"), std::string::npos) << text;
  EXPECT_NE(text.find("Quote first"), std::string::npos) << text;
  EXPECT_NE(text.find("ab"), std::string::npos) << text;
  expect_same_boxes(plain_before, boxes_of(after_index, "Plain line that stays"), "plain");
  std::vector<Rect> masks;
  for (const auto& m : marks) masks.push_back(m.rect);
  EXPECT_EQ(diff_outside(before, render(*doc), masks, 2.0), 0);
}

TEST(Redaction, RemovesKoreanCidGlyphs) {
  auto doc = PdfiumDocument::open(testdata("redact-quote.pdf"));
  ASSERT_TRUE(doc);
  const auto index = text_of(*doc);
  const auto tail_before = boxes_of(index, "줄");
  const RedactionMark mark{0, united(boxes_of(index, "텍스트"))};
  ASSERT_FALSE(mark.rect.empty());
  auto result = doc->redact({mark}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(result->glyphs(), 3);
  const auto after_index = text_of(*doc);
  const std::string text = after_index.all_text();
  EXPECT_EQ(text.find("텍스트"), std::string::npos) << text;
  EXPECT_NE(text.find("한글"), std::string::npos) << text;
  EXPECT_NE(text.find("줄"), std::string::npos) << text;
  expect_same_boxes(tail_before, boxes_of(after_index, "줄"), "줄");
}

TEST(Redaction, RemovesType3Glyphs) {
  auto doc = PdfiumDocument::open(testdata("redact-quote.pdf"));
  ASSERT_TRUE(doc);
  const auto index = text_of(*doc);
  const auto abab = boxes_of(index, "ABAB");
  ASSERT_EQ(abab.size(), 4u);
  const RedactionMark mark{0, abab[0].united(abab[1])};
  auto result = doc->redact({mark}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(result->glyphs(), 2);
  const auto after_index = text_of(*doc);
  const auto remaining = boxes_of(after_index, "AB");
  ASSERT_EQ(remaining.size(), 2u);
  EXPECT_NEAR(remaining[0].x, abab[2].x, 0.05) << "남은 Type3 글리프는 제자리";
  EXPECT_EQ(after_index.all_text().find("ABAB"), std::string::npos);
}

TEST(Redaction, RemovesInvisibleOcrText) {
  const Rect scan{72, 72, 468, 360};  // 이미지 자리 (쪽 포인트)
  {
    auto doc = PdfiumDocument::open(testdata("redact-ocr.pdf"));
    ASSERT_TRUE(doc);
    EXPECT_EQ(image_count(*doc, 0), 1);
    const Bitmap before = render(*doc);
    const RedactionMark mark = mark_of(*doc, 0, "OCR line one");
    RedactionOptions keep_images;
    keep_images.remove_images = false;
    auto preview = doc->preview_redaction({mark}, keep_images);
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->marks[0].glyphs, 12);
    EXPECT_EQ(preview->marks[0].images, 0);
    auto result = doc->redact({mark}, keep_images);
    ASSERT_TRUE(result) << result.error().message;
    const std::string text = all_text(*doc);
    EXPECT_EQ(text.find("OCR line one"), std::string::npos) << text;
    EXPECT_NE(text.find("Invisible OCR line two"), std::string::npos) << text;
    EXPECT_NE(text.find("Visible line below"), std::string::npos) << text;
    EXPECT_EQ(image_count(*doc, 0), 1) << "이미지 남기기";
    EXPECT_EQ(diff_outside(before, render(*doc), {mark.rect}, 2.0), 0);
  }
  {
    auto doc = PdfiumDocument::open(testdata("redact-ocr.pdf"));
    ASSERT_TRUE(doc);
    const RedactionMark mark = mark_of(*doc, 0, "OCR line one");
    auto preview = doc->preview_redaction({mark}, {});
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->marks[0].images, 1);
    EXPECT_EQ(preview->marks[0].whole_images, 1) << "표시보다 큰 이미지가 통째로 지워진다";
    auto result = doc->redact({mark}, {});
    ASSERT_TRUE(result) << result.error().message;
    EXPECT_EQ(result->images(), 1);
    EXPECT_EQ(image_count(*doc, 0), 0);
    const Bitmap after = render(*doc);
    EXPECT_TRUE(pixel_is(after, scan.x + 10, scan.bottom() - 10, 255, 255, 255))
        << "이미지가 있던 자리는 흰 종이";
    EXPECT_TRUE(
        pixel_is(after, mark.rect.x + mark.rect.w / 2, mark.rect.y + mark.rect.h / 2, 0, 0, 0));
  }
}

TEST(Redaction, RemovesImagesAndCleansResources) {
  auto doc = PdfiumDocument::open(testdata("redact-image.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_EQ(doc->page_count(), 2);
  EXPECT_EQ(image_count(*doc, 0), 3)
      << "쪽 직속 Im1·Im2·인라인 (Form 안 Im3 는 page_objects 에 없다)";
  const Bitmap page1_before = render(*doc, 1);
  auto original = doc->save_to_memory();
  ASSERT_TRUE(original);
  const std::string original_text(original->begin(), original->end());
  ASSERT_NE(original_text.find("/DeviceRGB"), std::string::npos);
  // 사용자 좌표 → 쪽 포인트(위에서부터): Im1 (72,640)+120×80, Im2 (400,300)+120×80, 인라인
  // (300,500)+60×60, Form 안 Im3 (72,120)+80×40
  const std::vector<RedactionMark> marks = {
      {0, Rect{70, 70, 124, 84}},
      {0, Rect{398, 410, 124, 84}},
      {0, Rect{298, 230, 64, 64}},
      {0, Rect{70, 630, 84, 44}},
  };
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  int images = 0, shared = 0;
  for (const auto& mp : preview->marks) {
    EXPECT_EQ(mp.skip, RedactionSkip::kNone) << redaction_skip_name(mp.skip);
    images += mp.images;
    shared += mp.shared_images;
  }
  EXPECT_EQ(images, 4);
  EXPECT_EQ(shared, 1) << "Im1 은 2쪽도 그린다";
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(result->images(), 4);
  EXPECT_EQ(image_count(*doc, 0), 0);
  EXPECT_NE(all_text(*doc, 0).find("Page line between"), std::string::npos);
  EXPECT_NE(all_text(*doc, 0).find("Form line beside"), std::string::npos);
  auto bytes = doc->save_to_memory();
  ASSERT_TRUE(bytes);
  const std::string saved(bytes->begin(), bytes->end());
  EXPECT_EQ(saved.find("/DeviceRGB"), std::string::npos) << "Im2 스트림이 파일에서 사라진다";
  EXPECT_EQ(saved.find("/Im2"), std::string::npos);
  EXPECT_EQ(saved.find("/Im3"), std::string::npos);
  EXPECT_EQ(saved.find(" BI "), std::string::npos);
  EXPECT_NE(saved.find("/Im1"), std::string::npos) << "공유 이미지는 남는다";
  EXPECT_EQ(image_count(*doc, 1), 1);
  EXPECT_EQ(render(*doc, 1).pixels, page1_before.pixels) << "2쪽은 그대로";
}

TEST(Redaction, PreviewReportsReasons) {
  {
    auto doc = PdfiumDocument::open(testdata("text-lines-form.pdf"));
    ASSERT_TRUE(doc);
    const std::vector<RedactionMark> marks = {
        mark_of(*doc, 0, "Nested form line"),
        mark_of(*doc, 0, "Inside form first"),
        mark_of(*doc, 2, "Shared form line"),
    };
    auto preview = doc->preview_redaction(marks, {});
    ASSERT_TRUE(preview) << preview.error().message;
    ASSERT_EQ(preview->marks.size(), 3u);
    EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kNestedForm);
    EXPECT_EQ(preview->marks[1].skip, RedactionSkip::kNone);
    EXPECT_EQ(preview->marks[2].skip, RedactionSkip::kSharedForm);
    auto refused = doc->redact({marks[2]}, {});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
    EXPECT_EQ(doc->document_state_count(), 0) << "거절은 토큰을 남기지 않는다";
    EXPECT_FALSE(doc->has_redactions());
    // 1단계 Form 안의 줄은 지워진다
    auto ok = doc->redact({marks[1]}, {});
    ASSERT_TRUE(ok) << ok.error().message;
    EXPECT_EQ(all_text(*doc, 0).find("Inside form first"), std::string::npos);
    EXPECT_NE(all_text(*doc, 0).find("Inside form second"), std::string::npos);
  }
  {
    auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_GT(doc->signature_count(), 0);
    const RedactionMark mark{0, Rect{72, 72, 100, 20}};
    auto preview = doc->preview_redaction({mark}, {});
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kSigned);
    auto refused = doc->redact({mark}, {});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  }
  {
    auto doc = PdfiumDocument::open(testdata("pattern-bomb.pdf"));
    ASSERT_TRUE(doc);
    const RedactionMark mark{1, Rect{72, 72, 100, 20}};
    auto preview = doc->preview_redaction({mark}, {});
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kHazard);
    EXPECT_FALSE(doc->redact({mark}, {}));
  }
  {
    auto doc = PdfiumDocument::open(testdata("perm-assemble-only.pdf"));
    ASSERT_TRUE(doc);
    const RedactionMark mark{0, Rect{72, 72, 100, 20}};
    auto preview = doc->preview_redaction({mark}, {});
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kPermission);
    auto refused = doc->redact({mark}, {});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().code, ErrorCode::kPermissionDenied);
  }
}

// 한 쪽에서 qpdf 가 거절하는 표시(공유 Form 줄)와 문제없는 표시(빈 영역)가 같이 있으면 거절되는
// 표시만 건너뛴다 — 예전에는 쪽 단위 거절이 그 쪽의 모든 표시에 붙었다 (#211)
TEST(Redaction, RefusalOnPageSkipsOnlyTheRefusedMark) {
  auto doc = PdfiumDocument::open(testdata("text-lines-form.pdf"));
  ASSERT_TRUE(doc);
  const std::vector<RedactionMark> marks = {
      mark_of(*doc, 2, "Shared form line"),
      RedactionMark{2, Rect{300, 400, 80, 40}},  // 빈 영역 — 덮개만
      mark_of(*doc, 0, "Inside form first"),     // 다른 쪽 — 영향 없음
  };
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  ASSERT_EQ(preview->marks.size(), 3u);
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kSharedForm);
  EXPECT_EQ(preview->marks[1].skip, RedactionSkip::kNone);
  EXPECT_EQ(preview->marks[2].skip, RedactionSkip::kNone);
  EXPECT_GT(preview->marks[2].glyphs, 0);
  // 앱의 "나머지 적용" 과 같이 통과한 표시만 적용하면 된다
  auto ok = doc->redact({marks[1], marks[2]}, {});
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_NE(all_text(*doc, 2).find("Shared form line"), std::string::npos);
  EXPECT_EQ(all_text(*doc, 0).find("Inside form first"), std::string::npos);
  EXPECT_TRUE(doc->has_redactions());
}

TEST(Redaction, MultiPageOneToken) {
  auto doc = PdfiumDocument::open(testdata("redact-image.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before0 = render(*doc, 0), before1 = render(*doc, 1);
  const std::vector<RedactionMark> marks = {mark_of(*doc, 0, "between the images"),
                                            mark_of(*doc, 1, "shared image")};
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(doc->document_state_count(), 1);
  ASSERT_EQ(result->pages.size(), 2u);
  EXPECT_EQ(result->pages[0].page, 0);
  EXPECT_EQ(result->pages[1].page, 1);
  EXPECT_EQ(doc->redacted_regions().size(), 2u);
  const Bitmap after0 = render(*doc, 0), after1 = render(*doc, 1);
  EXPECT_NE(after0.pixels, before0.pixels);
  EXPECT_NE(after1.pixels, before1.pixels);
  ASSERT_TRUE(doc->restore_document_state(result->before));
  EXPECT_EQ(render(*doc, 0).pixels, before0.pixels);
  EXPECT_EQ(render(*doc, 1).pixels, before1.pixels);
  EXPECT_TRUE(doc->redacted_regions().empty());
  EXPECT_FALSE(doc->has_redactions()) << "복원하면 리댁션 없음";
  doc->drop_document_state(result->before);
  auto again = doc->redact(marks, {});
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(render(*doc, 0).pixels, after0.pixels);
  EXPECT_EQ(render(*doc, 1).pixels, after1.pixels);
}

TEST(Redaction, EncryptedDocumentKeepsEncryption) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic-enc.pdf"), "owner");
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->security_info().encrypted);
  const RedactionMark mark = mark_of(*doc, 0, "brown fox");
  auto result = doc->redact({mark}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(all_text(*doc).find("brown fox"), std::string::npos);
  ScopedTempDir dir;
  const auto out = dir / "redacted-enc.pdf";
  auto saved = save_document_safely(*doc, out, {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_FALSE(PdfiumDocument::open(out)) << "암호가 유지된다";
  auto reopened = PdfiumDocument::open(out, "owner");
  ASSERT_TRUE(reopened);
  EXPECT_TRUE(reopened->security_info().encrypted);
  EXPECT_EQ(all_text(*reopened).find("brown fox"), std::string::npos);
  EXPECT_NE(all_text(*reopened).find("jumps over"), std::string::npos);
}

TEST(Redaction, ContentStreamSplitAcrossStreams) {
  auto doc = PdfiumDocument::open(testdata("text-lines-split.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before = render(*doc);
  const auto index = text_of(*doc);
  const auto whole_before = boxes_of(index, "Whole line here");
  const auto split_tail = boxes_of(index, "split");
  const std::vector<RedactionMark> marks = {{0, united(boxes_of(index, "operands"))},
                                            {0, united(boxes_of(index, "Arr"))}};
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  const auto after_index = text_of(*doc);
  const std::string text = after_index.all_text();
  EXPECT_EQ(text.find("operands"), std::string::npos) << text;
  EXPECT_EQ(text.find("Arr"), std::string::npos) << text;
  EXPECT_NE(text.find("Split"), std::string::npos) << text;
  EXPECT_NE(text.find("ay split"), std::string::npos) << text;
  EXPECT_NE(text.find("Whole line here"), std::string::npos) << text;
  expect_same_boxes(whole_before, boxes_of(after_index, "Whole line here"), "whole");
  expect_same_boxes(split_tail, boxes_of(after_index, "split"), "split");
  EXPECT_EQ(diff_outside(before, render(*doc), {marks[0].rect, marks[1].rect}, 2.0), 0);
}

TEST(Redaction, VerificationFailureRollsBack) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before = render(*doc);
  auto bytes_before = doc->save_to_memory();
  ASSERT_TRUE(bytes_before);
  const RedactionMark mark = mark_of(*doc, 0, "brown fox");
  // 검증 직전에 표시 자리에 흰 이미지를 넣는다 → 덮개·이미지 검증이 실패해야 한다
  doc->redact_verify_hook_for_testing = [&](PdfiumDocument& d) {
    ImagePixels px;
    px.width = px.height = 2;
    px.bgra.assign(16, 255);
    ImageSpec spec;
    spec.source = px;
    spec.rect = mark.rect;
    auto added = d.add_image_object(0, spec);
    EXPECT_TRUE(added);
  };
  auto result = doc->redact({mark}, {});
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, ErrorCode::kSaveVerifyFailed);
  EXPECT_NE(result.error().message.find("redaction verify"), std::string::npos)
      << result.error().message;
  doc->redact_verify_hook_for_testing = nullptr;
  EXPECT_EQ(doc->document_state_count(), 0);
  EXPECT_FALSE(doc->has_redactions());
  EXPECT_TRUE(doc->redacted_regions().empty());
  EXPECT_EQ(render(*doc).pixels, before.pixels) << "롤백 뒤 렌더 동일";
  EXPECT_NE(all_text(*doc).find("brown fox"), std::string::npos);
  EXPECT_EQ(image_count(*doc, 0), 0) << "훅이 넣은 이미지도 함께 사라진다";
  // 롤백 뒤에는 정상 적용이 된다
  auto ok = doc->redact({mark}, {});
  ASSERT_TRUE(ok) << ok.error().message;
}

TEST(Redaction, SaveRefusesIncrementalAndReverifies) {
  auto doc = PdfiumDocument::open(testdata("redact-image.pdf"));
  ASSERT_TRUE(doc);
  const std::vector<RedactionMark> marks = {mark_of(*doc, 1, "shared image"),
                                            {1, Rect{70, 70, 124, 84}}};
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;
  auto refused = save_document_safely(*doc, dir / "inc.pdf", incremental);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  const auto out = dir / "redacted.pdf";
  auto saved = save_document_safely(*doc, out, {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  for (const auto& ch : text_of(*reopened, 1).chars) {
    if (ch.box.empty()) continue;
    for (const auto& m : marks) EXPECT_FALSE(ch.box.intersects(m.rect)) << "글자가 남았다";
  }
  EXPECT_EQ(image_count(*reopened, 1), 0);
  auto check = QpdfTools::check(out);
  ASSERT_TRUE(check);
  EXPECT_TRUE(check->warnings.empty());
  // 쪽 삭제 뒤 영역 재배치: 0쪽을 지우면 1쪽 영역이 0쪽으로
  ASSERT_TRUE(doc->delete_pages({0}));
  ASSERT_EQ(doc->page_count(), 1);
  ASSERT_EQ(doc->redacted_regions().size(), 1u);
  EXPECT_EQ(doc->redacted_regions().begin()->first, 0);
  EXPECT_EQ(doc->redacted_regions().begin()->second.size(), 2u);
  auto saved2 = save_document_safely(*doc, dir / "moved.pdf", {});
  ASSERT_TRUE(saved2) << saved2.error().message;
}

// 테스트 폰트로 TextObjectsSpec 을 만든다 (text_object_test 와 같다)
TextObjectsSpec text_spec(const std::string& text, Point origin, double size) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  EXPECT_TRUE(face);
  const edit::ShapedText shaped = (*face)->shape(text, size);
  std::vector<std::uint32_t> gids;
  for (const auto& g : shaped.glyphs) gids.push_back(g.gid);
  auto subset = (*face)->subset(gids);
  EXPECT_TRUE(subset);
  TextObjectsSpec spec;
  spec.font.key = subset->key;
  spec.font.ttf = subset->ttf;
  spec.font.cid_to_gid = subset->cid_to_gid;
  TextLineSpec line;
  line.origin = {origin.x, origin.y + shaped.ascent};
  line.font_size = size;
  line.color = {255, 255, 255, 255};
  std::vector<std::pair<std::uint32_t, std::u32string>> cu;
  for (const auto& g : shaped.glyphs) {
    line.cids.push_back(subset->old_to_new.at(g.gid));
    cu.emplace_back(subset->old_to_new.at(g.gid), g.text);
  }
  spec.font.to_unicode_cmap = edit::make_to_unicode_cmap(cu);
  spec.lines.push_back(line);
  return spec;
}

// 리뷰 수정 (#207): 두 쪽이 같은 콘텐츠 스트림을 가리키면 거절 — 수술이 다른 쪽도 바꾼다
TEST(Redaction, SharedContentStreamIsRefused) {
  auto doc = PdfiumDocument::open(testdata("redact-shared.pdf"));
  ASSERT_TRUE(doc);
  const RedactionMark mark = mark_of(*doc, 0, "Shared content");
  auto preview = doc->preview_redaction({mark}, {});
  ASSERT_TRUE(preview) << preview.error().message;
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kSharedContent);
  auto refused = doc->redact({mark}, {});
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
  EXPECT_NE(refused.error().message.find("shared-content"), std::string::npos)
      << refused.error().message;
  EXPECT_EQ(doc->document_state_count(), 0);
  EXPECT_NE(all_text(*doc, 1).find("Shared content"), std::string::npos) << "다른 쪽은 그대로";
  // 빈 영역(글자 없음)은 수술이 없어 덮개만 그린다 — 공유 스트림을 건드리지 않는다
  auto ok = doc->redact({{0, Rect{400, 700, 50, 30}}}, {});
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_NE(all_text(*doc, 1).find("Shared content"), std::string::npos);
}

// 리뷰 수정 (#207): 표시와 겹치는 주석은 쪽 내용 위에 그려져 덮개로 가려지지 않는다 → 거절
TEST(Redaction, AnnotationUnderMarkIsRefused) {
  auto doc = PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(doc);
  auto annots = doc->annotations(0);
  ASSERT_TRUE(annots);
  ASSERT_FALSE(annots->empty());
  const Rect under = annots->front().rect;
  ASSERT_FALSE(under.empty());
  const std::vector<RedactionMark> marks = {{0, under}, {0, Rect{500, 740, 40, 20}}};
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kAnnotation);
  EXPECT_EQ(preview->marks[1].skip, RedactionSkip::kNone);
  auto refused = doc->redact({marks[0]}, {});
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
}

// 리뷰 수정 (#207): 쪽 회전은 리댁션 영역도 돌린다 — 저장 검증이 옛 좌표를 보지 않는다
TEST(Redaction, RotationKeepsRegionsAligned) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  const RedactionMark mark = mark_of(*doc, 0, "brown fox");
  ASSERT_TRUE(doc->redact({mark}, {}));
  auto size = doc->page_size(0);
  ASSERT_TRUE(size);
  const double height = size->height;
  ASSERT_TRUE(doc->set_page_rotation(0, 1));
  ASSERT_EQ(doc->redacted_regions().at(0).size(), 1u);
  const Rect turned = doc->redacted_regions().at(0).front();
  const Rect& r = mark.rect;
  EXPECT_NEAR(turned.x, height - (r.y + r.h), 1e-6);
  EXPECT_NEAR(turned.y, r.x, 1e-6);
  EXPECT_NEAR(turned.w, r.h, 1e-6);
  EXPECT_NEAR(turned.h, r.w, 1e-6);
  // 돌린 쪽에서 영역 안에 글자가 없고(덮개 자리) 밖의 글자는 있다
  bool any_char = false;
  for (const auto& ch : text_of(*doc, 0).chars) {
    if (ch.box.empty()) continue;
    any_char = true;
    EXPECT_FALSE(ch.box.intersects(turned));
  }
  EXPECT_TRUE(any_char);
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "rotated.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  // 되돌리면 원래 영역
  ASSERT_TRUE(doc->set_page_rotation(0, 0));
  const Rect back = doc->redacted_regions().at(0).front();
  EXPECT_NEAR(back.x, r.x, 1e-6);
  EXPECT_NEAR(back.y, r.y, 1e-6);
  EXPECT_NEAR(back.w, r.w, 1e-6);
  EXPECT_NEAR(back.h, r.h, 1e-6);
}

// 리뷰 수정 (#207): 덮개 위에 넣은 OnPdf 텍스트 상자는 되살아난 글이 아니다 — 저장이 된다
TEST(Redaction, TextAddedOverCoverStillSaves) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  const RedactionMark mark = mark_of(*doc, 0, "brown fox");
  ASSERT_TRUE(doc->redact({mark}, {}));
  // 테스트 글꼴 서브셋에 있는 글자만 (fetch_font.py TEXT)
  const TextObjectsSpec spec = text_spec("지울 글", {mark.rect.x, mark.rect.y}, mark.rect.h * 0.8);
  auto added = doc->add_text_objects(0, spec);
  ASSERT_TRUE(added) << added.error().message;
  ScopedTempDir dir;
  const auto out = dir / "labelled.pdf";
  auto saved = save_document_safely(*doc, out, {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(all_text(*reopened).find("brown fox"), std::string::npos);
  EXPECT_NE(all_text(*reopened).find("지울 글"), std::string::npos);
}

// 리뷰 F1: 지운 글을 감싼 마크 콘텐츠의 대체 문자열(/ActualText·/Alt)은 인라인·이름 자원·구조 트리
// 어디에 있든 파일에서 사라진다. 지우지 않은 구간의 것은 남는다
TEST(Redaction, StripsAlternateTextOfRedactedMarkedContent) {
  auto doc = PdfiumDocument::open(testdata("redact-marked.pdf"));
  ASSERT_TRUE(doc);
  // PDFium 추출은 /ActualText 문자열을 객체 사각형에 고르게 펼쳐 돌려준다 → 글자 검색도 그 문자열
  const std::vector<RedactionMark> marks = {mark_of(*doc, 0, "inline"), mark_of(*doc, 0, "named"),
                                            mark_of(*doc, 0, "struct")};
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  for (const auto& mp : preview->marks) EXPECT_EQ(mp.skip, RedactionSkip::kNone);
  EXPECT_EQ(preview->marks[0].glyphs, 1) << "/ActualText 객체는 한 조각 (통째로)";
  EXPECT_EQ(preview->marks[2].glyphs, 6);
  auto result = doc->redact(marks, {});
  ASSERT_TRUE(result) << result.error().message;
  ScopedTempDir dir;
  const auto out = dir / "marked.pdf";
  auto saved = save_document_safely(*doc, out, {});
  ASSERT_TRUE(saved) << saved.error().message;
  const std::string file = file_bytes(out);
  for (const char* secret : {"Secret inline text", "Secret named text", "Alt named",
                             "Secret struct text", "Alt struct", "Parent secret"}) {
    EXPECT_EQ(file.find(secret), std::string::npos) << secret << " 가 파일에 남았다";
  }
  auto bytes = doc->save_to_memory();
  ASSERT_TRUE(bytes);
  auto stream = QpdfTools::page_content(*bytes, {}, 0);
  ASSERT_TRUE(stream) << stream.error().message;
  EXPECT_EQ(stream->find("ActualText"), std::string::npos) << *stream;
  EXPECT_NE(stream->find("/Span << /MCID 7 >> BDC"), std::string::npos)
      << "이름 자원 속성은 인라인 사전으로: " << *stream;
  EXPECT_NE(stream->find("/MCID 0"), std::string::npos) << "MCID 는 남는다";
  const std::string text = all_text(*doc);
  EXPECT_NE(text.find("Plain line stays"), std::string::npos);
  EXPECT_NE(text.find("Tagged "), std::string::npos) << text;
  EXPECT_NE(text.find(" line"), std::string::npos) << text;
  for (const char* gone : {"Secret", "Inline alt", "Named alt", "struct"})
    EXPECT_EQ(text.find(gone), std::string::npos) << gone << ": " << text;
  auto check = QpdfTools::check(out);
  ASSERT_TRUE(check);
  EXPECT_TRUE(check->warnings.empty());
}

// 리뷰 F4: Tm 으로 돌린 가로 글도 글리프 단위로 지운다 (세로쓰기가 아니다)
TEST(Redaction, RotatedTextIsRedactedByGlyph) {
  auto doc = PdfiumDocument::open(testdata("redact-marked.pdf"));
  ASSERT_TRUE(doc);
  const RedactionMark mark = mark_of(*doc, 0, "line", "Rotated line text");
  auto preview = doc->preview_redaction({mark}, {});
  ASSERT_TRUE(preview) << preview.error().message;
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kNone);
  EXPECT_EQ(preview->marks[0].glyphs, 4);
  auto result = doc->redact({mark}, {});
  ASSERT_TRUE(result) << result.error().message;
  const std::string text = all_text(*doc);
  EXPECT_NE(text.find("Rotated text"), std::string::npos) << text;
  EXPECT_EQ(text.find("Rotated line"), std::string::npos) << text;
}

TEST(Redaction, RejectsBadMarks) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  EXPECT_FALSE(doc->redact({}, {}));
  EXPECT_FALSE(doc->redact({{5, Rect{0, 0, 10, 10}}}, {}));
  EXPECT_FALSE(doc->redact({{0, Rect{0, 0, 0, 0}}}, {}));
  EXPECT_EQ(doc->document_state_count(), 0);
  // 글자가 없는 빈 영역도 덮개는 그려진다
  auto result = doc->redact({{0, Rect{400, 700, 50, 30}}}, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(result->glyphs(), 0);
  EXPECT_TRUE(pixel_is(render(*doc), 425, 715, 0, 0, 0));
}

}  // namespace
}  // namespace onpdf::engine

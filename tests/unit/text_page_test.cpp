// 실제 PDF 에서 텍스트 인덱스 추출 (전역 PdfiumLibrary 환경)

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/view/text_index.h"

#include "../test_support.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <string>
#include <string_view>

namespace onpdf::engine {
namespace {

using onpdf::test::testdata;

// 글자 상자(포인트)가 렌더된 글리프 위에 놓이는지: 쪽을 scale 2 로 그려 각 상자 안에 어두운 픽셀이
// 있어야 한다. 다른 그래픽(테두리·막대)이 있어도 영향받지 않고, 좌표계가 어긋나면(회전 미반영 등)
// 대부분 실패한다.
void expect_char_boxes_contain_ink(const char* file, int page) {
  auto doc = PdfiumDocument::open(testdata(file));
  ASSERT_TRUE(doc) << doc.error().message;
  auto index = doc->load_text(page);
  ASSERT_TRUE(index) << index.error().message;
  ASSERT_GT(index->char_count(), 0);
  RenderOptions options;
  options.scale = 2.0f;
  auto bitmap = doc->render_page(page, options);
  ASSERT_TRUE(bitmap);
  int boxed = 0, inked = 0;
  for (const auto& c : index->chars) {
    if (c.box.empty() || c.code == U' ') continue;
    ++boxed;
    const int x0 = std::max(0, static_cast<int>(c.box.x * 2)),
              y0 = std::max(0, static_cast<int>(c.box.y * 2));
    const int x1 = std::min(bitmap->width, static_cast<int>(c.box.right() * 2) + 1);
    const int y1 = std::min(bitmap->height, static_cast<int>(c.box.bottom() * 2) + 1);
    bool dark = false;
    for (int y = y0; y < y1 && !dark; ++y) {
      const std::uint8_t* row = bitmap->row(y);
      for (int x = x0; x < x1; ++x) {
        if (row[x * 4] < 160 || row[x * 4 + 1] < 160 || row[x * 4 + 2] < 160) {
          dark = true;
          break;
        }
      }
    }
    if (dark) ++inked;
  }
  ASSERT_GT(boxed, 0);
  EXPECT_GE(inked, boxed * 9 / 10)
      << file << " page " << page << ": " << inked << " / " << boxed << " char boxes contain ink";
}

TEST(TextPage, KoreanEmbeddedTextAndLines) {
  auto doc = PdfiumDocument::open(testdata("korean-embedded.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  EXPECT_EQ(index->char_count(), 103);
  EXPECT_EQ(index->lines.size(), 4u);
  const std::string text = index->all_text();
  EXPECT_NE(text.find("안녕하세요, OnPdf 입니다."), std::string::npos);
  EXPECT_EQ(index->text(index->lines[0].chars), "안녕하세요, OnPdf 입니다.");
  EXPECT_TRUE(index->links.empty());
  // 줄은 위에서 아래로
  for (std::size_t i = 1; i < index->lines.size(); ++i) {
    EXPECT_GT(index->lines[i].box.y, index->lines[i - 1].box.y);
  }
}

TEST(TextPage, SystemFontKoreanViaCMap) {
  auto doc = PdfiumDocument::open(testdata("korean-system-font.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  EXPECT_NE(index->all_text().find("시스템 폰트"), std::string::npos);
}

TEST(TextPage, ScannedPageHasNoText) {
  auto doc = PdfiumDocument::open(testdata("scanned.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  EXPECT_EQ(index->char_count(), 0);
  EXPECT_TRUE(index->lines.empty());
  EXPECT_EQ(index->nearest_position({10, 10}), 0);
}

TEST(TextPage, CharBoxesMatchRenderedContent) {
  expect_char_boxes_contain_ink("korean-embedded.pdf", 0);
  expect_char_boxes_contain_ink("simple.pdf", 0);
}

TEST(TextPage, RotatedPageBoxesMatchRenderAndFormOneLine) {
  expect_char_boxes_contain_ink("mixed-sizes.pdf", 5);
  expect_char_boxes_contain_ink("mixed-sizes.pdf", 6);
  auto doc = PdfiumDocument::open(testdata("mixed-sizes.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(5);
  ASSERT_TRUE(index);
  EXPECT_EQ(index->lines.size(), 1u);
  EXPECT_NE(index->all_text().find("Rotate 90"), std::string::npos);
  // 회전된 쪽에서는 글자가 세로로 쌓인다(쪽 포인트 y 증가, x 거의 같음) — 좌표계가 렌더와 같다는
  // 증거
  const auto& a = index->chars[0].box;
  const auto& b = index->chars[1].box;
  EXPECT_NEAR(a.x, b.x, a.w + 1.0);
  EXPECT_GT(std::abs(b.y - a.y), 1.0);
}

// 글자 범위 (첫 일치). ASCII needle
view::TextRange range_of(const view::PageTextIndex& index, std::string_view needle) {
  for (int i = 0; i + static_cast<int>(needle.size()) <= index.char_count(); ++i) {
    bool same = true;
    for (std::size_t k = 0; k < needle.size() && same; ++k)
      same = index.chars[static_cast<std::size_t>(i) + k].code ==
             static_cast<char32_t>(static_cast<unsigned char>(needle[k]));
    if (same) return {i, i + static_cast<int>(needle.size())};
  }
  return {};
}

// 마크업 사각형(#215)은 고른 글자와 무관하게 줄 높이가 같다 — 글리프 상자는 낮은 글자(er)·높은
// 글자(Le)·내려가는 글자(po)마다 다르다. 진행 방향 길이는 글리프 상자와 같다
TEST(TextPage, MarkupRectsHaveFontHeightRegardlessOfLetters) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  std::vector<Rect> glyph, markup;
  for (std::string_view word : {"er", "Le", "po"}) {
    const view::TextRange r = range_of(*index, word);
    ASSERT_FALSE(r.empty()) << word;
    const auto g = index->selection_rects(r);
    const auto m = index->markup_rects(r);
    ASSERT_EQ(g.size(), 1u) << word;
    ASSERT_EQ(m.size(), 1u) << word;
    EXPECT_NEAR(m[0].x, g[0].x, 1e-9) << word;
    EXPECT_NEAR(m[0].w, g[0].w, 1e-9) << word;
    EXPECT_LE(m[0].y, g[0].y + 1e-6) << word << ": 글리프를 덮는다";
    EXPECT_GE(m[0].bottom(), g[0].bottom() - 1e-6) << word;
    glyph.push_back(g[0]);
    markup.push_back(m[0]);
  }
  EXPECT_GT(std::abs(glyph[0].h - glyph[1].h), 1.0) << "글리프 상자는 글자마다 높이가 다르다";
  EXPECT_GT(std::abs(glyph[0].bottom() - glyph[2].bottom()), 1.0);
  for (std::size_t k = 1; k < markup.size(); ++k) {
    EXPECT_NEAR(markup[k].y, markup[0].y, 0.01);
    EXPECT_NEAR(markup[k].h, markup[0].h, 0.01);
  }
}

// 한글 CID 글꼴 줄 (#215): 받침 없는 글자(가나)·받침 있는 글자(한글)·숫자(0123)가 같은 줄에서 같은
// 마크업 높이
TEST(TextPage, MarkupRectsKoreanCidFont) {
  auto doc = PdfiumDocument::open(testdata("korean-embedded.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  const std::u32string line = U"가나다라마바사아자차카타파하 0123456789";
  int start = -1;
  for (int i = 0; i + static_cast<int>(line.size()) <= index->char_count() && start < 0; ++i) {
    bool same = true;
    for (std::size_t k = 0; k < line.size() && same; ++k)
      same = index->chars[static_cast<std::size_t>(i) + k].code == line[k];
    if (same) start = i;
  }
  ASSERT_GE(start, 0);
  const auto ga = index->markup_rects({start, start + 2});            // 가나
  const auto digits = index->markup_rects({start + 15, start + 19});  // 0123
  ASSERT_EQ(ga.size(), 1u);
  ASSERT_EQ(digits.size(), 1u);
  EXPECT_NEAR(ga[0].y, digits[0].y, 0.01);
  EXPECT_NEAR(ga[0].h, digits[0].h, 0.01);
}

// 90° 회전 쪽: 글이 세로로 진행하므로 직각 방향은 가로 — 마크업 사각형의 x·폭이 같다
TEST(TextPage, MarkupRectsOnRotatedPage) {
  auto doc = PdfiumDocument::open(testdata("mixed-sizes.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(5);
  ASSERT_TRUE(index) << index.error().message;
  const view::TextRange a = range_of(*index, "ot");
  const view::TextRange b = range_of(*index, "Ro");
  ASSERT_FALSE(a.empty());
  ASSERT_FALSE(b.empty());
  const auto ma = index->markup_rects(a);
  const auto mb = index->markup_rects(b);
  const auto ga = index->selection_rects(a);
  ASSERT_EQ(ma.size(), 1u);
  ASSERT_EQ(mb.size(), 1u);
  EXPECT_NEAR(ma[0].x, mb[0].x, 0.01);
  EXPECT_NEAR(ma[0].w, mb[0].w, 0.01);
  EXPECT_NEAR(ma[0].y, ga[0].y, 1e-9) << "진행 방향(세로) 길이는 글리프 상자 그대로";
  EXPECT_NEAR(ma[0].h, ga[0].h, 1e-9);
}

TEST(TextPage, LinksFromAnnotationsPdf) {
  auto doc = PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  ASSERT_EQ(index->links.size(), 3u);
  int uri = 0, page = 0, blocked = 0;
  for (const auto& link : index->links) {
    if (link.kind == view::LinkKind::kUri) {
      ++uri;
      if (!view::is_safe_uri(link.uri)) ++blocked;
    } else {
      ++page;
      EXPECT_EQ(link.page, 1);
      // 링크는 추출 때 바로 쪽 포인트로 변환한다: /XYZ 72 700 → (72, 792-700=92). 미변환 좌표는
      // 두지 않는다
      ASSERT_TRUE(link.location.has_value());
      EXPECT_FALSE(link.user_location.has_value());
      EXPECT_NEAR(link.location->x, 72.0, 0.01);
      EXPECT_NEAR(link.location->y, 92.0, 0.01);
      // 목차가 쓰는 지연 변환 경로와 같은 결과 (두 경로가 같은 좌표계)
      auto lazy = doc->resolve_location(link.page, {72, 700});
      ASSERT_TRUE(lazy) << lazy.error().message;
      EXPECT_NEAR(lazy->x, link.location->x, 0.01);
      EXPECT_NEAR(lazy->y, link.location->y, 0.01);
    }
    EXPECT_FALSE(link.box.empty());
  }
  EXPECT_EQ(uri, 2);
  EXPECT_EQ(page, 1);
  EXPECT_EQ(blocked, 1);
  // 링크 사각형 hit: 내부 링크 Rect [72 360 300 380] → 쪽 포인트 y = 792-380 .. 792-360
  const auto* hit = index->link_at({100, 792 - 370});
  ASSERT_NE(hit, nullptr);
  EXPECT_EQ(hit->kind, view::LinkKind::kPage);
}

// 줄 묶음 휴리스틱: 회전 텍스트 매트릭스·1 Tf+Tm 스케일·위첨자·2단 (리뷰 W1/W2 회귀)
TEST(TextPage, LineHeuristicsHandleRotatedMatrixAndScaledFont) {
  auto doc = PdfiumDocument::open(testdata("text-layout.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  std::vector<std::string> lines;
  for (const auto& line : index->lines) lines.push_back(index->text(line.chars));
  auto has = [&](const char* needle) {
    return std::any_of(lines.begin(), lines.end(),
                       [&](const std::string& l) { return l == needle; });
  };
  EXPECT_TRUE(has("Normal line of text")) << index->all_text();
  EXPECT_TRUE(has("Rotated text matrix")) << index->all_text();  // 회전 Tm 이 한 줄
  EXPECT_TRUE(has("E=mc2")) << index->all_text();                // 1 Tf 스케일 + 위첨자가 한 줄
  // 같은 기준선의 두 단은 PDFium 이 읽기 순서로 합치거나 나눌 수 있다 — 어느 쪽이든 한 줄에 두
  // 단어가 모두 있거나 각각 한 줄
  const bool columns_ok = has("Left column Right column") || has("Right column Left column") ||
                          (has("Left column") && has("Right column"));
  EXPECT_TRUE(columns_ok) << index->all_text();
  EXPECT_LE(index->lines.size(), 5u) << index->all_text();
  // 회전 줄은 세로로 길고, 그 줄에서 nearest_position 이 y 축으로 동작한다
  const auto rotated = std::find_if(
      index->lines.begin(), index->lines.end(),
      [&](const view::TextLine& l) { return index->text(l.chars) == "Rotated text matrix"; });
  ASSERT_NE(rotated, index->lines.end());
  EXPECT_GT(rotated->box.h, rotated->box.w);
  const int first = rotated->chars.start;
  const auto& c0 = index->chars[static_cast<std::size_t>(first)].box;
  const auto& c1 = index->chars[static_cast<std::size_t>(first + 1)].box;
  EXPECT_LT(c1.y, c0.y);  // 위로 흐르는 글: 둘째 글자가 더 위
  // 첫 글자 중심에서 읽기 방향으로 살짝 지난 지점(둘째 글자 쪽) → 첫 글자 뒤 = first+1
  const double c0_center = c0.y + c0.h / 2, c1_center = c1.y + c1.h / 2;
  const int just_after_first =
      index->nearest_position({c0.x + c0.w / 2, c0_center - (c0_center - c1_center) * 0.3});
  EXPECT_EQ(just_after_first, first + 1);
  // 줄의 위쪽 끝(읽기 방향 끝) 너머 → 줄 끝, 아래쪽 너머 → 줄 시작
  EXPECT_EQ(index->nearest_position({c0.x + c0.w / 2, rotated->box.y - 5}), rotated->chars.end);
  EXPECT_EQ(index->nearest_position({c0.x + c0.w / 2, rotated->box.bottom() + 5}),
            rotated->chars.start);
  // source_index 는 PDFium 인덱스 (줄바꿈 문자를 버리므로 단조 증가하되 건너뛸 수 있음)
  for (std::size_t i = 1; i < index->chars.size(); ++i) {
    EXPECT_GT(index->chars[i].source_index, index->chars[i - 1].source_index);
  }
}

// ---- 검색 (search_page) ----
struct SearchOutcome {
  view::PageSearchResult result;
  std::shared_ptr<const view::PageTextIndex> index;  // 결과 텍스트 확인용 (별도 로드)
  [[nodiscard]] std::string text(std::size_t i) const {
    return index ? index->text(result.ranges[i]) : std::string{};
  }
};

void run_search(const char* file, int page, const char* query, view::SearchOptions o,
                SearchOutcome& out) {
  auto doc = PdfiumDocument::open(testdata(file));
  ASSERT_TRUE(doc) << doc.error().message;
  auto r = doc->search_page(page, query, o);
  ASSERT_TRUE(r) << r.error().message;
  out.result = std::move(*r);
  auto idx = doc->load_text(page);
  ASSERT_TRUE(idx) << idx.error().message;
  out.index = std::make_shared<const view::PageTextIndex>(std::move(*idx));
}

SearchOutcome search(const char* file, int page, const char* query, view::SearchOptions o = {}) {
  SearchOutcome out;
  run_search(file, page, query, o, out);
  return out;
}

TEST(TextPageSearch, KoreanEmbedded) {
  const auto r = search("korean-embedded.pdf", 0, "한글");
  ASSERT_EQ(r.result.ranges.size(), 1u);
  EXPECT_EQ(r.text(0), "한글");
  ASSERT_EQ(r.result.rects.size(), 1u);
  EXPECT_EQ(r.result.rects[0].size(), 1u);
  EXPECT_GT(r.result.char_count, 100);  // PDFium 원본 글자 수 (줄바꿈 포함)
  // 결과 목록의 문맥 (#326): 결과마다 하나, 일치 부분이 검색어
  ASSERT_EQ(r.result.contexts.size(), 1u);
  const view::HitContext& context = r.result.contexts[0];
  EXPECT_EQ(context.text.substr(static_cast<std::size_t>(context.match_start),
                                static_cast<std::size_t>(context.match_size)),
            "한글");
  EXPECT_GT(context.text.size(), static_cast<std::size_t>(context.match_size));
  EXPECT_EQ(context.text.find('\n'), std::string::npos);
}

TEST(TextPageSearch, CaseAndWholeWord) {
  EXPECT_EQ(search("simple.pdf", 0, "page").result.ranges.size(), 1u);  // "test page"
  EXPECT_EQ(search("simple.pdf", 1, "page").result.ranges.size(), 1u);  // "Page 2"
  view::SearchOptions match_case;
  match_case.match_case = true;
  EXPECT_EQ(search("simple.pdf", 1, "page", match_case).result.ranges.size(), 0u);
  EXPECT_EQ(search("simple.pdf", 1, "Page", match_case).result.ranges.size(), 1u);
  view::SearchOptions word;
  word.whole_word = true;
  EXPECT_EQ(search("simple.pdf", 0, "tes", word).result.ranges.size(), 0u);
  EXPECT_EQ(search("simple.pdf", 0, "test", word).result.ranges.size(), 1u);
  EXPECT_EQ(search("simple.pdf", 0, "tes").result.ranges.size(), 1u);
}

TEST(TextPageSearch, NoTextAndNoHits) {
  const auto scanned = search("scanned.pdf", 0, "a");
  EXPECT_TRUE(scanned.result.ranges.empty());
  EXPECT_EQ(scanned.result.char_count, 0);
  const auto none = search("simple.pdf", 0, "zzzz");
  EXPECT_TRUE(none.result.ranges.empty());
  EXPECT_TRUE(none.result.rects.empty());
  EXPECT_GT(none.result.char_count, 0);
}

TEST(TextPageSearch, SystemFontRotatedAndSuperscript) {
  const auto sys = search("korean-system-font.pdf", 0, "시스템");
  ASSERT_EQ(sys.result.ranges.size(), 1u);
  EXPECT_EQ(sys.text(0), "시스템");
  const auto rot = search("mixed-sizes.pdf", 5, "Rotate");
  ASSERT_EQ(rot.result.ranges.size(), 1u);
  ASSERT_EQ(rot.result.rects[0].size(), 1u);
  EXPECT_GT(rot.result.rects[0][0].h, rot.result.rects[0][0].w);  // 회전 쪽: 세로로 긴 하이라이트
  const auto sup = search("text-layout.pdf", 0, "E=mc2");
  ASSERT_EQ(sup.result.ranges.size(), 1u);
  EXPECT_EQ(sup.text(0), "E=mc2");
}

TEST(TextPageSearch, MultipleHitsInLargeDocumentPage) {
  const auto r = search("large-1000.pdf", 499, "Page 500");
  ASSERT_EQ(r.result.ranges.size(), 1u);
  EXPECT_EQ(r.text(0), "Page 500");
}

TEST(TextPageSearch, InvalidUtf8QueryDoesNotTruncate) {
  // overlong "C0 80"(U+0000) 은 U+FFFD 로 바뀌어야 한다. NUL 이면 쿼리가 비어 모든 위치에 맞을 수
  // 있다
  const auto r = search("simple.pdf", 0, "\xC0\x80page");
  EXPECT_TRUE(r.result.ranges.empty());
}

TEST(TextPage, BookmarksPdfHasNoLinkAnnotations) {
  auto doc = PdfiumDocument::open(testdata("bookmarks.pdf"));
  ASSERT_TRUE(doc);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index);
  EXPECT_TRUE(index->links.empty());
  EXPECT_GT(index->char_count(), 0);
}

}  // namespace
// 유니코드 매핑 오류 글자는 U+FFFD 로 추출되고, PDFium 이 준 글자 코드("ABAB")로는 검색되지 않는다
// (#12 C1 결정). 이 파일은 ToUnicode 없는 Type3 글꼴이라 PDFium 값 그대로면 "ABAB" 가 된다 — 그
// 값을 쓰지 않는 것이 결정이다
TEST(TextPage, UnicodeMapErrorBecomesReplacement) {
  auto doc = PdfiumDocument::open(testdata("unicode-map-error.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto index = doc->load_text(0);
  ASSERT_TRUE(index) << index.error().message;
  std::u32string text;
  for (const auto& ch : index->chars) text += ch.code;
  EXPECT_NE(text.find(U"\uFFFD\uFFFD\uFFFD\uFFFD"), std::u32string::npos);
  EXPECT_EQ(text.find(U"ABAB"), std::u32string::npos);
  EXPECT_NE(text.find(U"Unicode map error test"), std::u32string::npos);  // 정상 글꼴 줄은 그대로
  auto found = doc->search_page(0, "ABAB", {});
  ASSERT_TRUE(found) << found.error().message;
  EXPECT_TRUE(found->ranges.empty());
}

TEST(TextPage, SanitizeTextCode) {
  EXPECT_EQ(view::sanitize_text_code('A'), U'A');
  EXPECT_EQ(view::sanitize_text_code(0xAC00), U'\uAC00');       // 한글 그대로
  EXPECT_EQ(view::sanitize_text_code(0x1F600), U'\U0001F600');  // 보조 평면 그대로
  EXPECT_EQ(view::sanitize_text_code(0), U'\uFFFD');
  EXPECT_EQ(view::sanitize_text_code(0xD800), U'\uFFFD');  // 서로게이트
  EXPECT_EQ(view::sanitize_text_code(0xDFFF), U'\uFFFD');
  EXPECT_EQ(view::sanitize_text_code(0xFFFE), U'\uFFFD');    // 비문자
  EXPECT_EQ(view::sanitize_text_code(0x110000), U'\uFFFD');  // 범위 밖
}

}  // namespace onpdf::engine

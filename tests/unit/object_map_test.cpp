// 순번 ↔ 위치 대조 (#393): 개수가 같아도 순번이 밀린 콘텐츠를 수술 전에 거절한다
#include "onpdf/core/engine/object_map.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <limits>

namespace onpdf::engine {
namespace {

using onpdf::test::read_bytes;
using onpdf::test::testdata;

TEST(ObjectMap, DistanceFollowsBaselineWhenStartIsUnknown) {
  const ExpectedText want{100, 50, 12};
  EXPECT_NEAR(place_distance(TextPlace{97, 54, 1, 0, true}, want), 5.0, 1e-9);
  // 앞 글에 이어진 연산자: 진행 방향 자리는 모르고 기준선만 본다
  EXPECT_NEAR(place_distance(TextPlace{20, 50, 1, 0, false}, want), 0.0, 1e-9);
  EXPECT_NEAR(place_distance(TextPlace{20, 58, 1, 0, false}, want), 8.0, 1e-9);
  EXPECT_NEAR(place_distance(TextPlace{100, 700, 0, 1, false}, want), 0.0, 1e-9);
}

TEST(ObjectMap, ReportsMissingAndNonFinitePlaces) {
  ContentPlaces actual;
  actual.text.push_back({10, 10, 1, 0, true});
  actual.images.push_back({0, 0, 100, 100});
  ExpectedPlaces want;
  want.text[0] = {10.5, 10, 12};
  want.images[0] = {1, 0, 100, 101};
  EXPECT_EQ(find_place_mismatch(actual, want), "");
  want.images[0] = {0, 0, 100, 140};
  EXPECT_NE(find_place_mismatch(actual, want).find("image 0"), std::string::npos);
  want.images.clear();
  want.text[1] = {10, 10, 12};
  EXPECT_EQ(find_place_mismatch(actual, want), "text 1: missing");
  want.text.erase(1);
  actual.text[0].x = std::numeric_limits<double>::quiet_NaN();
  EXPECT_NE(find_place_mismatch(actual, want), "");
}

// 저장소의 글·이미지·Form·단락 픽스처 전부에서 모든 객체가 제자리다
TEST(ObjectMap, FixturesMatchPdfium) {
  int files = 0, checked = 0;
  for (const auto& entry : std::filesystem::directory_iterator(testdata("."))) {
    if (entry.path().extension() != ".pdf") continue;
    if (entry.path().filename() == "text-lines-shifted.pdf") continue;
    auto doc = PdfiumDocument::open(entry.path());
    if (!doc) continue;
    const auto bytes = read_bytes(entry.path());
    ++files;
    for (int page = 0; page < std::min(doc->page_count(), 10); ++page) {
      auto check = doc->debug_check_object_map(page, bytes);
      if (!check) continue;  // 손상 문서
      EXPECT_EQ(check->mismatches, 0) << entry.path() << " p" << page << ": " << check->first;
      checked += check->checked;
    }
  }
  EXPECT_GT(files, 30);
  EXPECT_GT(checked, 200);
}

const TextLineInfo* line_with(const std::vector<TextLineInfo>& lines, const std::string& text) {
  for (const auto& l : lines)
    if (l.text.find(text) != std::string::npos) return &l;
  return nullptr;
}

TEST(ObjectMap, ShiftedOrdinalsRefuseLineEditBeforeSurgery) {
  const auto file = testdata("text-lines-shifted.pdf");
  auto doc = PdfiumDocument::open(file);
  ASSERT_TRUE(doc);
  auto check = doc->debug_check_object_map(0, read_bytes(file));
  ASSERT_TRUE(check);
  EXPECT_EQ(check->count_mismatches, 0) << "개수만 보면 맞는 문서여야 한다";
  EXPECT_GE(check->mismatches, 3);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* second = line_with(*lines, "Second visible");
  ASSERT_NE(second, nullptr);
  const std::string id = second->id;
  auto removed = doc->remove_text_line(0, id);
  ASSERT_FALSE(removed);
  EXPECT_EQ(removed.error().code, ErrorCode::kUnsupported);
  EXPECT_TRUE(removed.error().message.starts_with("object-map-mismatch"))
      << removed.error().message;
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  for (const char* kept : {"First visible", "Second visible", "Third visible", "Line after"})
    EXPECT_NE(text->all_text().find(kept), std::string::npos) << kept;
}

// 밀린 구간을 지난 줄은 순번과 위치가 다시 맞는다 — 그 줄은 고칠 수 있다
TEST(ObjectMap, LineOutsideTheShiftStaysEditable) {
  auto doc = PdfiumDocument::open(testdata("text-lines-shifted.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* after = line_with(*lines, "Line after");
  ASSERT_NE(after, nullptr);
  const std::string id = after->id;
  auto removed = doc->remove_text_line(0, id);
  ASSERT_TRUE(removed) << removed.error().message;
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_EQ(text->all_text().find("Line after"), std::string::npos);
  EXPECT_NE(text->all_text().find("Third visible"), std::string::npos);
}

TEST(ObjectMap, ShiftedOrdinalsRefuseRedaction) {
  auto doc = PdfiumDocument::open(testdata("text-lines-shifted.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* second = line_with(*lines, "Second visible");
  ASSERT_NE(second, nullptr);
  const std::vector<RedactionMark> marks{{0, second->bbox}};
  auto preview = doc->preview_redaction(marks, {});
  ASSERT_TRUE(preview) << preview.error().message;
  ASSERT_EQ(preview->marks.size(), 1u);
  EXPECT_EQ(preview->marks[0].skip, RedactionSkip::kBroken);
  auto applied = doc->redact(marks, {});
  ASSERT_FALSE(applied);
  EXPECT_NE(applied.error().message.find("object-map-mismatch"), std::string::npos)
      << applied.error().message;
}

}  // namespace
}  // namespace onpdf::engine

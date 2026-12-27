// 글자 수가 같은 줄 수정 (#394): Tj/TJ 문자열 안의 코드만 바꿔 TJ 커닝·표 열 간격을 그대로 둔다
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/text_line_commands.h"

#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf::engine {
namespace {

using onpdf::test::read_bytes;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

std::string content_of(PdfiumDocument& doc) {
  auto bytes = doc.save_to_memory();
  EXPECT_TRUE(bytes);
  auto content = QpdfTools::page_content(*bytes, "", 0);
  EXPECT_TRUE(content);
  return content ? *content : std::string();
}

std::string replaced(std::string s, const std::string& from, const std::string& to) {
  const auto at = s.find(from);
  EXPECT_NE(at, std::string::npos) << from;
  return at == std::string::npos ? s : s.replace(at, from.size(), to);
}

std::optional<TextLineInfo> line_with(const PdfiumDocument& doc, const std::string& text) {
  auto lines = doc.text_lines(0);
  EXPECT_TRUE(lines);
  if (lines)
    for (const auto& l : *lines)
      if (l.text.find(text) != std::string::npos) return l;
  return std::nullopt;
}

// 줄을 찾아 old_part 를 new_part 로 바꾼 글로 수정한다
Result<LineEditResult> edit(PdfiumDocument& doc, const std::string& old_part,
                            const std::string& new_part) {
  const auto line = line_with(doc, old_part);
  if (!line) return make_error(ErrorCode::kInvalidArgument, "line not found: " + old_part);
  LineReplacement r;
  r.utf8 = replaced(line->text, old_part, new_part);
  return doc.replace_text_line(0, line->id, r);
}

TEST(CodeSwap, HexCellKeepsEveryOtherByte) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = content_of(*doc);
  const auto old_line = line_with(*doc, "1200");
  ASSERT_TRUE(old_line);
  auto result = edit(*doc, "1200", "1800");
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->box.empty()) << "코드 치환은 텍스트 상자를 만들지 않는다";
  EXPECT_NE(result->before, 0u);
  // 숫자 0~9 의 GID 는 11~20 (0x0B~0x14)
  EXPECT_EQ(content_of(*doc), replaced(before, "<000C000D000B000B>", "<000C0013000B000B>"));
  const auto line = line_with(*doc, "1800");
  ASSERT_TRUE(line);
  EXPECT_NE(line->text.find("35"), std::string::npos);
  EXPECT_NEAR(line->bbox.x, old_line->bbox.x, 0.01);
  EXPECT_NEAR(line->bbox.right(), old_line->bbox.right(), 0.6) << "마지막 열이 밀리지 않는다";
}

TEST(CodeSwap, KoreanCharacterIsSwapped) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  auto result = edit(*doc, "항목", "제목");
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->box.empty());
  EXPECT_TRUE(line_with(*doc, "제목"));
}

TEST(CodeSwap, LiteralStringWithEscapes) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = content_of(*doc);
  auto result = edit(*doc, "Item (1)", "Item (7)");
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->box.empty());
  const std::string once = replaced(before, "(Item \\(1\\))", "(Item \\(7\\))");
  EXPECT_EQ(content_of(*doc), once);
  // 8진 표기 바로 뒤와 8진 표기 자체
  result = edit(*doc, "(7) 1200", "(7) 1243");
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_EQ(content_of(*doc), replaced(once, "(12\\0600)", "(1243)"));
  EXPECT_TRUE(line_with(*doc, "1243"));
}

TEST(CodeSwap, FollowingOperatorStaysInPlace) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = content_of(*doc);
  auto result = edit(*doc, "480", "520");  // 숫자는 폭이 같다 → 뒤 TJ 도 제자리
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->box.empty());
  EXPECT_EQ(content_of(*doc), replaced(before, "(480)", "(520)"));
}

TEST(CodeSwap, FormContentIsSwapped) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = content_of(*doc);
  auto result = edit(*doc, "640", "950");
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->box.empty());
  EXPECT_EQ(content_of(*doc), before) << "쪽 콘텐츠는 그대로, Form 안만 바뀐다";
  EXPECT_TRUE(line_with(*doc, "950"));
}

// 폭이 크게 다르거나 글자 수가 다르면 보통 수술(텍스트 상자)로
TEST(CodeSwap, FallsBackToSurgery) {
  for (const auto& [from, to] :
       {std::pair{"ill", "WWW"}, std::pair{"900", "9000"}, std::pair{"900", "9 0"}}) {
    auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
    ASSERT_TRUE(doc);
    auto result = edit(*doc, from, to);
    ASSERT_TRUE(result) << from << ": " << result.error().message;
    EXPECT_FALSE(result->box.empty()) << from << " → " << to;
  }
}

TEST(CodeSwap, FormatChangeUsesSurgery) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  const auto line = line_with(*doc, "1200");
  ASSERT_TRUE(line);
  LineReplacement r;
  r.utf8 = replaced(line->text, "1200", "1300");
  r.color = Color{255, 0, 0, 255};
  auto result = doc->replace_text_line(0, line->id, r);
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_FALSE(result->box.empty());
}

TEST(CodeSwap, CommandUndoRedoAndSave) {
  auto opened = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(opened);
  PdfiumDocument& doc = *opened;
  const std::string before = content_of(doc);
  const auto line = line_with(doc, "1200");
  ASSERT_TRUE(line);
  edit::ReplaceTextLineCommand command(0, line->id, replaced(line->text, "1200", "4567"),
                                       std::nullopt, std::nullopt, nullptr);
  ASSERT_TRUE(command.execute(doc));
  EXPECT_TRUE(command.box().empty());
  const std::string after = content_of(doc);
  EXPECT_NE(after, before);
  ASSERT_TRUE(command.undo(doc));
  EXPECT_EQ(content_of(doc), before);
  ASSERT_TRUE(command.execute(doc));
  EXPECT_EQ(content_of(doc), after);
  // 고친 줄은 새 id 로 다시 고칠 수 있다
  auto again = edit(doc, "4567", "4568");
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_TRUE(again->box.empty());
  ScopedTempDir dir;
  const auto out = dir / "cells.pdf";
  ASSERT_TRUE(save_document_safely(doc, out, {}));
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  EXPECT_TRUE(line_with(*reopened, "4568"));
  command.discard(doc);
}

// 계획이 콘텐츠와 맞지 않으면 바이트를 만들지 않는다
TEST(CodeSwap, RefusesWhenPlanDoesNotMatch) {
  const auto bytes = read_bytes(testdata("text-lines-cells.pdf"));
  CodeSwapPlan plan;
  plan.text_counts[-1] = 5;
  plan.swaps.push_back({-1, 0, 2, 8, U'1', U'2'});
  auto ok = QpdfTools::swap_codes(bytes, "", 0, plan);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(ok->refusal, "");
  const auto refusal = [&](CodeSwapPlan p) {
    auto r = QpdfTools::swap_codes(bytes, "", 0, p);
    EXPECT_TRUE(r);
    return r ? r->refusal : std::string("error");
  };
  auto wrong = plan;
  wrong.text_counts[-1] = 4;
  EXPECT_EQ(refusal(wrong), "content-mismatch");
  wrong = plan;
  wrong.swaps[0].from = U'9';
  EXPECT_EQ(refusal(wrong), "no-code");
  wrong = plan;
  wrong.swaps[0].to = U'龍';
  EXPECT_EQ(refusal(wrong), "no-code");
  wrong = plan;
  wrong.swaps[0].glyph_count = 7;
  EXPECT_EQ(refusal(wrong), "glyph-mismatch");
  wrong = plan;
  wrong.expected[-1].text[0] = {72, 400, 12};
  EXPECT_EQ(refusal(wrong), "object-map-mismatch");
}

}  // namespace
}  // namespace onpdf::engine

// 문단 리플로우 (#248): 줄바꿈 순수 함수, 문단 판정, 문단 교체(엔진·Command), 넘침, 상자 재수정
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/paragraph_layout.h"
#include "onpdf/edit/text_line_commands.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <cmath>
#include <gtest/gtest.h>
#include <set>

namespace onpdf {
namespace {

using engine::TextLineInfo;
using engine::TextParagraphInfo;
using onpdf::test::testdata;

std::shared_ptr<const edit::FontFace> test_face() {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  EXPECT_TRUE(face);
  return face ? *face : nullptr;
}

// ------------------------------------------------------------------ 줄바꿈 (edit 순수 함수)

std::string lines_of(const edit::LaidParagraph& laid) {
  std::string out;
  int line = -1;
  for (const auto& p : laid.pieces) {
    if (p.line != line) {
      if (line >= 0) out += "|";
      line = p.line;
    }
    out += p.utf8;
  }
  return out;
}

const auto kMono = [](int, char32_t) { return 10.0; };  // 모든 글자 10pt
const auto kEm = [](int) { return 10.0; };

TEST(ParagraphLayout, GreedyWrapKeepsTrailingSpacesAndIndent) {
  // 폭 100 = 10글자. 첫 줄은 들여쓰기 20 → 8글자
  const auto laid =
      edit::layout_paragraph({{0, U"aaa bbb ccc ddd eee"}}, kMono, kEm, 100, 20, false);
  EXPECT_EQ(lines_of(laid), "aaa bbb |ccc ddd |eee");
  EXPECT_EQ(laid.lines, 3);
  ASSERT_EQ(laid.pieces.size(), 3u) << "왼쪽 맞춤 줄은 같은 구간을 한 조각으로";
  EXPECT_DOUBLE_EQ(laid.pieces[0].x, 0.0);
}

TEST(ParagraphLayout, LongWordBreaksByCharacterAndForcedBreak) {
  const auto laid =
      edit::layout_paragraph({{0, U"abcdefghijklmn op\nqr"}}, kMono, kEm, 100, 0, false);
  EXPECT_EQ(lines_of(laid), "abcdefghij|klmn op|qr");
  bool forced = false;
  for (const auto& p : laid.pieces)
    if (p.utf8 == "qr") forced = p.forced_break;
  EXPECT_TRUE(forced);
}

TEST(ParagraphLayout, RunsSplitPiecesAndKeepSources) {
  const auto laid =
      edit::layout_paragraph({{0, U"aa "}, {1, U"BB"}, {0, U" cc"}}, kMono, kEm, 100, 0, false);
  ASSERT_EQ(laid.pieces.size(), 3u);
  EXPECT_EQ(laid.pieces[1].source, 1);
  EXPECT_DOUBLE_EQ(laid.pieces[1].x, 30.0);
  EXPECT_EQ(laid.pieces[1].utf8, "BB ") << "다음 구간의 첫 공백은 앞 조각에 붙는다";
  EXPECT_EQ(laid.pieces[2].utf8, "cc");
  EXPECT_DOUBLE_EQ(laid.pieces[2].x, 60.0);
}

TEST(ParagraphLayout, JustifiedSpreadsWordsExceptLastLine) {
  // 폭 100: "aaa bb" (자연 60) → 남는 40 을 공백 1개에 → bb 가 x=80
  const auto laid = edit::layout_paragraph({{0, U"aaa bb cccc"}}, kMono, kEm, 100, 0, true);
  EXPECT_EQ(lines_of(laid), "aaa bb |cccc");
  ASSERT_GE(laid.pieces.size(), 3u);
  EXPECT_EQ(laid.pieces[1].utf8, "bb ");
  EXPECT_DOUBLE_EQ(laid.pieces[1].x + 20.0, 100.0) << "줄 끝 = 폭";
  EXPECT_DOUBLE_EQ(laid.pieces.back().x, 0.0) << "마지막 줄은 왼쪽";
}

TEST(ParagraphLayout, JustifiedLineWithoutSpacesUsesCappedTc) {
  // 9글자(90) 줄은 남는 10 → 글자 사이 8칸 → 1.25 > 0.1em(1.0) → 왼쪽 그대로
  auto laid = edit::layout_paragraph({{0, U"abcdefghi jk"}}, kMono, kEm, 100, 0, true);
  EXPECT_DOUBLE_EQ(laid.line_tc[0], 0.0);
  // 10글자 줄 + 남는 폭 없음 → Tc 0 / 남는 5 → 5/9 ≤ 1 → Tc
  laid = edit::layout_paragraph({{0, U"abcdefghij k"}}, kMono, kEm, 105, 0, true);
  EXPECT_NEAR(laid.line_tc[0], 5.0 / 9.0, 1e-9);
}

TEST(ParagraphLayout, SpaceOnlyRunJoinsThePreviousPiece) {
  // 굵은 낱말 뒤 공백이 다른 구간이어도 공백만의 조각은 만들지 않는다
  const auto laid =
      edit::layout_paragraph({{0, U"aa"}, {1, U" "}, {0, U"bb"}}, kMono, kEm, 100, 0, false);
  for (const auto& p : laid.pieces) EXPECT_NE(p.utf8, " ");
  EXPECT_EQ(lines_of(laid), "aa bb");
}

// ------------------------------------------------------------------ 문단 판정 (엔진)

const TextLineInfo* find_line(const std::vector<TextLineInfo>& lines, const std::string& needle) {
  for (const auto& l : lines)
    if (l.text.find(needle) != std::string::npos) return &l;
  return nullptr;
}

TEST(Paragraphs, DetectsLeftJustifiedAndColumnsButNotCentered) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const auto para_of = [&](const std::string& needle) {
    const TextLineInfo* l = find_line(*lines, needle);
    EXPECT_NE(l, nullptr) << needle;
    return l ? l->paragraph : nullptr;
  };
  auto english = para_of("quick brown");
  ASSERT_NE(english, nullptr);
  EXPECT_EQ(english->line_count, 4);
  EXPECT_NEAR(english->first_indent, 18.0, 0.6);
  EXPECT_NEAR(english->leading, 15.0, 0.1);
  EXPECT_FALSE(english->justified);
  EXPECT_EQ(para_of("important"), english) << "같은 문단의 줄은 같은 정보를 공유";
  EXPECT_EQ(english->runs.size(), 3u) << "보통 · 굵게 · 보통 (줄을 넘는 보통은 하나)";
  EXPECT_NE(english->text.find("lazy dog and this important"), std::string::npos) << english->text;

  auto korean = para_of("한글 텍스트");
  ASSERT_NE(korean, nullptr);
  EXPECT_EQ(korean->line_count, 3);
  EXPECT_TRUE(korean->justified);

  auto plain = para_of("첫째 둘째");
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->line_count, 3);
  EXPECT_FALSE(plain->justified);

  auto helv = para_of("Plain Helvetica");
  ASSERT_NE(helv, nullptr);
  EXPECT_EQ(helv->line_count, 3);

  EXPECT_EQ(para_of("Centered title"), nullptr);
  EXPECT_EQ(para_of("longer centered"), nullptr);

  auto left_col = para_of("Left column");
  auto right_col = para_of("Right column");
  ASSERT_NE(left_col, nullptr);
  ASSERT_NE(right_col, nullptr);
  EXPECT_NE(left_col, right_col);
  EXPECT_EQ(left_col->line_count, 2);
  EXPECT_EQ(right_col->line_count, 2);
}

// ------------------------------------------------------------------ 문단 교체 (엔진 + Command)

std::shared_ptr<const TextParagraphInfo> paragraph_with(engine::PdfiumDocument& doc,
                                                        const std::string& needle) {
  auto lines = doc.text_lines(0);
  EXPECT_TRUE(lines);
  if (!lines) return nullptr;
  const TextLineInfo* l = find_line(*lines, needle);
  return l ? l->paragraph : nullptr;
}

std::vector<engine::TextObjectInfo> box_objects(engine::PdfiumDocument& doc,
                                                const std::string& box) {
  std::vector<engine::TextObjectInfo> out;
  auto objects = doc.text_objects(0);
  EXPECT_TRUE(objects);
  if (objects)
    for (const auto& o : *objects)
      if (o.box == box) out.push_back(o);
  return out;
}

std::vector<std::shared_ptr<const edit::FontFace>> faces_for(const TextParagraphInfo& p) {
  return std::vector<std::shared_ptr<const edit::FontFace>>(p.runs.size(), test_face());
}

TEST(ParagraphEdit, LongerTextRewrapsKeepingBoldAndIndent) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "quick brown");
  ASSERT_NE(para, nullptr);
  const double left = para->bbox.x;
  std::string text = para->text;
  const std::string from = "lazy dog";
  text.replace(text.find(from), from.size(), "very lazy and sleepy dog");
  edit::ReplaceParagraphCommand cmd(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                    faces_for(*para));
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_FALSE(cmd.used_fallback());
  const auto objs = box_objects(*doc, cmd.box());
  ASSERT_FALSE(objs.empty());
  std::set<double> baselines;
  bool bold_seen = false;
  double max_right = 0;
  for (const auto& o : objs) {
    baselines.insert(std::round(o.baseline_origin.y * 10) / 10);
    if (o.text.find("important") != std::string::npos) {
      EXPECT_TRUE(o.font_name.ends_with("-Bold")) << o.font_name;
      bold_seen = true;
    }
    max_right = std::max(max_right, o.bbox.right());
  }
  EXPECT_TRUE(bold_seen);
  EXPECT_GE(baselines.size(), 4u);
  EXPECT_LE(max_right, left + para->width + para->first_indent + 1.0) << "문단 폭 안";
  EXPECT_NEAR(objs.front().baseline_origin.x, left + 18.0, 1.0) << "첫 줄 들여쓰기 유지";
  auto extracted = doc->load_text(0);
  ASSERT_TRUE(extracted);
  std::string all = extracted->all_text();
  for (char& c : all)
    if (c == '\r' || c == '\n') c = ' ';
  std::string squeezed;
  for (char c : all)
    if (!(c == ' ' && !squeezed.empty() && squeezed.back() == ' ')) squeezed += c;
  EXPECT_NE(squeezed.find("very lazy and sleepy dog and this important word"), std::string::npos)
      << squeezed;
  // 상자 재수정: 문단으로 다시 읽힌다
  auto again = doc->text_paragraph(0, cmd.box());
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(again->text, text);
  EXPECT_NEAR(again->width, para->width, 0.5);
  EXPECT_EQ(again->runs.size(), 3u);
  // 취소 → 원래, 다시 실행
  ASSERT_TRUE(cmd.undo(*doc));
  ASSERT_NE(paragraph_with(*doc, "quick brown"), nullptr);
  EXPECT_NE(doc->load_text(0)->all_text().find("lazy dog"), std::string::npos);
  ASSERT_TRUE(cmd.execute(*doc));
  cmd.discard(*doc);
}

TEST(ParagraphEdit, JustifiedLinesFillTheWidth) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "한글 텍스트");
  ASSERT_NE(para, nullptr);
  ASSERT_TRUE(para->justified);
  const std::string text =
      "한글 텍스트 추가 검증 임베딩 왕복 객체 편집 대한민국 서울특별시 메모 "
      "작성자 북마크 저장 열기 회전 쪽 둘째";
  edit::ReplaceParagraphCommand cmd(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                    faces_for(*para));
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  const auto objs = box_objects(*doc, cmd.box());
  std::map<int, double> right_of_line;
  std::map<int, double> y_to_line;
  for (const auto& o : objs) {
    const double y = std::round(o.baseline_origin.y * 10) / 10;
    right_of_line[static_cast<int>(y)] =
        std::max(right_of_line[static_cast<int>(y)], o.bbox.right());
  }
  ASSERT_GE(right_of_line.size(), 3u);
  const double right = para->bbox.x + para->width;
  int full = 0;
  auto it = right_of_line.begin();
  for (std::size_t i = 0; i + 1 < right_of_line.size(); ++i, ++it)
    if (std::abs(it->second - right) <= 1.0) ++full;
  EXPECT_EQ(full, static_cast<int>(right_of_line.size()) - 1) << "마지막 줄 말고는 오른쪽 끝";
  EXPECT_LT(right_of_line.rbegin()->second, right - 5.0) << "마지막 줄은 왼쪽 맞춤";
  std::string all = doc->load_text(0)->all_text();
  EXPECT_EQ(all.find("  "), std::string::npos) << "늘린 공백도 공백 하나";
  EXPECT_NE(all.find("서울특별시"), std::string::npos);
  cmd.discard(*doc);
}

TEST(ParagraphEdit, OverlapIsReportedAndCanBeForced) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "첫째 둘째");
  ASSERT_NE(para, nullptr);
  const std::string text = para->text + " 저장 열기 회전 쪽 저장 열기 회전 쪽 저장 열기 회전 쪽";
  edit::ReplaceParagraphCommand refused(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                        faces_for(*para));
  auto r = refused.execute(*doc);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().message, "paragraph-overlaps");
  EXPECT_NE(paragraph_with(*doc, "첫째 둘째"), nullptr) << "문서는 그대로";
  edit::ReplaceParagraphCommand forced(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                       faces_for(*para), true);
  auto ok = forced.execute(*doc);
  ASSERT_TRUE(ok) << ok.error().message;
  forced.discard(*doc);
}

TEST(ParagraphEdit, NonEmbeddedParagraphUsesOneFallbackFontAndSizeScales) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "Plain Helvetica");
  ASSERT_NE(para, nullptr);
  // 커지면 아래 가운데 정렬 줄과 겹친다 — 겹침 허용으로
  edit::ReplaceParagraphCommand cmd(0, para->id, std::nullopt, 16.5, std::nullopt, test_face(),
                                    faces_for(*para), true);
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_TRUE(cmd.used_fallback());
  const auto objs = box_objects(*doc, cmd.box());
  ASSERT_FALSE(objs.empty());
  std::set<std::string> fonts;
  for (const auto& o : objs) {
    fonts.insert(o.font_name);
    EXPECT_NEAR(o.font_size, 16.5, 0.05);
  }
  EXPECT_EQ(fonts.size(), 1u) << "구간 하나 = 서브셋 글꼴 하나";
  EXPECT_GT(cmd.line_count(), para->line_count) << "글자가 커져 줄이 늘어난다";
  cmd.discard(*doc);
}

TEST(ParagraphEdit, SavedParagraphSurvivesRoundTrip) {
  onpdf::test::ScopedTempDir dir;
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "quick brown");
  ASSERT_NE(para, nullptr);
  const std::string text = para->text + " And one more sentence.";
  edit::ReplaceParagraphCommand cmd(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                    faces_for(*para));
  ASSERT_TRUE(cmd.execute(*doc));
  const auto path = dir.path() / "para.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, path, {}));
  auto check = engine::QpdfTools::check(path);
  ASSERT_TRUE(check);
  EXPECT_TRUE(check->warnings.empty());
  auto reopened = engine::PdfiumDocument::open(path);
  ASSERT_TRUE(reopened);
  auto again = reopened->text_paragraph(0, cmd.box());
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(again->text, text);
  cmd.discard(*doc);
}

TEST(ParagraphEdit, CommandOnFakeDocument) {
  onpdf::test::FakeDocument doc({{612, 792}});
  TextParagraphInfo info;
  info.id = "q:fake/2";
  info.width = 60;  // 10글자 × 6pt
  info.leading = 14;
  engine::TextRunInfo run;
  run.text = "aaa bbb ccc";
  run.font_size = 12;
  info.runs = {run};
  info.text = run.text;
  info.line_count = 2;
  doc.add_paragraph(0, info);
  doc.refuse_overlap = true;
  edit::ReplaceParagraphCommand first(0, "q:fake/2", std::string("aaa bbb ccc ddd"), std::nullopt,
                                      std::nullopt, test_face(), {nullptr});
  auto r = first.execute(doc);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().message, "paragraph-overlaps");
  edit::ReplaceParagraphCommand cmd(0, "q:fake/2", std::string("aaa bbb ccc ddd"), std::nullopt,
                                    std::nullopt, test_face(), {nullptr}, true);
  ASSERT_TRUE(cmd.execute(doc));
  ASSERT_EQ(doc.paragraph_edits.size(), 1u);
  EXPECT_EQ(doc.paragraph_edits[0].line_count, 2);  // "aaa bbb " | "ccc ddd"
  ASSERT_TRUE(cmd.undo(doc));
  ASSERT_TRUE(cmd.execute(doc));
  cmd.discard(doc);
}

}  // namespace
}  // namespace onpdf

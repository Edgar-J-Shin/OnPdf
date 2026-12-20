// 문단 리플로우 (#248): 줄바꿈 순수 함수, 문단 판정, 문단 교체(엔진·Command), 넘침, 상자 재수정
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/paragraph_layout.h"
#include "onpdf/edit/text_layout.h"
#include "onpdf/edit/text_line_commands.h"

#include "../fake_document.h"
#include "../test_support.h"
#include "text_lines.h"
#include <cmath>
#include <filesystem>
#include <gtest/gtest.h>
#include <map>
#include <optional>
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
  const auto laid = edit::layout_paragraph({{0, U"aaa bbb ccc ddd eee"}}, kMono, kEm, 100, 20,
                                           engine::ParagraphAlign::kLeft);
  EXPECT_EQ(lines_of(laid), "aaa bbb |ccc ddd |eee");
  EXPECT_EQ(laid.lines, 3);
  ASSERT_EQ(laid.pieces.size(), 3u) << "왼쪽 맞춤 줄은 같은 구간을 한 조각으로";
  EXPECT_DOUBLE_EQ(laid.pieces[0].x, 0.0);
}

TEST(ParagraphLayout, InkWidthLineFitsDespiteSideBearings) {
  // #353: 문단 폭은 잉크 기준이라 전진 폭 합이 조금 넘는다 — 가장 긴 줄·한 낱말 줄이 그대로 남아야
  // 한다
  const auto one = edit::layout_paragraph({{0, U"abcdefghij"}}, kMono, kEm, 99, 0,
                                          engine::ParagraphAlign::kLeft);
  EXPECT_EQ(lines_of(one), "abcdefghij") << "한 낱말 줄을 글자 단위로 나누지 않는다";
  const auto two = edit::layout_paragraph({{0, U"aaaa bbbbb ccc"}}, kMono, kEm, 99, 0,
                                          engine::ParagraphAlign::kLeft);
  EXPECT_EQ(lines_of(two), "aaaa bbbbb |ccc");
}

TEST(ParagraphLayout, LongWordBreaksByCharacterAndForcedBreak) {
  const auto laid = edit::layout_paragraph({{0, U"abcdefghijklmn op\nqr"}}, kMono, kEm, 100, 0,
                                           engine::ParagraphAlign::kLeft);
  EXPECT_EQ(lines_of(laid), "abcdefghij|klmn op|qr");
  bool forced = false;
  for (const auto& p : laid.pieces)
    if (p.utf8 == "qr") forced = p.forced_break;
  EXPECT_TRUE(forced);
}

TEST(ParagraphLayout, RunsSplitPiecesAndKeepSources) {
  const auto laid = edit::layout_paragraph({{0, U"aa "}, {1, U"BB"}, {0, U" cc"}}, kMono, kEm, 100,
                                           0, engine::ParagraphAlign::kLeft);
  ASSERT_EQ(laid.pieces.size(), 3u);
  EXPECT_EQ(laid.pieces[1].source, 1);
  EXPECT_DOUBLE_EQ(laid.pieces[1].x, 30.0);
  EXPECT_EQ(laid.pieces[1].utf8, "BB ") << "다음 구간의 첫 공백은 앞 조각에 붙는다";
  EXPECT_EQ(laid.pieces[2].utf8, "cc");
  EXPECT_DOUBLE_EQ(laid.pieces[2].x, 60.0);
}

TEST(ParagraphLayout, JustifiedSpreadsWordsExceptLastLine) {
  // 폭 100: "aaa bb" (자연 60) → 남는 40 을 공백 1개에 → bb 가 x=80
  const auto laid = edit::layout_paragraph({{0, U"aaa bb cccc"}}, kMono, kEm, 100, 0,
                                           engine::ParagraphAlign::kJustified);
  EXPECT_EQ(lines_of(laid), "aaa bb |cccc");
  ASSERT_GE(laid.pieces.size(), 3u);
  EXPECT_EQ(laid.pieces[1].utf8, "bb ");
  EXPECT_DOUBLE_EQ(laid.pieces[1].x + 20.0, 100.0) << "줄 끝 = 폭";
  EXPECT_DOUBLE_EQ(laid.pieces.back().x, 0.0) << "마지막 줄은 왼쪽";
}

TEST(ParagraphLayout, JustifiedLineWithoutSpacesUsesCappedTc) {
  // 9글자(90) 줄은 남는 10 → 글자 사이 8칸 → 1.25 > 0.1em(1.0) → 왼쪽 그대로
  auto laid = edit::layout_paragraph({{0, U"abcdefghi jk"}}, kMono, kEm, 100, 0,
                                     engine::ParagraphAlign::kJustified);
  EXPECT_DOUBLE_EQ(laid.line_tc[0], 0.0);
  // 10글자 줄 + 남는 폭 없음 → Tc 0 / 남는 5 → 5/9 ≤ 1 → Tc
  laid = edit::layout_paragraph({{0, U"abcdefghij k"}}, kMono, kEm, 105, 0,
                                engine::ParagraphAlign::kJustified);
  EXPECT_NEAR(laid.line_tc[0], 5.0 / 9.0, 1e-9);
}

TEST(ParagraphLayout, CenterAndRightOffsetLines) {
  // 폭 80 = 8글자: "aaa bbb " | "cc" → 자연 폭(끝 공백 제외) 70·20
  const auto center = edit::layout_paragraph({{0, U"aaa bbb cc"}}, kMono, kEm, 80, 0,
                                             engine::ParagraphAlign::kCenter);
  ASSERT_EQ(center.pieces.size(), 2u);
  EXPECT_DOUBLE_EQ(center.pieces[0].x, 5.0);
  EXPECT_DOUBLE_EQ(center.pieces[1].x, 30.0);
  const auto right = edit::layout_paragraph({{0, U"aaa bbb cc"}}, kMono, kEm, 80, 0,
                                            engine::ParagraphAlign::kRight);
  EXPECT_DOUBLE_EQ(right.pieces[0].x, 10.0);
  EXPECT_DOUBLE_EQ(right.pieces[1].x, 60.0);
}

TEST(ParagraphLayout, SpaceOnlyRunJoinsThePreviousPiece) {
  // 굵은 낱말 뒤 공백이 다른 구간이어도 공백만의 조각은 만들지 않는다
  const auto laid = edit::layout_paragraph({{0, U"aa"}, {1, U" "}, {0, U"bb"}}, kMono, kEm, 100, 0,
                                           engine::ParagraphAlign::kLeft);
  for (const auto& p : laid.pieces) EXPECT_NE(p.utf8, " ");
  EXPECT_EQ(lines_of(laid), "aa bb");
}

// ------------------------------------------------------------------ 문단 판정 (엔진)

const TextLineInfo* find_line(const std::vector<TextLineInfo>& lines, const std::string& needle) {
  for (const auto& l : lines)
    if (l.text.find(needle) != std::string::npos) return &l;
  return nullptr;
}

// #264: 목차 줄 (제목 …… 쪽 번호) — 모든 줄이 숫자로 끝나면 가운데·오른쪽 문단이 아니다
TEST(Paragraphs, TocLinesEndWithNumbers) {
  using engine::detail::ends_with_number;
  EXPECT_TRUE(ends_with_number(U"AFTERWORD 273"));
  EXPECT_TRUE(ends_with_number(U"Us, Now 276 "));
  EXPECT_TRUE(ends_with_number(U"1장 시작 …… 12"));
  EXPECT_TRUE(ends_with_number(U"Introduction.........5"));
  EXPECT_FALSE(ends_with_number(U"the lazy dog when text is"));
  EXPECT_FALSE(ends_with_number(U"version v2"));
  EXPECT_FALSE(ends_with_number(U""));
}

TEST(Paragraphs, DetectsLeftJustifiedAndColumnsButNotTitleLines) {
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
  EXPECT_EQ(english->alignment, engine::ParagraphAlign::kLeft);
  EXPECT_EQ(para_of("important"), english) << "같은 문단의 줄은 같은 정보를 공유";
  EXPECT_EQ(english->runs.size(), 3u) << "보통 · 굵게 · 보통 (줄을 넘는 보통은 하나)";
  EXPECT_NE(english->text.find("lazy dog and this important"), std::string::npos) << english->text;

  auto korean = para_of("한글 텍스트");
  ASSERT_NE(korean, nullptr);
  EXPECT_EQ(korean->line_count, 3);
  EXPECT_EQ(korean->alignment, engine::ParagraphAlign::kJustified);

  auto plain = para_of("첫째 둘째");
  ASSERT_NE(plain, nullptr);
  EXPECT_EQ(plain->line_count, 3);
  EXPECT_EQ(plain->alignment, engine::ParagraphAlign::kLeft);

  auto helv = para_of("Plain Helvetica");
  ASSERT_NE(helv, nullptr);
  EXPECT_EQ(helv->line_count, 3);

  // 가운데 정렬이지만 줄바꿈으로 생긴 문단이 아니다 — 제목 줄 뒤 다음 줄 첫 낱말이 들어간다 (#252)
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
  ASSERT_EQ(para->alignment, engine::ParagraphAlign::kJustified);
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
  EXPECT_TRUE(engine::parse_paragraph_overlap(r.error().message)) << r.error().message;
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

// 글꼴·정렬 바꾸기 (#331): 원본 글꼴로 그릴 수 있는 문단도 새 글꼴로 다시 줄바꿈, 정렬은 마크에
// 남아 재수정이 이어 간다
TEST(ParagraphEdit, NewFontAndAlignment) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "quick brown");
  ASSERT_NE(para, nullptr);
  const auto before = doc->render_page(0, {})->pixels;
  edit::TextRestyle restyle;
  restyle.face = test_face();
  restyle.align = engine::ParagraphAlign::kCenter;
  edit::ReplaceParagraphCommand cmd(0, para->id, std::nullopt, std::nullopt, std::nullopt, nullptr,
                                    faces_for(*para), true, false, restyle);
  EXPECT_EQ(cmd.id(), "format_paragraph");
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  auto now = doc->text_paragraph(0, cmd.box());
  ASSERT_TRUE(now);
  EXPECT_EQ(now->alignment, engine::ParagraphAlign::kCenter);
  EXPECT_EQ(now->text, para->text);
  EXPECT_NEAR(now->width, para->width, 0.1);
  EXPECT_NEAR(now->first_indent, 0.0, 0.01);
  for (const auto& run : now->runs) EXPECT_FALSE(run.original_font);
  // 줄마다 가운데가 문단 가운데 (문단 왼쪽은 원래 첫 줄 들여쓰기 전 자리)
  std::map<int, Rect> rows;
  for (const auto& o : box_objects(*doc, cmd.box())) {
    const int row = static_cast<int>(std::lround(o.baseline_origin.y));
    auto [it, fresh] = rows.try_emplace(row, o.bbox);
    if (!fresh) it->second = it->second.united(o.bbox);
  }
  ASSERT_GE(rows.size(), 2u);
  const double center = rows.begin()->second.x + rows.begin()->second.w / 2.0;
  for (const auto& [row, rect] : rows) EXPECT_NEAR(rect.x + rect.w / 2.0, center, 3.0) << row;
  // 재수정: 정렬 유지, 왼쪽으로 되돌리면 같은 폭
  edit::TextRestyle left;
  left.align = engine::ParagraphAlign::kLeft;
  edit::ReplaceParagraphCommand again(0, cmd.box(), std::nullopt, std::nullopt, std::nullopt,
                                      nullptr, {}, true, false, left);
  ASSERT_TRUE(again.execute(*doc));
  now = doc->text_paragraph(0, again.box());
  EXPECT_EQ(now->alignment, engine::ParagraphAlign::kLeft);
  EXPECT_NEAR(now->bbox.x, para->bbox.x, 2.0);
  ASSERT_TRUE(again.undo(*doc));
  ASSERT_TRUE(cmd.undo(*doc));
  EXPECT_EQ(doc->render_page(0, {})->pixels, before);
  ASSERT_TRUE(cmd.execute(*doc));
  cmd.discard(*doc);
  again.discard(*doc);
}

// ------------------------------------------------------------------ 2차 (#252)

TEST(Paragraphs, DetectsCenterAndRightButNotNumberColumns) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const auto para_of = [&](const std::string& needle) {
    const TextLineInfo* l = find_line(*lines, needle);
    EXPECT_NE(l, nullptr) << needle;
    return l ? l->paragraph : nullptr;
  };
  auto a = para_of("quick brown fox jumps over");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->alignment, engine::ParagraphAlign::kLeft);
  EXPECT_EQ(a->line_count, 3);
  auto centered = para_of("the lazy dog when");
  ASSERT_NE(centered, nullptr);
  EXPECT_EQ(centered->alignment, engine::ParagraphAlign::kCenter);
  EXPECT_EQ(centered->line_count, 3);
  EXPECT_DOUBLE_EQ(centered->first_indent, 0.0);
  auto right = para_of("and ends.");
  ASSERT_NE(right, nullptr);
  EXPECT_EQ(right->alignment, engine::ParagraphAlign::kRight);
  EXPECT_EQ(right->line_count, 3);
  EXPECT_EQ(para_of("56,789"), nullptr) << "공백 없는 숫자 열은 문단이 아니다";
  EXPECT_NE(para_of("Right column first"), a) << "옆 단은 따로";
}

TEST(Paragraphs, TableColumnsAreNotParagraphsAndProseSplitsAtShortLines) {
  // #353: 행간이 일정한 이름·값 표 열을 왼쪽 정렬 문단으로 묶어, 이름 칸을 두 번 누르면 문단
  // 편집기가 열리고 글자 단위로 나뉘었다
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs-table.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const auto para_of = [&](const std::string& needle) {
    const TextLineInfo* l = find_line(*lines, needle);
    EXPECT_NE(l, nullptr) << needle;
    return l ? l->paragraph : nullptr;
  };
  // 이름 열(공백 없는 한 낱말)은 꽉 찬 줄이 아니라 문단이 아니다. 다음 줄 첫 낱말이 정말 안
  // 들어가는 값 두 줄("OnPdf Labs Inc." + "Kim", "Seoul, Korea" + URL)은 줄바꿈과 구별할 수 없지만,
  // 행간이 넓고 같은 기준선마다 옆 열의 칸이 있어 표의 한 열이다
  for (const char* cell :
       {"Company", "CEO", "Founded", "Employees", "Address", "Homepage", "OnPdf Labs",
        "Kim Minchul", "March 1999", "158", "Seoul, Korea", "http://example.com"})
    EXPECT_EQ(para_of(cell), nullptr) << cell;
  auto first = para_of("The quick brown fox");
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->line_count, 3);
  EXPECT_EQ(para_of("until it ends."), first);
  auto second = para_of("Another paragraph starts");
  ASSERT_NE(second, nullptr);
  EXPECT_NE(second, first) << "짧은 끝 줄에서 나뉜다";
  EXPECT_EQ(second->line_count, 3);
  EXPECT_EQ(para_of("tells them apart."), second);
  // 가운데 정렬 두 줄 제목: 짧은 첫 줄 + 긴 둘째 줄은 줄바꿈이 아니다 (1차의 들여쓴 첫 줄로도,
  // 2차의 가운데 맞춤으로도)
  EXPECT_EQ(para_of("ONPDF LABS"), nullptr);
  EXPECT_EQ(para_of("COMPANY PROFILE"), nullptr);
}

// 같은 기준선(0.5pt)끼리 묶은 줄의 잉크 [왼쪽, 오른쪽]
std::map<int, std::pair<double, double>> box_lines(engine::PdfiumDocument& doc,
                                                   const std::string& box) {
  std::map<int, std::pair<double, double>> out;
  for (const auto& o : box_objects(doc, box)) {
    const int key = static_cast<int>(std::lround(o.baseline_origin.y * 2));
    auto [it, fresh] = out.try_emplace(key, o.bbox.x, o.bbox.right());
    if (!fresh) {
      it->second.first = std::min(it->second.first, o.bbox.x);
      it->second.second = std::max(it->second.second, o.bbox.right());
    }
  }
  return out;
}

TEST(ParagraphEdit, CenteredAndRightParagraphsRewrapAligned) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc);
  for (const std::string needle : {"the lazy dog when", "and ends."}) {
    auto para = paragraph_with(*doc, needle);
    ASSERT_NE(para, nullptr) << needle;
    const bool center = para->alignment == engine::ParagraphAlign::kCenter;
    const double mid = para->bbox.x + para->bbox.w / 2, right = para->bbox.right();
    const std::string text = para->text + " over the lazy dog";
    edit::ReplaceParagraphCommand cmd(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                      faces_for(*para), true);
    auto done = cmd.execute(*doc);
    ASSERT_TRUE(done) << done.error().message;
    const auto rows = box_lines(*doc, cmd.box());
    ASSERT_GE(rows.size(), 3u);
    for (const auto& [y, ink] : rows) {
      if (center)
        EXPECT_NEAR((ink.first + ink.second) / 2, mid, 1.0) << needle << " y " << y;
      else
        EXPECT_NEAR(ink.second, right, 1.0) << needle << " y " << y;
    }
    auto again = doc->text_paragraph(0, cmd.box());  // 상자 재수정도 같은 정렬
    ASSERT_TRUE(again) << again.error().message;
    EXPECT_EQ(again->alignment, para->alignment);
    cmd.discard(*doc);
  }
}

TEST(ParagraphEdit, MovedParagraphBoxReeditsInPlace) {
  // 원본 글꼴 문단과 대체 글꼴 문단(Helvetica 비임베딩) 모두
  for (const std::string needle : {"quick brown", "Plain Helvetica"}) {
    auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
    ASSERT_TRUE(doc);
    auto para = paragraph_with(*doc, needle);
    ASSERT_NE(para, nullptr) << needle;
    edit::ReplaceParagraphCommand first(0, para->id, para->text + " now", std::nullopt,
                                        std::nullopt, test_face(), faces_for(*para), true);
    ASSERT_TRUE(first.execute(*doc)) << needle;
    const auto before = box_objects(*doc, first.box());
    ASSERT_FALSE(before.empty()) << needle;
    std::vector<std::string> ids;
    for (const auto& o : before) ids.push_back(o.id);
    edit::MoveObjectsCommand move(0, ids, Point{30.0, 100.0});
    ASSERT_TRUE(move.execute(*doc)) << needle;
    auto moved = doc->text_paragraph(0, first.box());
    ASSERT_TRUE(moved) << needle << ": " << moved.error().message;
    edit::ReplaceParagraphCommand second(0, first.box(), moved->text + " again", std::nullopt,
                                         std::nullopt, test_face(), faces_for(*moved), true);
    auto done = second.execute(*doc);
    ASSERT_TRUE(done) << needle << ": " << done.error().message;
    const auto after = box_objects(*doc, second.box());
    ASSERT_FALSE(after.empty()) << needle;
    EXPECT_NEAR(after.front().baseline_origin.x, before.front().baseline_origin.x + 30.0, 0.5)
        << needle;
    EXPECT_NEAR(after.front().baseline_origin.y, before.front().baseline_origin.y + 100.0, 0.5)
        << needle << ": 옮긴 자리에서 다시 나뉜다 (0.15.0 은 원래 자리로 돌아갔다)";
    second.discard(*doc);
    first.discard(*doc);
  }
}

// 줄 글(앞부분)의 잉크 상자
std::optional<Rect> line_box(engine::PdfiumDocument& doc, const std::string& needle) {
  auto lines = doc.text_lines(0);
  if (!lines) return std::nullopt;
  const TextLineInfo* l = find_line(*lines, needle);
  return l ? std::optional<Rect>(l->bbox) : std::nullopt;
}

TEST(ParagraphPush, MovesSameColumnContentDown) {
  test::ScopedTempDir dir;
  const auto path = dir.path() / "flow.pdf";
  std::filesystem::copy_file(testdata("text-paragraphs-flow.pdf"), path);
  auto doc = engine::PdfiumDocument::open(path);
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "quick brown fox jumps over");
  ASSERT_NE(para, nullptr);
  const auto helv = line_box(*doc, "Helvetica line below");
  const auto form = line_box(*doc, "Form text below");
  const auto side = line_box(*doc, "Right column first");
  ASSERT_TRUE(helv && form && side);
  auto images = doc->page_objects(0);
  ASSERT_TRUE(images);
  ASSERT_EQ(images->size(), 1u);
  const Rect image = images->front().bbox;
  const std::string text = para->text + " while the paragraph wraps to the same width again";
  // 1. 내리기 없이: 겹침 + 내리기 가능
  edit::ReplaceParagraphCommand asked(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                      faces_for(*para));
  auto r = asked.execute(*doc);
  ASSERT_FALSE(r);
  auto overlap = engine::parse_paragraph_overlap(r.error().message);
  ASSERT_TRUE(overlap) << r.error().message;
  EXPECT_TRUE(overlap->push_possible) << overlap->push_refusal;
  // 2. 내리기
  edit::ReplaceParagraphCommand cmd(0, para->id, text, std::nullopt, std::nullopt, test_face(),
                                    faces_for(*para), false, true);
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  const auto helv2 = line_box(*doc, "Helvetica line below");
  const auto form2 = line_box(*doc, "Form text below");
  const auto side2 = line_box(*doc, "Right column first");
  ASSERT_TRUE(helv2 && form2 && side2);
  const double dy = helv2->y - helv->y;
  EXPECT_GE(dy, 10.0) << "늘어난 줄만큼 내려간다";
  EXPECT_NEAR(form2->y - form->y, dy, 0.01) << "Form 도 같이";
  EXPECT_NEAR(side2->y, side->y, 0.01) << "옆 단은 그대로";
  images = doc->page_objects(0);
  ASSERT_TRUE(images);
  EXPECT_NEAR(images->front().bbox.y - image.y, dy, 0.01) << "이미지도 같이";
  const auto rows = box_lines(*doc, cmd.box());
  ASSERT_FALSE(rows.empty());
  auto all = doc->load_text(0);
  ASSERT_TRUE(all);
  EXPECT_NE(all->all_text().find("and its second line"), std::string::npos);
  // 3. 저장 → qpdf 검사 → 다시 열기
  auto saved = engine::save_document_safely(*doc, path, {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto check = engine::QpdfTools::check(path);
  ASSERT_TRUE(check);
  EXPECT_TRUE(check->warnings.empty());
  // 4. 취소 → 제자리, 다시 실행 → 다시 내려감
  ASSERT_TRUE(cmd.undo(*doc));
  EXPECT_NEAR(line_box(*doc, "Helvetica line below")->y, helv->y, 0.01);
  ASSERT_TRUE(cmd.execute(*doc));
  EXPECT_NEAR(line_box(*doc, "Helvetica line below")->y, helv2->y, 0.01);
  cmd.discard(*doc);
}

TEST(ParagraphPush, ReportsWhyContentCannotBePushed) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc);
  const auto reason = [&](const std::string& needle, const std::string& extra) -> std::string {
    auto para = paragraph_with(*doc, needle);
    EXPECT_NE(para, nullptr) << needle;
    if (!para) return {};
    edit::ReplaceParagraphCommand cmd(0, para->id, para->text + extra, std::nullopt, std::nullopt,
                                      test_face(), faces_for(*para));
    auto r = cmd.execute(*doc);
    EXPECT_FALSE(r) << needle;
    if (r) return {};
    auto overlap = engine::parse_paragraph_overlap(r.error().message);
    EXPECT_TRUE(overlap) << r.error().message;
    return overlap ? overlap->push_refusal : std::string();
  };
  EXPECT_EQ(reason("Paragraph with a note", " and the quick brown fox jumps over the lazy dog"),
            "push-annotations");
  EXPECT_EQ(reason("Paragraph at the bottom", " and the quick brown fox jumps over the lazy dog"),
            "push-overflows-page");
  // 내리기를 고집하면 같은 사유로 거절
  auto para = paragraph_with(*doc, "Paragraph with a note");
  ASSERT_NE(para, nullptr);
  edit::ReplaceParagraphCommand pushed(
      0, para->id, para->text + " and the quick brown fox jumps over the lazy dog", std::nullopt,
      std::nullopt, test_face(), faces_for(*para), false, true);
  auto r = pushed.execute(*doc);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().message, "paragraph-push:push-annotations");
}

TEST(ParagraphPush, CommandPassesPushBelowOnFake) {
  onpdf::test::FakeDocument doc({{612, 792}});
  TextParagraphInfo info;
  info.id = "q:fake/2";
  info.width = 60;
  info.leading = 14;
  engine::TextRunInfo run;
  run.text = "aaa bbb ccc";
  run.font_size = 12;
  info.runs = {run};
  info.text = run.text;
  info.line_count = 2;
  doc.add_paragraph(0, info);
  doc.refuse_overlap = true;
  edit::ReplaceParagraphCommand cmd(0, "q:fake/2", std::string("aaa bbb ccc ddd eee"), std::nullopt,
                                    std::nullopt, test_face(), {nullptr}, false, true);
  ASSERT_TRUE(cmd.execute(doc));
  ASSERT_EQ(doc.paragraph_edits.size(), 1u);
  EXPECT_TRUE(doc.paragraph_edits[0].push_below);
  ASSERT_TRUE(cmd.undo(doc));
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_TRUE(doc.paragraph_edits.back().push_below) << "다시 실행도 내린다";
  cmd.discard(doc);
}

TEST(ParagraphPush, OverlapMessageParser) {
  auto ok = engine::parse_paragraph_overlap("paragraph-overlaps");
  ASSERT_TRUE(ok);
  EXPECT_TRUE(ok->push_possible);
  auto no = engine::parse_paragraph_overlap("paragraph-overlaps:push-collides");
  ASSERT_TRUE(no);
  EXPECT_FALSE(no->push_possible);
  EXPECT_EQ(no->push_refusal, "push-collides");
  EXPECT_FALSE(engine::parse_paragraph_overlap("paragraph-overflows-page"));
}

// ------------------------------------------------------------------ qpdf 내리기 수술 (#252)

std::vector<std::uint8_t> tiny_pdf(const std::string& content) {
  std::string s =
      "%PDF-1.4\n1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
      "2 0 obj << /Type /Pages /Kids [3 0 R] /Count 1 >> endobj\n"
      "3 0 obj << /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R "
      "/Resources << /Font << /F1 6 0 R >> /XObject << /Im1 5 0 R >> >> >> endobj\n"
      "4 0 obj << /Length " +
      std::to_string(content.size()) + " >> stream\n" + content +
      "\nendstream endobj\n"
      "5 0 obj << /Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceGray "
      "/BitsPerComponent 8 /Length 1 >> stream\n\x80\nendstream endobj\n"
      "6 0 obj << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> endobj\n"
      "trailer << /Root 1 0 R /Size 7 >>\n%%EOF\n";
  return {s.begin(), s.end()};
}

engine::ShowOpSurgery shift_of(std::set<int> text, std::set<int> images, std::set<int> paths,
                               int image_count, int path_count) {
  engine::ShowOpSurgery ops;
  engine::ContentShift shift;
  shift.dy = -10;
  shift.text_ordinals = std::move(text);
  shift.image_ordinals = std::move(images);
  shift.path_ordinals = std::move(paths);
  shift.image_count = image_count;
  shift.path_count = path_count;
  ops.shift = shift;
  return ops;
}

TEST(QpdfShift, WrapsTextImagesAndPathsInTheirOwnSpace) {
  const auto pdf = tiny_pdf(
      "q 0.5 0 0 0.5 0 0 cm BT /F1 20 Tf 100 100 Td (a) Tj ET Q "
      "q 10 0 0 10 50 50 cm /Im1 Do Q 1 0 0 rg 10 10 20 20 re f 0 0 m 5 5 l S");
  auto report = engine::QpdfTools::remove_text_show_ops(pdf, {}, 0, shift_of({0}, {0}, {0}, 1, 2));
  ASSERT_TRUE(report) << report.error().message;
  EXPECT_EQ(report->shift_refusal, "");
  EXPECT_EQ(report->shifted, 3);
  auto content = engine::QpdfTools::page_content(report->bytes, {}, 0);
  ASSERT_TRUE(content);
  EXPECT_NE(content->find("0 -20 Td (a) Tj 0 20 Td"), std::string::npos) << *content;
  EXPECT_NE(content->find("q 1 0 0 1 0 -1 cm /Im1 Do Q"), std::string::npos) << *content;
  EXPECT_NE(content->find("q 1 0 0 1 0 -10 cm 10 10 20 20 re f Q"), std::string::npos) << *content;
  EXPECT_NE(content->find("0 0 m 5 5 l S"), std::string::npos) << "옮기지 않은 경로는 그대로";
}

TEST(QpdfShift, RefusesWhatCannotMoveInPlace) {
  const auto refusal = [](const std::string& content, engine::ShowOpSurgery ops) {
    auto report = engine::QpdfTools::remove_text_show_ops(tiny_pdf(content), {}, 0, ops);
    EXPECT_TRUE(report) << (report ? "" : report.error().message);
    return report ? report->shift_refusal : std::string("error");
  };
  EXPECT_EQ(refusal("0 0 m 5 5 l 5 0 l h W f", shift_of({}, {}, {0}, 0, 1)), "clip");
  EXPECT_EQ(refusal("BT /F1 12 Tf 10 10 Td (a) Tj (b) Tj ET", shift_of({1}, {}, {}, 0, 0)),
            "displacement");
  EXPECT_EQ(refusal("BT /F1 12 Tf 10 10 Td (a) Tj (b) Tj ET", shift_of({0}, {}, {}, 0, 0)),
            "displacement")
      << "뒤 글이 위치 연산자 없이 이어진다";
  EXPECT_EQ(refusal("BT /F1 12 Tf /Im1 Do ET", shift_of({}, {0}, {}, 1, 0)), "in-text-object");
  EXPECT_EQ(refusal("/Im1 Do", shift_of({}, {0}, {}, 2, 0)), "count");
  EXPECT_EQ(refusal("q 0 0 0 0 0 0 cm /Im1 Do Q", shift_of({}, {0}, {}, 1, 0)), "singular");
}

// ------------------------------------------------------------------ 제자리 편집기 (#342)

TEST(InlineEditLayout, ParagraphLineStartsFollowPieces) {
  // 왼쪽 맞춤: 줄 끝 공백은 앞 줄 조각, 다음 줄은 다음 낱말에서
  const std::u32string text = U"aaa bbb ccc ddd eee";
  const auto laid =
      edit::layout_paragraph({{0, text}}, kMono, kEm, 100, 20, engine::ParagraphAlign::kLeft);
  EXPECT_EQ(edit::paragraph_line_starts(text, laid), (std::vector<int>{0, 8, 16}));
  // 양쪽 맞춤은 낱말마다 조각을 나누지만 줄 시작은 같다
  const auto just =
      edit::layout_paragraph({{0, text}}, kMono, kEm, 100, 20, engine::ParagraphAlign::kJustified);
  EXPECT_EQ(edit::paragraph_line_starts(text, just), (std::vector<int>{0, 8, 16}));
  // 강제 줄바꿈과 빈 줄
  const std::u32string forced = U"aa\n\nbb";
  const auto f =
      edit::layout_paragraph({{0, forced}}, kMono, kEm, 100, 0, engine::ParagraphAlign::kLeft);
  EXPECT_EQ(edit::paragraph_line_starts(forced, f).front(), 0);
  EXPECT_EQ(edit::paragraph_line_starts(forced, f).back(), 4) << lines_of(f);
}

TEST(InlineEditLayout, GapSpaceInsertedBetweenRunsIsSkipped) {
  // 구간 사이 간격 공백은 편집 글에 없을 수 있다 (style_paragraph_text 가 끼운다)
  const std::u32string text = U"boldword plain";
  const auto laid = edit::layout_paragraph({{0, U"boldword "}, {1, U"plain"}}, kMono, kEm, 100, 0,
                                           engine::ParagraphAlign::kLeft);
  EXPECT_EQ(edit::paragraph_line_starts(text, laid), (std::vector<int>{0, 9}));
  // 맞출 수 없는 글은 빈 벡터
  EXPECT_TRUE(edit::paragraph_line_starts(U"zzz", laid).empty());
}

TEST(InlineEditLayout, TextLineStartsForBoxes) {
  EXPECT_EQ(edit::text_line_starts(U"ab cd\nef", {"ab", "cd", "ef"}), (std::vector<int>{0, 3, 6}));
  EXPECT_EQ(edit::text_line_starts(U"ab\n\ncd", {"ab", "", "cd"}), (std::vector<int>{0, 3, 4}));
  EXPECT_EQ(edit::text_line_starts(U"", {}), (std::vector<int>{0}));
}

TEST(InlineEditLayout, StyleParagraphTextMatchesTheCommandRuns) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto para = paragraph_with(*doc, "quick brown");
  ASSERT_NE(para, nullptr);
  const auto styled = edit::style_paragraph_text(para->runs, std::nullopt);
  ASSERT_GE(styled.size(), 2u) << "굵은 구간이 따로 있다";
  std::u32string all;
  for (const auto& r : styled) all += r.text;
  EXPECT_EQ(edit::encode_utf8(all), para->text);
  // 새 글은 구간에 나눠 담기고 이어 붙이면 새 글
  const std::string fresh = para->text + " more";
  const auto edited = edit::style_paragraph_text(para->runs, fresh);
  all.clear();
  for (const auto& r : edited) all += r.text;
  EXPECT_EQ(edit::encode_utf8(all), fresh);
}

TEST(InlineEditLayout, GlyphTableMatchesMeasuredWidthsAndMarksMissing) {
  auto doc = engine::PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  for (const std::string needle : {"quick brown", "가나다라"}) {
    auto para = paragraph_with(*doc, needle);
    ASSERT_NE(para, nullptr) << needle;
    const std::string chars = para->runs.front().text.substr(0, 6);
    auto table = doc->run_glyph_table(0, para->id, 0, chars);
    ASSERT_TRUE(table) << table.error().message;
    auto covers = doc->run_font_covers(0, para->id, 0, chars);
    ASSERT_TRUE(covers);
    if (*covers) {
      auto widths = doc->measure_run_glyphs(0, para->id, 0, chars);
      ASSERT_TRUE(widths);
      ASSERT_EQ(widths->size(), table->size());
      for (std::size_t i = 0; i < table->size(); ++i) {
        ASSERT_TRUE((*table)[i].has_value()) << needle << " #" << i;
        EXPECT_DOUBLE_EQ(*(*table)[i], (*widths)[i]);
      }
    }
    // 서브셋에 없을 글자 (원본 글꼴이 못 그린다 — 확정 때 대체 글꼴)
    auto missing = doc->run_glyph_table(0, para->id, 0, "\xE2\x98\x83");  // U+2603
    ASSERT_TRUE(missing);
    ASSERT_EQ(missing->size(), 1u);
    EXPECT_FALSE(missing->front().has_value()) << needle;
  }
}

// 여러 구간을 한 번에 (리뷰 W2): 구간별 호출과 같은 결과, 빈 구간은 빈 표
TEST(InlineEditLayout, GlyphTablesForAllRunsMatchPerRunTables) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const engine::TextLineInfo* mixed = nullptr;
  for (const auto& l : *lines)
    if (l.runs.size() >= 2) mixed = &l;
  ASSERT_NE(mixed, nullptr) << "구간이 둘 이상인 줄";
  std::vector<std::string> run_chars;
  for (const auto& r : mixed->runs) run_chars.push_back(r.text.substr(0, 4));
  run_chars.push_back("");  // 빈 구간은 묻지 않는다 (구간 수 밖이어도)
  auto all = doc->run_glyph_tables(0, mixed->id, run_chars);
  ASSERT_TRUE(all) << all.error().message;
  ASSERT_EQ(all->size(), run_chars.size());
  EXPECT_TRUE(all->back().empty());
  for (std::size_t i = 0; i < mixed->runs.size(); ++i) {
    auto one = doc->run_glyph_table(0, mixed->id, static_cast<int>(i), run_chars[i]);
    ASSERT_TRUE(one);
    EXPECT_EQ(*one, (*all)[i]) << "구간 " << i;
  }
  // 구간 수 밖의 비어 있지 않은 구간은 오류
  std::vector<std::string> outside(mixed->runs.size() + 1);
  outside.back() = "x";
  EXPECT_FALSE(doc->run_glyph_tables(0, mixed->id, outside).has_value());
}

TEST(InlineEditLayout, DefaultGlyphTableUsesCoverageAndWidths) {
  // 가짜 문서는 EditableDocument 기본 구현 (글자마다 covers + measure)
  onpdf::test::FakeDocument doc({{612, 792}});
  TextParagraphInfo info;
  info.id = "q:fake/1";
  engine::TextRunInfo run;
  run.text = "ab";
  run.font_size = 12;
  info.runs = {run};
  info.text = run.text;
  doc.add_paragraph(0, info);
  auto table = doc.run_glyph_table(0, info.id, 0, "a\xEA\xB0\x80");  // a 가
  ASSERT_TRUE(table) << table.error().message;
  ASSERT_EQ(table->size(), 2u);
  EXPECT_EQ((*table)[0], std::optional<double>(6.0));
  EXPECT_EQ((*table)[1], std::optional<double>(6.0));
}

TEST(InlineEditLayout, RotatedPagesAreNotUpright) {
  auto doc = engine::PdfiumDocument::open(testdata("mixed-sizes.pdf"));
  ASSERT_TRUE(doc);
  auto upright = doc->text_lines(0);
  ASSERT_TRUE(upright);
  ASSERT_FALSE(upright->empty());
  EXPECT_TRUE(upright->front().upright);
  auto rotated = doc->text_lines(5);  // /Rotate 90
  ASSERT_TRUE(rotated);
  ASSERT_FALSE(rotated->empty());
  EXPECT_FALSE(rotated->front().upright);
}

}  // namespace
}  // namespace onpdf

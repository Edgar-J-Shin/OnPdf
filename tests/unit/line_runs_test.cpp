// 줄 수정 서식 구간 보존 (#239): 구간 판정(엔진), 글 대응(edit 순수 함수), 구간 수정(엔진·Command),
// 스타일 인식 글꼴 매칭
#include "onpdf/edit/line_runs.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/edit/font_catalog.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/text_line_commands.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf {
namespace {

using engine::TextLineInfo;
using engine::TextRunInfo;
using onpdf::test::testdata;

const TextLineInfo* find_line(const std::vector<TextLineInfo>& lines, const std::string& needle) {
  for (const auto& l : lines)
    if (l.text.find(needle) != std::string::npos) return &l;
  return nullptr;
}

std::shared_ptr<const edit::FontFace> test_face() {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  EXPECT_TRUE(face);
  return face ? *face : nullptr;
}

TextRunInfo run(std::string text, bool gap_space = false, double gap = 0.0) {
  TextRunInfo r;
  r.text = std::move(text);
  r.gap_is_space = gap_space;
  r.gap_after = gap;
  r.font_size = 12.0;
  return r;
}

std::string describe(const std::vector<edit::MappedRun>& runs) {
  std::string out;
  for (const auto& r : runs) {
    if (!out.empty()) out += r.gap_is_space ? "|_" : "|";
    out += std::to_string(r.source) + ":" + r.utf8;
  }
  return out;
}

// ------------------------------------------------------------------ 글 대응 (edit)

TEST(MapLineRuns, KeepsRunsAroundAnEditInsideARun) {
  const std::vector<TextRunInfo> runs = {run("Bold start", true, 4.0), run("then regular end")};
  const auto mapped = edit::map_line_runs(runs, "Bold begin then regular end");
  EXPECT_EQ(describe(mapped), "0:Bold begin|_1:then regular end");
  ASSERT_EQ(mapped.size(), 2u);
  EXPECT_DOUBLE_EQ(mapped[1].gap_before, 4.0);
}

TEST(MapLineRuns, InsertedTextFollowsThePreviousCharacter) {
  const std::vector<TextRunInfo> runs = {run("Bold", true, 3.0), run("plain")};
  // 경계(간격 공백 앞)에 넣은 글자는 앞 구간
  EXPECT_EQ(describe(edit::map_line_runs(runs, "Bolder plain")), "0:Bolder|_1:plain");
  // 간격 앞뒤 어디에 넣었는지 모호하면 간격을 살리는 자리(간격 앞)를 고른다 — 넣은 글은 앞 구간
  EXPECT_EQ(describe(edit::map_line_runs(runs, "Bold new plain")), "0:Bold new|_1:plain");
  // 맨 앞은 첫 구간
  EXPECT_EQ(describe(edit::map_line_runs(runs, "A Bold plain")), "0:A Bold|_1:plain");
}

TEST(MapLineRuns, DeletingAMiddleRunMergesGaps) {
  const std::vector<TextRunInfo> runs = {run("one", true, 3.0), run("two", true, 5.0),
                                         run("three")};
  EXPECT_EQ(describe(edit::map_line_runs(runs, "one three")), "0:one|_2:three");
  EXPECT_EQ(describe(edit::map_line_runs(runs, "one two")), "0:one|_1:two");
  // 이어진 구간(간격 공백 없음)의 원래 간격은 그대로
  const std::vector<TextRunInfo> tight = {run("ab", false, 0.5), run("cd"), run("ef")};
  const auto mapped = edit::map_line_runs(tight, "abXcdef");
  EXPECT_EQ(describe(mapped), "0:abX|1:cd|2:ef");
  EXPECT_DOUBLE_EQ(mapped[1].gap_before, 0.5);
}

TEST(MapLineRuns, SameRunOnBothSidesOfAGapBecomesOneRun) {
  // 가운데 구간을 지우면 양쪽이 같은 구간이 될 수는 없지만, 앞 구간에 넣은 글이 간격 뒤까지
  // 이어지면 간격은 공백 글자로 합쳐진다
  const std::vector<TextRunInfo> runs = {run("ab", true, 3.0), run("cd")};
  EXPECT_EQ(describe(edit::map_line_runs(runs, "ab xy")), "0:ab xy");
}

TEST(MapLineRuns, WholeReplacementUsesTheFirstRun) {
  const std::vector<TextRunInfo> runs = {run("Bold", true, 3.0), run("plain")};
  EXPECT_EQ(describe(edit::map_line_runs(runs, "Totally new")), "0:Totally new");
}

TEST(MapLineRuns, HangulAndAstralCodePoints) {
  const std::vector<TextRunInfo> runs = {run("한글 제목", true, 6.0), run("메모 작성자")};
  EXPECT_EQ(describe(edit::map_line_runs(runs, "한글 제목 메모 작성자 둘째")),
            "0:한글 제목|_1:메모 작성자 둘째");
  EXPECT_EQ(describe(edit::map_line_runs(runs, "한글 😀 제목 메모 작성자")),
            "0:한글 😀 제목|_1:메모 작성자");
}

TEST(MapLineRuns, UnchangedRunsKeepGaps) {
  const std::vector<TextRunInfo> runs = {run("a", true, 2.0), run("b", false, 0.25), run("c")};
  const auto out = edit::unchanged_runs(runs);
  EXPECT_EQ(describe(out), "0:a|_1:b|2:c");
  EXPECT_DOUBLE_EQ(out[1].gap_before, 2.0);
  EXPECT_DOUBLE_EQ(out[2].gap_before, 0.25);
}

// ------------------------------------------------------------------ 구간 판정 (엔진)

TEST(LineRuns, BoldMixedLineHasTwoRuns) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* mixed = find_line(*lines, "Bold start");
  ASSERT_NE(mixed, nullptr);
  ASSERT_EQ(mixed->runs.size(), 2u);
  EXPECT_TRUE(mixed->runs_consistent);
  EXPECT_EQ(mixed->runs[0].text, "Bold start");
  EXPECT_EQ(mixed->runs[0].font_name, "Helvetica-Bold");
  EXPECT_GE(mixed->runs[0].weight, 700);
  EXPECT_EQ(mixed->runs[1].font_name, "Helvetica");
  EXPECT_EQ(mixed->runs[1].weight, 400);
  EXPECT_TRUE(mixed->runs[0].gap_is_space);
  EXPECT_GT(mixed->runs[0].gap_after, 0.0);
  EXPECT_EQ(mixed->runs[0].text + " " + mixed->runs[1].text, mixed->text);
  // 평범한 줄은 한 구간
  for (const auto& l : *lines) {
    if (&l == mixed || !l.editable) continue;
    if (!l.mixed_fonts && !l.mixed_colors) EXPECT_EQ(l.runs.size(), 1u) << l.text;
  }
}

TEST(LineRuns, ColorRunsAndRunsFixture) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-color.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* mixed = find_line(*lines, "red word");
  ASSERT_NE(mixed, nullptr);
  ASSERT_EQ(mixed->runs.size(), 3u);
  EXPECT_EQ(mixed->runs[1].text, "red");
  EXPECT_EQ(mixed->runs[1].color.r, 255);
  std::string joined;
  for (const auto& r : mixed->runs) joined += r.text + (r.gap_is_space ? " " : "");
  EXPECT_EQ(joined, mixed->text);

  auto runs_doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(runs_doc);
  auto rl = runs_doc->text_lines(0);
  ASSERT_TRUE(rl);
  const TextLineInfo* bold = find_line(*rl, "한글 제목");
  ASSERT_NE(bold, nullptr);
  ASSERT_EQ(bold->runs.size(), 2u);
  EXPECT_EQ(bold->runs[0].weight, 700);
  EXPECT_TRUE(bold->runs[0].font_embedded);
  EXPECT_EQ(bold->runs[1].weight, 400);
  const TextLineInfo* sizes = find_line(*rl, "첫째");
  ASSERT_NE(sizes, nullptr);
  ASSERT_EQ(sizes->runs.size(), 2u);
  EXPECT_NEAR(sizes->runs[1].font_size, 16.0, 0.01);
}

// ------------------------------------------------------------------ 구간 수정 (엔진 + Command)

struct RunEdit {
  std::unique_ptr<engine::PdfiumDocument> doc;
  std::vector<TextLineInfo> before;
};

std::vector<std::shared_ptr<const edit::FontFace>> faces_for(const TextLineInfo& line) {
  return std::vector<std::shared_ptr<const edit::FontFace>>(line.runs.size(), test_face());
}

TEST(RunEdit, EmbeddedRunsKeepTheirFontsWhenTextChanges) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* bold = find_line(*lines, "한글 제목");
  ASSERT_NE(bold, nullptr);
  const double second_x = bold->runs[1].baseline_origin.x;
  edit::ReplaceTextLineCommand cmd(0, bold->id, std::string("한글 제목 둘째 메모 작성자"),
                                   std::nullopt, std::nullopt, test_face(), faces_for(*bold));
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_FALSE(cmd.used_fallback()) << "임베딩 글꼴이 글자를 다 가진다";
  EXPECT_EQ(cmd.run_count(), 2);
  auto objects = doc->text_objects(0);
  ASSERT_TRUE(objects);
  std::vector<engine::TextObjectInfo> box;
  for (const auto& o : *objects)
    if (o.box == cmd.box()) box.push_back(o);
  ASSERT_EQ(box.size(), 2u);
  EXPECT_EQ(box[0].text, "한글 제목 둘째");
  EXPECT_TRUE(box[0].font_name.ends_with("-Bold")) << box[0].font_name;
  EXPECT_TRUE(box[0].original_font);
  EXPECT_EQ(box[1].text, "메모 작성자");
  EXPECT_FALSE(box[1].font_name.ends_with("-Bold")) << box[1].font_name;
  EXPECT_GT(box[1].baseline_origin.x, second_x + 10.0) << "뒤 구간은 늘어난 폭만큼 밀린다";
  EXPECT_NEAR(box[1].baseline_origin.y, box[0].baseline_origin.y, 0.01);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_NE(text->all_text().find("한글 제목 둘째 메모 작성자"), std::string::npos)
      << text->all_text();

  // 상자 재수정: 구간이 그대로 읽힌다
  auto box_runs = doc->line_runs(0, cmd.box());
  ASSERT_TRUE(box_runs) << box_runs.error().message;
  ASSERT_EQ(box_runs->size(), 2u);
  EXPECT_TRUE((*box_runs)[0].gap_is_space);
  EXPECT_EQ((*box_runs)[0].weight, 700);

  // 취소 → 원래 줄, 다시 실행 → 같은 결과
  ASSERT_TRUE(cmd.undo(*doc));
  auto restored = doc->text_lines(0);
  ASSERT_TRUE(restored);
  ASSERT_NE(find_line(*restored, "한글 제목 메모 작성자"), nullptr);
  ASSERT_TRUE(cmd.execute(*doc));
  auto again = doc->load_text(0);
  ASSERT_TRUE(again);
  EXPECT_NE(again->all_text().find("한글 제목 둘째 메모 작성자"), std::string::npos);
  cmd.discard(*doc);
}

// 첫 구간을 통째로 지우면 남은 구간이 줄 시작으로 온다 (빈칸이 남지 않는다)
TEST(RunEdit, DeletingTheFirstRunMovesTheRestToTheLineStart) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* bold = find_line(*lines, "한글 제목");
  ASSERT_NE(bold, nullptr);
  const double start = bold->bbox.x;
  edit::ReplaceTextLineCommand cmd(0, bold->id, std::string("메모 작성자"), std::nullopt,
                                   std::nullopt, test_face(), faces_for(*bold));
  ASSERT_TRUE(cmd.execute(*doc));
  auto objects = doc->text_objects(0);
  ASSERT_TRUE(objects);
  std::vector<engine::TextObjectInfo> box;
  for (const auto& o : *objects)
    if (o.box == cmd.box()) box.push_back(o);
  ASSERT_EQ(box.size(), 1u);
  EXPECT_FALSE(box[0].font_name.ends_with("-Bold")) << "보통 구간만 남는다";
  EXPECT_NEAR(box[0].bbox.x, start, 1.0) << "줄 시작 자리";
  cmd.discard(*doc);
}

// 구간별 자간 (#242): 굵게 0.8 Tc + 보통 1.5 Tc 줄을 고쳐도 구간마다 자기 자간, 뒤 구간은 겹치지
// 않고, 추출은 글자 사이 공백 없이 그대로. 옮겨도(자간 재적용 #87) 폭이 유지된다
TEST(RunEdit, PerRunLetterSpacingIsKept) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* spaced = find_line(*lines, "저장 열기");
  ASSERT_NE(spaced, nullptr);
  ASSERT_EQ(spaced->runs.size(), 2u);
  EXPECT_NEAR(spaced->runs[0].letter_spacing, 0.8, 0.1);
  EXPECT_NEAR(spaced->runs[1].letter_spacing, 1.5, 0.1);
  const double old_width = spaced->bbox.w;
  edit::ReplaceTextLineCommand cmd(0, spaced->id, std::string("저장 열기 회전 쪽 입력 저장"),
                                   std::nullopt, std::nullopt, test_face(), faces_for(*spaced));
  ASSERT_TRUE(cmd.execute(*doc));
  const auto box_objects = [&] {
    std::vector<engine::TextObjectInfo> box;
    auto objects = doc->text_objects(0);
    EXPECT_TRUE(objects);
    if (objects)
      for (const auto& o : *objects)
        if (o.box == cmd.box()) box.push_back(o);
    return box;
  };
  auto box = box_objects();
  ASSERT_EQ(box.size(), 2u);
  EXPECT_NEAR(box[0].letter_spacing, 0.8, 0.1);
  EXPECT_NEAR(box[1].letter_spacing, 1.5, 0.1);
  EXPECT_GT(box[1].bbox.x, box[0].bbox.right() + 2.0) << "Tc 로 늘어난 앞 구간과 겹치지 않는다";
  EXPECT_GT(box[0].bbox.w + box[1].bbox.w, old_width * 0.9);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_NE(text->all_text().find("저장 열기 회전 쪽 입력 저장"), std::string::npos)
      << text->all_text();
  auto runs = doc->line_runs(0, cmd.box());
  ASSERT_TRUE(runs);
  ASSERT_EQ(runs->size(), 2u);
  EXPECT_NEAR((*runs)[1].letter_spacing, 1.5, 0.1) << "상자 재수정은 마크 ls 를 구간별로 읽는다";
  const double width0 = box[0].bbox.w, width1 = box[1].bbox.w;

  // 옮기면 PDFium 이 스트림을 다시 써 Tc 를 잃는다 → 재적용이 구간마다 자기 값으로 되돌린다
  edit::MoveObjectsCommand move(0, {box[0].id, box[1].id}, {0.0, 20.0});
  ASSERT_TRUE(move.execute(*doc));
  (void)doc->settle_letter_spacing();
  box = box_objects();
  ASSERT_EQ(box.size(), 2u);
  EXPECT_NEAR(box[0].bbox.w, width0, 0.3);
  EXPECT_NEAR(box[1].bbox.w, width1, 0.3) << "보통 구간이 굵은 구간 자간(첫 값)으로 바뀌지 않는다";

  ASSERT_TRUE(move.undo(*doc));
  (void)doc->settle_letter_spacing();
  ASSERT_TRUE(cmd.undo(*doc));
  auto restored = doc->text_lines(0);
  ASSERT_TRUE(restored);
  ASSERT_NE(find_line(*restored, "저장 열기 회전 쪽 입력"), nullptr);
  ASSERT_TRUE(cmd.execute(*doc));
  EXPECT_NE(doc->load_text(0)->all_text().find("저장 열기 회전 쪽 입력 저장"), std::string::npos);
  cmd.discard(*doc);
}

TEST(RunEdit, SizeChangeScalesEveryRun) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* sizes = find_line(*lines, "첫째");
  ASSERT_NE(sizes, nullptr);
  const double baseline = sizes->runs[0].baseline_origin.y;
  edit::ReplaceTextLineCommand cmd(0, sizes->id, std::nullopt, 18.0, std::nullopt, test_face(),
                                   faces_for(*sizes));
  ASSERT_TRUE(cmd.execute(*doc));
  auto objects = doc->text_objects(0);
  ASSERT_TRUE(objects);
  std::vector<engine::TextObjectInfo> box;
  for (const auto& o : *objects)
    if (o.box == cmd.box()) box.push_back(o);
  ASSERT_EQ(box.size(), 2u);
  EXPECT_NEAR(box[0].font_size, 18.0, 0.05);
  EXPECT_NEAR(box[1].font_size, 24.0, 0.05) << "16pt 구간도 같은 비율 (×1.5)";
  EXPECT_NEAR(box[0].baseline_origin.y, baseline, 0.05) << "기준선 유지";
  cmd.discard(*doc);
}

TEST(RunEdit, ColorChangeKeepsFonts) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* colors = find_line(*lines, "빨강");
  ASSERT_NE(colors, nullptr);
  ASSERT_EQ(colors->runs.size(), 3u);
  edit::ReplaceTextLineCommand cmd(0, colors->id, std::nullopt, std::nullopt,
                                   engine::Color{0, 0, 255, 255}, test_face(), faces_for(*colors));
  ASSERT_TRUE(cmd.execute(*doc));
  auto objects = doc->text_objects(0);
  ASSERT_TRUE(objects);
  int blue = 0;
  for (const auto& o : *objects) {
    if (o.box != cmd.box()) continue;
    EXPECT_EQ(o.color.b, 255);
    EXPECT_EQ(o.color.r, 0);
    ++blue;
  }
  EXPECT_EQ(blue, 3);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_NE(text->all_text().find("테스트 빨강 문서"), std::string::npos) << text->all_text();
  cmd.discard(*doc);
}

TEST(RunEdit, NonEmbeddedRunsUseTheirOwnFallbackFaces) {
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* mixed = find_line(*lines, "Bold start");
  ASSERT_NE(mixed, nullptr);
  auto bold_face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttc", 1);
  ASSERT_TRUE(bold_face);
  std::vector<std::shared_ptr<const edit::FontFace>> faces = {*bold_face, test_face()};
  const std::string edited = "Bold begin then regular end of the mixed line";
  edit::ReplaceTextLineCommand cmd(0, mixed->id, edited, std::nullopt, std::nullopt, test_face(),
                                   faces);
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_TRUE(cmd.used_fallback());
  auto objects = doc->text_objects(0);
  ASSERT_TRUE(objects);
  std::vector<engine::TextObjectInfo> box;
  for (const auto& o : *objects)
    if (o.box == cmd.box()) box.push_back(o);
  ASSERT_EQ(box.size(), 2u);
  EXPECT_EQ(box[0].text, "Bold begin");
  EXPECT_EQ(box[1].text, "then regular end of the mixed line");
  EXPECT_NE(box[0].font_name, box[1].font_name) << "구간마다 자기 대체 글꼴";
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_NE(text->all_text().find(edited), std::string::npos) << text->all_text();
  cmd.discard(*doc);
}

TEST(RunEdit, SavedRunsSurviveRoundTrip) {
  onpdf::test::ScopedTempDir dir;
  auto doc = engine::PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const TextLineInfo* bold = find_line(*lines, "한글 제목");
  ASSERT_NE(bold, nullptr);
  edit::ReplaceTextLineCommand cmd(0, bold->id, std::string("한글 제목 메모 작성자 둘째"),
                                   std::nullopt, std::nullopt, test_face(), faces_for(*bold));
  ASSERT_TRUE(cmd.execute(*doc));
  const auto out = dir.path() / "runs.pdf";
  ASSERT_TRUE(doc->save_to(out, false));
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check) << check.error().message;
  auto reopened = engine::PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  auto runs = reopened->line_runs(0, cmd.box());
  ASSERT_TRUE(runs) << runs.error().message;
  ASSERT_EQ(runs->size(), 2u);
  EXPECT_EQ((*runs)[0].text, "한글 제목");
  EXPECT_EQ((*runs)[1].text, "메모 작성자 둘째");
  EXPECT_EQ((*runs)[0].weight, 700);
  cmd.discard(*doc);
}

TEST(RunEdit, CommandUsesRunCoversAndRejectsStaleRuns) {
  onpdf::test::FakeDocument doc({{612, 792}});
  TextRunInfo a = run("Bold", true, 3.0);
  TextRunInfo b = run("plain");
  doc.add_run_line(0, "fake-line", {a, b}, {true, false});
  edit::ReplaceTextLineCommand cmd(0, "fake-line", std::string("Bold plainer"), std::nullopt,
                                   std::nullopt, test_face(), {nullptr, test_face()});
  auto done = cmd.execute(doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_EQ(cmd.run_count(), 2);
  ASSERT_EQ(doc.run_cover_queries.size(), 2u);
  EXPECT_EQ(doc.run_cover_queries[0], "0:Bold");
  EXPECT_EQ(doc.run_cover_queries[1], "1:plainer");
  EXPECT_TRUE(cmd.used_fallback());
  ASSERT_TRUE(cmd.undo(doc));
  ASSERT_TRUE(cmd.execute(doc));
  cmd.discard(doc);

  onpdf::test::FakeDocument stale({{612, 792}});
  stale.add_run_line(0, "fake-line", {a, b, run("c")}, {});
  edit::ReplaceTextLineCommand old(0, "fake-line", std::string("x"), std::nullopt, std::nullopt,
                                   test_face(), {nullptr, nullptr});
  auto refused = old.execute(stale);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kInvalidState);
}

// ------------------------------------------------------------------ 스타일 인식 글꼴 매칭

TEST(FontCatalogStyle, PicksTheWeightAndAliasesBase14) {
  auto entry = [](std::string family, std::string style, int weight) {
    edit::FontEntry e;
    e.path = "/fonts/" + family + "-" + style + ".ttf";
    e.family = std::move(family);
    e.style = std::move(style);
    e.weight = weight;
    e.glyph_count = 2000;
    return e;
  };
  const auto catalog = edit::FontCatalog::from_entries({
      entry("Arial", "Regular", 400),
      entry("Arial", "Bold", 700),
      entry("Arial", "Italic", 400),
      entry("Arial", "Bold Italic", 700),
  });
  auto bold = catalog.match("Helvetica-Bold", true, style_from_name("Helvetica-Bold"));
  ASSERT_FALSE(bold.empty()) << "Helvetica → Arial 별칭";
  EXPECT_EQ(bold.front()->style, "Bold");
  auto regular = catalog.match("Arial", true, FontStyle{});
  ASSERT_FALSE(regular.empty());
  EXPECT_EQ(regular.front()->style, "Regular");
  EXPECT_EQ(catalog.match("Arial", true).front()->style, "Regular") << "기존 매칭 불변";
  auto bold_italic = catalog.match("Arial,BoldItalic", true, style_from_name("Arial,BoldItalic"));
  ASSERT_FALSE(bold_italic.empty());
  EXPECT_EQ(bold_italic.front()->style, "Bold Italic");
  EXPECT_TRUE(catalog.match("Helvetica-Bold", true).empty()) << "별칭은 스타일 매칭에서만";
}

TEST(FontStyleName, ParsesCommonSuffixes) {
  EXPECT_EQ(style_from_name("Helvetica-Bold").weight, 700);
  EXPECT_EQ(style_from_name("ABCDEF+NotoSansKR-SemiBold").weight, 600);
  EXPECT_TRUE(style_from_name("Times-BoldItalic").italic);
  EXPECT_TRUE(style_from_name("Courier-Oblique").italic);
  EXPECT_EQ(style_from_name("Helvetica").weight, 400);
  EXPECT_EQ(style_from_name("Arial,Black").weight, 900);
}

}  // namespace
}  // namespace onpdf

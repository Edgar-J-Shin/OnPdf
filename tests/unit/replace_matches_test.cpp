// 찾아 바꾸기 (#467): 일치 규칙, 계획(줄·문단·상자·건너뜀), 묶음 실행·취소·다시 실행, 옆 내용 확인
#include "onpdf/edit/replace_matches.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/add_text_command.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf::edit {
namespace {

using engine::PdfiumDocument;
using onpdf::test::FakeDocument;
using onpdf::test::testdata;

std::size_t count_of(std::u32string_view text, std::u32string_view query, MatchOptions o = {}) {
  return find_matches(text, query, o).size();
}

TEST(FindMatches, CaseWordAndSpaces) {
  EXPECT_EQ(count_of(U"The cat, THE dog, other", U"the"), 3u);
  EXPECT_EQ(count_of(U"The cat, THE dog, other", U"the", {.match_case = true}), 1u);
  EXPECT_EQ(count_of(U"The cat, THE dog, other", U"the", {.whole_word = true}), 2u);
  EXPECT_EQ(count_of(U"한글 문서와 문서", U"문서", {.whole_word = true}), 2u)
      << "한글 조사는 막지 않는다";
  EXPECT_EQ(count_of(U"a\u00A0b a b", U"a b"), 2u);
  EXPECT_EQ(count_of(U"ÀÉ Жук Ωμ", U"àé жук ωμ"), 1u);
  EXPECT_EQ(count_of(U"aaaa", U"aa"), 2u) << "겹치지 않는다";
  EXPECT_TRUE(find_matches(U"abc", U"", {}).empty());
}

class ReplaceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto face = FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    ASSERT_TRUE(face);
    face_ = *face;
  }
  FaceProvider faces() {
    return [face = face_](const std::string&, FontStyle, const std::string&) {
      return FaceChoice{face, false};
    };
  }
  static ReplaceRequest request(const PdfiumDocument& doc, const std::string& query,
                                const std::string& with, MatchOptions options = {}) {
    ReplaceRequest r{query, with, options, {}, std::nullopt};
    for (int page = 0; page < doc.page_count(); ++page) {
      auto found = doc.search_page(page, query, {options.match_case, options.whole_word});
      if (found && !found->rects.empty()) r.pages.push_back({page, found->rects});
    }
    return r;
  }
  static std::string text_of(const PdfiumDocument& doc, int page) {
    std::string out;
    for (const auto& l : *doc.text_lines(page)) out += l.text + "\n";
    for (const auto& o : *doc.text_objects(page)) out += o.text + "\n";
    return out;
  }
  static std::size_t hits(const PdfiumDocument& doc, const std::string& query) {
    std::size_t n = 0;
    for (int page = 0; page < doc.page_count(); ++page)
      n += doc.search_page(page, query, {})->ranges.size();
    return n;
  }
  std::shared_ptr<const FontFace> face_;
};

TEST_F(ReplaceTest, ReplacesEverywhereInOneUndoStep) {
  for (const char* name : {"text-paragraphs.pdf", "text-paragraphs-flow.pdf"}) {
    SCOPED_TRACE(name);
    auto doc = PdfiumDocument::open(testdata(name));
    ASSERT_TRUE(doc);
    const std::size_t found = hits(*doc, "the");
    ASSERT_GT(found, 2u);
    const std::string before = text_of(*doc, 0);
    const auto first = doc->render_page(0, {.scale = 1.0f})->pixels;
    auto plan = plan_replacements(*doc, request(*doc, "the", "that"), faces());
    ASSERT_TRUE(plan) << plan.error().message;
    EXPECT_EQ(plan->match_count() + plan->skipped_count(), static_cast<int>(found));
    ReplaceMatchesCommand command(*plan, faces());
    int last = 0;
    command.set_progress([&](int done, int total) {
      EXPECT_EQ(done, last + 1);
      EXPECT_LE(done, total);
      last = done;
    });
    auto done = command.execute(*doc);
    ASSERT_TRUE(done) << done.error().message;
    int skipped = 0;
    for (const auto& s : command.skipped()) skipped += s.count;
    EXPECT_EQ(command.replaced() + skipped, static_cast<int>(found));
    EXPECT_GT(command.replaced(), 0);
    EXPECT_EQ(hits(*doc, "the"), static_cast<std::size_t>(skipped));
    const std::string after = text_of(*doc, 0);
    ASSERT_TRUE(command.undo(*doc));
    EXPECT_EQ(text_of(*doc, 0), before);
    EXPECT_EQ(doc->render_page(0, {.scale = 1.0f})->pixels, first);
    ASSERT_TRUE(command.execute(*doc)) << "다시 실행";
    EXPECT_EQ(text_of(*doc, 0), after);
    ASSERT_TRUE(command.undo(*doc));
    EXPECT_EQ(text_of(*doc, 0), before);
    command.discard(*doc);
  }
}

TEST_F(ReplaceTest, SingleHitOnly) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  const std::size_t found = hits(*doc, "the");
  for (std::size_t k = 0; k < doc->search_page(0, "the", {})->ranges.size(); ++k) {
    SCOPED_TRACE(k);
    auto all = request(*doc, "the", "THE");
    all.pages.resize(1);
    all.only = k;
    const auto context = doc->search_page(0, "the", {})->contexts.at(k);
    auto plan = plan_replacements(*doc, all, faces());
    ASSERT_TRUE(plan);
    if (plan->items.empty()) continue;
    EXPECT_EQ(plan->match_count(), 1);
    ReplaceMatchesCommand command(*plan, faces());
    if (!command.execute(*doc)) continue;
    const auto now = doc->search_page(0, "THE", {.match_case = true});
    ASSERT_EQ(now->ranges.size(), 1u);
    // 바로 그 자리를 바꿨다: 뒤따르는 글이 같다 (앞 글은 추출 순서가 바뀔 수 있다)
    const auto tail = [](const view::HitContext& c) {
      return c.text.substr(static_cast<std::size_t>(c.match_start + c.match_size), 8);
    };
    EXPECT_EQ(tail(now->contexts.front()), tail(context));
    ASSERT_TRUE(command.undo(*doc));
    command.discard(*doc);
    EXPECT_EQ(hits(*doc, "the"), found);
  }
}

TEST_F(ReplaceTest, StopsAtNeighboursAndReportsReasons) {
  auto doc = PdfiumDocument::open(testdata("text-move.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = text_of(*doc, 0);
  // 같은 높이의 옆 글("Tighter")에 닿으면 바꾸지 않는다
  auto plan = plan_replacements(
      *doc,
      request(*doc, "Plain", "A replacement that is far too long for this small part of the line"),
      faces());
  ASSERT_TRUE(plan);
  ASSERT_EQ(plan->items.size(), 1u);
  EXPECT_FALSE(plan->items.front().substituted.empty()) << "비임베딩 글꼴: 대체를 미리 알린다";
  ReplaceMatchesCommand wide(*plan, faces());
  auto refused = wide.execute(*doc);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().message, kNothingReplaced);
  ASSERT_EQ(wide.skipped().size(), 1u);
  EXPECT_EQ(wide.skipped().front().reason, ReplaceSkip::kNoRoom);
  EXPECT_EQ(text_of(*doc, 0), before);
  // 조금 길어지는 것은 된다
  auto fits = plan_replacements(*doc, request(*doc, "Plain", "Plains"), faces());
  ASSERT_TRUE(fits);
  ReplaceMatchesCommand ok(*fits, faces());
  ASSERT_TRUE(ok.execute(*doc));
  EXPECT_EQ(hits(*doc, "Plains"), 1u);
  ASSERT_TRUE(ok.undo(*doc));
  ok.discard(*doc);
  // 어느 글꼴에도 없는 글자, Form 안의 글, 세로 방향 글
  auto glyph = plan_replacements(*doc, request(*doc, "Plain", "\U0001F600"), faces());
  ASSERT_TRUE(glyph);
  ASSERT_EQ(glyph->skipped.size(), 1u);
  EXPECT_EQ(glyph->skipped.front().reason, ReplaceSkip::kNoGlyph);
  auto upright = plan_replacements(*doc, request(*doc, "Upright", "Turned"), faces());
  ASSERT_TRUE(upright);
  ASSERT_EQ(upright->skipped.size(), 1u);
  EXPECT_EQ(upright->skipped.front().reason, ReplaceSkip::kNotEditable);
}

TEST_F(ReplaceTest, MixesOwnBoxesWithOriginalText) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  TextBoxSpec spec;
  spec.page = 0;
  spec.size = 12;
  spec.origin = {72, 740};
  spec.utf8 = "the first\nand the second";
  spec.face = face_;
  AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  const std::string before = text_of(*doc, 0);
  const std::size_t found = hits(*doc, "the");
  auto plan = plan_replacements(*doc, request(*doc, "the", "this"), faces());
  ASSERT_TRUE(plan);
  ReplaceMatchesCommand command(*plan, faces());
  ASSERT_TRUE(command.execute(*doc));
  EXPECT_NE(text_of(*doc, 0).find("and this second"), std::string::npos);
  EXPECT_LT(hits(*doc, "the"), found - 2);
  ASSERT_TRUE(command.undo(*doc));
  EXPECT_EQ(text_of(*doc, 0), before);
  ASSERT_TRUE(command.execute(*doc));
  EXPECT_NE(text_of(*doc, 0).find("and this second"), std::string::npos);
  ASSERT_TRUE(command.undo(*doc));
  EXPECT_EQ(text_of(*doc, 0), before);
  command.discard(*doc);
  // 저장본에도 남는다
  ReplaceMatchesCommand again(*plan, faces());
  ASSERT_TRUE(again.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  ASSERT_TRUE(engine::save_document_safely(*doc, dir / "out.pdf", {}));
  auto reopened = PdfiumDocument::open(dir / "out.pdf");
  ASSERT_TRUE(reopened);
  EXPECT_EQ(text_of(*reopened, 0), text_of(*doc, 0));
}

TEST_F(ReplaceTest, StopFlagKeepsWhatWasDone) {
  auto doc = PdfiumDocument::open(testdata("text-move.pdf"));
  ASSERT_TRUE(doc);
  const std::string before = text_of(*doc, 0);
  auto plan = plan_replacements(*doc, request(*doc, "ed", "id"), faces());
  ASSERT_TRUE(plan);
  ASSERT_GE(plan->items.size(), 3u);
  auto stop = std::make_shared<std::atomic_bool>(false);
  ReplaceMatchesCommand command(*plan, faces());
  command.set_stop_flag(stop);
  command.set_progress([&](int done, int) { stop->store(done >= 2); });
  ASSERT_TRUE(command.execute(*doc));
  EXPECT_TRUE(command.stopped());
  EXPECT_EQ(command.replaced(), 2);
  ASSERT_TRUE(command.undo(*doc));
  EXPECT_EQ(text_of(*doc, 0), before);
  ASSERT_TRUE(command.execute(*doc)) << "다시 실행은 했던 것만";
  EXPECT_NE(text_of(*doc, 0).find("Packid"), std::string::npos);
  EXPECT_NE(text_of(*doc, 0).find("Sharid"), std::string::npos);
}

}  // namespace
}  // namespace onpdf::edit

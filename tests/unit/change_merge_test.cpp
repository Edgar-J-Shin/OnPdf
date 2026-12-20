// 이력 점프(#347): 여러 단계 ChangeSet 합치기 + 연속 실행 취소와 한 단계씩의 동등성
#include "onpdf/edit/change_merge.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/move_pages.h"
#include "onpdf/edit/rotate_page.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <memory>
#include <vector>

namespace onpdf::edit {
namespace {

using engine::ChangeSet;
using engine::PageSize;
using onpdf::test::testdata;

ChangeSet content(std::vector<int> pages, std::vector<std::pair<int, PageSize>> sizes = {}) {
  ChangeSet c;
  c.pages = std::move(pages);
  c.new_sizes = std::move(sizes);
  return c;
}

ChangeSet structure(std::vector<PageSize> all, int focus, std::vector<int> selected = {}) {
  ChangeSet c;
  c.structural = true;
  c.all_sizes = std::move(all);
  c.focus_page = focus;
  c.selected_pages = std::move(selected);
  return c;
}

TEST(MergeChanges, EmptyListIsNoChange) {
  const ChangeSet out = merge_changes({});
  EXPECT_FALSE(out.structural);
  EXPECT_TRUE(out.pages.empty());
  EXPECT_TRUE(out.new_sizes.empty());
  EXPECT_FALSE(out.spacing_lost);
  EXPECT_FALSE(out.outline_changed);
}

TEST(MergeChanges, SingleStepIsReturnedAsIs) {
  ChangeSet one = content({3, 1}, {{3, {10, 20}}});
  one.spacing_lost = true;
  const ChangeSet out = merge_changes({one});
  EXPECT_EQ(out.pages, (std::vector<int>{3, 1}));
  ASSERT_EQ(out.new_sizes.size(), 1u);
  EXPECT_TRUE(out.spacing_lost);
}

// 내용 편집만: 쪽 합집합(정렬·중복 제거), 쪽마다 마지막 크기
TEST(MergeChanges, ContentStepsUnionPagesAndKeepLastSize) {
  const ChangeSet out = merge_changes(
      {content({2}, {{2, {792, 612}}}), content({0, 2}), content({2}, {{2, {612, 792}}})});
  EXPECT_FALSE(out.structural);
  EXPECT_EQ(out.pages, (std::vector<int>{0, 2}));
  ASSERT_EQ(out.new_sizes.size(), 1u);
  EXPECT_EQ(out.new_sizes[0].first, 2);
  EXPECT_DOUBLE_EQ(out.new_sizes[0].second.width, 612);
  EXPECT_DOUBLE_EQ(out.new_sizes[0].second.height, 792);
}

// 구조 편집 뒤 회전: 마지막 구조 단계의 쪽 목록 위에 그 뒤 크기를 덮는다
TEST(MergeChanges, StructuralThenRotationOverlaysSizes) {
  const ChangeSet out = merge_changes({
      content({5}, {{5, {1, 1}}}),                  // 구조 전 — 쪽 번호가 맞지 않아 버린다
      structure({{612, 792}, {612, 792}}, 1, {1}),  // 쪽 2개
      structure({{612, 792}, {500, 700}, {300, 400}}, 2, {2}),  // 마지막 구조 단계
      content({0}, {{0, {792, 612}}}),                          // 그 뒤 회전
      content({9}, {{9, {1, 1}}}),                              // 범위 밖은 무시
  });
  EXPECT_TRUE(out.structural);
  EXPECT_TRUE(out.pages.empty());
  ASSERT_EQ(out.all_sizes.size(), 3u);
  EXPECT_DOUBLE_EQ(out.all_sizes[0].width, 792);
  EXPECT_DOUBLE_EQ(out.all_sizes[1].width, 500);
  EXPECT_DOUBLE_EQ(out.all_sizes[2].height, 400);
  EXPECT_EQ(out.focus_page, 2);
  EXPECT_EQ(out.selected_pages, (std::vector<int>{2}));
}

TEST(MergeChanges, FlagsAreOred) {
  ChangeSet a = content({0});
  a.spacing_lost = true;
  ChangeSet b;
  b.outline_changed = true;
  const ChangeSet out = merge_changes({a, b, content({1})});
  EXPECT_TRUE(out.spacing_lost);
  EXPECT_TRUE(out.outline_changed);
  EXPECT_EQ(out.pages, (std::vector<int>{0, 1}));
}

// 문서 상태: 쪽 수·회전·크기·주석 수
struct DocState {
  int pages = 0;
  std::vector<int> rotations;
  std::vector<PageSize> sizes;
  std::vector<std::size_t> annotations;
  bool operator==(const DocState& o) const {
    if (pages != o.pages || rotations != o.rotations || annotations != o.annotations) return false;
    for (std::size_t i = 0; i < sizes.size(); ++i)
      if (sizes[i].width != o.sizes[i].width || sizes[i].height != o.sizes[i].height) return false;
    return true;
  }
};

DocState state_of(const engine::PdfiumDocument& doc) {
  DocState s;
  s.pages = doc.page_count();
  for (int p = 0; p < s.pages; ++p) {
    s.rotations.push_back(*doc.page_rotation(p));
    s.sizes.push_back(*doc.page_size(p));
    s.annotations.push_back(doc.annotations(p)->size());
  }
  return s;
}

std::vector<std::unique_ptr<Command>> make_commands() {
  std::vector<std::unique_ptr<Command>> cmds;
  cmds.push_back(std::make_unique<RotatePageCommand>(0, 1));
  engine::AnnotationSpec hl;
  hl.kind = engine::AnnotationKind::kHighlight;
  hl.quads = {{10, 10, 100, 12}};
  cmds.push_back(std::make_unique<AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{1, hl}}));
  cmds.push_back(std::make_unique<MovePagesCommand>(std::vector<int>{1}, 0));
  cmds.push_back(std::make_unique<DeletePagesCommand>(std::vector<int>{1}));
  return cmds;
}

// 워커 작업 하나에서 n단계를 잇달아 취소·다시 실행해도 한 단계씩 한 것과 같은 문서
TEST(MergeChanges, ConsecutiveUndoRedoMatchesStepwiseOnPdfium) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  const DocState opened = state_of(*doc);
  auto cmds = make_commands();
  std::vector<DocState> after;  // after[i] = i+1 개 적용
  for (auto& c : cmds) {
    auto r = c->execute(*doc);
    ASSERT_TRUE(r) << c->id() << ": " << r.error().message;
    after.push_back(state_of(*doc));
  }

  // 한 번에 4단계 취소 — 합친 변경은 구조 편집
  std::vector<ChangeSet> steps;
  for (std::size_t i = cmds.size(); i-- > 0;) {
    auto r = cmds[i]->undo(*doc);
    ASSERT_TRUE(r) << cmds[i]->id() << ": " << r.error().message;
    steps.push_back(*r);
    if (i > 0) {
      EXPECT_TRUE(state_of(*doc) == after[i - 1]) << "undo step " << i;
    }
  }
  EXPECT_TRUE(state_of(*doc) == opened);
  const ChangeSet merged = merge_changes(steps);
  EXPECT_TRUE(merged.structural);
  ASSERT_EQ(merged.all_sizes.size(), static_cast<std::size_t>(opened.pages));
  for (std::size_t p = 0; p < opened.sizes.size(); ++p) {
    EXPECT_DOUBLE_EQ(merged.all_sizes[p].width, opened.sizes[p].width);
    EXPECT_DOUBLE_EQ(merged.all_sizes[p].height, opened.sizes[p].height);
  }

  // 한 번에 4단계 다시 실행
  steps.clear();
  for (std::size_t i = 0; i < cmds.size(); ++i) {
    auto r = cmds[i]->execute(*doc);
    ASSERT_TRUE(r) << cmds[i]->id() << ": " << r.error().message;
    steps.push_back(*r);
    EXPECT_TRUE(state_of(*doc) == after[i]) << "redo step " << i;
  }
  const ChangeSet redone = merge_changes(steps);
  EXPECT_TRUE(redone.structural);
  ASSERT_EQ(redone.all_sizes.size(), static_cast<std::size_t>(after.back().pages));
  for (std::size_t p = 0; p < after.back().sizes.size(); ++p)
    EXPECT_DOUBLE_EQ(redone.all_sizes[p].width, after.back().sizes[p].width);
}

}  // namespace
}  // namespace onpdf::edit

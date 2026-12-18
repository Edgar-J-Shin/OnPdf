#include "onpdf/edit/duplicate_pages.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace onpdf::edit {
namespace {

using onpdf::test::FakeDocument;
using onpdf::test::testdata;

// CLAUDE.md: 실행 → 취소 → 재실행 후 문서 상태 비교 (#336)
TEST(DuplicatePagesCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{1, 1}, {2, 2}, {3, 3}, {4, 4}});
  ASSERT_TRUE(doc.set_page_rotation(3, 1));  // 회전도 사본에 따라간다
  DuplicatePagesCommand cmd({3, 1});         // 정렬 전
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_TRUE(change->structural);
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, 1, 1, 2, 3, 3}));
  EXPECT_EQ(doc.rotations(), (std::vector<int>{0, 0, 0, 0, 1, 1}));
  EXPECT_EQ(cmd.copies(), (std::vector<int>{2, 5}));
  EXPECT_EQ(change->selected_pages, (std::vector<int>{2, 5})) << "사본을 고른다";
  EXPECT_EQ(change->focus_page, 2);
  EXPECT_EQ(doc.snapshot_count(), 1);

  auto undone = cmd.undo(doc);
  ASSERT_TRUE(undone) << undone.error().message;
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, 1, 2, 3}));
  EXPECT_EQ(undone->selected_pages, (std::vector<int>{1, 3}));

  ASSERT_TRUE(cmd.execute(doc));  // 다시 실행: 스냅샷을 새로 뜬다
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, 1, 1, 2, 3, 3}));
  EXPECT_EQ(doc.snapshot_count(), 1);
  cmd.discard(doc);
  EXPECT_EQ(doc.snapshot_count(), 0);
}

TEST(DuplicatePagesCommand, RefusesEmptyAndOutOfRangeWithoutChange) {
  FakeDocument doc({{1, 1}, {2, 2}});
  DuplicatePagesCommand none({});
  EXPECT_FALSE(none.execute(doc));
  DuplicatePagesCommand bad({0, 2});
  auto r = bad.execute(doc);
  ASSERT_FALSE(r);
  EXPECT_EQ(r.error().code, ErrorCode::kInvalidArgument);
  EXPECT_FALSE(bad.undo(doc));  // 실행 전 undo
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, 1}));
  EXPECT_EQ(doc.snapshot_count(), 0);
}

TEST(DuplicatePagesCommand, ExecuteUndoRedoOnPdfiumAndSave) {
  onpdf::test::ScopedTempDir dir;
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_EQ(doc->page_count(), 2);
  const auto first = *doc->page_size(0);
  const auto second = *doc->page_size(1);
  const std::string text0 = doc->load_text(0)->all_text();
  DuplicatePagesCommand cmd({0, 1});
  auto change = cmd.execute(*doc);
  ASSERT_TRUE(change) << change.error().message;
  ASSERT_EQ(doc->page_count(), 4);
  EXPECT_DOUBLE_EQ(doc->page_size(1)->width, first.width) << "0쪽 사본이 1쪽";
  EXPECT_DOUBLE_EQ(doc->page_size(3)->width, second.width);
  EXPECT_EQ(doc->load_text(1)->all_text(), text0);

  ASSERT_TRUE(cmd.undo(*doc));
  ASSERT_EQ(doc->page_count(), 2);
  EXPECT_DOUBLE_EQ(doc->page_size(1)->width, second.width);

  ASSERT_TRUE(cmd.execute(*doc));
  ASSERT_EQ(doc->page_count(), 4);
  const auto out = dir.path() / "duplicated.pdf";
  ASSERT_TRUE(doc->save_to(out, false));
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check) << check.error().message;
  auto reopened = engine::PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(reopened->page_count(), 4);
  EXPECT_EQ(reopened->load_text(1)->all_text(), text0);
  cmd.discard(*doc);
  EXPECT_EQ(doc->snapshot_count(), 0);
}

}  // namespace
}  // namespace onpdf::edit

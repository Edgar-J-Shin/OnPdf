#include "onpdf/edit/insert_blank_pages.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>
#include <vector>

namespace onpdf::edit {
namespace {

using engine::PageSize;
using onpdf::test::FakeDocument;
using onpdf::test::testdata;

// CLAUDE.md: 실행 → 취소 → 재실행 후 문서 상태 비교 (#336)
TEST(InsertBlankPagesCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{1, 1}, {2, 2}});
  InsertBlankPagesCommand cmd(1, PageSize{300, 400}, 2);
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_TRUE(change->structural);
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, -1, -1, 1}));
  EXPECT_DOUBLE_EQ(doc.page_size(1)->width, 300);
  EXPECT_EQ(change->selected_pages, (std::vector<int>{1, 2}));
  EXPECT_EQ(change->focus_page, 1);

  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, 1}));
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.labels(), (std::vector<int>{0, -1, -1, 1}));
}

TEST(InsertBlankPagesCommand, RefusesBadArgumentsWithoutChange) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const PageSize letter{612, 792};
  struct Args {
    int at;
    PageSize size;
    int count;
  };
  for (const Args& a :
       {Args{-1, letter, 1}, Args{3, letter, 1}, Args{0, PageSize{0, 792}, 1},
        Args{0, PageSize{612, 20000}, 1}, Args{0, letter, 0}, Args{0, letter, 101}}) {
    InsertBlankPagesCommand cmd(a.at, a.size, a.count);
    auto r = cmd.execute(*doc);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error().code, ErrorCode::kInvalidArgument) << r.error().message;
    EXPECT_EQ(doc->page_count(), 2);
  }
}

TEST(InsertBlankPagesCommand, ExecuteUndoRedoOnPdfiumAndSave) {
  onpdf::test::ScopedTempDir dir;
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const auto second = *doc->page_size(1);
  InsertBlankPagesCommand cmd(1, PageSize{420, 595});
  ASSERT_TRUE(cmd.execute(*doc));
  ASSERT_EQ(doc->page_count(), 3);
  EXPECT_DOUBLE_EQ(doc->page_size(1)->width, 420);
  EXPECT_DOUBLE_EQ(doc->page_size(1)->height, 595);
  EXPECT_TRUE(doc->load_text(1)->all_text().empty());
  EXPECT_DOUBLE_EQ(doc->page_size(2)->width, second.width);

  ASSERT_TRUE(cmd.undo(*doc));
  ASSERT_EQ(doc->page_count(), 2);
  ASSERT_TRUE(cmd.execute(*doc));
  const auto out = dir.path() / "blank.pdf";
  ASSERT_TRUE(doc->save_to(out, false));
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check) << check.error().message;
  auto reopened = engine::PdfiumDocument::open(out);
  ASSERT_TRUE(reopened);
  ASSERT_EQ(reopened->page_count(), 3);
  EXPECT_DOUBLE_EQ(reopened->page_size(1)->width, 420);
  EXPECT_TRUE(reopened->load_text(1)->all_text().empty());
}

// 폼 문서: 빈 쪽을 넣은 뒤에도 폼 환경이 다시 맞춰져 필드 값을 읽는다 (reset_form)
TEST(InsertBlankPagesCommand, FormDocumentKeepsFields) {
  auto doc = engine::PdfiumDocument::open(testdata("form-fields.pdf"));
  ASSERT_TRUE(doc);
  const auto before = doc->form_values();
  ASSERT_TRUE(before);
  InsertBlankPagesCommand cmd(0, PageSize{612, 792});
  ASSERT_TRUE(cmd.execute(*doc));
  const auto after = doc->form_values();
  ASSERT_TRUE(after) << after.error().message;
  EXPECT_EQ(*after, *before);
  ASSERT_TRUE(cmd.undo(*doc));
  EXPECT_EQ(*doc->form_values(), *before);
}

}  // namespace
}  // namespace onpdf::edit

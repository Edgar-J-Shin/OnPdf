// ApplyRedactionsCommand (#207): 실행 → 취소 → 재실행, 실패는 토큰 없음, 밀려나면 discard
#include "onpdf/edit/redaction_commands.h"

#include "onpdf/edit/undo_stack.h"

#include "../fake_document.h"
#include <gtest/gtest.h>
#include <memory>

namespace onpdf::edit {
namespace {

using onpdf::test::FakeDocument;

FakeDocument make_doc() {
  FakeDocument doc({{612, 792}, {612, 792}});
  doc.add_line(0, "p/0/1", "first line");
  doc.add_line(0, "p/1/2", "second line");
  doc.add_line(1, "p/0/3", "other page");
  engine::ImagePixels px;
  px.width = px.height = 2;
  px.bgra.assign(16, 0);
  EXPECT_TRUE(doc.add_image_object(0, engine::ImageSpec{px, Rect{72.0, 100.0, 50.0, 10.0}, {}}));
  return doc;
}

// 첫 줄(y 100~114.4)과 겹치는 표시
engine::RedactionMark first_line_mark(int page = 0) {
  return {page, Rect{72.0, 100.0, 100.0, 10.0}};
}

TEST(ApplyRedactionsCommand, ExecuteUndoRedo) {
  FakeDocument doc = make_doc();
  ApplyRedactionsCommand cmd({first_line_mark(0), first_line_mark(1)}, {});
  EXPECT_EQ(cmd.id(), "redact");
  auto change = cmd.execute(doc);
  ASSERT_TRUE(change) << change.error().message;
  EXPECT_EQ(change->pages, (std::vector<int>{0, 1}));
  EXPECT_EQ(doc.lines_on(0).size(), 1u);
  EXPECT_EQ(doc.lines_on(1).size(), 0u);
  EXPECT_EQ(doc.images_on(0).size(), 0u) << "겹친 이미지도 지운다";
  EXPECT_TRUE(doc.has_redactions());
  EXPECT_EQ(doc.document_state_count(), 1);
  ASSERT_EQ(cmd.result().pages.size(), 2u);
  EXPECT_EQ(cmd.result().glyphs(), 20);
  EXPECT_EQ(cmd.result().images(), 1);
  auto undone = cmd.undo(doc);
  ASSERT_TRUE(undone);
  EXPECT_EQ(doc.lines_on(0).size(), 2u);
  EXPECT_EQ(doc.lines_on(1).size(), 1u);
  EXPECT_EQ(doc.images_on(0).size(), 1u);
  EXPECT_FALSE(doc.has_redactions());
  EXPECT_EQ(doc.document_state_count(), 1) << "취소는 토큰을 유지한다";
  auto redone = cmd.execute(doc);
  ASSERT_TRUE(redone);
  EXPECT_EQ(doc.lines_on(0).size(), 1u);
  EXPECT_EQ(doc.document_state_count(), 1) << "다시 실행은 옛 토큰을 버리고 새로 만든다";
  cmd.discard(doc);
  EXPECT_EQ(doc.document_state_count(), 0);
}

TEST(ApplyRedactionsCommand, KeepImagesOption) {
  FakeDocument doc = make_doc();
  engine::RedactionOptions options;
  options.remove_images = false;
  ApplyRedactionsCommand cmd({first_line_mark()}, options);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.images_on(0).size(), 1u);
  EXPECT_EQ(cmd.result().images(), 0);
}

TEST(ApplyRedactionsCommand, FailureLeavesNoToken) {
  FakeDocument doc = make_doc();
  doc.fail_next_redact = true;
  ApplyRedactionsCommand cmd({first_line_mark()}, {});
  auto failed = cmd.execute(doc);
  ASSERT_FALSE(failed);
  EXPECT_EQ(failed.error().code, ErrorCode::kSaveVerifyFailed);
  EXPECT_EQ(doc.document_state_count(), 0);
  EXPECT_EQ(doc.lines_on(0).size(), 2u);
  EXPECT_FALSE(cmd.undo(doc)) << "실행 전 취소는 실패";
  ApplyRedactionsCommand empty({}, {});
  EXPECT_FALSE(empty.execute(doc));
}

TEST(ApplyRedactionsCommand, EvictedFromStackDropsToken) {
  FakeDocument doc = make_doc();
  UndoStack stack(1);
  auto cmd = std::make_shared<ApplyRedactionsCommand>(std::vector{first_line_mark()},
                                                      engine::RedactionOptions{});
  ASSERT_TRUE(cmd->execute(doc));
  stack.push(std::move(cmd));
  EXPECT_EQ(doc.document_state_count(), 1);
  auto other = std::make_shared<ApplyRedactionsCommand>(std::vector{first_line_mark(1)},
                                                        engine::RedactionOptions{});
  ASSERT_TRUE(other->execute(doc));
  auto evicted = stack.push(std::move(other));
  ASSERT_EQ(evicted.size(), 1u);
  evicted[0]->discard(doc);
  EXPECT_EQ(doc.document_state_count(), 1);
}

}  // namespace
}  // namespace onpdf::edit

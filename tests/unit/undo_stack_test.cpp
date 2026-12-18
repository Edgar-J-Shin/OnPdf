#include "onpdf/edit/undo_stack.h"

#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string_view>

namespace onpdf::edit {
namespace {

class NoopCommand final : public Command {
 public:
  explicit NoopCommand(int tag) : tag(tag) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "noop"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument&) override {
    return engine::ChangeSet{};
  }
  Result<engine::ChangeSet> undo(engine::EditableDocument&) override { return engine::ChangeSet{}; }
  int tag;
};

std::shared_ptr<Command> cmd(int tag) {
  return std::make_shared<NoopCommand>(tag);
}
int tag_of(const std::shared_ptr<Command>& c) {
  return c ? static_cast<NoopCommand&>(*c).tag : -1;
}

TEST(UndoStack, UndoRedoOrder) {
  UndoStack stack;
  EXPECT_FALSE(stack.can_undo());
  EXPECT_TRUE(stack.is_clean());
  stack.push(cmd(1));
  stack.push(cmd(2));
  EXPECT_EQ(tag_of(stack.undo_target()), 2);
  EXPECT_FALSE(stack.can_redo());
  stack.did_undo();
  EXPECT_EQ(tag_of(stack.undo_target()), 1);
  EXPECT_EQ(tag_of(stack.redo_target()), 2);
  stack.did_redo();
  EXPECT_EQ(tag_of(stack.undo_target()), 2);
  EXPECT_FALSE(stack.is_clean());
}

// 최근 실행 (#334): 적용된 것만 최신순
TEST(UndoStack, RecentListsAppliedCommandsNewestFirst) {
  UndoStack stack(3);
  EXPECT_TRUE(stack.recent(5).empty());
  for (int i = 1; i <= 4; ++i) stack.push(cmd(i));  // 상한 3: 1 이 밀려난다
  auto recent = stack.recent(5);
  ASSERT_EQ(recent.size(), 3u);
  EXPECT_EQ(tag_of(recent[0]), 4);
  EXPECT_EQ(tag_of(recent[2]), 2);
  EXPECT_EQ(stack.recent(2).size(), 2u);
  stack.did_undo();
  recent = stack.recent(5);
  ASSERT_EQ(recent.size(), 2u) << "되돌린 것은 넣지 않는다";
  EXPECT_EQ(tag_of(recent[0]), 3);
  stack.push(cmd(5));  // 다시 실행 기록을 버리고 분기
  recent = stack.recent(5);
  ASSERT_EQ(recent.size(), 3u);
  EXPECT_EQ(tag_of(recent[0]), 5);
  EXPECT_EQ(tag_of(recent[1]), 3);
}

TEST(UndoStack, NewCommandDropsRedoHistory) {
  UndoStack stack;
  stack.push(cmd(1));
  stack.push(cmd(2));
  stack.did_undo();
  stack.push(cmd(3));
  EXPECT_FALSE(stack.can_redo());
  EXPECT_EQ(stack.size(), 2u);
  EXPECT_EQ(tag_of(stack.undo_target()), 3);
}

TEST(UndoStack, CleanTracksSavePoint) {
  UndoStack stack;
  stack.push(cmd(1));
  EXPECT_FALSE(stack.is_clean());
  stack.set_clean();  // 저장
  EXPECT_TRUE(stack.is_clean());
  stack.did_undo();  // 저장 뒤 실행 취소 → 수정됨
  EXPECT_FALSE(stack.is_clean());
  stack.did_redo();  // 다시 저장 지점
  EXPECT_TRUE(stack.is_clean());
}

TEST(UndoStack, BranchingAwayFromSavePointNeverCleanAgain) {
  UndoStack stack;
  stack.push(cmd(1));
  stack.push(cmd(2));
  stack.set_clean();  // 2 까지 적용한 상태로 저장
  stack.did_undo();
  stack.push(cmd(3));  // 저장 지점(2)이 다시 실행 기록에서 사라짐
  EXPECT_FALSE(stack.is_clean());
  stack.did_undo();
  EXPECT_FALSE(stack.is_clean());
}

TEST(UndoStack, LimitDropsOldestAndSavePoint) {
  UndoStack stack(3);
  stack.push(cmd(1));
  stack.push(cmd(2));
  stack.push(cmd(3));
  stack.push(cmd(4));
  EXPECT_EQ(stack.size(), 3u);
  stack.did_undo();
  stack.did_undo();
  stack.did_undo();
  EXPECT_FALSE(stack.can_undo());
  EXPECT_EQ(tag_of(stack.redo_target()), 2);  // 1 은 버려졌다
  EXPECT_FALSE(stack.is_clean()) << "save point (empty document) was trimmed away";
}

TEST(UndoStack, ClearResets) {
  UndoStack stack;
  stack.push(cmd(1));
  stack.clear();
  EXPECT_FALSE(stack.can_undo());
  EXPECT_FALSE(stack.can_redo());
  EXPECT_TRUE(stack.is_clean());
}

// push 는 버려진 다시 실행 기록과 상한 초과분을 돌려준다 (호출자가 워커에서 discard 를 부른다)
TEST(UndoStack, PushReturnsEvictedCommands) {
  UndoStack stack(2);
  auto a = cmd(1);
  auto b = cmd(2);
  EXPECT_TRUE(stack.push(a).empty());
  EXPECT_TRUE(stack.push(b).empty());
  auto over = stack.push(cmd(3));  // 상한 2 → a 가 밀려난다
  ASSERT_EQ(over.size(), 1u);
  EXPECT_EQ(over[0], a);
  stack.did_undo();
  stack.did_undo();  // b, 3 모두 취소 → 둘 다 다시 실행 기록
  auto branched = stack.push(cmd(4));
  ASSERT_EQ(branched.size(), 2u);
  EXPECT_EQ(branched[0], b);
  EXPECT_TRUE(stack.push(nullptr).empty());
}

// invalidate: 기록을 버리고 저장할 때까지 수정됨 (clear 와 달리 깨끗해지지 않는다)
TEST(UndoStack, InvalidateDropsHistoryAndStaysDirty) {
  UndoStack stack;
  stack.push(cmd(1));
  stack.set_clean();
  stack.invalidate();
  EXPECT_FALSE(stack.can_undo());
  EXPECT_FALSE(stack.can_redo());
  EXPECT_FALSE(stack.is_clean());
  stack.set_clean();
  EXPECT_TRUE(stack.is_clean());
}

TEST(UndoStack, DistanceFromCleanCountsStepsBothWays) {
  UndoStack stack;
  EXPECT_EQ(stack.distance_from_clean(), 0u);
  stack.push(cmd(1));
  stack.push(cmd(2));
  EXPECT_EQ(stack.distance_from_clean(), 2u);
  stack.set_clean();
  EXPECT_EQ(stack.distance_from_clean(), 0u);
  stack.did_undo();
  stack.did_undo();
  EXPECT_EQ(stack.distance_from_clean(), 2u);  // 저장 뒤 되돌린 것도 저장 안 된 변경
  stack.did_redo();
  EXPECT_EQ(stack.distance_from_clean(), 1u);
}

TEST(UndoStack, DistanceFromCleanIsUnknownOnceSavePointIsLost) {
  UndoStack stack;
  stack.push(cmd(1));
  stack.set_clean();
  stack.did_undo();
  stack.push(cmd(2));  // 저장 지점이 있던 다시 실행 기록이 버려졌다
  EXPECT_EQ(stack.distance_from_clean(), std::nullopt);
  stack.invalidate();
  EXPECT_EQ(stack.distance_from_clean(), std::nullopt);
  stack.clear();
  EXPECT_EQ(stack.distance_from_clean(), 0u);
}

// 이력 (#347): 위치·저장 지점·항목 조회·잘림
TEST(UndoStack, HistoryPositionAndCleanPoint) {
  UndoStack stack;
  EXPECT_EQ(stack.position(), 0u);
  EXPECT_EQ(stack.clean_position(), std::optional<std::size_t>(0));
  EXPECT_FALSE(stack.trimmed());
  for (int i = 1; i <= 4; ++i) stack.push(cmd(i));
  stack.set_clean();  // 4 에서 저장
  stack.did_undo();
  stack.did_undo();
  stack.did_undo();  // 위치 1
  EXPECT_EQ(stack.position(), 1u);
  EXPECT_EQ(stack.clean_position(), std::optional<std::size_t>(4));
  EXPECT_EQ(stack.distance_from_clean(), std::optional<std::size_t>(3));
  EXPECT_EQ(tag_of(stack.command_at(0)), 1);
  EXPECT_EQ(tag_of(stack.command_at(3)), 4);  // 다시 실행할 항목도 조회된다
  EXPECT_EQ(stack.command_at(4), nullptr);
  stack.did_redo();
  stack.did_redo();
  stack.did_redo();
  EXPECT_TRUE(stack.is_clean());
  EXPECT_EQ(stack.distance_from_clean(), std::optional<std::size_t>(0));
}

TEST(UndoStack, TrimmedAfterLimitOrInvalidateAndResetByClear) {
  UndoStack stack(2);
  stack.push(cmd(1));
  stack.push(cmd(2));
  EXPECT_FALSE(stack.trimmed());
  stack.push(cmd(3));  // 1 이 밀려난다
  EXPECT_TRUE(stack.trimmed());
  EXPECT_EQ(tag_of(stack.command_at(0)), 2);
  stack.clear();
  EXPECT_FALSE(stack.trimmed());
  stack.push(cmd(4));
  stack.invalidate();
  EXPECT_TRUE(stack.trimmed());
  EXPECT_EQ(stack.position(), 0u);
  EXPECT_EQ(stack.clean_position(), std::nullopt);
}

}  // namespace
}  // namespace onpdf::edit

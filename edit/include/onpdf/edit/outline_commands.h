#pragma once

// 목차(책갈피) 편집 Command (#256). 문서는 오버레이에 편집을 쌓고 비증분 저장이 /Outlines 를 다시
// 쓴다. Command 는 항목 id 와 이전 값만 보관한다. 결과는 ChangeSet::outline_changed (쪽은 그대로)

#include "onpdf/edit/command.h"

#include <string>
#include <vector>

namespace onpdf::edit {

// 새 책갈피. 취소 = 떼어 두기, 다시 실행 = 같은 id 로 다시 붙이기
class AddOutlineItemCommand final : public Command {
 public:
  explicit AddOutlineItemCommand(engine::OutlineInsert spec) : spec_(std::move(spec)) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "add_bookmark"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] const std::string& item_id() const noexcept { return item_id_; }

 private:
  engine::OutlineInsert spec_;
  std::string item_id_;                            // 첫 실행이 만든 id
  std::vector<engine::OutlinePosition> detached_;  // 취소로 떼어 둔 자리
};

// 여러 책갈피 삭제(하위 포함). 조상이 함께 선택된 항목은 엔진이 뺀다
class RemoveOutlineItemsCommand final : public Command {
 public:
  explicit RemoveOutlineItemsCommand(std::vector<std::string> ids) : ids_(std::move(ids)) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "remove_bookmarks"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  std::vector<std::string> ids_;
  std::vector<engine::OutlinePosition> positions_;
};

class RenameOutlineItemCommand final : public Command {
 public:
  RenameOutlineItemCommand(std::string item_id, std::string title)
      : item_id_(std::move(item_id)), title_(std::move(title)) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "rename_bookmark"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  std::string item_id_;
  std::string title_;
  std::string previous_;
  bool previous_overridden_ = false;
};

// 여러 책갈피를 한 부모 아래 index 자리로 (문서 순서 유지). ids 는 문서(전위) 순서이고 서로의
// 하위가 아니어야 한다 (앱이 고른다). index = 놓은 자리 앞의 형제 수 기준 (옮기기 전 목록), -1 = 끝
class MoveOutlineItemsCommand final : public Command {
 public:
  MoveOutlineItemsCommand(std::vector<std::string> ids, std::string parent_id, int index)
      : ids_(std::move(ids)), parent_id_(std::move(parent_id)), index_(index) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "move_bookmarks"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  std::vector<std::string> ids_;
  std::string parent_id_;
  int index_;
  std::vector<engine::OutlinePosition> before_;  // 옮긴 순서대로 이전 자리
};

// 대상을 지금 위치로 (nullopt 면 원래 대상 — 원본 항목만)
class SetOutlineTargetCommand final : public Command {
 public:
  SetOutlineTargetCommand(std::string item_id, std::optional<engine::OutlineTarget> target)
      : item_id_(std::move(item_id)), target_(target) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "retarget_bookmark"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  std::string item_id_;
  std::optional<engine::OutlineTarget> target_;
  engine::OutlineTargetToken previous_;
};

}  // namespace onpdf::edit

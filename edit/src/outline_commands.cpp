#include "onpdf/edit/outline_commands.h"

#include <algorithm>

namespace onpdf::edit {

namespace {
engine::ChangeSet outline_change() {
  engine::ChangeSet change;
  change.outline_changed = true;
  return change;
}
}  // namespace

Result<engine::ChangeSet> AddOutlineItemCommand::execute(engine::EditableDocument& doc) {
  if (item_id_.empty()) {
    auto created = doc.add_outline_item(spec_);
    if (!created) return std::unexpected(created.error());
    item_id_ = *created;
  } else {
    if (auto ok = doc.reattach_outline_items(detached_); !ok) return std::unexpected(ok.error());
    detached_.clear();
  }
  return outline_change();
}

Result<engine::ChangeSet> AddOutlineItemCommand::undo(engine::EditableDocument& doc) {
  if (item_id_.empty()) return make_error(ErrorCode::kInvalidState, "undo before execute");
  auto detached = doc.detach_outline_items({item_id_});
  if (!detached) return std::unexpected(detached.error());
  detached_ = std::move(*detached);
  return outline_change();
}

Result<engine::ChangeSet> RemoveOutlineItemsCommand::execute(engine::EditableDocument& doc) {
  if (ids_.empty()) return make_error(ErrorCode::kInvalidArgument, "no bookmarks to remove");
  auto detached = doc.detach_outline_items(ids_);
  if (!detached) return std::unexpected(detached.error());
  positions_ = std::move(*detached);
  return outline_change();
}

Result<engine::ChangeSet> RemoveOutlineItemsCommand::undo(engine::EditableDocument& doc) {
  if (positions_.empty()) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto ok = doc.reattach_outline_items(positions_); !ok) return std::unexpected(ok.error());
  positions_.clear();
  return outline_change();
}

Result<engine::ChangeSet> RenameOutlineItemCommand::execute(engine::EditableDocument& doc) {
  auto state = doc.outline_item(item_id_);
  if (!state) return std::unexpected(state.error());
  previous_ = state->title;
  previous_overridden_ = state->title_overridden;
  if (auto ok = doc.set_outline_title(item_id_, title_); !ok) return std::unexpected(ok.error());
  return outline_change();
}

Result<engine::ChangeSet> RenameOutlineItemCommand::undo(engine::EditableDocument& doc) {
  auto ok = previous_overridden_ ? doc.set_outline_title(item_id_, previous_)
                                 : doc.restore_outline_title(item_id_);
  if (!ok) return std::unexpected(ok.error());
  return outline_change();
}

Result<engine::ChangeSet> MoveOutlineItemsCommand::execute(engine::EditableDocument& doc) {
  if (ids_.empty()) return make_error(ErrorCode::kInvalidArgument, "no bookmarks to move");
  // 놓은 자리(옮기기 전 목록 기준)를 각 항목을 뺀 목록 기준으로: 같은 부모에서 그 앞에 있던 선택
  // 항목 수만큼 당긴다
  int base = index_;
  if (index_ >= 0) {
    for (const auto& id : ids_) {
      auto state = doc.outline_item(id);
      if (!state) return std::unexpected(state.error());
      if (state->position.parent_id == parent_id_ && state->position.index < index_) --base;
    }
  }
  before_.clear();
  for (std::size_t k = 0; k < ids_.size(); ++k) {
    const int at = base < 0 ? -1 : base + static_cast<int>(k);
    auto previous = doc.move_outline_item(ids_[k], parent_id_, at);
    if (!previous) {
      // 이미 옮긴 것을 되돌려 문서를 처음 상태로 둔다
      for (auto it = before_.rbegin(); it != before_.rend(); ++it)
        (void)doc.move_outline_item(it->id, it->parent_id, it->index);
      before_.clear();
      return std::unexpected(previous.error());
    }
    before_.push_back(*previous);
  }
  return outline_change();
}

Result<engine::ChangeSet> MoveOutlineItemsCommand::undo(engine::EditableDocument& doc) {
  if (before_.empty()) return make_error(ErrorCode::kInvalidState, "undo before execute");
  for (auto it = before_.rbegin(); it != before_.rend(); ++it) {
    auto moved = doc.move_outline_item(it->id, it->parent_id, it->index);
    if (!moved) return std::unexpected(moved.error());
  }
  return outline_change();
}

Result<engine::ChangeSet> SetOutlineTargetCommand::execute(engine::EditableDocument& doc) {
  auto previous = doc.set_outline_target(item_id_, target_);
  if (!previous) return std::unexpected(previous.error());
  previous_ = *previous;
  return outline_change();
}

Result<engine::ChangeSet> SetOutlineTargetCommand::undo(engine::EditableDocument& doc) {
  if (auto ok = doc.restore_outline_target(item_id_, previous_); !ok)
    return std::unexpected(ok.error());
  return outline_change();
}

}  // namespace onpdf::edit

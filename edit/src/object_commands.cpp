#include "onpdf/edit/object_commands.h"

#include <utility>

namespace onpdf::edit {
namespace {

Result<engine::ChangeSet> page_change(int page) {
  engine::ChangeSet change;
  change.pages = {page};
  return change;
}

// 원본 이미지 하나인가 (#463). 다른 객체와 섞이면 오류
Result<bool> original_image(const std::vector<std::string>& ids) {
  if (ids.empty()) return make_error(ErrorCode::kInvalidArgument, "no ids");
  if (ids.size() == 1) return engine::is_original_image_id(ids.front());
  for (const std::string& id : ids)
    if (engine::is_original_image_id(id))
      return make_error(ErrorCode::kInvalidArgument, "original images are edited one at a time");
  return false;
}

void drop_state(engine::EditableDocument& doc, engine::DocumentStateId& state) noexcept {
  if (state != 0) doc.drop_document_state(state);
  state = 0;
}

// 수술 결과를 받아 둔다. 다시 실행이면 앞선 토큰은 버린다
Result<engine::ChangeSet> keep_state(engine::EditableDocument& doc, int page,
                                     engine::DocumentStateId& state,
                                     const Result<engine::DocumentStateId>& before) {
  if (!before) return std::unexpected(before.error());
  drop_state(doc, state);
  state = *before;
  return page_change(page);
}

Result<engine::ChangeSet> restore_state(engine::EditableDocument& doc, int page,
                                        engine::DocumentStateId state) {
  if (auto restored = doc.restore_document_state(state); !restored)
    return std::unexpected(restored.error());
  return page_change(page);
}

}  // namespace

// ---------------------------------------------------------------- Add image

AddImageCommand::AddImageCommand(int page, engine::ImageSpec spec)
    : page_(page), spec_(std::move(spec)) {}

Result<engine::ChangeSet> AddImageCommand::execute(engine::EditableDocument& doc) {
  if (detached_ != 0) {  // 재실행: 떼어 둔 같은 객체를 다시 붙인다 (픽셀을 다시 넣지 않는다)
    if (auto reattached = doc.reattach_objects(detached_); !reattached)
      return std::unexpected(reattached.error());
    detached_ = 0;
    return page_change(page_);
  }
  if (executed_) return make_error(ErrorCode::kInvalidState, "already executed");
  auto added = doc.add_image_object(page_, spec_);
  if (!added) return std::unexpected(added.error());
  object_id_ = std::move(*added);
  spec_.source = engine::ImagePixels{};  // 픽셀·JPEG 데이터는 더 필요 없다 (메인 스레드 메모리)
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> AddImageCommand::undo(engine::EditableDocument& doc) {
  if (!executed_ || detached_ != 0)
    return make_error(ErrorCode::kInvalidState, "undo before execute");
  auto detached = doc.detach_objects(page_, {object_id_});
  if (!detached) return std::unexpected(detached.error());
  detached_ = *detached;
  return page_change(page_);
}

void AddImageCommand::discard(engine::EditableDocument& doc) noexcept {
  if (detached_ != 0) doc.drop_detached(detached_);
  detached_ = 0;
}

// ---------------------------------------------------------------- Move

MoveObjectsCommand::MoveObjectsCommand(int page, std::vector<std::string> ids, Point delta,
                                       bool keyboard)
    : page_(page), ids_(std::move(ids)), delta_(delta), keyboard_(keyboard) {}

Result<engine::ChangeSet> MoveObjectsCommand::execute(engine::EditableDocument& doc) {
  const auto original = original_image(ids_);
  if (!original) return std::unexpected(original.error());
  if (*original) {
    auto objects = doc.page_objects(page_);
    if (!objects) return std::unexpected(objects.error());
    for (const auto& o : *objects) {
      if (o.id != ids_.front()) continue;
      auto change = keep_state(
          doc, page_, before_,
          doc.place_original_image(page_, o.id,
                                   {o.bbox.x + delta_.x, o.bbox.y + delta_.y, o.bbox.w, o.bbox.h}));
      executed_ = executed_ || change.has_value();
      return change;
    }
    return make_error(ErrorCode::kInvalidArgument, "image not found");
  }
  if (auto moved = doc.move_page_objects(page_, ids_, delta_); !moved)
    return std::unexpected(moved.error());
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> MoveObjectsCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (before_ != 0) return restore_state(doc, page_, before_);
  if (auto moved = doc.move_page_objects(page_, ids_, {-delta_.x, -delta_.y}); !moved)
    return std::unexpected(moved.error());
  return page_change(page_);
}

bool MoveObjectsCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const MoveObjectsCommand*>(&next);
  if (other == nullptr || !keyboard_ || !other->keyboard_ || other->page_ != page_ ||
      other->ids_ != ids_)
    return false;
  delta_.x += other->delta_.x;
  delta_.y += other->delta_.y;
  return true;  // 상태 토큰은 첫 이동 전 것을 남긴다 (other 의 것은 호출자가 discard)
}

void MoveObjectsCommand::discard(engine::EditableDocument& doc) noexcept {
  drop_state(doc, before_);
}

// ---------------------------------------------------------------- Resize

ResizeObjectCommand::ResizeObjectCommand(int page, std::string id, Rect before, Rect after)
    : page_(page), object_id_(std::move(id)), before_(before), after_(after) {}

Result<engine::ChangeSet> ResizeObjectCommand::execute(engine::EditableDocument& doc) {
  if (engine::is_original_image_id(object_id_)) {
    auto change =
        keep_state(doc, page_, before_state_, doc.place_original_image(page_, object_id_, after_));
    executed_ = executed_ || change.has_value();
    return change;
  }
  if (auto set = doc.set_object_rect(page_, object_id_, after_); !set)
    return std::unexpected(set.error());
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> ResizeObjectCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (before_state_ != 0) return restore_state(doc, page_, before_state_);
  if (auto set = doc.set_object_rect(page_, object_id_, before_); !set)
    return std::unexpected(set.error());
  return page_change(page_);
}

void ResizeObjectCommand::discard(engine::EditableDocument& doc) noexcept {
  drop_state(doc, before_state_);
}

// ---------------------------------------------------------------- Remove

RemoveObjectsCommand::RemoveObjectsCommand(int page, std::vector<std::string> ids)
    : page_(page), ids_(std::move(ids)) {}

Result<engine::ChangeSet> RemoveObjectsCommand::execute(engine::EditableDocument& doc) {
  const auto original = original_image(ids_);
  if (!original) return std::unexpected(original.error());
  if (*original)
    return keep_state(doc, page_, before_, doc.remove_original_image(page_, ids_.front()));
  auto detached = doc.detach_objects(page_, ids_);
  if (!detached) return std::unexpected(detached.error());
  detached_ = *detached;
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> RemoveObjectsCommand::undo(engine::EditableDocument& doc) {
  if (before_ != 0) return restore_state(doc, page_, before_);
  if (!executed_ || detached_ == 0)
    return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto reattached = doc.reattach_objects(detached_); !reattached)
    return std::unexpected(reattached.error());
  detached_ = 0;
  return page_change(page_);
}

void RemoveObjectsCommand::discard(engine::EditableDocument& doc) noexcept {
  drop_state(doc, before_);
  if (detached_ != 0) doc.drop_detached(detached_);
  detached_ = 0;
}

// ---------------------------------------------------------------- Rotate (#331)

namespace {

// 길이 size 인 것을 [0, limit] 안으로 옮길 거리. 들어가지 않으면 그대로 둔다
double shift_inside(double start, double size, double limit) {
  if (size > limit) return 0.0;
  if (start < 0.0) return -start;
  if (start + size > limit) return limit - (start + size);
  return 0.0;
}

}  // namespace

RotateObjectCommand::RotateObjectCommand(int page, std::string id, int turns)
    : page_(page), object_id_(std::move(id)), turns_(turns) {}

Result<engine::ChangeSet> RotateObjectCommand::execute(engine::EditableDocument& doc) {
  if (!executed_) {
    auto objects = doc.page_objects(page_);
    if (!objects) return std::unexpected(objects.error());
    auto size = doc.page_size(page_);
    if (!size) return std::unexpected(size.error());
    for (const auto& o : *objects) {
      if (o.id != object_id_) continue;
      const bool quarter = turns_ % 2 != 0;  // 폭과 높이가 바뀐다
      const double w = quarter ? o.bbox.h : o.bbox.w, h = quarter ? o.bbox.w : o.bbox.h;
      shift_ = {shift_inside(o.bbox.x + (o.bbox.w - w) / 2.0, w, size->width),
                shift_inside(o.bbox.y + (o.bbox.h - h) / 2.0, h, size->height)};
    }
  }
  if (auto turned = doc.rotate_object(page_, object_id_, turns_, shift_); !turned)
    return std::unexpected(turned.error());
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> RotateObjectCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto turned = doc.rotate_object(page_, object_id_, -turns_, {-shift_.x, -shift_.y}); !turned)
    return std::unexpected(turned.error());
  return page_change(page_);
}

bool RotateObjectCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const RotateObjectCommand*>(&next);
  if (other == nullptr || other->page_ != page_ || other->object_id_ != object_id_) return false;
  turns_ += other->turns_;  // 가운데를 중심으로 돌므로 이동은 그대로 더해진다
  shift_.x += other->shift_.x;
  shift_.y += other->shift_.y;
  return true;
}

// ---------------------------------------------------------------- Replace image (#331)

ReplaceImageCommand::ReplaceImageCommand(int page, std::string id, engine::ImageSource source)
    : page_(page), object_id_(std::move(id)), source_(std::move(source)) {}

Result<engine::ChangeSet> ReplaceImageCommand::execute(engine::EditableDocument& doc) {
  discard(doc);  // 다시 실행: 앞선 토큰은 더 쓰지 않는다
  auto before = doc.replace_image_object(page_, object_id_, source_);
  if (!before) return std::unexpected(before.error());
  before_ = *before;
  return page_change(page_);
}

Result<engine::ChangeSet> ReplaceImageCommand::undo(engine::EditableDocument& doc) {
  if (before_ == 0) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return page_change(page_);
}

void ReplaceImageCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

// ---------------------------------------------------------------- Reorder (#331)

ReorderObjectCommand::ReorderObjectCommand(int page, std::string id, engine::ObjectOrder order)
    : page_(page), object_id_(std::move(id)), order_(order) {}

Result<engine::ChangeSet> ReorderObjectCommand::execute(engine::EditableDocument& doc) {
  discard(doc);
  auto result = doc.reorder_object(page_, object_id_, order_);
  if (!result) return std::unexpected(result.error());
  before_ = result->before;
  hidden_ = result->hidden;
  return page_change(page_);
}

Result<engine::ChangeSet> ReorderObjectCommand::undo(engine::EditableDocument& doc) {
  if (before_ == 0) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return page_change(page_);
}

void ReorderObjectCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

}  // namespace onpdf::edit

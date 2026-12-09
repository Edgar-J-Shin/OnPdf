#include "onpdf/edit/page_decoration_command.h"

#include <set>

namespace onpdf::edit {

ApplyPageDecorationsCommand::ApplyPageDecorationsCommand(std::optional<PageDecorationSpec> spec,
                                                         std::shared_ptr<const FontFace> face,
                                                         DecorationContext context)
    : spec_(std::move(spec)), face_(std::move(face)), context_(std::move(context)) {}

engine::ChangeSet ApplyPageDecorationsCommand::change() const {
  std::set<int> pages;
  for (const auto& [p, ids] : old_ids_) pages.insert(p);
  for (const auto& [p, ids] : added_) pages.insert(p);
  engine::ChangeSet change;
  change.pages.assign(pages.begin(), pages.end());
  return change;
}

Result<engine::ChangeSet> ApplyPageDecorationsCommand::execute(engine::EditableDocument& doc) {
  if (done_) {  // 다시 실행: 옛 것을 다시 떼고 새 것을 다시 붙인다
    for (const auto& [p, ids] : old_ids_) {
      auto detached = doc.detach_objects(p, ids);
      if (!detached) return std::unexpected(detached.error());
      old_detached_[p] = *detached;
    }
    for (const auto& [p, id] : new_detached_) {
      if (auto ok = doc.reattach_objects(id); !ok) return std::unexpected(ok.error());
    }
    new_detached_.clear();
    applied_ = true;
    return change();
  }
  if (spec_ && !face_) return make_error(ErrorCode::kInvalidArgument, "no font for decorations");
  // 새 꾸밈 계획을 먼저 만든다 (실패하면 문서를 건드리지 않는다)
  std::optional<DecorationPlan> plan;
  if (spec_) {
    auto made = plan_decorations(
        *spec_, doc.page_count(), [&](int p) { return doc.page_size(p); },
        [&](int p) { return doc.render_refused(p); }, *face_, context_);
    if (!made) return std::unexpected(made.error());
    plan = std::move(*made);
    skipped_ = plan->skipped;
  }
  // 보상: 지금까지 한 일을 거꾸로
  auto rollback = [&]() {
    for (const auto& [p, ids] : added_) (void)doc.remove_text_objects(p, ids);
    added_.clear();
    for (const auto& [p, id] : old_detached_) (void)doc.reattach_objects(id);
    old_detached_.clear();
    old_ids_.clear();
  };
  // 1) 옛 꾸밈 떼기 (모든 쪽, 묶음 무관)
  for (int p = 0; p < doc.page_count(); ++p) {
    auto decorations = doc.page_decorations(p);
    if (!decorations) {
      rollback();
      return std::unexpected(decorations.error());
    }
    if (decorations->empty()) continue;
    std::vector<std::string> ids;
    for (const auto& d : *decorations) ids.push_back(d.id);
    auto detached = doc.detach_objects(p, ids);
    if (!detached) {
      rollback();
      return std::unexpected(detached.error());
    }
    old_ids_[p] = std::move(ids);
    old_detached_[p] = *detached;
  }
  // 2) 새 꾸밈
  if (plan) {
    for (const auto& [p, spec] : plan->pages) {
      auto added = doc.add_text_objects(p, spec);
      if (!added) {
        rollback();
        return std::unexpected(added.error());
      }
      added_[p] = added->ids;
    }
  }
  if (old_ids_.empty() && added_.empty())
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  done_ = true;
  applied_ = true;
  return change();
}

Result<engine::ChangeSet> ApplyPageDecorationsCommand::undo(engine::EditableDocument& doc) {
  if (!done_ || !applied_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  for (const auto& [p, ids] : added_) {
    auto detached = doc.detach_objects(p, ids);
    if (!detached) return std::unexpected(detached.error());
    new_detached_[p] = *detached;
  }
  for (const auto& [p, id] : old_detached_) {
    if (auto ok = doc.reattach_objects(id); !ok) return std::unexpected(ok.error());
  }
  old_detached_.clear();
  applied_ = false;
  return change();
}

void ApplyPageDecorationsCommand::discard(engine::EditableDocument& doc) noexcept {
  for (const auto& [p, id] : old_detached_) doc.drop_detached(id);
  for (const auto& [p, id] : new_detached_) doc.drop_detached(id);
  old_detached_.clear();
  new_detached_.clear();
}

}  // namespace onpdf::edit

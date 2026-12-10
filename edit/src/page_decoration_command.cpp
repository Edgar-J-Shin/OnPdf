#include "onpdf/edit/page_decoration_command.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace onpdf::edit {

ApplyPageDecorationsCommand::ApplyPageDecorationsCommand(std::optional<PageDecorationSpec> spec,
                                                         std::shared_ptr<const FontFace> face,
                                                         DecorationContext context,
                                                         DecorationApplyOptions options)
    : spec_(std::move(spec)),
      face_(std::move(face)),
      context_(std::move(context)),
      options_(std::move(options)) {
  if (!spec_) options_ = {};  // 모두 지우기는 모든 쪽
}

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
  // 이미지 원본이 없으면 문서 안의 같은 이미지 워터마크를 둔다 (#268). 대상 쪽마다 있어야 한다
  std::set<std::string> keep_ids;
  if (plan && spec_->image && !options_.image_source) {
    for (int p : plan->targets) {
      if (doc.render_refused(p)) continue;
      auto decorations = doc.page_decorations(p);
      if (!decorations) return std::unexpected(decorations.error());
      bool found = false;
      for (const auto& d : *decorations) {
        if (d.role != "image" || d.config.empty()) continue;
        auto old = parse_decorations(d.config);
        if (old && old->image && *old->image == *spec_->image) {
          keep_ids.insert(d.id);
          found = true;
        }
      }
      if (!found)
        return make_error(ErrorCode::kInvalidArgument, "decoration image source required");
    }
  }
  const std::set<int> targets =
      plan ? std::set<int>(plan->targets.begin(), plan->targets.end()) : std::set<int>{};
  // 보상: 지금까지 한 일을 거꾸로 (넣은 것은 떼어 버린다 — 글·이미지 객체 모두)
  auto rollback = [&]() {
    for (const auto& [p, ids] : added_) {
      if (auto detached = doc.detach_objects(p, ids)) doc.drop_detached(*detached);
    }
    added_.clear();
    for (const auto& [p, id] : old_detached_) (void)doc.reattach_objects(id);
    old_detached_.clear();
    old_ids_.clear();
  };
  // 1) 옛 꾸밈 떼기 (모든 쪽, 묶음 무관 — "이 범위만" 이면 대상 쪽만, 둘 이미지는 빼고)
  for (int p = 0; p < doc.page_count(); ++p) {
    if (options_.replace_only_targets && !targets.count(p)) continue;
    auto decorations = doc.page_decorations(p);
    if (!decorations) {
      rollback();
      return std::unexpected(decorations.error());
    }
    std::vector<std::string> ids;
    for (const auto& d : *decorations)
      if (!keep_ids.count(d.id)) ids.push_back(d.id);
    if (ids.empty()) continue;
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
    // 이미지 워터마크 (#268): Form XObject 하나를 모든 자리가 참조
    if (options_.image_source && !plan->images.empty()) {
      engine::DecorationImageSpec image;
      image.source = *options_.image_source;
      image.alpha = static_cast<std::uint8_t>(
          std::lround(std::clamp(spec_->image ? spec_->image->opacity : 100, 1, 100) * 2.55));
      engine::DecorationMark mark;
      mark.set = plan->set;
      mark.config = serialize_decorations(*spec_);
      auto ids = doc.add_decoration_images(image, plan->images, mark);
      if (!ids) {
        rollback();
        return std::unexpected(ids.error());
      }
      for (std::size_t k = 0; k < ids->size(); ++k)
        added_[plan->images[k].page].push_back((*ids)[k]);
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

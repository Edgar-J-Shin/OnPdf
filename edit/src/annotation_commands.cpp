#include "onpdf/edit/annotation_commands.h"

#include <algorithm>
#include <utility>

namespace onpdf::edit {
namespace {

engine::ChangeSet page_change(std::vector<int> pages) {
  std::sort(pages.begin(), pages.end());
  pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
  engine::ChangeSet change;
  change.pages = std::move(pages);
  return change;
}

}  // namespace

std::string_view add_command_id(engine::AnnotationKind kind) noexcept {
  switch (kind) {
    case engine::AnnotationKind::kHighlight:
      return "add_highlight";
    case engine::AnnotationKind::kUnderline:
      return "add_underline";
    case engine::AnnotationKind::kStrikeOut:
      return "add_strikeout";
    case engine::AnnotationKind::kSquiggly:
      return "add_squiggly";
    case engine::AnnotationKind::kText:
      return "add_note";
    case engine::AnnotationKind::kInk:
      return "add_ink";
    case engine::AnnotationKind::kSquare:
      return "add_square";
    case engine::AnnotationKind::kCircle:
      return "add_circle";
    default:
      return "add_annotation";
  }
}

// ---------------------------------------------------------------- Add

AddAnnotationsCommand::AddAnnotationsCommand(
    std::vector<std::pair<int, engine::AnnotationSpec>> items)
    : items_(std::move(items)),
      id_(items_.empty() ? "add_annotation" : add_command_id(items_.front().second.kind)) {}

Result<engine::ChangeSet> AddAnnotationsCommand::execute(engine::EditableDocument& doc) {
  if (items_.empty()) return make_error(ErrorCode::kInvalidArgument, "no annotations to add");
  std::vector<int> pages;
  for (std::size_t i = 0; i < items_.size(); ++i) {
    auto& [page, spec] = items_[i];
    auto added = doc.add_annotation(page, spec);
    if (!added) {
      // 보상: 이 실행에서 만든 것을 지운다 (다중 쪽 마크업이 중간에 실패해도 반만 남지 않게)
      for (std::size_t k = 0; k < i; ++k)
        (void)doc.remove_annotation(items_[k].first, items_[k].second.id);
      return std::unexpected(added.error());
    }
    spec.id = *added;  // 재실행 때 같은 NM
    pages.push_back(page);
  }
  executed_ = true;
  return page_change(std::move(pages));
}

Result<engine::ChangeSet> AddAnnotationsCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  std::vector<int> pages;
  for (auto it = items_.rbegin(); it != items_.rend(); ++it) {
    if (auto removed = doc.remove_annotation(it->first, it->second.id); !removed)
      return std::unexpected(removed.error());
    pages.push_back(it->first);
  }
  return page_change(std::move(pages));
}

// ---------------------------------------------------------------- Remove

RemoveAnnotationCommand::RemoveAnnotationCommand(int page, std::string id)
    : page_(page), annotation_id_(std::move(id)) {}

Result<engine::ChangeSet> RemoveAnnotationCommand::execute(engine::EditableDocument& doc) {
  auto snap = doc.snapshot_annotation(page_, annotation_id_);
  if (!snap) return std::unexpected(snap.error());
  snapshot_ = std::move(*snap);
  annotation_id_ = snapshot_.id;  // "#n" 이었다면 이제 NM
  if (auto removed = doc.remove_annotation(page_, annotation_id_); !removed)
    return std::unexpected(removed.error());
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> RemoveAnnotationCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_annotation(page_, snapshot_); !restored)
    return std::unexpected(restored.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- Reply (#389)

namespace {

// 답글 추가 공용: spec 으로 추가한 뒤 자기 in_reply_to 로 부모의 NM 을 알아낸다 ("#index" 부모는
// 엔진이 첫 답글에서 NM 을 붙인다)
Result<engine::ChangeSet> add_reply_spec(engine::EditableDocument& doc, int page,
                                         std::string& parent_id, std::string& reply_id,
                                         engine::AnnotationSpec spec) {
  spec.kind = engine::AnnotationKind::kText;
  spec.in_reply_to = parent_id;
  spec.flags = engine::kReplyFlags;
  spec.id = reply_id;  // 다시 실행이면 같은 NM
  auto added = doc.add_annotation(page, spec);
  if (!added) return std::unexpected(added.error());
  reply_id = *added;
  if (auto list = doc.annotations(page)) {
    for (const engine::AnnotationInfo& info : *list) {
      if (info.id == reply_id && !info.in_reply_to.empty()) {
        parent_id = info.in_reply_to;
        break;
      }
    }
  }
  return page_change({page});
}

}  // namespace

AddReplyCommand::AddReplyCommand(int page, std::string parent_id, std::string contents_utf8,
                                 std::string author)
    : page_(page),
      parent_id_(std::move(parent_id)),
      contents_(std::move(contents_utf8)),
      author_(std::move(author)) {}

Result<engine::ChangeSet> AddReplyCommand::execute(engine::EditableDocument& doc) {
  if (contents_.empty()) return make_error(ErrorCode::kInvalidArgument, "empty reply");
  engine::AnnotationSpec spec;
  spec.contents = contents_;
  spec.author = author_;
  auto change = add_reply_spec(doc, page_, parent_id_, reply_id_, std::move(spec));
  if (!change) return change;
  executed_ = true;
  return change;
}

Result<engine::ChangeSet> AddReplyCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto removed = doc.remove_annotation(page_, reply_id_); !removed)
    return std::unexpected(removed.error());
  return page_change({page_});
}

SetReviewStateCommand::SetReviewStateCommand(int page, std::string parent_id,
                                             engine::ReviewState state, std::string author)
    : page_(page), parent_id_(std::move(parent_id)), state_(state), author_(std::move(author)) {}

Result<engine::ChangeSet> SetReviewStateCommand::execute(engine::EditableDocument& doc) {
  engine::AnnotationSpec spec;
  spec.state = std::string(engine::review_state_name(state_));
  spec.state_model = std::string(engine::kStateModelReview);
  spec.contents = author_.empty() ? spec.state : spec.state + " set by " + author_;  // Acrobat 문구
  spec.author = author_;
  auto change = add_reply_spec(doc, page_, parent_id_, reply_id_, std::move(spec));
  if (!change) return change;
  executed_ = true;
  return change;
}

Result<engine::ChangeSet> SetReviewStateCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto removed = doc.remove_annotation(page_, reply_id_); !removed)
    return std::unexpected(removed.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- Color

SetAnnotationColorCommand::SetAnnotationColorCommand(int page, std::string id, engine::Color color)
    : page_(page), annotation_id_(std::move(id)), color_(color) {}

Result<engine::ChangeSet> SetAnnotationColorCommand::execute(engine::EditableDocument& doc) {
  auto before = doc.snapshot_annotation(page_, annotation_id_);
  if (!before) return std::unexpected(before.error());
  before_ = std::move(*before);
  annotation_id_ = before_.id;
  if (auto set = doc.set_annotation_color(page_, annotation_id_, color_); !set)
    return std::unexpected(set.error());
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetAnnotationColorCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  // 이전 색으로 (모양은 PDFium 이 다시 그린다)
  if (auto set = doc.set_annotation_color(page_, annotation_id_, before_.color); !set)
    return std::unexpected(set.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- Contents

SetAnnotationContentsCommand::SetAnnotationContentsCommand(int page, std::string id,
                                                           std::string contents_utf8)
    : page_(page), annotation_id_(std::move(id)), contents_(std::move(contents_utf8)) {}

Result<engine::ChangeSet> SetAnnotationContentsCommand::execute(engine::EditableDocument& doc) {
  auto before = doc.snapshot_annotation(page_, annotation_id_);
  if (!before) return std::unexpected(before.error());
  before_ = before->contents;
  annotation_id_ = before->id;
  if (auto set = doc.set_annotation_contents(page_, annotation_id_, contents_); !set)
    return std::unexpected(set.error());
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetAnnotationContentsCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto set = doc.set_annotation_contents(page_, annotation_id_, before_); !set)
    return std::unexpected(set.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- Border width

SetAnnotationBorderWidthCommand::SetAnnotationBorderWidthCommand(int page, std::string id,
                                                                 double width)
    : page_(page), annotation_id_(std::move(id)), width_(width) {}

Result<engine::ChangeSet> SetAnnotationBorderWidthCommand::execute(engine::EditableDocument& doc) {
  if (!(width_ > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "border width must be positive");
  auto before = doc.snapshot_annotation(page_, annotation_id_);
  if (!before) return std::unexpected(before.error());
  if (!engine::has_border_width(before->kind))
    return make_error(ErrorCode::kInvalidArgument, "annotation has no border width");
  // 재실행에서는 첫 실행의 스냅샷(원래 값)을 유지한다 — 재생성 뒤의 스냅샷은 이미 새 폭이다
  if (!executed_) before_ = *before;
  annotation_id_ = before_.id;
  if (before->has_bs) {
    // /BS /W 가 /Border 를 덮으므로 /BS 없이 같은 주석을 다시 만든다 (삭제 취소와 같은 경로·같은
    // 한계)
    engine::AnnotationSnapshot after = *before;
    after.border_width = static_cast<float>(width_);
    after.has_border = true;
    after.has_bs = false;
    if (auto removed = doc.remove_annotation(page_, annotation_id_); !removed)
      return std::unexpected(removed.error());
    if (auto restored = doc.restore_annotation(page_, after); !restored) {
      (void)doc.restore_annotation(
          page_,
          before_);  // 보상: 지운 주석을 원래 스냅샷으로 되살린다 (실패해도 오류는 원인 그대로)
      return std::unexpected(restored.error());
    }
    recreated_ = true;
  } else {
    if (auto set = doc.set_annotation_border_width(page_, annotation_id_, width_); !set)
      return std::unexpected(set.error());
  }
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetAnnotationBorderWidthCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (recreated_) {
    // 원래 /BS 는 되살릴 수 없다: 스냅샷(/Border 값 또는 없음)으로 다시 만든다
    if (auto removed = doc.remove_annotation(page_, annotation_id_); !removed)
      return std::unexpected(removed.error());
    if (auto restored = doc.restore_annotation(page_, before_); !restored) {
      engine::AnnotationSnapshot current = before_;  // 보상: 실행 뒤 상태(새 폭)로라도 되살린다
      current.border_width = static_cast<float>(width_);
      current.has_border = true;
      current.has_bs = false;
      (void)doc.restore_annotation(page_, current);
      return std::unexpected(restored.error());
    }
    return page_change({page_});
  }
  const double previous = before_.has_border ? before_.border_width : 1.0;  // PDF 기본 폭
  if (auto set = doc.set_annotation_border_width(page_, annotation_id_, previous); !set)
    return std::unexpected(set.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- Opacity

SetAnnotationOpacityCommand::SetAnnotationOpacityCommand(int page, std::string id,
                                                         std::uint8_t alpha)
    : page_(page), annotation_id_(std::move(id)), alpha_(alpha) {}

Result<engine::ChangeSet> SetAnnotationOpacityCommand::execute(engine::EditableDocument& doc) {
  auto before = doc.snapshot_annotation(page_, annotation_id_);
  if (!before) return std::unexpected(before.error());
  if (!before->has_color) return make_error(ErrorCode::kInvalidArgument, "annotation has no color");
  if (!executed_) before_ = *before;
  annotation_id_ = before_.id;
  engine::Color color = before_.color;
  color.a = alpha_;
  if (auto set = doc.set_annotation_color(page_, annotation_id_, color); !set)
    return std::unexpected(set.error());
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetAnnotationOpacityCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto set = doc.set_annotation_color(page_, annotation_id_, before_.color); !set)
    return std::unexpected(set.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- 서식 (#319)

SetAnnotationStyleCommand::SetAnnotationStyleCommand(int page, std::string id,
                                                     std::optional<engine::Color> color,
                                                     std::optional<std::uint8_t> alpha,
                                                     std::optional<double> border_width)
    : page_(page),
      annotation_id_(std::move(id)),
      color_(color),
      alpha_(alpha),
      width_(border_width) {
  if (color_ && alpha_) color_->a = *alpha_;
}

SetAnnotationStyleCommand::~SetAnnotationStyleCommand() = default;

Result<engine::ChangeSet> SetAnnotationStyleCommand::execute(engine::EditableDocument& doc) {
  if (!color_ && !alpha_ && !width_)
    return make_error(ErrorCode::kInvalidArgument, "nothing to apply");
  std::string id = annotation_id_;
  if (width_) {
    if (!width_command_)
      width_command_ = std::make_unique<SetAnnotationBorderWidthCommand>(page_, id, *width_);
    if (auto done = width_command_->execute(doc); !done) return std::unexpected(done.error());
    id = width_command_->annotation_id();
  }
  if (color_) {
    if (!color_command_)
      color_command_ = std::make_unique<SetAnnotationColorCommand>(page_, id, *color_);
    if (auto done = color_command_->execute(doc); !done) {
      if (width_command_) (void)width_command_->undo(doc);  // 보상: 한 단계로 보이도록
      return std::unexpected(done.error());
    }
  } else if (alpha_) {
    if (!opacity_command_)
      opacity_command_ = std::make_unique<SetAnnotationOpacityCommand>(page_, id, *alpha_);
    if (auto done = opacity_command_->execute(doc); !done) {
      if (width_command_) (void)width_command_->undo(doc);
      return std::unexpected(done.error());
    }
  }
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetAnnotationStyleCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (color_command_) {
    if (auto done = color_command_->undo(doc); !done) return std::unexpected(done.error());
  }
  if (opacity_command_) {
    if (auto done = opacity_command_->undo(doc); !done) return std::unexpected(done.error());
  }
  if (width_command_) {
    if (auto done = width_command_->undo(doc); !done) return std::unexpected(done.error());
  }
  return page_change({page_});
}

// ---------------------------------------------------------------- 이동 (#217)

MoveAnnotationCommand::MoveAnnotationCommand(int page, std::string id, Point delta, bool keyboard)
    : page_(page), annotation_id_(std::move(id)), delta_(delta), keyboard_(keyboard) {}

Result<engine::ChangeSet> MoveAnnotationCommand::execute(engine::EditableDocument& doc) {
  auto moved = doc.move_annotation(page_, annotation_id_, delta_);
  if (!moved) return std::unexpected(moved.error());
  annotation_id_ = std::move(*moved);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> MoveAnnotationCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  auto moved = doc.move_annotation(page_, annotation_id_, {-delta_.x, -delta_.y});
  if (!moved) return std::unexpected(moved.error());
  return page_change({page_});
}

bool MoveAnnotationCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const MoveAnnotationCommand*>(&next);
  if (other == nullptr || !keyboard_ || !other->keyboard_ || other->page_ != page_ ||
      other->annotation_id_ != annotation_id_)
    return false;
  delta_.x += other->delta_.x;
  delta_.y += other->delta_.y;
  return true;
}

}  // namespace onpdf::edit

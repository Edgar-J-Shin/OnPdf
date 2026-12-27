#include "onpdf/edit/annotation_commands.h"

#include "onpdf/edit/freetext_appearance.h"
#include "onpdf/edit/line_appearance.h"
#include "onpdf/edit/stamp_appearance.h"

#include <algorithm>
#include <cmath>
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

// 선 (#391): 점·스타일·색·굵기로 상자(쪽 포인트)와 상자 로컬 본문을 만든다
struct LineGeometry {
  Rect rect;
  std::string appearance;
};

LineGeometry line_geometry(const std::vector<Point>& points, const engine::LineStyle& style,
                           engine::Color color, double width) {
  LineGeometry out;
  out.rect = line_rect(points, width, style);
  out.appearance = build_line_appearance({points, out.rect, style, color, width});
  return out;
}

// 이전 상태 + 변경 → 엔진에 넘길 완전한 LineUpdate (rect·appearance 포함)
engine::LineUpdate compose_line_update(const engine::LineState& base,
                                       const engine::LineUpdate& partial) {
  engine::LineUpdate full = partial;
  const std::vector<Point>& points = partial.points ? *partial.points : base.info.points;
  const engine::LineStyle style =
      partial.style ? *partial.style : static_cast<const engine::LineStyle&>(base.info);
  const engine::Color color = partial.color.value_or(base.color);
  // 다른 프로그램 선의 /BS /W 0·/Border [0 0 0] 은 폭 0 으로 읽힌다 — 빌더는 0 을 1 로 그리고
  // 엔진 set_line 은 양수만 받으므로, 둘이 어긋나지 않게 여기서 1 로 정규화해 명시한다(리뷰 W2:
  // 안 하면 그 선은 옮길 수 없고 서식 변경의 취소도 거절돼 이력이 비워진다)
  double width = partial.border_width.value_or(base.border_width);
  if (!(width > 0.0)) {
    width = 1.0;
    full.border_width = 1.0;
  }
  auto geometry = line_geometry(points, style, color, width);
  full.rect = geometry.rect;
  full.appearance = std::move(geometry.appearance);
  return full;
}

// 이전 상태 전체를 되돌리는 LineUpdate
engine::LineUpdate revert_line_update(const engine::LineState& base) {
  engine::LineUpdate revert;
  revert.points = base.info.points;
  revert.style = static_cast<const engine::LineStyle&>(base.info);
  revert.color = base.color;
  revert.border_width = base.border_width;
  return compose_line_update(base, revert);
}

// 텍스트 상자 AP 본문 (#390): 상자 크기(쪽 포인트)·스타일·글로 글리프 외곽선 본문을 만든다
Result<std::string> freetext_body(const FontFace* face, const engine::FreeTextStyle& style,
                                  const Rect& rect_pt, std::string_view text) {
  if (face == nullptr)
    return make_error(ErrorCode::kInvalidArgument, "text box needs a font face");
  return build_freetext_appearance(style, rect_pt.w, rect_pt.h, text, *face);
}

// 도장 (#392): 회전 전 크기·각도로 경계 상자를 center 가운데에 놓는다
Rect stamp_rect_around(Point center, double base_w, double base_h, double angle) {
  const auto [w, h] = stamp_bounds(base_w, base_h, angle);
  return Rect{center.x - w / 2.0, center.y - h / 2.0, w, h};
}

Point rect_center(const Rect& r) { return Point{r.x + r.w / 2.0, r.y + r.h / 2.0}; }

// 텍스트 도장 AP 본문 — 엔진 set_stamp 와 같은 규칙으로 이전 상태에 변경을 입힌 뒤 만든다: rect 가
// 오면 회전 전 크기를 비례해 바꾼다(엔진이 아는 base 와 어긋나지 않게 같은 식)
Result<std::string> stamp_body(const FontFace* face, const engine::StampState& before,
                               const engine::StampUpdate& update) {
  if (before.info.kind != engine::StampKind::kText) return std::string{};  // 이미지는 엔진 소스로
  if (face == nullptr) return make_error(ErrorCode::kInvalidArgument, "stamp needs a font face");
  engine::StampTextStyle style = before.info.text.value_or(engine::StampTextStyle{});
  if (update.color) {
    style.color = *update.color;
    style.color.a = 255;
  }
  const double angle = update.angle.value_or(before.info.angle);
  const std::uint8_t opacity = update.opacity.value_or(before.info.opacity);
  double bw = before.info.base_width, bh = before.info.base_height;
  if (update.rect) {
    const auto [ew, eh] = stamp_bounds(bw, bh, angle);
    if (ew > 0.0) {
      const double k = update.rect->w / ew;
      bw *= k;
      bh *= k;
    }
  }
  return build_text_stamp_appearance(style, bw, bh, angle, opacity, *face);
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
    case engine::AnnotationKind::kFreeText:
      return "add_freetext";
    case engine::AnnotationKind::kLine:
      return "add_line";
    case engine::AnnotationKind::kPolyLine:
      return "add_polyline";
    case engine::AnnotationKind::kStamp:
      return "add_stamp";
    default:
      return "add_annotation";
  }
}

// ---------------------------------------------------------------- Add

AddAnnotationsCommand::AddAnnotationsCommand(
    std::vector<std::pair<int, engine::AnnotationSpec>> items,
    std::shared_ptr<const FontFace> face)
    : items_(std::move(items)),
      face_(std::move(face)),
      id_(items_.empty() ? "add_annotation" : add_command_id(items_.front().second.kind)) {}

Result<engine::ChangeSet> AddAnnotationsCommand::execute(engine::EditableDocument& doc) {
  if (items_.empty()) return make_error(ErrorCode::kInvalidArgument, "no annotations to add");
  std::vector<int> pages;
  for (std::size_t i = 0; i < items_.size(); ++i) {
    auto& [page, spec] = items_[i];
    if (spec.kind == engine::AnnotationKind::kFreeText && spec.appearance.empty()) {
      // 첫 실행: AP 본문을 여기서(워커) 만든다. 다시 실행은 같은 본문
      if (!spec.freetext || spec.rect.empty())
        return make_error(ErrorCode::kInvalidArgument, "text box needs style and rect");
      auto body = freetext_body(face_.get(), *spec.freetext, spec.rect, spec.contents);
      if (!body) {
        for (std::size_t k = 0; k < i; ++k)
          (void)doc.remove_annotation(items_[k].first, items_[k].second.id);
        return std::unexpected(body.error());
      }
      spec.appearance = std::move(*body);
    }
    if (engine::is_line_kind(spec.kind) && spec.appearance.empty()) {
      // 선 (#391): 상자와 본문을 점·스타일에서 만든다 (다시 실행은 같은 본문)
      if (spec.line_points.size() < 2) {
        for (std::size_t k = 0; k < i; ++k)
          (void)doc.remove_annotation(items_[k].first, items_[k].second.id);
        return make_error(ErrorCode::kInvalidArgument, "line needs two points");
      }
      // value_or({}) 는 libc++(Xcode 26.6)가 템플릿 인자를 추론하지 못한다 — 타입을 적는다
      auto geometry = line_geometry(spec.line_points, spec.line_style.value_or(engine::LineStyle{}),
                                    spec.color, spec.border_width);
      spec.rect = geometry.rect;
      spec.appearance = std::move(geometry.appearance);
    }
    if (spec.kind == engine::AnnotationKind::kStamp && !spec.stamp_prepared) {
      // 도장 (#392): 회전 전 크기(0 이면 rect 크기)·각도로 경계 상자를 rect 가운데에 다시 잡고, 텍스트
      // 도장은 본문을 만든다. 다시 실행은 같은 rect·본문
      const auto fail = [&](Error error) -> Result<engine::ChangeSet> {
        for (std::size_t k = 0; k < i; ++k)
          (void)doc.remove_annotation(items_[k].first, items_[k].second.id);
        return std::unexpected(std::move(error));
      };
      if (spec.rect.empty()) return fail(Error{ErrorCode::kInvalidArgument, "stamp needs rect"});
      spec.stamp_angle = normalize_stamp_angle(spec.stamp_angle);  // 마크·엔진 표가 같은 값 (리뷰 W3)
      if (!(spec.stamp_base_width > 0.0) || !(spec.stamp_base_height > 0.0)) {
        spec.stamp_base_width = spec.rect.w;
        spec.stamp_base_height = spec.rect.h;
      }
      spec.rect = stamp_rect_around(rect_center(spec.rect), spec.stamp_base_width,
                                    spec.stamp_base_height, spec.stamp_angle);
      if (spec.stamp_text) {
        if (!face_) return fail(Error{ErrorCode::kInvalidArgument, "stamp needs a font face"});
        auto body = build_text_stamp_appearance(*spec.stamp_text, spec.stamp_base_width,
                                                spec.stamp_base_height, spec.stamp_angle,
                                                spec.color.a, *face_);
        if (!body) return fail(body.error());
        spec.appearance = std::move(*body);
      } else if (!spec.stamp_image) {
        return fail(Error{ErrorCode::kInvalidArgument, "stamp needs text or an image"});
      }
      spec.stamp_prepared = true;
    }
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
  // 선 (#391): 복원은 운반체 + 우리 AP 라 스냅샷을 뜨기 전에 현재 기하(쪽 포인트)로 본문을 만든다
  // (다른 프로그램 선도 같다 — 지시선이 있는 선은 모양을 잃지만 삭제 취소는 가능해야 한다)
  std::optional<LineGeometry> line;
  if (auto state = doc.line_info(page_, annotation_id_); state && state->info.points.size() >= 2) {
    line = line_geometry(state->info.points, static_cast<const engine::LineStyle&>(state->info),
                         state->color, state->border_width);
  }
  // 도장 (#392): 다른 프로그램 것·소스 없는 이미지 도장은 스냅샷으로 되살릴 수 없다 → 상태 토큰.
  // 다시 실행(두 번째 execute)도 새 토큰을 뜬다(그 사이 문서가 달라졌다)
  if (auto stamp = doc.stamp_info(page_, annotation_id_)) {
    const bool snapshot_ok =
        stamp->info.ours &&
        (stamp->info.kind == engine::StampKind::kText || stamp->info.has_source);
    if (!snapshot_ok) {
      auto token = doc.remove_annotation_keeping_state(page_, annotation_id_);
      if (!token) return std::unexpected(token.error());
      if (state_) doc.drop_document_state(*state_);
      state_ = *token;
      token_path_ = true;
      executed_ = true;
      return page_change({page_});
    }
  }
  // 스냅샷 경로 (리뷰 W1): 앞선 실행이 토큰 경로였다면(다시 실행 때 소스 판정이 바뀜) 그 토큰을 놓고
  // 취소가 스냅샷으로 가게 한다 — 옛 토큰으로 문서 전체를 되돌리면 안 된다
  if (state_) {
    doc.drop_document_state(*state_);
    state_.reset();
  }
  token_path_ = false;
  auto snap = doc.snapshot_annotation(page_, annotation_id_);
  if (!snap) return std::unexpected(snap.error());
  snapshot_ = std::move(*snap);
  if (line && snapshot_.line) {
    snapshot_.appearance = std::move(line->appearance);
    snapshot_.line_rect = line->rect;
  }
  annotation_id_ = snapshot_.id;  // "#n" 이었다면 이제 NM
  if (auto removed = doc.remove_annotation(page_, annotation_id_); !removed)
    return std::unexpected(removed.error());
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> RemoveAnnotationCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (token_path_) {  // 도장 토큰 (#392): 문서 전체를 지우기 전 바이트로
    if (!state_) return make_error(ErrorCode::kInvalidState, "state token released");
    if (auto restored = doc.restore_document_state(*state_); !restored)
      return std::unexpected(restored.error());
    return page_change({page_});
  }
  if (auto restored = doc.restore_annotation(page_, snapshot_); !restored)
    return std::unexpected(restored.error());
  return page_change({page_});
}

void RemoveAnnotationCommand::discard(engine::EditableDocument& doc) noexcept {
  if (state_) doc.drop_document_state(*state_);
  state_.reset();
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
                                                         std::uint8_t alpha,
                                                         std::shared_ptr<const FontFace> face)
    : page_(page), annotation_id_(std::move(id)), alpha_(alpha), face_(std::move(face)) {}

SetAnnotationOpacityCommand::~SetAnnotationOpacityCommand() = default;

Result<engine::ChangeSet> SetAnnotationOpacityCommand::execute(engine::EditableDocument& doc) {
  // 도장 (#392): 색 setter 는 도장에 kUnsupported 라 SetStampCommand 하나로 (첫 실행에서 판정)
  if (!executed_ && !stamp_command_ && doc.stamp_info(page_, annotation_id_)) {
    engine::StampUpdate update;
    update.opacity = alpha_;
    stamp_command_ =
        std::make_unique<SetStampCommand>(page_, annotation_id_, std::move(update), face_);
  }
  if (stamp_command_) {
    if (auto done = stamp_command_->execute(doc); !done) return std::unexpected(done.error());
    annotation_id_ = stamp_command_->annotation_id();
    executed_ = true;
    return page_change({page_});
  }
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
  if (stamp_command_) {
    if (auto done = stamp_command_->undo(doc); !done) return std::unexpected(done.error());
    return page_change({page_});
  }
  if (auto set = doc.set_annotation_color(page_, annotation_id_, before_.color); !set)
    return std::unexpected(set.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- 서식 (#319)

SetAnnotationStyleCommand::SetAnnotationStyleCommand(int page, std::string id,
                                                     std::optional<engine::Color> color,
                                                     std::optional<std::uint8_t> alpha,
                                                     std::optional<double> border_width,
                                                     std::shared_ptr<const FontFace> face)
    : page_(page),
      annotation_id_(std::move(id)),
      color_(color),
      alpha_(alpha),
      width_(border_width),
      face_(std::move(face)) {
  if (color_ && alpha_) color_->a = *alpha_;
}

SetAnnotationStyleCommand::~SetAnnotationStyleCommand() = default;

Result<engine::ChangeSet> SetAnnotationStyleCommand::execute(engine::EditableDocument& doc) {
  if (!color_ && !alpha_ && !width_)
    return make_error(ErrorCode::kInvalidArgument, "nothing to apply");
  // 도장 (#392): 색은 텍스트 도장만, 두께는 뜻이 없어 무시 — SetStampCommand 하나로
  if (!executed_ && !stamp_command_ && !line_command_) {
    if (auto state = doc.stamp_info(page_, annotation_id_)) {
      engine::StampUpdate update;
      if (state->info.kind == engine::StampKind::kText && color_) {
        update.color = *color_;
        update.color->a = 255;
      }
      if (alpha_) {
        update.opacity = *alpha_;
      } else if (color_) {
        update.opacity = color_->a;
      }
      if (!update.color && !update.opacity)
        return make_error(ErrorCode::kInvalidArgument, "nothing to apply to a stamp");
      stamp_command_ =
          std::make_unique<SetStampCommand>(page_, annotation_id_, std::move(update), face_);
    }
  }
  if (stamp_command_) {
    if (auto done = stamp_command_->execute(doc); !done) return std::unexpected(done.error());
    annotation_id_ = stamp_command_->annotation_id();
    executed_ = true;
    return page_change({page_});
  }
  // 선 (#391): 색·굵기 setter 는 선에 kUnsupported 라 SetLineCommand 하나로 (첫 실행에서 판정)
  if (!executed_ && !line_command_) {
    if (auto state = doc.line_info(page_, annotation_id_)) {
      engine::LineUpdate update;
      if (color_) {
        update.color = *color_;
      } else if (alpha_) {
        update.color = state->color;
        update.color->a = *alpha_;
      }
      update.border_width = width_;
      line_command_ = std::make_unique<SetLineCommand>(page_, annotation_id_, std::move(update));
    }
  }
  if (line_command_) {
    if (auto done = line_command_->execute(doc); !done) return std::unexpected(done.error());
    annotation_id_ = line_command_->annotation_id();
    executed_ = true;
    return page_change({page_});
  }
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
  if (stamp_command_) {
    if (auto done = stamp_command_->undo(doc); !done) return std::unexpected(done.error());
    return page_change({page_});
  }
  if (line_command_) {
    if (auto done = line_command_->undo(doc); !done) return std::unexpected(done.error());
    return page_change({page_});
  }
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

// ---------------------------------------------------------------- 텍스트 상자 (#390)

SetFreeTextCommand::SetFreeTextCommand(int page, std::string id, engine::FreeTextUpdate update,
                                       std::shared_ptr<const FontFace> face)
    : page_(page),
      annotation_id_(std::move(id)),
      update_(std::move(update)),
      face_(std::move(face)) {}

Result<engine::ChangeSet> SetFreeTextCommand::execute(engine::EditableDocument& doc) {
  if (!update_.text && !update_.style && !update_.rect)
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  if (!executed_) {
    auto before = doc.freetext_info(page_, annotation_id_);
    if (!before) return std::unexpected(before.error());
    before_ = std::move(*before);
  }
  const engine::FreeTextStyle style = update_.style ? *update_.style : before_.info;
  const std::string& text = update_.text ? *update_.text : before_.text;
  const Rect rect = update_.rect ? *update_.rect : before_.rect;
  auto body = freetext_body(face_.get(), style, rect, text);
  if (!body) return std::unexpected(body.error());
  engine::FreeTextUpdate update = update_;
  update.appearance = std::move(*body);
  auto nm = doc.set_freetext(page_, annotation_id_, update);
  if (!nm) return std::unexpected(nm.error());
  annotation_id_ = std::move(*nm);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetFreeTextCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  auto body = freetext_body(face_.get(), before_.info, before_.rect, before_.text);
  if (!body) return std::unexpected(body.error());
  engine::FreeTextUpdate revert;
  revert.text = before_.text;
  revert.style = before_.info;
  if (update_.rect) revert.rect = before_.rect;
  revert.appearance = std::move(*body);
  if (auto done = doc.set_freetext(page_, annotation_id_, revert); !done)
    return std::unexpected(done.error());
  return page_change({page_});
}

bool SetFreeTextCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const SetFreeTextCommand*>(&next);
  if (other == nullptr || other->page_ != page_ || other->annotation_id_ != annotation_id_)
    return false;
  // 같은 종류의 변경끼리만 (글은 글, 스타일은 스타일) — 섞이면 이력 한 줄의 뜻이 흐려진다
  const bool same_shape = other->update_.text.has_value() == update_.text.has_value() &&
                          other->update_.style.has_value() == update_.style.has_value() &&
                          other->update_.rect.has_value() == update_.rect.has_value();
  if (!same_shape || update_.rect) return false;
  if (other->update_.text) update_.text = other->update_.text;
  if (other->update_.style) update_.style = other->update_.style;
  return true;
}

ResizeAnnotationCommand::ResizeAnnotationCommand(int page, std::string id, Rect rect,
                                                 std::shared_ptr<const FontFace> face)
    : page_(page), annotation_id_(std::move(id)), rect_(rect), face_(std::move(face)) {}

Result<engine::ChangeSet> ResizeAnnotationCommand::execute(engine::EditableDocument& doc) {
  if (rect_.empty()) return make_error(ErrorCode::kInvalidArgument, "empty rect");
  // 도장 (#392): /Rect 만 (비율은 엔진이 검사). "#index" 도장은 첫 실행에서 NM 이 붙는다
  if (auto stamp = doc.stamp_info(page_, annotation_id_)) {
    if (!executed_) before_ = stamp->rect;
    engine::StampUpdate update;
    update.rect = rect_;
    auto nm = doc.set_stamp(page_, annotation_id_, update);
    if (!nm) return std::unexpected(nm.error());
    annotation_id_ = std::move(*nm);
    stamp_ = true;
    executed_ = true;
    return page_change({page_});
  }
  auto state = doc.freetext_info(page_, annotation_id_);
  if (!state) return std::unexpected(state.error());  // 텍스트 상자가 아니면 엔진이 거절한다
  if (!executed_) before_ = state->rect;
  auto body = freetext_body(face_.get(), state->info, rect_, state->text);
  if (!body) return std::unexpected(body.error());
  engine::FreeTextUpdate update;
  update.rect = rect_;
  update.appearance = std::move(*body);
  auto nm = doc.set_freetext(page_, annotation_id_, update);
  if (!nm) return std::unexpected(nm.error());
  annotation_id_ = std::move(*nm);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> ResizeAnnotationCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (stamp_) {
    engine::StampUpdate update;
    update.rect = before_;
    if (auto done = doc.set_stamp(page_, annotation_id_, update); !done)
      return std::unexpected(done.error());
    return page_change({page_});
  }
  auto state = doc.freetext_info(page_, annotation_id_);
  if (!state) return std::unexpected(state.error());
  auto body = freetext_body(face_.get(), state->info, before_, state->text);
  if (!body) return std::unexpected(body.error());
  engine::FreeTextUpdate update;
  update.rect = before_;
  update.appearance = std::move(*body);
  if (auto done = doc.set_freetext(page_, annotation_id_, update); !done)
    return std::unexpected(done.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- 이동 (#217)

MoveAnnotationCommand::MoveAnnotationCommand(int page, std::string id, Point delta, bool keyboard,
                                             std::shared_ptr<const FontFace> face)
    : page_(page),
      annotation_id_(std::move(id)),
      delta_(delta),
      keyboard_(keyboard),
      face_(std::move(face)) {}

namespace {

// 텍스트 상자(#390)는 /Rect 를 옮기면 AP 를 다시 만들어야 한다 — 말풍선 상자는 엔진이 kUnsupported
// 로 거절하므로 본문을 만들지 않는다. 텍스트 상자가 아니거나(조회 실패) 찾을 수 없으면 빈 본문 —
// 그런 오류는 move_annotation 이 제대로 알린다
Result<std::string> move_appearance(engine::EditableDocument& doc, int page,
                                    std::string_view id, const FontFace* face) {
  auto state = doc.freetext_info(page, id);
  if (!state || state->info.has_callout) return std::string{};
  return freetext_body(face, state->info, state->rect, state->text);
}

}  // namespace

namespace {

// 선 (#391): 엔진의 move_annotation 은 선을 거절한다 — 점 전체를 Δ 옮긴 set_line 으로. 선이 아니면
// nullopt (일반 경로). 지시선이 있는 선은 set_line 이 kUnsupported 로 알린다
std::optional<Result<std::string>> move_line(engine::EditableDocument& doc, int page,
                                             std::string_view id, Point delta) {
  auto state = doc.line_info(page, id);
  if (!state) return std::nullopt;
  if (state->info.points.size() < 2) return std::nullopt;
  engine::LineUpdate update;
  update.points = state->info.points;
  for (Point& p : *update.points) {
    p.x += delta.x;
    p.y += delta.y;
  }
  return doc.set_line(page, id, compose_line_update(*state, update));
}

}  // namespace

Result<engine::ChangeSet> MoveAnnotationCommand::execute(engine::EditableDocument& doc) {
  if (auto line = move_line(doc, page_, annotation_id_, delta_)) {
    if (!*line) return std::unexpected(line->error());
    annotation_id_ = std::move(**line);
    executed_ = true;
    return page_change({page_});
  }
  auto body = move_appearance(doc, page_, annotation_id_, face_.get());
  if (!body) return std::unexpected(body.error());
  auto moved = doc.move_annotation(page_, annotation_id_, delta_, *body);
  if (!moved) return std::unexpected(moved.error());
  annotation_id_ = std::move(*moved);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> MoveAnnotationCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  const Point back{-delta_.x, -delta_.y};
  if (auto line = move_line(doc, page_, annotation_id_, back)) {
    if (!*line) return std::unexpected(line->error());
    return page_change({page_});
  }
  auto body = move_appearance(doc, page_, annotation_id_, face_.get());
  if (!body) return std::unexpected(body.error());
  auto moved = doc.move_annotation(page_, annotation_id_, back, *body);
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

// ---------------------------------------------------------------- 펜 획 (#395)

SetInkStrokesCommand::SetInkStrokesCommand(int page, std::string id,
                                           std::vector<std::vector<Point>> strokes)
    : page_(page), annotation_id_(std::move(id)), strokes_(std::move(strokes)) {}

Result<engine::ChangeSet> SetInkStrokesCommand::execute(engine::EditableDocument& doc) {
  if (!before_) {  // 첫 실행: 이전 획을 기억한다 (다시 실행은 같은 값)
    const auto list = doc.annotations(page_);  // 임시가 아니라 변수에 — 포인터가 식 뒤에도 산다
    if (!list) return std::unexpected(list.error());
    const auto it = std::find_if(list->begin(), list->end(), [&](const engine::AnnotationInfo& a) {
      return a.id == annotation_id_;
    });
    if (it == list->end()) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (it->kind != engine::AnnotationKind::kInk)
      return make_error(ErrorCode::kUnsupported, "set_ink_strokes");
    before_ = it->ink;
  }
  auto nm = doc.set_ink_strokes(page_, annotation_id_, strokes_);
  if (!nm) return std::unexpected(nm.error());
  annotation_id_ = std::move(*nm);  // "#index" 였으면 부여된 NM
  return page_change({page_});
}

Result<engine::ChangeSet> SetInkStrokesCommand::undo(engine::EditableDocument& doc) {
  if (!before_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  auto nm = doc.set_ink_strokes(page_, annotation_id_, *before_);
  if (!nm) return std::unexpected(nm.error());
  return page_change({page_});
}

// ---------------------------------------------------------------- 선·화살표 (#391)

SetLineCommand::SetLineCommand(int page, std::string id, engine::LineUpdate update)
    : page_(page), annotation_id_(std::move(id)), update_(std::move(update)) {}

bool SetLineCommand::endpoints_only() const noexcept {
  return update_.points && !update_.style && !update_.color && !update_.border_width;
}

std::string_view SetLineCommand::id() const noexcept {
  return endpoints_only() ? "set_line_endpoints" : "set_line_style";
}

Result<engine::ChangeSet> SetLineCommand::execute(engine::EditableDocument& doc) {
  if (!update_.points && !update_.style && !update_.color && !update_.border_width)
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  if (update_.points && update_.points->size() < 2)
    return make_error(ErrorCode::kInvalidArgument, "line needs two points");
  if (update_.border_width && !(*update_.border_width > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "border width must be positive");
  if (!executed_) {
    auto before = doc.line_info(page_, annotation_id_);
    if (!before) return std::unexpected(before.error());
    if (update_.points && before->info.points.size() != update_.points->size())
      return make_error(ErrorCode::kInvalidArgument, "point count differs");
    before_ = std::move(*before);
  }
  auto nm = doc.set_line(page_, annotation_id_, compose_line_update(before_, update_));
  if (!nm) return std::unexpected(nm.error());
  annotation_id_ = std::move(*nm);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetLineCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto done = doc.set_line(page_, annotation_id_, revert_line_update(before_)); !done)
    return std::unexpected(done.error());
  return page_change({page_});
}

bool SetLineCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const SetLineCommand*>(&next);
  if (other == nullptr || other->page_ != page_ || other->annotation_id_ != annotation_id_)
    return false;
  // 끝점 끌기 연타만 한 단계로 (스타일 변경은 이력에 따로 남긴다)
  if (!endpoints_only() || !other->endpoints_only()) return false;
  if (other->update_.points->size() != update_.points->size()) return false;
  update_.points = other->update_.points;
  return true;
}

// ---------------------------------------------------------------- 도장 (#392)

SetStampCommand::SetStampCommand(int page, std::string id, engine::StampUpdate update,
                                 std::shared_ptr<const FontFace> face)
    : page_(page),
      annotation_id_(std::move(id)),
      update_(std::move(update)),
      face_(std::move(face)) {}

bool SetStampCommand::angle_only() const noexcept {
  return update_.angle && !update_.opacity && !update_.color && !update_.rect;
}

std::string_view SetStampCommand::id() const noexcept {
  return angle_only() ? "rotate_stamp" : "set_stamp_style";
}

Result<engine::ChangeSet> SetStampCommand::execute(engine::EditableDocument& doc) {
  if (!update_.angle && !update_.opacity && !update_.color && !update_.rect)
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  if (update_.angle) update_.angle = normalize_stamp_angle(*update_.angle);  // (리뷰 W3)
  if (!executed_) {
    auto before = doc.stamp_info(page_, annotation_id_);
    if (!before) return std::unexpected(before.error());
    before_ = std::move(*before);
  }
  engine::StampUpdate update = update_;
  if (update.color) update.color->a = 255;  // 불투명도는 opacity 로만
  // 각도만 바뀌면 엔진이 가운데를 지키는 새 경계(stamp_rotated_size)를 스스로 잡는다
  const bool restyle = update_.angle || update_.opacity || update_.color;
  if (restyle) {
    auto body = stamp_body(face_.get(), before_, update_);
    if (!body) return std::unexpected(body.error());
    update.appearance = std::move(*body);
  }
  auto nm = doc.set_stamp(page_, annotation_id_, update);
  if (!nm) return std::unexpected(nm.error());
  annotation_id_ = std::move(*nm);  // "#index" 였으면 부여된 NM
  executed_ = true;
  return page_change({page_});
}

Result<engine::ChangeSet> SetStampCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  engine::StampUpdate revert;
  revert.rect = before_.rect;
  if (update_.angle) revert.angle = before_.info.angle;
  if (update_.opacity) revert.opacity = before_.info.opacity;
  if (update_.color && before_.info.text) {
    revert.color = before_.info.text->color;
    revert.color->a = 255;
  }
  if (update_.angle || update_.opacity || update_.color) {
    engine::StampUpdate restyle;  // 이전 값 그대로 — rect 는 빼서 base 를 비례 조정하지 않게
    restyle.angle = revert.angle;
    restyle.opacity = revert.opacity;
    restyle.color = revert.color;
    auto body = stamp_body(face_.get(), before_, restyle);
    if (!body) return std::unexpected(body.error());
    revert.appearance = std::move(*body);
  }
  if (auto done = doc.set_stamp(page_, annotation_id_, revert); !done)
    return std::unexpected(done.error());
  return page_change({page_});
}

bool SetStampCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const SetStampCommand*>(&next);
  if (other == nullptr || other->page_ != page_ || other->annotation_id_ != annotation_id_)
    return false;
  // 회전 연타는 회전끼리, 스타일은 스타일끼리 (크기 변경은 ResizeAnnotationCommand 몫)
  if (update_.rect || other->update_.rect) return false;
  if (angle_only() != other->angle_only()) return false;
  if (other->update_.angle) update_.angle = other->update_.angle;
  if (other->update_.opacity) update_.opacity = other->update_.opacity;
  if (other->update_.color) update_.color = other->update_.color;
  return true;
}

}  // namespace onpdf::edit

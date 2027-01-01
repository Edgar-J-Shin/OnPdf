#include "onpdf/edit/text_line_commands.h"

#include "onpdf/core/engine/text_object.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/line_runs.h"
#include "onpdf/edit/paragraph_layout.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <map>

namespace onpdf::edit {
namespace {

Result<engine::ChangeSet> page_change(int page) {
  engine::ChangeSet change;
  change.pages = {page};
  return change;
}

constexpr std::string_view kBoxPrefix = "onpdf-box-";

struct LineGeometry {
  Point origin;  // 상자 왼쪽 위 (쪽 포인트)
  double bottom =
      0.0;  // 상자 아래 (기준선 근사: 대체 글꼴 경로가 크기를 바꿀 때 origin.y = bottom − ascent)
  double size = 0.0;
  engine::Color color;
  std::string text;
  std::optional<Point> baseline;  // 기준선 시작 (알면 bottom 근사 대신 쓴다, #331)
};

// 대체 글꼴 스펙: 새 크기·색, 기준선 근사 유지
Result<engine::TextObjectsSpec> fallback_spec(int page, const LineGeometry& geometry,
                                              const std::string& utf8, double size,
                                              engine::Color color,
                                              const std::shared_ptr<const FontFace>& face,
                                              const std::string& box) {
  TextBoxSpec spec;
  spec.page = page;
  spec.size = size > 0.0 ? size : 12.0;
  const double ascent = face->shape("", spec.size).ascent;
  spec.origin = geometry.baseline ? Point{geometry.baseline->x, geometry.baseline->y - ascent}
                                  : Point{geometry.origin.x, geometry.bottom - ascent};
  spec.color = color;
  spec.utf8 = utf8;
  spec.face = face;
  return build_text_objects_spec(spec, box, {});
}

// 줄(또는 OnPdf 상자)의 자리·크기·색·원문
Result<LineGeometry> geometry_of(engine::EditableDocument& doc, int page,
                                 std::string_view line_id) {
  LineGeometry out;
  if (line_id.starts_with(kBoxPrefix)) {
    auto objects = doc.text_objects(page);
    if (!objects) return std::unexpected(objects.error());
    bool found = false;
    for (const auto& o : *objects) {
      if (o.box != line_id) continue;
      if (!found) {
        out.origin = {o.bbox.x, o.bbox.y};
        out.bottom = o.bbox.bottom();
        out.size = o.font_size;
        out.baseline = o.baseline_origin;
        out.color = o.color;
        out.text = o.box_text.empty() ? o.text : o.box_text;
        found = true;
      } else if (o.box_text.empty()) {
        out.text += "\n" + o.text;
      }
    }
    if (!found)
      return make_error(ErrorCode::kInvalidArgument, "text box not found: " + std::string(line_id));
    return out;
  }
  auto lines = doc.text_lines(page);
  if (!lines) return std::unexpected(lines.error());
  for (const auto& l : *lines) {
    if (l.id != line_id) continue;
    out.origin = {l.bbox.x, l.bbox.y};
    out.bottom = l.bbox.bottom();
    out.size = l.font_size;
    if (!l.runs.empty()) out.baseline = l.runs.front().baseline_origin;
    out.color = l.color;
    out.text = l.text;
    return out;
  }
  return make_error(ErrorCode::kInvalidArgument, "line not found: " + std::string(line_id));
}

}  // namespace

ReplaceTextLineCommand::ReplaceTextLineCommand(int page, std::string line_id,
                                               std::optional<std::string> utf8,
                                               std::optional<double> size,
                                               std::optional<engine::Color> color,
                                               std::shared_ptr<const FontFace> fallback_face)
    : page_(page),
      line_id_(std::move(line_id)),
      utf8_(std::move(utf8)),
      size_(size),
      color_(color),
      face_(std::move(fallback_face)),
      onpdf_box_(line_id_.starts_with(kBoxPrefix)) {
  if (color_) color_->a = 255;
}

ReplaceTextLineCommand::ReplaceTextLineCommand(
    int page, std::string line_id, std::optional<std::string> utf8, std::optional<double> size,
    std::optional<engine::Color> color, std::shared_ptr<const FontFace> fallback_face,
    std::vector<std::shared_ptr<const FontFace>> run_faces)
    : ReplaceTextLineCommand(page, std::move(line_id), std::move(utf8), size, color,
                             std::move(fallback_face)) {
  run_faces_ = std::move(run_faces);
}

std::string ReplaceTextLineCommand::fallback_family() const {
  if (new_face_) return new_face_->family_name();
  if (fallback_runs_.empty()) return face_ ? face_->family_name() : std::string();
  std::vector<std::string> names;
  for (const int run : fallback_runs_) {
    const auto& face = run >= 0 && run < static_cast<int>(run_faces_.size()) &&
                               run_faces_[static_cast<std::size_t>(run)] != nullptr
                           ? run_faces_[static_cast<std::size_t>(run)]
                           : face_;
    if (face == nullptr) continue;
    std::string name = face->family_name();
    if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
  }
  std::string out;
  for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
  return out;
}

// 구간 수정 (#239): 구간마다 원본 글꼴이 못 그리면 그 구간의 대체 글꼴 스펙을 만든다
Result<engine::LineReplacement> ReplaceTextLineCommand::run_replacement(
    engine::EditableDocument& doc, std::string_view target,
    const std::vector<engine::TextRunInfo>& runs) {
  engine::LineReplacement replacement;
  replacement.size = size_;
  replacement.color = color_;
  replacement.force_fallback = new_face_ != nullptr;
  const std::vector<MappedRun> mapped = utf8_ ? map_line_runs(runs, *utf8_) : unchanged_runs(runs);
  if (mapped.empty()) return make_error(ErrorCode::kInvalidArgument, "empty text");
  const double base = runs.front().font_size;
  const double ratio = size_ && base > 0.0 ? *size_ / base : 1.0;
  std::string full;
  for (std::size_t k = 0; k < mapped.size(); ++k) {
    const MappedRun& m = mapped[k];
    if (k > 0 && m.gap_is_space) full += ' ';
    full += m.utf8;
    engine::RunReplacement run;
    run.source = m.source;
    run.utf8 = m.utf8;
    run.gap_before = m.gap_before;
    run.gap_is_space = m.gap_is_space;
    run.letter_spacing = runs[static_cast<std::size_t>(m.source)].letter_spacing;  // (#242)
    auto covers =
        new_face_ ? Result<bool>(false) : doc.run_font_covers(page_, target, m.source, m.utf8);
    if (!covers) return std::unexpected(covers.error());
    if (!*covers) {
      const auto& src = runs[static_cast<std::size_t>(m.source)];
      std::shared_ptr<const FontFace> face =
          new_face_ ? new_face_
          : m.source < static_cast<int>(run_faces_.size()) &&
                  run_faces_[static_cast<std::size_t>(m.source)] != nullptr
              ? run_faces_[static_cast<std::size_t>(m.source)]
              : face_;
      if (face == nullptr)
        return make_error(ErrorCode::kUnsupported, "original font cannot draw the text");
      TextBoxSpec spec;
      spec.page = page_;
      spec.size = src.font_size > 0.0 ? src.font_size * ratio : 12.0;
      spec.origin = {src.baseline_origin.x,
                     src.baseline_origin.y - face->shape("", spec.size).ascent};
      spec.color = src.color;  // 알파는 원래 구간 것
      if (color_) {
        spec.color.r = color_->r;
        spec.color.g = color_->g;
        spec.color.b = color_->b;
      }
      spec.utf8 = m.utf8;
      spec.face = face;
      auto built = build_text_objects_spec(spec, engine::make_text_box_id(), {});
      if (!built) return std::unexpected(built.error());
      run.fallback = std::move(*built);
    }
    replacement.runs.push_back(std::move(run));
  }
  replacement.utf8 = full;
  run_count_ = static_cast<int>(mapped.size());
  return replacement;
}

Result<engine::ChangeSet> ReplaceTextLineCommand::execute(engine::EditableDocument& doc) {
  if (!utf8_ && !size_ && !color_ && !new_face_)
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  if (utf8_ && utf8_->empty()) return make_error(ErrorCode::kInvalidArgument, "empty text");
  if (size_ && !(*size_ > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "font size must be positive");
  // 다시 실행: 같은 줄 id 로 재수술 (복원된 바이트에서 id 가 같다). OnPdf 상자 경로는 상자 id 가
  // 그대로다
  const std::string_view target =
      (executed_ && onpdf_box_) ? std::string_view(box_) : std::string_view(line_id_);
  auto geometry = geometry_of(doc, page_, target);
  if (!geometry) return std::unexpected(geometry.error());
  if (!executed_) {
    previous_utf8_ = geometry->text;
    previous_size_ = geometry->size;
    previous_color_ = geometry->color;
  }
  // 서식 구간 (#239): 구간이 둘 이상이고 앱이 구간 글꼴을 넘겼으면 구간 수정
  if (!run_faces_.empty()) {
    auto runs = doc.line_runs(page_, target);
    if (!runs) return std::unexpected(runs.error());
    if (runs->size() > 1) {
      if (runs->size() != run_faces_.size())
        return make_error(ErrorCode::kInvalidState, "runs changed");
      auto replacement = run_replacement(doc, target, *runs);
      if (!replacement) return std::unexpected(replacement.error());
      if (before_ != 0) {
        doc.drop_document_state(before_);
        before_ = 0;
      }
      auto result = doc.replace_text_line(page_, target, *replacement);
      if (!result) return std::unexpected(result.error());
      before_ = result->before;
      used_fallback_ = result->used_fallback;
      missing_text_ = result->missing_text;
      fallback_runs_ = result->fallback_runs;
      box_ = result->box;
      ids_ = result->ids;
      executed_ = true;
      return page_change(page_);
    }
  }
  run_count_ = 1;
  const std::string text = utf8_ ? *utf8_ : geometry->text;
  const double size = size_ ? *size_ : geometry->size;
  const engine::Color color = color_ ? *color_ : geometry->color;
  engine::LineReplacement replacement;
  replacement.utf8 = text;
  replacement.size = size_;
  replacement.color = color_;
  replacement.force_fallback = new_face_ != nullptr;
  auto covers = new_face_ ? Result<bool>(false) : doc.line_font_covers(page_, target, text);
  if (!covers) return std::unexpected(covers.error());
  if (!*covers) {
    const auto& face = new_face_ ? new_face_ : face_;
    if (face == nullptr)
      return make_error(ErrorCode::kUnsupported, "original font cannot draw the text");
    auto built = fallback_spec(page_, *geometry, text, size, color, face,
                               onpdf_box_ ? std::string(target) : engine::make_text_box_id());
    if (!built) return std::unexpected(built.error());
    replacement.fallback = std::move(*built);
  }
  if (before_ != 0) {
    doc.drop_document_state(before_);
    before_ = 0;
  }
  auto result = doc.replace_text_line(page_, target, replacement);
  if (!result) return std::unexpected(result.error());
  before_ = result->before;
  used_fallback_ = result->used_fallback;
  missing_text_ = result->missing_text;
  box_ = result->box;
  ids_ = result->ids;
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> ReplaceTextLineCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (before_ != 0) {
    if (auto restored = doc.restore_document_state(before_); !restored)
      return std::unexpected(restored.error());
    return page_change(page_);
  }
  // OnPdf 상자: 수술이 없었다 → 이전 글·크기·색으로 다시 교체 (원본 글꼴 유지)
  engine::LineReplacement replacement;
  replacement.utf8 = previous_utf8_;
  // previous_size_ 는 TextObjectInfo::font_size 라 0 이 아니다. 0 이면 크기는 현재 값을 둔다 (리뷰
  // W1)
  replacement.size = previous_size_ > 0.0 ? std::optional<double>(previous_size_) : std::nullopt;
  replacement.color = previous_color_;
  if (auto geometry = geometry_of(doc, page_, box_); geometry && face_ != nullptr) {
    if (auto built = fallback_spec(page_, *geometry, previous_utf8_, previous_size_,
                                   previous_color_, face_, box_)) {
      replacement.fallback = std::move(*built);
    }
  }
  auto result = doc.replace_text_line(page_, box_, replacement);
  if (!result) return std::unexpected(result.error());
  return page_change(page_);
}

bool ReplaceTextLineCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const ReplaceTextLineCommand*>(&next);
  if (other == nullptr || utf8_ || other->utf8_ || !executed_ || !other->executed_)
    return false;  // 서식만
  if (other->page_ != page_ || box_.empty() || other->line_id_ != box_)
    return false;  // 이 명령이 만든 상자를 잇는 것만
  if (other->size_) size_ = other->size_;
  if (other->color_) color_ = other->color_;
  if (other->new_face_) new_face_ = other->new_face_;
  box_ = other->box_;
  ids_ = other->ids_;
  used_fallback_ = other->used_fallback_;
  missing_text_ = other->missing_text_;
  run_faces_ = other->run_faces_;  // 구간 안내는 마지막 실행 기준 (#239)
  fallback_runs_ = other->fallback_runs_;
  run_count_ = other->run_count_;
  // before_(첫 수술 전 토큰)는 그대로 — 취소는 첫 상태로. other 의 토큰은 호출자(UndoStack 이
  // 돌려준 뒤 discard)가 해제한다
  return true;
}

void ReplaceTextLineCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

ReplaceParagraphCommand::ReplaceParagraphCommand(
    int page, std::string paragraph_id, std::optional<std::string> utf8, std::optional<double> size,
    std::optional<engine::Color> color, std::shared_ptr<const FontFace> fallback_face,
    std::vector<std::shared_ptr<const FontFace>> run_faces, bool allow_overlap, bool push_below,
    TextRestyle restyle)
    : page_(page),
      id_(std::move(paragraph_id)),
      utf8_(std::move(utf8)),
      size_(size),
      color_(color),
      face_(std::move(fallback_face)),
      run_faces_(std::move(run_faces)),
      allow_overlap_(allow_overlap),
      push_below_(push_below) {
  restyle_ = std::move(restyle);
  if (color_) color_->a = 255;
}

std::string ReplaceParagraphCommand::fallback_family() const {
  if (restyle_.face) return restyle_.face->family_name();
  std::vector<std::string> names;
  for (const int run : fallback_runs_) {
    const auto& face = run >= 0 && run < static_cast<int>(run_faces_.size()) &&
                               run_faces_[static_cast<std::size_t>(run)] != nullptr
                           ? run_faces_[static_cast<std::size_t>(run)]
                           : face_;
    if (face == nullptr) continue;
    std::string name = face->family_name();
    if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
  }
  std::string out;
  for (const auto& name : names) out += (out.empty() ? "" : ", ") + name;
  return out;
}

Result<engine::ChangeSet> ReplaceParagraphCommand::execute(engine::EditableDocument& doc) {
  if (!utf8_ && !size_ && !color_ && restyle_.empty())
    return make_error(ErrorCode::kInvalidArgument, "nothing to change");
  if (utf8_ && utf8_->empty()) return make_error(ErrorCode::kInvalidArgument, "empty text");
  if (size_ && !(*size_ > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "font size must be positive");
  // 다시 실행: 문단 id 는 복원된 바이트에서 같고, 상자(재수정)는 상자 id 그대로
  const std::string target = id_;
  auto info = doc.text_paragraph(page_, target);
  if (!info) return std::unexpected(info.error());
  const auto& runs = info->runs;
  if (runs.empty()) return make_error(ErrorCode::kInvalidState, "paragraph has no runs");
  // 1. 글 대응 → 구간별 글 (간격 토큰은 앞 조각 끝의 공백 글자로 — 줄이 다시 나뉘므로 위치 간격은
  // 의미가 없다)
  const std::vector<ParagraphStyleRun> styled = style_paragraph_text(runs, utf8_);  // (#342)
  if (styled.empty()) return make_error(ErrorCode::kInvalidArgument, "empty text");
  const double base = runs.front().font_size;
  const double ratio = size_ && base > 0.0 ? *size_ / base : 1.0;
  // 2. 구간마다 원본 글꼴/대체 글꼴과 글자 폭 표
  std::map<int, std::u32string> text_of;
  for (const auto& r : styled) {
    for (const char32_t c : r.text)
      if (c != U'\n') text_of[r.source] += c;
  }
  std::map<int, bool> original;
  std::map<int, std::map<char32_t, double>> advance_of;
  for (const auto& [source, chars] : text_of) {
    const auto& run = runs[static_cast<std::size_t>(source)];
    const std::string utf8 = encode_utf8(chars);
    auto covers =
        restyle_.face ? Result<bool>(false) : doc.run_font_covers(page_, target, source, utf8);
    if (!covers) return std::unexpected(covers.error());
    std::u32string unique;
    for (const char32_t c : chars)
      if (unique.find(c) == std::u32string::npos) unique += c;
    const double spacing = run.letter_spacing * ratio;
    auto& table = advance_of[source];
    if (*covers) {
      auto widths = doc.measure_run_glyphs(page_, target, source, encode_utf8(unique));
      if (!widths) return std::unexpected(widths.error());
      if (widths->size() != unique.size())
        return make_error(ErrorCode::kInvalidState, "glyph width count mismatch");
      for (std::size_t i = 0; i < unique.size(); ++i)
        table[unique[i]] = (*widths)[i] * ratio + spacing;
    } else {
      const auto& face = restyle_.face ? restyle_.face
                         : source < static_cast<int>(run_faces_.size()) &&
                                 run_faces_[static_cast<std::size_t>(source)] != nullptr
                             ? run_faces_[static_cast<std::size_t>(source)]
                             : face_;
      if (face == nullptr)
        return make_error(ErrorCode::kUnsupported, "original font cannot draw the text");
      if (!face->missing(utf8).empty())
        return make_error(ErrorCode::kInvalidArgument, "fallback font cannot draw the text");
      for (const char32_t c : unique)
        table[c] =
            face->shape(encode_utf8(std::u32string(1, c)), run.font_size * ratio).width + spacing;
    }
    original[source] = *covers;
  }
  // 3. 줄바꿈·배치
  const engine::ParagraphAlign align = restyle_.align.value_or(info->alignment);
  const bool indented =
      align == engine::ParagraphAlign::kLeft || align == engine::ParagraphAlign::kJustified;
  const LaidParagraph laid = layout_paragraph(
      styled,
      [&](int source, char32_t c) {
        const auto& table = advance_of[source];
        const auto it = table.find(c);
        return it == table.end() ? 0.0 : it->second;
      },
      [&](int source) { return runs[static_cast<std::size_t>(source)].font_size * ratio; },
      info->width, indented ? info->first_indent : 0.0, align);
  if (laid.pieces.empty()) return make_error(ErrorCode::kInvalidArgument, "empty text");
  engine::ParagraphReplacement replacement;
  replacement.line_count = laid.lines;
  replacement.line_tc = laid.line_tc;
  replacement.size = size_;
  replacement.color = color_;
  replacement.align = restyle_.align;
  replacement.allow_overlap = allow_overlap_;
  replacement.push_below = push_below_;
  replacement.text = utf8_ ? *utf8_ : info->text;
  std::map<int, std::vector<std::size_t>> fallback_pieces;
  for (const LaidPiece& p : laid.pieces) {
    engine::ParagraphPiece piece;
    piece.line = p.line;
    piece.source = p.source;
    piece.utf8 = p.utf8;
    piece.x = p.x;
    piece.forced_break = p.forced_break;
    if (!original[p.source]) {
      piece.fallback_line = static_cast<int>(fallback_pieces[p.source].size());
      fallback_pieces[p.source].push_back(replacement.pieces.size());
    }
    replacement.pieces.push_back(std::move(piece));
  }
  // 대체 구간은 조각마다 한 줄인 스펙 하나 (서브셋 글꼴 하나를 함께 쓴다)
  for (const auto& [source, indices] : fallback_pieces) {
    const auto& run = runs[static_cast<std::size_t>(source)];
    const auto& face = restyle_.face ? restyle_.face
                       : source < static_cast<int>(run_faces_.size()) &&
                               run_faces_[static_cast<std::size_t>(source)] != nullptr
                           ? run_faces_[static_cast<std::size_t>(source)]
                           : face_;
    TextBoxSpec spec;
    spec.page = page_;
    spec.size = run.font_size * ratio;
    spec.color = run.color;
    if (color_) {
      spec.color.r = color_->r;
      spec.color.g = color_->g;
      spec.color.b = color_->b;
    }
    spec.face = face;
    for (std::size_t i = 0; i < indices.size(); ++i) {
      if (i > 0) spec.utf8 += '\n';
      spec.utf8 += replacement.pieces[indices[i]].utf8;
    }
    auto built = build_text_objects_spec(spec, engine::make_text_box_id(), {});
    if (!built) return std::unexpected(built.error());
    if (built->lines.size() != indices.size())
      return make_error(ErrorCode::kInvalidState, "fallback spec line count mismatch");
    replacement.fallback_specs[source] = std::move(*built);
  }
  if (before_ != 0) {
    doc.drop_document_state(before_);
    before_ = 0;
  }
  auto result = doc.replace_paragraph(page_, target, replacement);
  if (!result) return std::unexpected(result.error());
  before_ = result->before;
  used_fallback_ = result->used_fallback;
  missing_text_ = result->missing_text;
  fallback_runs_ = result->fallback_runs;
  box_ = result->box;
  line_count_ = laid.lines;
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> ReplaceParagraphCommand::undo(engine::EditableDocument& doc) {
  if (!executed_ || before_ == 0)
    return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return page_change(page_);
}

bool ReplaceParagraphCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const ReplaceParagraphCommand*>(&next);
  if (other == nullptr || utf8_ || other->utf8_ || !executed_ || !other->executed_) return false;
  if (other->page_ != page_ || box_.empty() || other->id_ != box_) return false;
  if (other->size_) size_ = other->size_;
  if (other->color_) color_ = other->color_;
  if (other->restyle_.face) restyle_.face = other->restyle_.face;
  if (other->restyle_.align) restyle_.align = other->restyle_.align;
  // 다시 실행은 첫 명령의 수술 전 상태에서 합친 값으로 한 번에 — 뒤 명령이 겹침을 허락했거나 아래
  // 내용을 내렸으면 같이 (#252)
  allow_overlap_ = allow_overlap_ || other->allow_overlap_;
  push_below_ = push_below_ || other->push_below_;
  box_ = other->box_;
  used_fallback_ = other->used_fallback_;
  missing_text_ = other->missing_text_;
  fallback_runs_ = other->fallback_runs_;
  run_faces_ = other->run_faces_;
  line_count_ = other->line_count_;
  return true;
}

void ReplaceParagraphCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

Result<engine::ChangeSet> MoveOriginalTextCommand::execute(engine::EditableDocument& doc) {
  auto before = doc.move_original_text(page_, text_id_, delta_);
  if (!before) return std::unexpected(before.error());
  discard(doc);  // 다시 실행: 앞선 토큰은 더 쓰지 않는다
  before_ = *before;
  return page_change(page_);
}

Result<engine::ChangeSet> MoveOriginalTextCommand::undo(engine::EditableDocument& doc) {
  if (before_ == 0) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return page_change(page_);
}

void MoveOriginalTextCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

bool MoveOriginalTextCommand::merge_with(const Command& next) {
  const auto* other = dynamic_cast<const MoveOriginalTextCommand*>(&next);
  if (other == nullptr || !keyboard_ || !other->keyboard_ || other->page_ != page_ ||
      other->text_id_ != text_id_)
    return false;
  delta_.x += other->delta_.x;
  delta_.y += other->delta_.y;
  return true;  // 토큰은 첫 이동 전 것을 남긴다 (other 의 것은 호출자가 discard)
}

RemoveTextLineCommand::RemoveTextLineCommand(int page, std::string line_id)
    : page_(page), line_id_(std::move(line_id)) {}

Result<engine::ChangeSet> RemoveTextLineCommand::execute(engine::EditableDocument& doc) {
  if (before_ != 0) {
    doc.drop_document_state(before_);
    before_ = 0;
  }
  auto result = doc.remove_text_line(page_, line_id_);
  if (!result) return std::unexpected(result.error());
  before_ = result->before;
  executed_ = true;
  return page_change(page_);
}

Result<engine::ChangeSet> RemoveTextLineCommand::undo(engine::EditableDocument& doc) {
  if (!executed_ || before_ == 0)
    return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return page_change(page_);
}

void RemoveTextLineCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

}  // namespace onpdf::edit

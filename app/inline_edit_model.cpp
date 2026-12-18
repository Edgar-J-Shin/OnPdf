#include "inline_edit_model.h"

#include "onpdf/edit/paragraph_layout.h"
#include "onpdf/edit/text_layout.h"

#include <algorithm>

namespace onpdf::app {

namespace {
constexpr char32_t kFirstAscii = U' ';
constexpr char32_t kLastAscii = U'~';
}  // namespace

InlineEditModel InlineEditModel::single(double baseline) {
  InlineEditModel model;
  model.mode_ = Mode::kSingle;
  model.first_baseline_ = baseline;
  return model;
}

InlineEditModel InlineEditModel::paragraph(
    const engine::TextParagraphInfo& info, onpdf::Rect target,
    std::vector<std::shared_ptr<const edit::FontFace>> run_faces,
    std::shared_ptr<const edit::FontFace> default_face) {
  InlineEditModel model;
  model.mode_ = Mode::kParagraph;
  model.runs_ = info.runs;
  model.width_ = info.width > 0.0 ? info.width : target.w;
  model.align_ = info.alignment;
  const bool indented = model.align_ == engine::ParagraphAlign::kLeft ||
                        model.align_ == engine::ParagraphAlign::kJustified;
  model.indent_ = indented ? info.first_indent : 0.0;
  const double size = info.font_size > 0.0
                          ? info.font_size
                          : (info.runs.empty() ? 12.0 : info.runs.front().font_size);
  model.leading_ = info.leading > 0.0 ? info.leading : size * 1.2;
  // 첫 기준선: 첫 구간 기준선 (모르면 글자 크기의 0.8)
  const double baseline = info.runs.empty() ? 0.0 : info.runs.front().baseline_origin.y - target.y;
  model.first_baseline_ = baseline > 0.0 && baseline < target.h + size ? baseline : size * 0.8;
  model.run_faces_ = std::move(run_faces);
  model.default_face_ = std::move(default_face);
  return model;
}

InlineEditModel InlineEditModel::box(std::shared_ptr<const edit::FontFace> face, double size,
                                     double line_spacing, double width,
                                     engine::ParagraphAlign align) {
  InlineEditModel model;
  model.mode_ = Mode::kBox;
  model.default_face_ = std::move(face);
  model.size_ = size > 0.0 ? size : 12.0;
  model.line_spacing_ = line_spacing > 0.0 ? line_spacing : 1.2;
  model.leading_ = model.size_ * model.line_spacing_;
  model.width_ = std::max(0.0, width);
  model.align_ = align;
  model.first_baseline_ = model.size_ * 0.8;
  return model;
}

void InlineEditModel::set_run_faces(std::vector<std::shared_ptr<const edit::FontFace>> faces) {
  run_faces_ = std::move(faces);
}

const edit::FontFace* InlineEditModel::face_for(int source) const {
  if (source >= 0 && source < static_cast<int>(run_faces_.size()) &&
      run_faces_[static_cast<std::size_t>(source)] != nullptr)
    return run_faces_[static_cast<std::size_t>(source)].get();
  return default_face_.get();
}

double InlineEditModel::advance(int source, char32_t c, bool original) const {
  const auto& run = runs_.at(static_cast<std::size_t>(source));
  if (original) {
    if (const auto table = tables_.find(source); table != tables_.end()) {
      if (const auto it = table->second.find(c); it != table->second.end() && it->second)
        return *it->second + run.letter_spacing;
    }
  }
  // 대체 글꼴 폭 (ReplaceParagraphCommand 와 같이 글자 하나씩 모양을 잡는다). 1pt 로 재어 둔다
  const edit::FontFace* face = face_for(source);
  if (face == nullptr) return run.font_size * 0.5 + run.letter_spacing;
  const auto key = std::make_pair(face, c);
  auto it = shaped_.find(key);
  if (it == shaped_.end())
    it =
        shaped_.emplace(key, face->shape(edit::encode_utf8(std::u32string(1, c)), 1.0).width).first;
  return it->second * run.font_size + run.letter_spacing;
}

std::vector<InlineEditModel::Line> InlineEditModel::lay_out(std::u32string_view text) {
  std::vector<Line> one{{0, 0.0, first_baseline_}};
  if (mode_ == Mode::kSingle || text.empty()) return one;
  const std::string utf8 = edit::encode_utf8(text);
  if (mode_ == Mode::kBox) {
    if (default_face_ == nullptr) return one;
    const edit::TextLayout laid =
        edit::layout_text(*default_face_, utf8, size_, {0.0, 0.0}, line_spacing_, width_, align_);
    std::vector<std::string> texts;
    texts.reserve(laid.lines.size());
    for (const auto& line : laid.lines) texts.push_back(line.text);
    const std::vector<int> starts = edit::text_line_starts(text, texts);
    if (starts.empty() || starts.size() != laid.lines.size()) return one;
    std::vector<Line> out;
    for (std::size_t i = 0; i < starts.size(); ++i)
      out.push_back({starts[i], laid.lines[i].baseline_origin.x, laid.lines[i].baseline_origin.y});
    return out;
  }
  // 문단
  if (runs_.empty()) return one;
  const std::vector<edit::ParagraphStyleRun> styled = edit::style_paragraph_text(runs_, utf8);
  if (styled.empty()) return one;
  // 구간마다 원본 글꼴로 그릴 수 있나 — 명령은 구간 글 전체를 묻는다 (run_font_covers). 표에 없는
  // 글자는 원본이 그릴 수 있다고 보고(임시 폭은 대체 글꼴) 물어볼 목록에 넣는다
  std::map<int, bool> original;
  for (const auto& r : styled) {
    if (r.source < 0 || r.source >= static_cast<int>(runs_.size())) return one;
    auto [it, inserted] = original.emplace(r.source, true);
    const auto table = tables_.find(r.source);
    for (const char32_t c : r.text) {
      if (c == U'\n') continue;
      const bool known = table != tables_.end() && table->second.contains(c);
      if (known) {
        if (!table->second.at(c)) it->second = false;
        continue;
      }
      std::u32string& asked = asked_[r.source];
      std::u32string& unknown = unknown_[r.source];
      if (asked.find(c) == std::u32string::npos && unknown.find(c) == std::u32string::npos)
        unknown += c;
    }
  }
  const edit::LaidParagraph laid = edit::layout_paragraph(
      styled, [&](int source, char32_t c) { return advance(source, c, original[source]); },
      [&](int source) { return runs_[static_cast<std::size_t>(source)].font_size; }, width_,
      indent_, align_);
  if (laid.pieces.empty()) return one;
  const std::vector<int> starts = edit::paragraph_line_starts(text, laid);
  if (starts.empty() || static_cast<int>(starts.size()) != laid.lines) return one;
  std::vector<Line> out;
  for (int i = 0; i < laid.lines; ++i) {
    double x = i == 0 ? indent_ : 0.0;
    for (const auto& piece : laid.pieces)
      if (piece.line == i) {
        x += piece.x;
        break;
      }
    out.push_back({starts[static_cast<std::size_t>(i)], x, first_baseline_ + i * leading_});
  }
  return out;
}

void InlineEditModel::merge_tables(const std::vector<GlyphTable>& tables,
                                   const std::vector<std::u32string>& chars) {
  const std::size_t n = std::min(tables.size(), chars.size());
  for (std::size_t source = 0; source < n; ++source) {
    const auto& table = tables[source];
    const auto& asked = chars[source];
    if (table.size() != asked.size()) continue;  // 엔진과 어긋남: 임시 폭 그대로
    auto& known = tables_[static_cast<int>(source)];
    for (std::size_t i = 0; i < asked.size(); ++i) known[asked[i]] = table[i];
  }
}

std::map<int, std::u32string> InlineEditModel::take_unknown() {
  std::map<int, std::u32string> out;
  for (auto& [source, chars] : unknown_) {
    if (chars.empty()) continue;
    asked_[source] += chars;
    out.emplace(source, std::move(chars));
  }
  unknown_.clear();
  return out;
}

std::map<int, std::u32string> InlineEditModel::initial_query() {
  std::map<int, std::u32string> out;
  if (mode_ != Mode::kParagraph) return out;
  for (std::size_t i = 0; i < runs_.size(); ++i) {
    std::u32string chars;
    auto add = [&chars](char32_t c) {
      if (c != U'\n' && chars.find(c) == std::u32string::npos) chars += c;
    };
    // 원래 글: UTF-8 → 코드 포인트
    for (const auto& piece : edit::style_paragraph_text({runs_[i]}, std::nullopt))
      for (const char32_t c : piece.text) add(c);
    for (char32_t c = kFirstAscii; c <= kLastAscii; ++c) add(c);
    asked_[static_cast<int>(i)] += chars;
    out.emplace(static_cast<int>(i), std::move(chars));
  }
  return out;
}

}  // namespace onpdf::app

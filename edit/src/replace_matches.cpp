#include "onpdf/edit/replace_matches.h"

#include "onpdf/edit/line_runs.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_layout.h"
#include "onpdf/edit/text_line_commands.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

namespace onpdf::edit {
namespace {

using Match = std::pair<std::size_t, std::size_t>;
using engine::EditableDocument;
using engine::ParagraphAlign;
using engine::TextLineInfo;
using engine::TextRunInfo;

constexpr std::string_view kBoxPrefix = "onpdf-box-";
constexpr double kFitTolerance = 0.5;  // pt

bool is_space(char32_t c) {
  return c == U' ' || c == U'\t' || c == U'\n' || c == U'\r' || c == U'\u00A0' || c == U'\u3000';
}

// 글자 하나 → 소문자 (라틴·그리스·키릴·전각). 길이가 바뀌는 접기는 하지 않는다
char32_t fold(char32_t c) {
  if (is_space(c)) return U' ';
  if (c >= U'A' && c <= U'Z') return c + 32;
  if (c < 0xC0) return c;
  if (c <= 0xDE) return c == 0xD7 ? c : c + 32;
  if (c >= 0x100 && c <= 0x17F) {
    if (c == 0x130 || c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17F) return c;
    if (c == 0x178) return 0xFF;
    const bool odd_upper = (c >= 0x139 && c <= 0x148) || c >= 0x179;
    return ((c & 1) != 0) == odd_upper ? c + 1 : c;
  }
  if (c >= 0x391 && c <= 0x3A9) return c + 32;
  if (c >= 0x400 && c <= 0x40F) return c + 80;
  if (c >= 0x410 && c <= 0x42F) return c + 32;
  if (c >= 0xFF21 && c <= 0xFF3A) return c + 32;
  return c;
}

bool is_word(char32_t c) {
  return (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') ||
         (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) || (c >= 0xFB00 && c <= 0xFB06);
}

bool holds(const Rect& box, Point p) {
  return p.x >= box.x - 1 && p.x <= box.right() + 1 && p.y >= box.y - 1 && p.y <= box.bottom() + 1;
}
Point middle(const Rect& r) {
  return {r.x + r.w / 2, r.y + r.h / 2};
}
bool close_to(const Rect& a, const Rect& b) {
  return std::abs(a.x - b.x) < 1.0 && std::abs(a.y - b.y) < 1.0;
}

std::string replaced_text(const std::u32string& text, const std::vector<Match>& matches,
                          const std::u32string& with) {
  std::u32string out;
  std::size_t at = 0;
  for (const auto& [start, size] : matches) {
    out.append(text, at, start - at);
    out += with;
    at = start + size;
  }
  out.append(text, at);
  return encode_utf8(out);
}

// 쪽의 OnPdf 텍스트 상자
struct Box {
  std::string id;
  std::string text;
  std::string font_name;
  Rect bbox;
  bool original_font = false;
  bool paragraph = false;
  bool single_line = true;
};
Result<std::vector<Box>> boxes_on(const EditableDocument& doc, int page) {
  auto objects = doc.text_objects(page);
  if (!objects) return std::unexpected(objects.error());
  std::vector<Box> out;
  for (const auto& o : *objects) {
    auto it = std::find_if(out.begin(), out.end(), [&](const Box& b) { return b.id == o.box; });
    if (it == out.end()) {
      Box box{o.box, o.box_text.empty() ? o.text : o.box_text, o.font_name, o.bbox};
      box.original_font = o.original_font;
      box.paragraph = o.paragraph;
      box.single_line = !(o.width > 0.0) && box.text.find('\n') == std::string::npos;
      out.push_back(std::move(box));
      continue;
    }
    const double right = std::max(it->bbox.right(), o.bbox.right());
    const double bottom = std::max(it->bbox.bottom(), o.bbox.bottom());
    it->bbox.x = std::min(it->bbox.x, o.bbox.x);
    it->bbox.y = std::min(it->bbox.y, o.bbox.y);
    it->bbox.w = right - it->bbox.x;
    it->bbox.h = bottom - it->bbox.y;
  }
  return out;
}

struct Substitution {
  std::u32string missing;
  std::string family;
  bool no_glyph = false;
};

// 구간별로 새 글을 원래 글꼴이 그리는지 보고, 못 그리면 대신 쓸 글꼴과 글자를 모은다
Result<Substitution> substitution_of(const EditableDocument& doc, int page, const std::string& id,
                                     const std::vector<TextRunInfo>& runs, const std::string& text,
                                     const std::u32string& added, const FaceProvider& faces) {
  Substitution out;
  for (const MappedRun& m : map_line_runs(runs, text)) {
    auto covers = doc.run_font_covers(page, id, m.source, m.utf8);
    if (!covers) return std::unexpected(covers.error());
    if (*covers) continue;
    const TextRunInfo& run = runs[static_cast<std::size_t>(m.source)];
    const FaceChoice choice = faces(run.font_name, FontStyle{run.weight, run.italic}, text);
    if (choice.face == nullptr || !choice.face->missing(text).empty()) {
      out.no_glyph = true;
      return out;
    }
    if (choice.same_family) continue;
    out.family = choice.face->family_name();
    bool any = false;
    for (const char32_t c : added) {
      if (is_space(c)) continue;
      auto one = doc.run_font_covers(page, id, m.source, encode_utf8(std::u32string(1, c)));
      if (one && *one) continue;
      any = true;
      if (out.missing.find(c) == std::u32string::npos) out.missing += c;
    }
    if (!any) out.missing += out.missing.empty() ? decode_utf8(m.utf8) : std::u32string();
  }
  return out;
}

// 줄을 새 글로 바꿨을 때 늘어나는 폭. 원래 글꼴로 잴 수 없으면 nullopt
std::optional<double> growth_of(const EditableDocument& doc, int page, const std::string& id,
                                const std::vector<TextRunInfo>& runs, const std::string& text) {
  const auto width = [&](int source, const std::string& utf8) -> std::optional<double> {
    if (utf8.empty()) return 0.0;
    auto covers = doc.run_font_covers(page, id, source, utf8);
    if (!covers || !*covers) return std::nullopt;
    auto glyphs = doc.measure_run_glyphs(page, id, source, utf8);
    if (!glyphs) return std::nullopt;
    double sum = 0.0;
    for (const double w : *glyphs) sum += w + runs[static_cast<std::size_t>(source)].letter_spacing;
    return sum;
  };
  double growth = 0.0;
  for (const MappedRun& m : map_line_runs(runs, text)) {
    const auto w = width(m.source, m.utf8);
    if (!w) return std::nullopt;
    growth += *w;
  }
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const auto w = width(static_cast<int>(i), runs[i].text);
    if (!w) return std::nullopt;
    growth -= *w;
  }
  return growth;
}

Result<std::vector<TextRunInfo>> runs_of(const EditableDocument& doc, int page,
                                         const TextLineInfo& line) {
  if (!line.runs.empty()) return line.runs;
  return doc.line_runs(page, line.id);
}

// 줄 편집이 서식을 잃지 않는가
bool keeps_style(const TextLineInfo& line) {
  return line.runs_consistent || !(line.mixed_fonts || line.mixed_colors);
}

class PagePlanner {
 public:
  PagePlanner(const EditableDocument& doc, const ReplaceRequest& request,
              const ReplaceRequest::Page& page, const FaceProvider& faces, ReplacePlan& plan)
      : doc_(doc),
        request_(request),
        page_(page),
        faces_(faces),
        plan_(plan),
        query_(decode_utf8(request.query)),
        with_(decode_utf8(request.replacement)) {}

  Result<void> run() {
    auto lines = doc_.text_lines(page_.page);
    if (!lines) return std::unexpected(lines.error());
    lines_ = std::move(*lines);
    auto boxes = boxes_on(doc_, page_.page);
    if (!boxes) return std::unexpected(boxes.error());
    boxes_ = std::move(*boxes);
    const int before = plan_.match_count() + plan_.skipped_count();
    if (request_.only) {
      if (auto one = run_single(*request_.only); !one) return one;
    } else {
      for (const Box& box : boxes_) {
        const std::u32string text = decode_utf8(box.text);
        if (auto done = plan_box(box, text, matches(text)); !done) return done;
      }
      std::set<std::string> seen;  // 문단 id
      for (const TextLineInfo& line : lines_) {
        if (line.paragraph) {
          if (!seen.insert(line.paragraph->id).second) continue;
          const std::u32string text = decode_utf8(line.paragraph->text);
          if (auto done = plan_paragraph(*line.paragraph, text, matches(text)); !done) return done;
        } else {
          const std::u32string text = decode_utf8(line.text);
          if (auto done = plan_line(line, text, matches(text), true); !done) return done;
        }
      }
    }
    // 검색은 찾았지만 고칠 글로 잇지 못한 것
    const int expected = request_.only ? 1 : static_cast<int>(page_.hits.size());
    const int handled = plan_.match_count() + plan_.skipped_count() - before;
    if (handled < expected) skip(expected - handled, ReplaceSkip::kNotFound, {});
    return {};
  }

 private:
  [[nodiscard]] std::vector<Match> matches(std::u32string_view text) const {
    return find_matches(text, query_, request_.options);
  }
  void skip(int count, ReplaceSkip reason, std::string text) {
    if (count > 0) plan_.skipped.push_back({page_.page, count, reason, std::move(text)});
  }

  // 결과 하나: 그 사각형이 놓인 글을 찾고, 같은 글 안의 앞선 결과 수로 몇 번째 일치인지 안다
  Result<void> run_single(std::size_t hit) {
    if (hit >= page_.hits.size() || page_.hits[hit].empty()) return {};
    const Point at = middle(page_.hits[hit].front());
    const auto earlier_in = [&](const Rect& area) {
      std::size_t n = 0;
      for (std::size_t k = 0; k < hit; ++k)
        if (!page_.hits[k].empty() && page_.hits[k].size() == 1 &&
            holds(area, middle(page_.hits[k].front())))
          ++n;
      return n;
    };
    const auto pick = [](const std::vector<Match>& all, std::size_t n) {
      return n < all.size() ? std::vector<Match>{all[n]} : std::vector<Match>{};
    };
    for (const Box& box : boxes_) {
      if (!holds(box.bbox, at)) continue;
      const std::u32string text = decode_utf8(box.text);
      if (const auto chosen = pick(matches(text), earlier_in(box.bbox)); !chosen.empty())
        return plan_box(box, text, chosen);
    }
    for (const TextLineInfo& line : lines_) {
      if (!holds(line.bbox, at)) continue;
      const std::u32string text = decode_utf8(line.text);
      const auto here = matches(text);
      const std::size_t n = earlier_in(line.bbox);
      if (!line.paragraph) {
        if (const auto chosen = pick(here, n); !chosen.empty())
          return plan_line(line, text, chosen, true);
        continue;
      }
      const std::u32string all = decode_utf8(line.paragraph->text);
      const auto offsets = offsets_of(*line.paragraph, all);
      if (!offsets) {
        if (const auto chosen = pick(here, n); !chosen.empty())
          return plan_line(line, text, chosen, false);
        continue;
      }
      const auto& ids = line.paragraph->line_ids;
      const auto index =
          static_cast<std::size_t>(std::find(ids.begin(), ids.end(), line.id) - ids.begin());
      if (index >= offsets->size()) continue;
      const std::size_t start = (*offsets)[index], end = start + text.size();
      if (page_.hits[hit].size() > 1) {  // 줄을 넘는 일치
        for (const Match& m : matches(all))
          if (m.first >= start && m.first < end && m.first + m.second > end)
            return plan_paragraph(*line.paragraph, all, {m});
        continue;
      }
      if (auto chosen = pick(here, n); !chosen.empty()) {
        chosen.front().first += start;
        return plan_paragraph(*line.paragraph, all, chosen);
      }
    }
    return {};
  }

  [[nodiscard]] const TextLineInfo* line_by_id(const std::string& id) const {
    for (const TextLineInfo& l : lines_)
      if (l.id == id) return &l;
    return nullptr;
  }

  // 문단 글 안에서 줄마다의 시작 자리. 줄 글을 공백으로 이은 글이 아니면 nullopt
  [[nodiscard]] std::optional<std::vector<std::size_t>> offsets_of(
      const engine::TextParagraphInfo& para, const std::u32string& all) const {
    std::vector<std::size_t> out;
    std::size_t at = 0;
    for (const std::string& id : para.line_ids) {
      const TextLineInfo* line = line_by_id(id);
      if (line == nullptr) return std::nullopt;
      const std::u32string text = decode_utf8(line->text);
      if (at < all.size() && is_space(all[at]) && !text.empty() && !is_space(text.front())) ++at;
      if (all.compare(at, text.size(), text) != 0) return std::nullopt;
      out.push_back(at);
      at += text.size();
    }
    return out;
  }

  Result<void> add(ReplaceItem item, const std::vector<TextRunInfo>& runs) {
    if (std::all_of(item.after.begin(), item.after.end(),
                    [](char c) { return c == ' ' || c == '\n'; })) {
      // 글이 모두 없어진다: 줄 삭제로 바꾸지 않고 남긴다
      skip(item.count, ReplaceSkip::kFailed, item.before);
      return {};
    }
    auto sub = substitution_of(doc_, item.page, item.id, runs, item.after, with_, faces_);
    if (!sub || sub->no_glyph) {
      skip(item.count, sub ? ReplaceSkip::kNoGlyph : ReplaceSkip::kFailed, item.before);
      return {};
    }
    item.substituted = encode_utf8(sub->missing);
    item.substitute_family = sub->family;
    plan_.items.push_back(std::move(item));
    return {};
  }

  Result<void> plan_box(const Box& box, const std::u32string& text,
                        const std::vector<Match>& chosen) {
    if (chosen.empty()) return {};
    ReplaceItem item{ReplaceItem::Kind::kBox,
                     page_.page,
                     box.id,
                     box.text,
                     replaced_text(text, chosen, with_),
                     box.bbox};
    item.count = static_cast<int>(chosen.size());
    item.check_room = box.single_line && !box.paragraph;
    if (box.paragraph) item.kind = ReplaceItem::Kind::kParagraph;
    if (!box.original_font && !box.paragraph) {  // 번들·시스템 글꼴로 쓴 상자
      const FaceChoice choice = faces_(box.font_name, style_from_name(box.font_name), item.after);
      if (choice.face == nullptr || !choice.face->missing(item.after).empty()) {
        skip(item.count, ReplaceSkip::kNoGlyph, item.before);
        return {};
      }
      plan_.items.push_back(std::move(item));
      return {};
    }
    auto runs = doc_.line_runs(page_.page, box.id);
    if (box.paragraph) {
      auto info = doc_.text_paragraph(page_.page, box.id);
      if (info) runs = info->runs;
    }
    if (!runs || runs->empty()) {
      skip(item.count, ReplaceSkip::kFailed, item.before);
      return {};
    }
    return add(std::move(item), *runs);
  }

  Result<void> plan_line(const TextLineInfo& line, const std::u32string& text,
                         const std::vector<Match>& chosen, bool check_room) {
    if (chosen.empty()) return {};
    const int count = static_cast<int>(chosen.size());
    if (!line.editable || !keeps_style(line)) {
      skip(count, line.editable ? ReplaceSkip::kMixedStyle : ReplaceSkip::kNotEditable, line.text);
      return {};
    }
    auto runs = runs_of(doc_, page_.page, line);
    if (!runs || runs->empty()) {
      skip(count, ReplaceSkip::kFailed, line.text);
      return {};
    }
    ReplaceItem item{ReplaceItem::Kind::kLine,           page_.page, line.id, line.text,
                     replaced_text(text, chosen, with_), line.bbox};
    item.count = count;
    item.check_room = check_room;
    return add(std::move(item), *runs);
  }

  Result<void> plan_paragraph(const engine::TextParagraphInfo& para, const std::u32string& all,
                              const std::vector<Match>& chosen) {
    if (chosen.empty()) return {};
    const auto offsets = offsets_of(para, all);
    // 일치를 줄로 나눈다
    std::map<std::size_t, std::vector<Match>> by_line;
    bool crosses = !offsets;
    if (offsets) {
      for (const Match& m : chosen) {
        const auto it = std::upper_bound(offsets->begin(), offsets->end(), m.first);
        const auto k = static_cast<std::size_t>(it - offsets->begin()) - 1;
        const std::size_t size = decode_utf8(line_by_id(para.line_ids[k])->text).size();
        if (m.first + m.second > (*offsets)[k] + size) crosses = true;
        by_line[k].emplace_back(m.first - (*offsets)[k], m.second);
      }
    }
    if (!crosses && std::all_of(by_line.begin(), by_line.end(), [&](const auto& entry) {
          return fits_line(para, entry.first, entry.second);
        })) {
      for (const auto& [k, here] : by_line) {
        const TextLineInfo& line = *line_by_id(para.line_ids[k]);
        if (auto done = plan_line(line, decode_utf8(line.text), here, false); !done) return done;
      }
      return {};
    }
    const int count = static_cast<int>(chosen.size());
    for (const std::string& id : para.line_ids) {
      const TextLineInfo* line = line_by_id(id);
      if (line != nullptr && !line->editable) {
        skip(count, ReplaceSkip::kNotEditable, para.text);
        return {};
      }
    }
    ReplaceItem item{ReplaceItem::Kind::kParagraph,     page_.page, para.id, para.text,
                     replaced_text(all, chosen, with_), para.bbox};
    item.count = count;
    return add(std::move(item), para.runs);
  }

  // 그 줄만 고쳐도 문단 모양이 남는가
  [[nodiscard]] bool fits_line(const engine::TextParagraphInfo& para, std::size_t k,
                               const std::vector<Match>& here) const {
    const TextLineInfo& line = *line_by_id(para.line_ids[k]);
    if (!line.editable || !keeps_style(line) || !line.upright) return false;
    auto runs = runs_of(doc_, page_.page, line);
    if (!runs || runs->empty()) return false;
    const auto growth = growth_of(doc_, page_.page, line.id, *runs,
                                  replaced_text(decode_utf8(line.text), here, with_));
    if (!growth) return false;
    const bool last = k + 1 == para.line_ids.size();
    switch (para.alignment) {
      case ParagraphAlign::kCenter:
      case ParagraphAlign::kRight:
        return std::abs(*growth) <= kFitTolerance;
      case ParagraphAlign::kJustified:
        if (!last) return std::abs(*growth) <= std::max(kFitTolerance, 0.01 * line.bbox.w);
        break;
      case ParagraphAlign::kLeft:
        break;
    }
    return line.bbox.right() + *growth <= para.bbox.right() + kFitTolerance;
  }

  const EditableDocument& doc_;
  const ReplaceRequest& request_;
  const ReplaceRequest::Page& page_;
  const FaceProvider& faces_;
  ReplacePlan& plan_;
  std::u32string query_;
  std::u32string with_;
  std::vector<TextLineInfo> lines_;
  std::vector<Box> boxes_;
};

// 앞선 바꾸기로 객체 순서가 밀려 줄 id 가 달라졌을 수 있다 → 글과 자리로 다시 찾는다
std::optional<std::string> locate(const EditableDocument& doc, const ReplaceItem& item) {
  if (item.id.starts_with(kBoxPrefix) || item.kind == ReplaceItem::Kind::kBox) return item.id;
  auto lines = doc.text_lines(item.page);
  if (!lines) return std::nullopt;
  std::optional<std::string> moved;
  for (const TextLineInfo& l : *lines) {
    const bool para = item.kind == ReplaceItem::Kind::kParagraph;
    if (para && !l.paragraph) continue;
    const std::string& id = para ? l.paragraph->id : l.id;
    const std::string& text = para ? l.paragraph->text : l.text;
    const Rect& box = para ? l.paragraph->bbox : l.bbox;
    if (text != item.before || !close_to(box, item.bbox)) continue;
    if (id == item.id) return id;
    if (!moved) moved = id;
  }
  return moved;
}

}  // namespace

std::vector<std::pair<std::size_t, std::size_t>> find_matches(std::u32string_view text,
                                                              std::u32string_view query,
                                                              MatchOptions options) {
  std::vector<Match> out;
  if (query.empty()) return out;
  const auto same = [&](char32_t a, char32_t b) {
    if (is_space(a) && is_space(b)) return true;
    return options.match_case ? a == b : fold(a) == fold(b);
  };
  for (std::size_t i = 0; i + query.size() <= text.size();) {
    bool hit =
        std::equal(query.begin(), query.end(), text.begin() + static_cast<std::ptrdiff_t>(i), same);
    if (hit && options.whole_word) {
      const std::size_t end = i + query.size();
      if (is_word(query.front()) && i > 0 && is_word(text[i - 1])) hit = false;
      if (is_word(query.back()) && end < text.size() && is_word(text[end])) hit = false;
    }
    if (hit) out.emplace_back(i, query.size());
    i += hit ? query.size() : 1;
  }
  return out;
}

int ReplacePlan::match_count() const {
  int n = 0;
  for (const auto& item : items) n += item.count;
  return n;
}
int ReplacePlan::skipped_count() const {
  int n = 0;
  for (const auto& s : skipped) n += s.count;
  return n;
}

Result<ReplacePlan> plan_replacements(const EditableDocument& doc, const ReplaceRequest& request,
                                      const FaceProvider& faces) {
  if (request.query.empty()) return make_error(ErrorCode::kInvalidArgument, "empty query");
  if (request.only && request.pages.size() != 1)
    return make_error(ErrorCode::kInvalidArgument, "one page expected");
  ReplacePlan plan;
  for (const auto& page : request.pages) {
    if (auto done = PagePlanner(doc, request, page, faces, plan).run(); !done)
      return std::unexpected(done.error());
  }
  return plan;
}

ReplaceMatchesCommand::ReplaceMatchesCommand(ReplacePlan plan, FaceProvider faces)
    : plan_(std::move(plan)), faces_(std::move(faces)) {}

// 글 하나를 바꾼다. 바꿨으면 done 이 그 Command. 못 바꿨으면 문서는 그대로이고 사유
std::optional<ReplaceSkip> ReplaceMatchesCommand::run_item(EditableDocument& doc,
                                                           const ReplaceItem& item,
                                                           std::shared_ptr<Command>& done) {
  const auto id = locate(doc, item);
  if (!id) return ReplaceSkip::kFailed;
  const auto box_info = [&](const std::string& box) -> std::optional<Box> {
    auto boxes = boxes_on(doc, item.page);
    if (!boxes) return std::nullopt;
    for (const Box& b : *boxes)
      if (b.id == box) return b;
    return std::nullopt;
  };
  const bool is_box = item.kind == ReplaceItem::Kind::kBox;
  std::optional<double> room;
  if (item.check_room) {
    auto blank = doc.blank_right_of(item.page, item.bbox);
    if (!blank) return ReplaceSkip::kFailed;
    room = *blank;
  }

  std::vector<TextRunInfo> runs;
  std::string font_name;
  bool original = true;
  if (item.kind == ReplaceItem::Kind::kParagraph) {
    auto info = doc.text_paragraph(item.page, *id);
    if (!info) return ReplaceSkip::kFailed;
    runs = info->runs;
  } else {
    auto found = doc.line_runs(item.page, *id);
    if (found) runs = std::move(*found);
    if (is_box) {
      const auto box = box_info(*id);
      if (!box || box->text != item.before) return ReplaceSkip::kFailed;
      font_name = box->font_name;
      original = box->original_font || runs.size() > 1;
    } else if (runs.empty()) {
      return ReplaceSkip::kFailed;
    }
  }
  if (font_name.empty() && !runs.empty()) font_name = runs.front().font_name;
  const FontStyle style = runs.empty() ? style_from_name(font_name)
                                       : FontStyle{runs.front().weight, runs.front().italic};
  const auto face = faces_(font_name, style, item.after).face;
  std::vector<std::shared_ptr<const FontFace>> run_faces;
  for (const TextRunInfo& run : runs)
    run_faces.push_back(faces_(run.font_name, FontStyle{run.weight, run.italic}, item.after).face);

  std::shared_ptr<Command> command;
  std::shared_ptr<ReplaceTextLineCommand> line;
  if (item.kind == ReplaceItem::Kind::kParagraph) {
    command = std::make_shared<ReplaceParagraphCommand>(item.page, *id, item.after, std::nullopt,
                                                        std::nullopt, face, std::move(run_faces));
  } else if (is_box && !original) {
    command = std::make_shared<ReplaceTextBoxCommand>(item.page, *id, face, item.after,
                                                      std::nullopt, std::nullopt);
  } else {
    if (runs.size() < 2) run_faces.clear();
    line = std::make_shared<ReplaceTextLineCommand>(item.page, *id, item.after, std::nullopt,
                                                    std::nullopt, face, std::move(run_faces));
    command = line;
  }
  auto result = command->execute(doc);
  (void)doc.settle_letter_spacing();
  if (!result) {
    command->discard(doc);
    return engine::parse_paragraph_overlap(result.error().message) ? ReplaceSkip::kNoRoom
                                                                   : ReplaceSkip::kFailed;
  }
  if (room) {  // 바꾼 글이 빈 자리를 넘었으면 되돌린다
    const auto after = box_info(line && !line->box().empty() ? line->box() : *id);
    if (after && after->bbox.right() > item.bbox.right() + *room + kFitTolerance) {
      auto undone = command->undo(doc);
      (void)doc.settle_letter_spacing();
      command->discard(doc);
      if (!undone) return ReplaceSkip::kFailed;
      return ReplaceSkip::kNoRoom;
    }
  }
  done = std::move(command);
  return std::nullopt;
}

Result<engine::ChangeSet> ReplaceMatchesCommand::changes() const {
  engine::ChangeSet change;
  change.pages = pages_;
  return change;
}

Result<engine::ChangeSet> ReplaceMatchesCommand::execute(EditableDocument& doc) {
  if (before_ != 0) {
    doc.drop_document_state(before_);
    before_ = 0;
  }
  const bool again = executed_;
  const auto undo_boxes = [&](std::size_t count) {
    while (count > 0) (void)boxes_[--count]->undo(doc);
  };
  std::set<int> pages;
  std::vector<const ReplaceItem*> surgery;
  const int total = static_cast<int>(plan_.items.size());
  int step = 0;
  const auto advance = [&] {
    ++step;
    if (progress_ && !again) progress_(step, total);
    if (stop_ && !again && stop_->load()) stopped_ = true;
  };
  // 1. 객체만 바꾸는 상자
  if (again) {
    for (std::size_t k = 0; k < boxes_.size(); ++k) {
      if (auto redone = boxes_[k]->execute(doc); !redone) {
        undo_boxes(k);
        return redone;
      }
    }
    if (!boxes_.empty()) (void)doc.settle_letter_spacing();
    surgery = surgery_;
  } else {
    replaced_ = 0;
    skipped_ = plan_.skipped;
    for (const ReplaceItem& item : plan_.items) {
      if (item.kind != ReplaceItem::Kind::kBox) {
        surgery.push_back(&item);
        continue;
      }
      if (stopped_) continue;
      std::shared_ptr<Command> done;
      if (const auto why = run_item(doc, item, done)) {
        skipped_.push_back({item.page, item.count, *why, item.before});
      } else {
        boxes_.push_back(std::move(done));
        replaced_ += item.count;
        pages.insert(item.page);
      }
      advance();
    }
  }
  // 2. 콘텐츠 수술: 앞 상태를 토큰 하나로 잡아 두고 글마다의 토큰은 바로 버린다
  std::vector<const ReplaceItem*> succeeded;
  if (!surgery.empty() && (again || !stopped_)) {
    auto before = doc.capture_document_state();
    if (!before) {
      undo_boxes(boxes_.size());
      if (!again) {
        for (const auto& box : boxes_) box->discard(doc);
        boxes_.clear();
      }
      return std::unexpected(before.error());
    }
    before_ = *before;
    doc.pin_document_state(before_);
    for (const ReplaceItem* item : surgery) {
      if (stopped_ && !again) break;
      std::shared_ptr<Command> done;
      const auto why = run_item(doc, *item, done);
      if (!why) {
        done->discard(doc);
        succeeded.push_back(item);
        pages.insert(item->page);
        if (!again) replaced_ += item->count;
      } else if (again) {  // 처음에는 됐던 것 — 같은 상태가 아니다
        auto restored = doc.restore_document_state(before_);
        doc.pin_document_state(0);
        undo_boxes(boxes_.size());
        if (!restored) return std::unexpected(restored.error());
        return make_error(ErrorCode::kInvalidState, "text changed since the first run");
      } else {
        skipped_.push_back({item->page, item->count, *why, item->before});
      }
      advance();
    }
    doc.pin_document_state(0);
    if (succeeded.empty()) {
      doc.drop_document_state(before_);
      before_ = 0;
    }
  }
  if (!again) {
    if (replaced_ == 0) return make_error(ErrorCode::kUnsupported, std::string(kNothingReplaced));
    surgery_ = std::move(succeeded);
    pages_.assign(pages.begin(), pages.end());
    executed_ = true;
  }
  return changes();
}

Result<engine::ChangeSet> ReplaceMatchesCommand::undo(EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (before_ != 0) {
    if (auto restored = doc.restore_document_state(before_); !restored)
      return std::unexpected(restored.error());
  }
  for (std::size_t k = boxes_.size(); k-- > 0;)
    if (auto undone = boxes_[k]->undo(doc); !undone) return undone;
  return changes();
}

void ReplaceMatchesCommand::discard(EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
  for (const auto& box : boxes_) box->discard(doc);
}

}  // namespace onpdf::edit

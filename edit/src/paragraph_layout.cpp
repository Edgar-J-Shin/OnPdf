#include "onpdf/edit/paragraph_layout.h"

#include "onpdf/edit/font_face.h"
#include "onpdf/edit/line_runs.h"
#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <utility>

namespace onpdf::edit {
namespace {

struct Glyph {
  int source;
  char32_t c;
  double advance;
};

struct Word {
  std::vector<Glyph> glyphs;  // 끝 공백 포함
  bool forced_break_before = false;
  [[nodiscard]] double body_width() const {  // 끝 공백 제외
    double w = 0;
    std::size_t n = glyphs.size();
    while (n > 0 && glyphs[n - 1].c == U' ') --n;
    for (std::size_t i = 0; i < n; ++i) w += glyphs[i].advance;
    return w;
  }
  [[nodiscard]] double full_width() const {
    double w = 0;
    for (const auto& g : glyphs) w += g.advance;
    return w;
  }
};

// 문단 폭은 원래 줄의 잉크 범위로 잰다(엔진 build_paragraphs) — 배치는 글자 전진 폭이라 가장 긴
// 줄은 첫·끝 글자의 옆 여백만큼 넘친다. 그만큼은 들어간 것으로 본다 (#353: 고치지 않은 문단의 가장
// 긴 줄이 다음 줄로 밀리거나, 한 낱말 줄이 글자 단위로 잘렸다)
constexpr double kBearingSlackEm = 0.2;

struct Line {
  std::vector<Word> words;
  bool forced_start = false;  // 강제 줄바꿈 뒤 줄
  bool ends_forced = false;   // 이 줄 뒤가 강제 줄바꿈
};

}  // namespace

LaidParagraph layout_paragraph(const std::vector<ParagraphStyleRun>& runs,
                               const std::function<double(int source, char32_t c)>& advance,
                               const std::function<double(int source)>& em, double width,
                               double first_indent, engine::ParagraphAlign align) {
  const bool justified = align == engine::ParagraphAlign::kJustified;
  // 1. 낱말로 나눈다
  std::vector<Word> words;
  bool pending_break = false;
  bool in_space = false;
  for (const auto& run : runs) {
    for (const char32_t c : run.text) {
      if (c == U'\n') {
        pending_break = true;
        in_space = false;
        continue;
      }
      if (c == U'\r') continue;
      const bool space = c == U' ';
      if (words.empty() || pending_break || (in_space && !space)) {
        if (space && (words.empty() || pending_break)) continue;  // 줄 첫머리 공백은 버린다
        words.push_back({});
        words.back().forced_break_before = pending_break;
        pending_break = false;
      }
      words.back().glyphs.push_back({run.source, c, advance(run.source, c)});
      in_space = space;
    }
  }
  // 2. 탐욕 채움 (긴 낱말은 글자 단위)
  std::vector<Line> lines(1);
  double used = 0.0;
  const auto avail = [&](std::size_t line) { return width - (line == 0 ? first_indent : 0.0); };
  const auto bearing_slack = [&](const Word& word) {
    return word.glyphs.empty() ? 0.0 : kBearingSlackEm * em(word.glyphs.front().source);
  };
  for (Word& word : words) {
    if (word.forced_break_before && !lines.back().words.empty()) {
      lines.back().ends_forced = true;
      lines.push_back({});
      lines.back().forced_start = true;
      used = 0.0;
    } else if (word.forced_break_before) {
      lines.back().forced_start = lines.size() > 1;
    }
    const double room = avail(lines.size() - 1) + bearing_slack(word);
    if (!lines.back().words.empty() && used + word.body_width() > room) {
      lines.push_back({});
      used = 0.0;
    }
    if (word.body_width() > avail(lines.size() - 1) + bearing_slack(word)) {  // 글자 단위로 자른다
      Word piece;
      for (const Glyph& g : word.glyphs) {
        const double limit = avail(lines.size() - 1) + bearing_slack(word);
        if (!piece.glyphs.empty() && g.c != U' ' && used + piece.full_width() + g.advance > limit) {
          used += piece.full_width();
          lines.back().words.push_back(std::move(piece));
          piece = {};
          lines.push_back({});
          used = 0.0;
        }
        piece.glyphs.push_back(g);
      }
      if (!piece.glyphs.empty()) {
        used += piece.full_width();
        lines.back().words.push_back(std::move(piece));
      }
      continue;
    }
    used += word.full_width();
    lines.back().words.push_back(std::move(word));
  }
  while (lines.size() > 1 && lines.back().words.empty()) lines.pop_back();

  // 3. 조각
  LaidParagraph out;
  out.lines = static_cast<int>(lines.size());
  out.line_tc.assign(lines.size(), 0.0);
  for (std::size_t li = 0; li < lines.size(); ++li) {
    const Line& line = lines[li];
    if (line.words.empty()) continue;
    const bool last = li + 1 == lines.size();
    double natural = 0.0;
    int spaces = 0, glyphs = 0;
    for (std::size_t w = 0; w < line.words.size(); ++w) {
      const bool final_word = w + 1 == line.words.size();
      natural += final_word ? line.words[w].body_width() : line.words[w].full_width();
      for (std::size_t g = 0; g < line.words[w].glyphs.size(); ++g) {
        const bool space = line.words[w].glyphs[g].c == U' ';
        if (space && !final_word) ++spaces;
        if (!space) ++glyphs;
      }
    }
    double per_space = 0.0;
    bool spread = false;
    if (justified && !last && !line.ends_forced) {
      const double extra = avail(li) - natural;
      if (extra > 0.01) {
        if (spaces > 0) {
          per_space = extra / spaces;
          spread = true;
        } else if (glyphs >= 2) {
          const double tc = extra / (glyphs - 1);
          if (tc <= 0.1 * em(line.words.front().glyphs.front().source)) out.line_tc[li] = tc;
        }
      }
    }
    double x = 0.0;
    int spaces_before = 0;
    bool first_piece = true;
    const std::size_t line_begin = out.pieces.size();
    for (const Word& word : line.words) {
      for (std::size_t g = 0; g < word.glyphs.size(); ++g) {
        const Glyph& glyph = word.glyphs[g];
        const double gx = x + per_space * spaces_before;
        // 새 조각: 처음, 구간이 바뀜, 양쪽 맞춤 줄의 낱말 첫 글자
        // 공백만으로 다른 구간 조각을 열지 않고 앞 조각에 붙인다 — 공백뿐인 대체 글꼴 조각은
        // 스펙에서 줄이 사라져 조각 수가 어긋난다
        const bool space_only_switch = !first_piece && glyph.c == U' ' &&
                                       out.pieces.back().source != glyph.source &&
                                       !(spread && g == 0);
        const bool start =
            !space_only_switch &&
            (first_piece || out.pieces.back().source != glyph.source || (spread && g == 0));
        if (start) {
          LaidPiece piece;
          piece.line = static_cast<int>(li);
          piece.source = glyph.source;
          piece.x = gx;
          piece.forced_break = first_piece && line.forced_start;
          out.pieces.push_back(std::move(piece));
          first_piece = false;
        }
        out.pieces.back().utf8 += encode_utf8(std::u32string(1, glyph.c));
        x += glyph.advance + out.line_tc[li];
        if (glyph.c == U' ') ++spaces_before;
      }
    }
    // 가운데·오른쪽 맞춤 (#252): 줄의 자연 폭(끝 공백 제외)을 남는 폭 안에서 옮긴다. 한 글자가
    // 폭보다 넓어 넘치면 0
    if (align == engine::ParagraphAlign::kCenter || align == engine::ParagraphAlign::kRight) {
      const double slack = std::max(0.0, avail(li) - natural);
      const double shift = align == engine::ParagraphAlign::kCenter ? slack / 2.0 : slack;
      for (std::size_t k = line_begin; k < out.pieces.size(); ++k) out.pieces[k].x += shift;
    }
  }
  return out;
}

std::vector<ParagraphStyleRun> style_paragraph_text(const std::vector<engine::TextRunInfo>& runs,
                                                    const std::optional<std::string>& utf8) {
  const std::vector<MappedRun> mapped = utf8 ? map_line_runs(runs, *utf8) : unchanged_runs(runs);
  std::vector<ParagraphStyleRun> styled;
  for (const MappedRun& m : mapped) {
    if (m.gap_is_space && !styled.empty() && !styled.back().text.empty() &&
        styled.back().text.back() != U' ' && styled.back().text.back() != U'\n')
      styled.back().text += U' ';
    styled.push_back({m.source, decode_utf8(m.utf8)});
  }
  return styled;
}

std::vector<int> paragraph_line_starts(std::u32string_view text, const LaidParagraph& laid) {
  std::vector<std::pair<int, std::u32string>> pieces;
  pieces.reserve(laid.pieces.size());
  for (const LaidPiece& piece : laid.pieces)
    pieces.emplace_back(piece.line, decode_utf8(piece.utf8));
  return detail::align_line_starts(text, pieces);
}

}  // namespace onpdf::edit

#include "onpdf/edit/line_runs.h"

#include "onpdf/edit/font_face.h"
#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <optional>

namespace onpdf::edit {
namespace {

struct Owned {
  char32_t c;
  int run;   // 구간 index
  bool gap;  // 구간 run 뒤의 간격 공백
};

}  // namespace

std::vector<MappedRun> map_line_runs(const std::vector<engine::TextRunInfo>& runs,
                                     std::string_view new_utf8) {
  const std::u32string fresh = decode_utf8(new_utf8);
  std::vector<MappedRun> out;
  if (fresh.empty()) return out;
  if (runs.empty()) {
    out.push_back({0, std::string(new_utf8), 0.0, false});
    return out;
  }
  std::vector<Owned> old;
  for (int r = 0; r < static_cast<int>(runs.size()); ++r) {
    for (const char32_t c : decode_utf8(runs[static_cast<std::size_t>(r)].text))
      old.push_back({c, r, false});
    if (runs[static_cast<std::size_t>(r)].gap_is_space && r + 1 < static_cast<int>(runs.size()))
      old.push_back({U' ', r, true});
  }
  const std::size_t n = fresh.size(), m = old.size();
  std::size_t prefix = 0;
  while (prefix < n && prefix < m && fresh[prefix] == old[prefix].c) ++prefix;
  std::size_t suffix = 0;
  while (suffix < n - prefix && suffix < m - prefix &&
         fresh[n - 1 - suffix] == old[m - 1 - suffix].c)
    ++suffix;
  if (prefix == 0 && suffix == 0) {  // 줄 전체를 바꿨다
    out.push_back({0, std::string(new_utf8), 0.0, false});
    return out;
  }
  // 같은 결과를 내는 편집 자리가 여럿이면(지운·넣은 글이 이웃 글자와 같다 — "one two three" 에서
  // "two " 를 지우기) 구간 경계에 맞는 자리를 고른다: 편집 양 끝이 구간·간격 경계이면 +1, 편집 뒤가
  // 간격 공백이면 +1(간격을 살린다). 같으면 오른쪽(욕심 앞부분)
  {
    const std::size_t del = m - prefix - suffix, ins = n - prefix - suffix;
    const auto key = [&](std::size_t i) { return old[i].run * 2 + (old[i].gap ? 1 : 0); };
    const auto boundary = [&](std::size_t i) {  // old[i-1] 과 old[i] 사이
      return i == 0 || i >= m || key(i - 1) != key(i);
    };
    const auto score = [&](std::size_t start) {
      int sc = (boundary(start) ? 1 : 0) + (del > 0 && boundary(start + del) ? 1 : 0);
      if (start + del < m && old[start + del].gap) ++sc;
      return sc;
    };
    std::size_t best = prefix;
    int best_score = score(prefix);
    for (std::size_t start = prefix; start > 0; --start) {
      const bool slide = (del == 0 || old[start - 1].c == old[start - 1 + del].c) &&
                         (ins == 0 || fresh[start - 1] == fresh[start - 1 + ins]);
      if (!slide) break;
      if (const int sc = score(start - 1); sc > best_score) {
        best = start - 1;
        best_score = sc;
      }
    }
    suffix += prefix - best;
    prefix = best;
  }
  // 새 글자마다 소유 구간
  std::vector<Owned> owned(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (i < prefix) {
      owned[i] = old[i];
    } else if (i >= n - suffix) {
      owned[i] = old[m - (n - i)];
    } else {
      const int run = i == 0 ? 0 : owned[i - 1].run;  // 간격 공백이면 그 앞 구간
      owned[i] = {fresh[i], run, false};
    }
    owned[i].c = fresh[i];
  }
  // 구간으로 묶기
  std::optional<int> pending_gap;  // 살아남은 간격 공백의 앞 구간
  std::u32string text;
  const auto flush = [&] {
    if (!text.empty()) out.back().utf8 = encode_utf8(text);
    text.clear();
  };
  for (std::size_t i = 0; i < n; ++i) {
    const Owned& o = owned[i];
    if (o.gap) {
      if (!out.empty() && !pending_gap) pending_gap = o.run;
      continue;
    }
    if (out.empty()) {
      out.push_back({o.run, {}, 0.0, false});
    } else if (o.run == out.back().source) {
      if (pending_gap) text += U' ';  // 사이 구간이 사라져 같은 구간끼리 만났다
    } else {
      flush();
      const int prev = out.back().source;
      MappedRun next{o.run, {}, 0.0, false};
      if (pending_gap) {
        next.gap_before = runs[static_cast<std::size_t>(*pending_gap)].gap_after;
        next.gap_is_space = true;
      } else if (o.run == prev + 1) {
        next.gap_before = runs[static_cast<std::size_t>(prev)].gap_after;
      }
      out.push_back(next);
    }
    pending_gap.reset();
    text += o.c;
  }
  flush();
  return out;
}

std::vector<MappedRun> unchanged_runs(const std::vector<engine::TextRunInfo>& runs) {
  std::vector<MappedRun> out;
  bool pending_space = false;
  double pending_gap = 0.0;
  bool have_gap = false;
  for (int r = 0; r < static_cast<int>(runs.size()); ++r) {
    const auto& run = runs[static_cast<std::size_t>(r)];
    if (!run.text.empty()) {
      out.push_back({r, run.text, out.empty() ? 0.0 : pending_gap, !out.empty() && pending_space});
    }
    // 빈 구간을 건너뛰면 간격은 앞 구간 것을 유지한다
    if (!run.text.empty() || !have_gap) {
      pending_gap = run.gap_after;
      pending_space = run.gap_is_space;
      have_gap = true;
    }
  }
  return out;
}

}  // namespace onpdf::edit

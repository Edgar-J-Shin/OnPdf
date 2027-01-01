#include "text_lines.h"

#include "onpdf/core/fnv.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <type_traits>

namespace onpdf::engine::detail {
namespace {

using Mat = std::array<double, 6>;

// PDF 행 벡터 규약: p' = p × A × B
Mat mul(const Mat& A, const Mat& B) {
  return {A[0] * B[0] + A[1] * B[2],        A[0] * B[1] + A[1] * B[3],
          A[2] * B[0] + A[3] * B[2],        A[2] * B[1] + A[3] * B[3],
          A[4] * B[0] + A[5] * B[2] + B[4], A[4] * B[1] + A[5] * B[3] + B[5]};
}

void apply(const Mat& m, double x, double y, double& ox, double& oy) {
  ox = x * m[0] + y * m[2] + m[4];
  oy = x * m[1] + y * m[3] + m[5];
}

Mat matrix_of(FPDF_PAGEOBJECT obj) {
  FS_MATRIX m{};
  if (!FPDFPageObj_GetMatrix(obj, &m)) return {1, 0, 0, 1, 0, 0};
  return {m.a, m.b, m.c, m.d, m.e, m.f};
}

bool is_space(char32_t c) {
  return c == U' ' || c == 0xA0 || c == U'\t' || c == 0x3000;
}

std::u32string trim(const std::u32string& s) {
  std::size_t b = 0, e = s.size();
  while (b < e && is_space(s[b])) ++b;
  while (e > b && is_space(s[e - 1])) --e;
  return s.substr(b, e - b);
}

std::u32string utf16_to_u32(const std::vector<unsigned short>& w) {
  std::u32string out;
  for (std::size_t i = 0; i < w.size(); ++i) {
    char32_t c = w[i];
    if (c == 0) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < w.size()) {
      c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char32_t>(w[i + 1]) - 0xDC00);
      ++i;
    }
    out += c;
  }
  return out;
}

// 쪽의 모든 텍스트 객체 글을 텍스트 페이지 한 번 훑기로 만든다 (#252). FPDFTextObj_GetText 는
// 호출마다 쪽 전체 글자를 훑어(CPDF_TextPage::GetTextByObject) 객체 수 × 글자 수 — 글자 16k 쪽에서
// 881ms 였다. 아래는 GetTextByPredicate 의 상태 기계(posy·IsContainPreChar·IsAddLineFeed)를
// 객체마다 그대로 돌리되, 두 일치 글자 사이의 비일치 글자들은 "첫 글자가 공백인가"·"공백 아닌
// 글자가 있는가" 만 영향을 주므로 공백 아닌 글자 누적 개수로 O(1) 에 처리한다
class ObjectTexts {
 public:
  explicit ObjectTexts(FPDF_TEXTPAGE tp) {
    const int n = tp != nullptr ? FPDFText_CountChars(tp) : 0;
    if (n <= 0) return;
    unicode_.resize(static_cast<std::size_t>(n));
    nonspace_.assign(static_cast<std::size_t>(n) + 1, 0);
    for (int i = 0; i < n; ++i) {
      const auto u = static_cast<char32_t>(FPDFText_GetUnicode(tp, i));
      unicode_[static_cast<std::size_t>(i)] = u;
      nonspace_[static_cast<std::size_t>(i) + 1] =
          nonspace_[static_cast<std::size_t>(i)] + (u != U' ' ? 1 : 0);
    }
    for (int i = 0; i < n; ++i) {
      FPDF_PAGEOBJECT obj = FPDFText_GetTextObject(tp, i);
      if (obj == nullptr) continue;
      State& s = states_[obj];
      double ox = 0, oy = 0;
      FPDFText_GetCharOrigin(tp, i, &ox, &oy);
      skip_gap(s, s.last + 1, i);
      // 일치 글자 (PDFium: posy 는 float)
      const float y = static_cast<float>(oy);
      if (std::fabs(s.posy - y) > 0 && !s.contain_pre && s.add_line_feed) {
        s.posy = y;
        if (!s.text.empty()) s.text += U"\r\n";
      }
      s.contain_pre = true;
      s.add_line_feed = false;
      const char32_t u = unicode_[static_cast<std::size_t>(i)];
      if (u != 0) s.text += u;
      s.last = i;
    }
    for (auto& [obj, s] : states_) {
      skip_gap(s, s.last + 1, n);
      s.text = join_surrogates(s.text);
    }
  }

  [[nodiscard]] std::u32string of(FPDF_PAGEOBJECT obj) const {
    const auto it = states_.find(obj);
    return it == states_.end() ? std::u32string{} : it->second.text;
  }

 private:
  struct State {
    float posy = 0;
    bool contain_pre = false, add_line_feed = false;
    int last = -1;
    std::u32string text;
  };

  // [from, to) 의 비일치 글자들
  void skip_gap(State& s, int from, int to) const {
    if (from >= to) return;
    const auto f = static_cast<std::size_t>(from), e = static_cast<std::size_t>(to);
    if (s.contain_pre && unicode_[f] == U' ') {
      s.text += U' ';
      s.contain_pre = false;
      s.add_line_feed = nonspace_[e] - nonspace_[f + 1] > 0;
      return;
    }
    s.contain_pre = false;
    if (nonspace_[e] - nonspace_[f] > 0) s.add_line_feed = true;
  }

  // Windows 의 wchar_t 는 16비트라 FPDFText_GetUnicode 가 대리 쌍을 반씩 준다
  static std::u32string join_surrogates(const std::u32string& s) {
    std::u32string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
      const char32_t c = s[i];
      if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 &&
          s[i + 1] < 0xE000) {
        out += 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
        ++i;
      } else {
        out += c;
      }
    }
    return out;
  }

  std::vector<char32_t> unicode_;
  std::vector<int> nonspace_;  // [k] = 앞 k 글자 중 공백(U+0020) 아닌 글자 수
  std::map<FPDF_PAGEOBJECT, State> states_;
};

// 마크 콘텐츠 속성에 대체 문자열(/ActualText·/Alt)이 있는 객체인가
bool has_alternate_text_mark(FPDF_PAGEOBJECT obj) {
  const int marks = FPDFPageObj_CountMarks(obj);
  for (int m = 0; m < marks; ++m) {
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_GetMark(obj, static_cast<unsigned long>(m));
    if (mark == nullptr) continue;
    if (FPDFPageObjMark_GetParamValueType(mark, "ActualText") != FPDF_OBJECT_UNKNOWN ||
        FPDFPageObjMark_GetParamValueType(mark, "Alt") != FPDF_OBJECT_UNKNOWN)
      return true;
  }
  return false;
}

// OnPdf 마크가 있는 객체인가 (이름 "OnPdf", UTF-16LE)
bool has_onpdf_mark(FPDF_PAGEOBJECT obj) {
  const int marks = FPDFPageObj_CountMarks(obj);
  for (int m = 0; m < marks; ++m) {
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_GetMark(obj, static_cast<unsigned long>(m));
    if (mark == nullptr) continue;
    unsigned short name[8] = {};
    unsigned long bytes = 0;
    if (!FPDFPageObjMark_GetName(mark, reinterpret_cast<FPDF_WCHAR*>(name), sizeof name, &bytes) ||
        bytes != 12)
      continue;
    if (name[0] == 'O' && name[1] == 'n' && name[2] == 'P' && name[3] == 'd' && name[4] == 'f')
      return true;
  }
  return false;
}

// OnPdf 마크에 "deco" 파라미터가 있다 (쪽 꾸밈, #260·#268)
bool has_decoration_mark(FPDF_PAGEOBJECT obj) {
  const int marks = FPDFPageObj_CountMarks(obj);
  for (int m = 0; m < marks; ++m) {
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_GetMark(obj, static_cast<unsigned long>(m));
    if (mark == nullptr) continue;
    if (FPDFPageObjMark_GetParamValueType(mark, "deco") == FPDF_OBJECT_STRING) return true;
  }
  return false;
}

struct Collector {
  FPDF_TEXTPAGE tp = nullptr;
  PageAnalysis& out;
  const ObjectTexts& texts;
  int form_counter = 0;
  bool in_decoration = false;  // 꾸밈 Form 안을 도는 중 (#268)

  void visit(FPDF_PAGEOBJECT obj, int index, FPDF_PAGEOBJECT parent, int container,
             const Mat& container_matrix, int depth) {
    const int type = FPDFPageObj_GetType(obj);
    if (type == FPDF_PAGEOBJ_FORM) {
      const int my_container = depth == 0 ? form_counter++ : container;
      if (depth >= 1) {
        // 2단계 이상: 텍스트가 있는지만 보고(편집 불가), 이미지는 경계만 모은다 (리댁션이 표시와
        // 겹치는 것을 거절하도록 — 수술 범위 밖이라 덮개 아래에 남는다, #207)
        if (has_text(obj, depth + 1)) out.has_deep_forms = true;
        collect_nested_images(obj, mul(matrix_of(obj), container_matrix), depth + 1);
        return;
      }
      const Mat inner = mul(matrix_of(obj), container_matrix);
      const bool decoration = depth == 0 && has_decoration_mark(obj);
      if (decoration) in_decoration = true;
      const int n = FPDFFormObj_CountObjects(obj);
      for (int i = 0; i < n; ++i) {
        if (FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(obj, static_cast<unsigned long>(i))) {
          visit(child, i, obj, my_container, inner, depth + 1);
        }
      }
      if (decoration) in_decoration = false;
      return;
    }
    if (type == FPDF_PAGEOBJ_IMAGE) {
      out.images.push_back(image_of(obj, container, index, container_matrix, false));
      out.images.back().decoration = in_decoration;
      return;
    }
    if (type != FPDF_PAGEOBJ_TEXT) return;
    AnalyzedObject t;
    t.handle = obj;
    t.parent_form = parent;
    t.container = container;
    t.index = index;
    t.depth = depth;
    t.container_matrix = container_matrix;
    t.matrix = mul(matrix_of(obj), container_matrix);
    float l = 0, b = 0, r = 0, tp_ = 0;
    if (FPDFPageObj_GetBounds(obj, &l, &b, &r, &tp_)) {
      t.has_bounds = true;
      t.left = t.bottom = 1e18;
      t.right = t.top = -1e18;
      const double xs[2] = {l, r}, ys[2] = {b, tp_};
      for (double x : xs) {
        for (double y : ys) {
          double px = 0, py = 0;
          apply(container_matrix, x, y, px, py);
          t.left = std::min(t.left, px);
          t.right = std::max(t.right, px);
          t.bottom = std::min(t.bottom, py);
          t.top = std::max(t.top, py);
        }
      }
    }
    t.font = FPDFTextObj_GetFont(obj);
    FPDFTextObj_GetFontSize(obj, &t.size);
    const double hx = std::hypot(t.matrix[0], t.matrix[1]),
                 vy = std::hypot(t.matrix[2], t.matrix[3]);
    t.eff_size = t.size * (vy > 0 ? vy : 1.0);
    if (hx > 0) {
      t.dir_x = t.matrix[0] / hx;
      t.dir_y = t.matrix[1] / hx;
    }
    t.text = texts.of(obj);
    FPDFPageObj_GetFillColor(obj, &t.r, &t.g, &t.b, &t.a);
    t.render_mode = FPDFTextObj_GetTextRenderMode(obj);
    t.onpdf = has_onpdf_mark(obj);
    t.actual_text = has_alternate_text_mark(obj);
    out.objects.push_back(std::move(t));
  }

  static AnalyzedImage image_of(FPDF_PAGEOBJECT obj, int container, int index,
                                const Mat& container_matrix, bool nested) {
    AnalyzedImage im;
    im.handle = obj;
    im.container = container;
    im.index = index;
    im.nested = nested;
    float l = 0, b = 0, r = 0, tp_ = 0;
    if (FPDFPageObj_GetBounds(obj, &l, &b, &r, &tp_)) {
      im.has_bounds = true;
      im.left = im.bottom = 1e18;
      im.right = im.top = -1e18;
      const double xs[2] = {l, r}, ys[2] = {b, tp_};
      for (double x : xs) {
        for (double y : ys) {
          double px = 0, py = 0;
          apply(container_matrix, x, y, px, py);
          im.left = std::min(im.left, px);
          im.right = std::max(im.right, px);
          im.bottom = std::min(im.bottom, py);
          im.top = std::max(im.top, py);
        }
      }
    }
    return im;
  }

  void collect_nested_images(FPDF_PAGEOBJECT form, const Mat& matrix, int depth) {
    if (depth > 8) return;
    const int n = FPDFFormObj_CountObjects(form);
    for (int i = 0; i < n; ++i) {
      FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(form, static_cast<unsigned long>(i));
      if (child == nullptr) continue;
      const int type = FPDFPageObj_GetType(child);
      if (type == FPDF_PAGEOBJ_IMAGE) {
        out.images.push_back(image_of(child, -2, i, matrix, true));
      } else if (type == FPDF_PAGEOBJ_FORM) {
        collect_nested_images(child, mul(matrix_of(child), matrix), depth + 1);
      }
    }
  }

  static bool has_text(FPDF_PAGEOBJECT form, int depth) {
    if (depth > 8) return false;
    const int n = FPDFFormObj_CountObjects(form);
    for (int i = 0; i < n; ++i) {
      FPDF_PAGEOBJECT child = FPDFFormObj_GetObject(form, static_cast<unsigned long>(i));
      if (child == nullptr) continue;
      const int type = FPDFPageObj_GetType(child);
      if (type == FPDF_PAGEOBJ_TEXT) return true;
      if (type == FPDF_PAGEOBJ_FORM && has_text(child, depth + 1)) return true;
    }
    return false;
  }
};

double along_of(const AnalyzedObject& o, double x, double y) {
  return x * o.dir_x + y * o.dir_y;
}
double normal_of(const AnalyzedObject& o) {
  return -o.matrix[4] * o.dir_y + o.matrix[5] * o.dir_x;
}

std::pair<double, double> along_range(const AnalyzedObject& o) {
  if (!o.has_bounds) {
    const double v = along_of(o, o.matrix[4], o.matrix[5]);
    return {v, v};
  }
  double lo = 1e18, hi = -1e18;
  const double xs[2] = {o.left, o.right}, ys[2] = {o.bottom, o.top};
  for (double x : xs) {
    for (double y : ys) {
      const double v = along_of(o, x, y);
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  return {lo, hi};
}

int dir_key(const AnalyzedObject& o) {
  return static_cast<int>(std::lround(std::atan2(o.dir_y, o.dir_x) * 180.0 / 3.14159265358979));
}

// 추출 글자 → 객체·줄 번호 대응
struct Extraction {
  std::map<FPDF_PAGEOBJECT, std::set<int>> obj_lines;
  std::vector<char32_t> chars;
  std::vector<FPDF_PAGEOBJECT> char_obj;
  std::vector<std::array<double, 4>>
      boxes;  // 글자 상자 l,b,r,t (쪽 사용자 좌표); 공백·생성 글자는 0
  std::vector<bool> has_box;
  // 객체 → 그 객체 글자의 추출 순번 [처음, 끝]. 줄 단위 훑기를 멤버 글자 범위로 줄인다 (#252 —
  // 범위 밖은 결과에 영향이 없다: 앞은 글이 비어 있고, 뒤는 대기 공백만 바뀐다)
  std::map<FPDF_PAGEOBJECT, std::pair<std::size_t, std::size_t>> obj_range;
  // blanks[i] = chars[0, i) 의 공백·줄바꿈 수. 건너뛴 구간에 공백이 있었는지 바로 안다 (#471)
  std::vector<std::uint32_t> blanks{0};
  [[nodiscard]] bool blank_between(std::size_t from, std::size_t to) const {
    return blanks[to] != blanks[from];
  }
};

// 멤버 객체 글자가 있는 추출 순번 구간 [begin, end) 들 — 겹친 것은 합치고 순번 순으로. 도면처럼 한
// 줄의 글이 추출 순서로 멀리 떨어져 있으면 사이의 남의 글자 수만 자를 훑게 되므로 건너뛴다 (#471)
template <typename Members>
std::vector<std::pair<std::size_t, std::size_t>> char_segments(const Extraction& ex,
                                                               const Members& members) {
  std::vector<std::pair<std::size_t, std::size_t>> out;
  for (const auto& m : members) {
    FPDF_PAGEOBJECT o = nullptr;
    if constexpr (std::is_same_v<std::decay_t<decltype(m)>, FPDF_PAGEOBJECT>) {
      o = m;
    } else {
      o = m.first;
    }
    const auto it = ex.obj_range.find(o);
    if (it != ex.obj_range.end()) out.emplace_back(it->second.first, it->second.second + 1);
  }
  std::sort(out.begin(), out.end());
  std::size_t kept = 0;
  for (std::size_t k = 1; k < out.size(); ++k) {
    if (out[k].first <= out[kept].second)
      out[kept].second = std::max(out[kept].second, out[k].second);
    else
      out[++kept] = out[k];
  }
  if (!out.empty()) out.resize(kept + 1);
  return out;
}

Extraction extract(FPDF_TEXTPAGE tp) {
  Extraction ex;
  const int n = FPDFText_CountChars(tp);
  int line = 0;
  bool line_has = false;
  for (int i = 0; i < n; ++i) {
    const char32_t c = static_cast<char32_t>(FPDFText_GetUnicode(tp, i));
    FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
    ex.chars.push_back(c);
    ex.blanks.push_back(ex.blanks.back() + (is_space(c) || c == U'\r' || c == U'\n' ? 1U : 0U));
    ex.char_obj.push_back(o);
    if (o != nullptr) {
      const auto idx = static_cast<std::size_t>(i);
      auto [it, fresh] = ex.obj_range.try_emplace(o, idx, idx);
      if (!fresh) it->second.second = idx;
    }
    double l = 0, r = 0, b = 0, t = 0;
    const bool box = o != nullptr && !is_space(c) && c != U'\r' && c != U'\n' &&
                     FPDFText_GetCharBox(tp, i, &l, &r, &b, &t) && r > l;
    ex.boxes.push_back({box ? l : 0.0, box ? b : 0.0, box ? r : 0.0, box ? t : 0.0});
    ex.has_box.push_back(box);
    if (c == U'\r' || c == U'\n') {
      if (line_has) ++line;
      line_has = false;
      continue;
    }
    if (o != nullptr && !is_space(c)) {
      ex.obj_lines[o].insert(line);
      line_has = true;
    }
  }
  return ex;
}

// 줄 멤버 객체의 글자를 추출 순서대로 (객체 사이의 생성 공백 포함)
// source 가 있으면 글자마다 추출 순번(끼운 공백은 -1)을 같은 길이로 적는다 (#394)
std::u32string line_text(const Extraction& ex, const std::set<FPDF_PAGEOBJECT>& members,
                         std::vector<int>* source = nullptr) {
  std::u32string out;
  bool pending_space = false;
  std::size_t at = 0;  // 여기까지 훑었다
  for (const auto& [from, to] : char_segments(ex, members)) {
    if (!out.empty() && ex.blank_between(at, from)) pending_space = true;
    at = to;
    for (std::size_t i = from; i < to; ++i) {
      const char32_t c = ex.chars[i];
      if (c == U'\r' || c == U'\n') {
        if (!out.empty()) pending_space = true;
        continue;
      }
      if (ex.char_obj[i] != nullptr && members.count(ex.char_obj[i]) != 0) {
        if (pending_space && !out.empty() && !is_space(out.back()) && !is_space(c)) {
          out += U' ';
          if (source != nullptr) source->push_back(-1);
        }
        pending_space = false;
        out += c;
        if (source != nullptr) source->push_back(static_cast<int>(i));
      } else if (!out.empty() && is_space(c)) {
        pending_space = true;
      }
    }
  }
  if (source != nullptr) {  // trim 과 같은 만큼 앞뒤를 뺀다
    std::size_t b = 0, e = out.size();
    while (b < e && is_space(out[b])) ++b;
    while (e > b && is_space(out[e - 1])) --e;
    *source = {source->begin() + static_cast<std::ptrdiff_t>(b),
               source->begin() + static_cast<std::ptrdiff_t>(e)};
  }
  return trim(out);
}

// 줄의 구간별 글 (#239). line_text 와 같은 규칙으로 글자를 모으되, 글자마다 구간을 붙인다. 두
// 구간 사이에 끼우는 공백(객체 밖 공백·줄바꿈)은 구간 글이 아니라 앞 구간의 gap_space 로 둔다.
// 추출 순서가 구간 순서와 어긋나면(뒤 구간 글자 뒤에 앞 구간 글자) false
bool fill_run_texts(const Extraction& ex, const std::map<FPDF_PAGEOBJECT, int>& run_of,
                    std::vector<AnalyzedRun>& runs) {
  struct Owned {
    char32_t c;
    int run;  // -1 = 구간 사이 간격 공백
  };
  std::vector<Owned> seq;
  bool pending_space = false;
  int last_run = -1;
  std::size_t at = 0;
  for (const auto& [from, to] : char_segments(ex, run_of)) {
    if (!seq.empty() && ex.blank_between(at, from)) pending_space = true;
    at = to;
    for (std::size_t i = from; i < to; ++i) {
      const char32_t c = ex.chars[i];
      if (c == U'\r' || c == U'\n') {
        if (!seq.empty()) pending_space = true;
        continue;
      }
      const auto it = ex.char_obj[i] != nullptr ? run_of.find(ex.char_obj[i]) : run_of.end();
      if (it != run_of.end()) {
        const int run = it->second;
        if (run < last_run) return false;
        if (pending_space && !seq.empty() && !is_space(seq.back().c) && !is_space(c))
          seq.push_back({U' ', run == last_run ? run : -1});
        pending_space = false;
        seq.push_back({c, run});
        last_run = run;
      } else if (!seq.empty() && is_space(c)) {
        pending_space = true;
      }
    }
  }
  // 앞뒤 공백 제거 (line_text 의 trim 과 같다)
  std::size_t b = 0, e = seq.size();
  while (b < e && is_space(seq[b].c)) ++b;
  while (e > b && is_space(seq[e - 1].c)) --e;
  int prev = -1;
  for (std::size_t i = b; i < e; ++i) {
    if (seq[i].run < 0) {
      if (prev >= 0) runs[static_cast<std::size_t>(prev)].gap_space = true;
      continue;
    }
    runs[static_cast<std::size_t>(seq[i].run)].text += seq[i].c;
    prev = seq[i].run;
  }
  return true;
}

struct GlyphSig {
  int segments = -1;
  std::vector<float> points;
  bool operator==(const GlyphSig& o) const { return segments == o.segments && points == o.points; }
};

GlyphSig glyph_signature(FPDF_FONT font, char32_t c) {
  GlyphSig s;
  FPDF_GLYPHPATH path = FPDFFont_GetGlyphPath(font, static_cast<uint32_t>(c), 12.0f);
  if (path == nullptr) return s;
  s.segments = FPDFGlyphPath_CountGlyphSegments(path);
  for (int i = 0; i < std::min(s.segments, 6); ++i) {
    float x = 0, y = 0;
    FPDF_PATHSEGMENT seg = FPDFGlyphPath_GetGlyphPathSegment(path, i);
    if (seg != nullptr && FPDFPathSegment_GetPoint(seg, &x, &y)) {
      s.points.push_back(x);
      s.points.push_back(y);
    }
  }
  return s;
}

}  // namespace

std::u32string object_text_reference(FPDF_PAGEOBJECT obj, FPDF_TEXTPAGE tp) {
  const unsigned long bytes = FPDFTextObj_GetText(obj, tp, nullptr, 0);
  if (bytes == 0) return {};
  std::vector<unsigned short> buf(bytes / 2 + 1, 0);
  FPDFTextObj_GetText(obj, tp, reinterpret_cast<FPDF_WCHAR*>(buf.data()), bytes);
  return utf16_to_u32(buf);
}

int count_object_text_mismatches(FPDF_PAGE page, FPDF_TEXTPAGE text_page) {
  const ObjectTexts texts(text_page);
  int bad = 0;
  std::vector<FPDF_PAGEOBJECT> stack;
  const int n = FPDFPage_CountObjects(page);
  for (int i = 0; i < n; ++i)
    if (FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i)) stack.push_back(o);
  while (!stack.empty()) {
    FPDF_PAGEOBJECT o = stack.back();
    stack.pop_back();
    const int type = FPDFPageObj_GetType(o);
    if (type == FPDF_PAGEOBJ_FORM) {
      const int m = FPDFFormObj_CountObjects(o);
      for (int k = 0; k < m; ++k)
        if (FPDF_PAGEOBJECT c = FPDFFormObj_GetObject(o, static_cast<unsigned long>(k)))
          stack.push_back(c);
    } else if (type == FPDF_PAGEOBJ_TEXT && texts.of(o) != object_text_reference(o, text_page)) {
      ++bad;
    }
  }
  return bad;
}

PageAnalysis analyze_page(FPDF_PAGE page, FPDF_TEXTPAGE text_page) {
  PageAnalysis out;
  const ObjectTexts texts(text_page);
  Collector col{text_page, out, texts};
  const int n = FPDFPage_CountObjects(page);
  for (int i = 0; i < n; ++i) {
    if (FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i))
      col.visit(o, i, nullptr, -1, {1, 0, 0, 1, 0, 0}, 0);
  }
  out.form_text_objects.assign(static_cast<std::size_t>(col.form_counter), 0);
  // 순번: 컨테이너 안 "비어 있지 않은" 텍스트 객체 순서 — qpdf 의 비어 있지 않은 표시 연산자 순번과
  // 같다 PDFium 은 비어 있지 않은 문자열이 하나라도 있어야 텍스트 객체를
  // 만들므로(Handle_ShowText/ShowText_Positioning) 모든 객체가 qpdf 의 "비어 있지 않은 표시 연산자"
  // 하나에 대응한다. 추출 글(FPDFTextObj_GetText)이 비는 공백만의 객체(` ( ) Tj`, Quartz· Word 가
  // 줄마다 수십 개)도 세야 한다 — 빼면 순번이 밀려 수술을 거절했다 (#75 측정: 코퍼스 65% 거절)
  for (auto& o : out.objects) {
    if (o.container < 0) {
      o.ordinal = out.page_text_objects++;
    } else {
      o.ordinal = out.form_text_objects[static_cast<std::size_t>(o.container)]++;
    }
  }
  out.form_image_objects.assign(static_cast<std::size_t>(col.form_counter), 0);
  for (auto& im : out.images) {
    if (im.nested) continue;  // 순번 없음 (수술 대상이 아니다)
    if (im.container < 0) {
      im.image_ordinal = out.page_image_objects++;
    } else {
      im.image_ordinal = out.form_image_objects[static_cast<std::size_t>(im.container)]++;
    }
  }
  const Extraction ex = extract(text_page);
  for (auto& o : out.objects) {
    if (auto it = ex.obj_lines.find(o.handle); it != ex.obj_lines.end())
      o.extract_lines.assign(it->second.begin(), it->second.end());
  }
  // 줄 묶기: 방향(1도) → 기준선 → 진행 방향 순 정렬 뒤, 같은 방향·기준선(±0.25em) 묶음을 1.5em 넘는
  // 간격에서 자른다
  std::vector<int> idx;
  for (int i = 0; i < static_cast<int>(out.objects.size()); ++i) {
    const auto& o = out.objects[static_cast<std::size_t>(i)];
    if (!o.onpdf && !trim(o.text).empty() && o.eff_size > 0.1)
      idx.push_back(i);  // OnPdf 상자는 줄이 아니다
  }
  auto obj = [&](int i) -> const AnalyzedObject& {
    return out.objects[static_cast<std::size_t>(i)];
  };
  std::sort(idx.begin(), idx.end(), [&](int x, int y) {
    const int dx = dir_key(obj(x)), dy = dir_key(obj(y));
    if (dx != dy) return dx < dy;
    if (obj(x).container != obj(y).container) return obj(x).container < obj(y).container;
    const double nx = normal_of(obj(x)), ny = normal_of(obj(y));
    if (std::abs(nx - ny) > 1e-6) return nx > ny;
    return along_range(obj(x)).first < along_range(obj(y)).first;
  });
  std::vector<std::vector<int>> bands;
  for (int i : idx) {
    const auto& o = obj(i);
    if (!bands.empty()) {
      const auto& last = obj(bands.back().front());
      if (dir_key(last) == dir_key(o) && last.container == o.container &&
          std::abs(normal_of(last) - normal_of(o)) <= 0.25 * std::max(last.eff_size, o.eff_size)) {
        bands.back().push_back(i);
        continue;
      }
    }
    bands.push_back({i});
  }
  for (auto& band : bands) {
    std::sort(band.begin(), band.end(),
              [&](int x, int y) { return along_range(obj(x)).first < along_range(obj(y)).first; });
    AnalyzedLine cur;
    double cur_end = -1e18;
    auto flush = [&] {
      if (cur.members.empty()) return;
      std::set<FPDF_PAGEOBJECT> members;
      std::set<int> extract_ids;
      FPDF_FONT first_font = nullptr;
      float first_size = 0;
      for (int k : cur.members) {
        const auto& o = obj(k);
        members.insert(o.handle);
        extract_ids.insert(o.extract_lines.begin(), o.extract_lines.end());
        if (o.extract_lines.size() > 1) cur.multi_line_object = true;
        if (first_font == nullptr) {
          first_font = o.font;
          first_size = o.size;
        } else if (o.font != first_font || std::abs(o.size - first_size) > 0.01f) {
          cur.mixed_fonts = true;
        }
      }
      cur.merged_lines = extract_ids.size() > 1;
      const auto segments = char_segments(ex, members);
      for (const auto& [from, to] : segments) {  // 잉크 폭: 멤버 객체의 비공백 글자 상자 (#77)
        for (std::size_t i = from; i < to; ++i) {
          if (!ex.has_box[i] || !members.count(ex.char_obj[i])) continue;
          cur.ink_left = std::min(cur.ink_left, ex.boxes[i][0]);
          cur.ink_right = std::max(cur.ink_right, ex.boxes[i][2]);
          ++cur.ink_chars;
        }
      }
      cur.invisible =
          obj(cur.members.front()).render_mode == 3 || obj(cur.members.front()).render_mode == 7;
      cur.text = line_text(ex, members);
      cur.container = obj(cur.members.front()).container;
      cur.baseline = normal_of(obj(cur.members.front()));
      cur.size = obj(cur.members.front()).eff_size;
      // 서식 구간 (#239): 진행 방향 순 이웃 객체의 글꼴 포인터·크기·RGB 가 같으면 한 구간
      {
        std::map<FPDF_PAGEOBJECT, int> run_of;
        for (int m = 0; m < static_cast<int>(cur.members.size()); ++m) {
          const auto& o = obj(cur.members[static_cast<std::size_t>(m)]);
          bool same = false;
          if (!cur.runs.empty()) {
            const auto& p = obj(cur.members[static_cast<std::size_t>(m - 1)]);
            same = p.font == o.font && std::abs(p.eff_size - o.eff_size) <= 0.01 && p.r == o.r &&
                   p.g == o.g && p.b == o.b;
          }
          if (same) {
            cur.runs.back().end = m + 1;
          } else {
            if (!cur.runs.empty()) {
              const auto& p = obj(cur.members[static_cast<std::size_t>(m - 1)]);
              cur.runs.back().gap = along_range(o).first - along_range(p).second;
            }
            cur.runs.push_back({m, m + 1, {}, false, 0.0, 1e18, -1e18, 0});
          }
          run_of[o.handle] = static_cast<int>(cur.runs.size()) - 1;
        }
        cur.runs_consistent = fill_run_texts(ex, run_of, cur.runs);
        for (const auto& [from, to] : segments) {  // 구간 잉크 폭 (#242)
          for (std::size_t i = from; i < to; ++i) {
            if (!ex.has_box[i]) continue;
            const auto it = run_of.find(ex.char_obj[i]);
            if (it == run_of.end()) continue;
            auto& run = cur.runs[static_cast<std::size_t>(it->second)];
            run.ink_left = std::min(run.ink_left, ex.boxes[i][0]);
            run.ink_right = std::max(run.ink_right, ex.boxes[i][2]);
            ++run.ink_chars;
          }
        }
        if (cur.runs_consistent) {
          std::u32string joined;
          for (const auto& run : cur.runs) {
            joined += run.text;
            if (run.gap_space) joined += U' ';
          }
          cur.runs_consistent = trim(joined) == cur.text;
        }
      }
      out.lines.push_back(std::move(cur));
      cur = AnalyzedLine{};
      cur_end = -1e18;
    };
    for (int i : band) {
      const auto& o = obj(i);
      const auto [lo, hi] = along_range(o);
      if (!cur.members.empty() && lo - cur_end > 1.5 * std::max(cur.eff_size, o.eff_size)) flush();
      if (cur.members.empty()) {
        cur.dir_x = o.dir_x;
        cur.dir_y = o.dir_y;
        cur.left = cur.bottom = 1e18;
        cur.right = cur.top = -1e18;
      }
      cur.members.push_back(i);
      cur.eff_size = std::max(cur.eff_size, o.eff_size);
      if (o.has_bounds) {
        cur.left = std::min(cur.left, o.left);
        cur.right = std::max(cur.right, o.right);
        cur.bottom = std::min(cur.bottom, o.bottom);
        cur.top = std::max(cur.top, o.top);
      }
      cur_end = std::max(cur_end, hi);
    }
    flush();
  }
  return out;
}

bool ends_with_number(const std::u32string& text) {
  std::size_t end = text.size();
  while (end > 0 && (text[end - 1] == U' ' || text[end - 1] == U'.' || text[end - 1] == U'\u00B7' ||
                     text[end - 1] == U'\u2026'))
    --end;
  std::size_t begin = end;
  while (begin > 0 && text[begin - 1] >= U'0' && text[begin - 1] <= U'9') --begin;
  // 숫자만 있고 바로 앞이 낱말 경계(공백·점·줄 시작)여야 쪽 번호다 ("v2" 같은 낱말 끝 숫자는
  // 아니다)
  return begin < end && (begin == 0 || text[begin - 1] == U' ' || text[begin - 1] == U'.' ||
                         text[begin - 1] == U'\u00B7' || text[begin - 1] == U'\u2026');
}

namespace {

bool horizontal_line(const AnalyzedLine& l) {
  // 가로 줄만 (사용자 좌표 기준). 잉크가 없는 줄은 문단을 끊지도 잇지도 않는다
  return !l.members.empty() && l.ink_chars > 0 && std::abs(l.dir_y) <= 0.01 && l.dir_x >= 0;
}

std::vector<int> reading_order(const PageAnalysis& analysis) {
  const auto& lines = analysis.lines;
  std::vector<int> order;
  for (int i = 0; i < static_cast<int>(lines.size()); ++i)
    if (horizontal_line(lines[static_cast<std::size_t>(i)])) order.push_back(i);
  std::sort(order.begin(), order.end(), [&](int a, int b) {
    const auto& la = lines[static_cast<std::size_t>(a)];
    const auto& lb = lines[static_cast<std::size_t>(b)];
    if (la.container != lb.container) return la.container < lb.container;
    if (std::abs(la.baseline - lb.baseline) > 1e-6) return la.baseline > lb.baseline;
    return la.ink_left < lb.ink_left;
  });
  return order;
}

// 공백 없이 줄을 바꾸는 글자 (한자·가나). 한글은 낱말 사이에 공백을 쓴다
bool breaks_without_space(char32_t c) {
  return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x4DBF) ||
         (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF);
}

// 줄바꿈으로 이어진 줄인가 (산문 확인의 한 줄 — #252, #353): 줄바꿈 자리(공백, 또는 한자·가나)가
// 있고 "꽉 찬" 줄이다 — 다음 줄 첫 낱말이 그 줄 끝에 들어갈 수 없을 만큼. room 은 그 줄이 쓸 수
// 있는 폭 (왼쪽 정렬은 줄 시작 ~ 문단 오른쪽 끝, 오른쪽·가운데는 문단 폭)
bool wraps_into_next(const AnalyzedLine& line, const AnalyzedLine& next, double room) {
  if (std::none_of(line.text.begin(), line.text.end(),
                   [](char32_t c) { return c == U' ' || breaks_without_space(c); }))
    return false;
  std::size_t word = std::min(next.text.find(U' '), next.text.size());
  if (!next.text.empty() && breaks_without_space(next.text.front())) word = 1;
  const double next_width = next.ink_right - next.ink_left;
  const double first_word = next.text.empty() ? 0.0
                                              : next_width * static_cast<double>(word) /
                                                    static_cast<double>(next.text.size());
  const double em = std::max(line.size, 1.0);
  const double width = line.ink_right - line.ink_left;
  // 줄바꿈으로 생긴 줄은 쓸 수 있는 폭을 대부분 채우거나, 덜 찼다면 다음 첫 낱말이 그 빈자리보다 길
  // 뿐 폭에 비해 짧다(폭의 절반 이하 — 좁은 단의 긴 낱말: 72% + 다음 낱말 23%, 한글 72% + 47%).
  // 다음 첫 낱말이 폭의 큰 몫인데 줄이 덜 찼으면 줄바꿈이 아니라 따로 놓은 줄이다 — 가운데 정렬
  // 제목 "SELVAS AI"(폭의 66%) / "COMPANY PROFILE"(첫 낱말이 폭의 63%) (#353)
  constexpr double kFullFill = 0.75, kShortWord = 0.5;
  if (width < kFullFill * room && first_word > kShortWord * room) return false;
  return width + 0.25 * em + first_word >= room - 0.5 * em;
}

// 모든 줄이 숫자로 끝나면 목차·쪽 번호 열이다 (#264)
bool all_end_with_number(const std::vector<AnalyzedLine>& lines, const std::vector<int>& members) {
  return std::all_of(members.begin(), members.end(), [&](int i) {
    return ends_with_number(lines[static_cast<std::size_t>(i)].text);
  });
}

// 2차 통과의 산문 확인: 마지막 줄을 뺀 모든 줄이 다음 줄로 이어져야 한다
bool aligned_paragraph_is_prose(const std::vector<AnalyzedLine>& lines,
                                const AnalyzedParagraph& para) {
  if (all_end_with_number(lines, para.lines)) return false;
  const double width = para.right - para.left;
  for (std::size_t k = 0; k + 1 < para.lines.size(); ++k) {
    // 가운데·오른쪽 맞춤은 들여쓰기가 없어 줄바꿈 줄은 폭을 거의 채운다 — 짧은 첫 줄 + 긴 둘째 줄은
    // 가운데 정렬 제목이다 ("SELVAS AI" 50% / "COMPANY PROFILE", #353)
    const auto& line = lines[static_cast<std::size_t>(para.lines[k])];
    if (line.ink_right - line.ink_left < 0.75 * width) return false;
    if (!wraps_into_next(lines[static_cast<std::size_t>(para.lines[k])],
                         lines[static_cast<std::size_t>(para.lines[k + 1])],
                         para.right - para.left))
      return false;
  }
  return true;
}

// 1차 통과의 산문 확인 (#353): 왼쪽이 맞고 행간이 일정한 묶음을 다음 줄로 이어지지 않는 줄(문단 끝)
// 에서 끊는다. 표의 라벨·값 열은 줄마다 끊겨 한 줄짜리만 남아 문단이 아니다. 문단 사이에 빈 줄도
// 들여쓰기도 없는 글은 문단마다 나뉜다 (예전에는 한 문단으로 묶여 리플로우가 문단을 이었다)
// 표 칸 (#353): 줄이 셋 이하이고 행간이 넓으며(1.75em 이상 — 표 행은 칸 여백이 있다, 본문은
// 1.2~1.5em) 모든 줄의 같은 기준선에 문단 가로 범위 밖의 다른 줄(옆 열의 칸)이 있으면 표의 한
// 열이다. 두 줄짜리는 첫 줄이 곧 가장 긴 줄이라 꽉 찬 줄 검사로 거를 수 없다 — 이름 열 "Company
// Name/CEO"
bool looks_like_table_cells(const std::vector<AnalyzedLine>& lines, const AnalyzedParagraph& para) {
  if (para.lines.size() < 2 || para.lines.size() > 3) return false;
  const double em = std::max(lines[static_cast<std::size_t>(para.lines.front())].size, 1.0);
  if (para.leading < 1.75 * em) return false;
  for (const int i : para.lines) {
    const auto& l = lines[static_cast<std::size_t>(i)];
    bool neighbour = false;
    for (std::size_t j = 0; j < lines.size() && !neighbour; ++j) {
      const auto& o = lines[j];
      if (std::find(para.lines.begin(), para.lines.end(), static_cast<int>(j)) != para.lines.end())
        continue;
      if (o.ink_chars == 0 || std::abs(o.dir_y) > 1e-3 || o.dir_x <= 0) continue;
      neighbour = std::abs(o.baseline - l.baseline) <= 0.25 * em &&
                  (o.ink_right <= para.left || o.ink_left >= para.right);
    }
    if (!neighbour) return false;
  }
  return true;
}

std::vector<AnalyzedParagraph> split_left_paragraph(const std::vector<AnalyzedLine>& lines,
                                                    const AnalyzedParagraph& group) {
  std::vector<AnalyzedParagraph> out;
  const auto emit = [&](std::size_t from, std::size_t to) {  // [from, to)
    if (to - from < 2) return;
    AnalyzedParagraph para;
    para.align = AnalyzedAlign::kLeft;
    para.lines.assign(group.lines.begin() + static_cast<std::ptrdiff_t>(from),
                      group.lines.begin() + static_cast<std::ptrdiff_t>(to));
    if (all_end_with_number(lines, para.lines)) return;
    const auto& first = lines[static_cast<std::size_t>(para.lines.front())];
    const auto& last = lines[static_cast<std::size_t>(para.lines.back())];
    para.first_left = para.left = first.ink_left;
    para.right = first.ink_right;
    for (const int i : para.lines) {
      const auto& l = lines[static_cast<std::size_t>(i)];
      para.left = std::min(para.left, l.ink_left);
      para.right = std::max(para.right, l.ink_right);
    }
    para.leading = (first.baseline - last.baseline) / static_cast<double>(para.lines.size() - 1);
    if (looks_like_table_cells(lines, para)) return;
    // 가운데 정렬 두 줄 제목: 첫 줄이 들여쓰기만큼 오른쪽에서도 떨어져 있으면(좌우 대칭) 들여쓴
    // 문단의 첫 줄이 아니다 — 줄바꿈된 첫 줄의 오른쪽 여백은 다음 낱말 폭에 따라 제멋대로다
    if (para.lines.size() == 2) {
      const double em = std::max(first.size, 1.0);
      const double indent = first.ink_left - para.left;
      const double right_gap = para.right - first.ink_right;
      if (indent > 0.5 * em && std::abs(indent - right_gap) <= 0.25 * em) return;
    }
    out.push_back(std::move(para));
  };
  std::size_t start = 0;
  for (std::size_t k = 0; k + 1 < group.lines.size(); ++k) {
    const auto& line = lines[static_cast<std::size_t>(group.lines[k])];
    if (!wraps_into_next(line, lines[static_cast<std::size_t>(group.lines[k + 1])],
                         group.right - line.ink_left)) {
      emit(start, k + 1);
      start = k + 1;
    }
  }
  emit(start, group.lines.size());
  return out;
}

struct OpenParagraph {
  AnalyzedParagraph para;
  int container = -1;
  double last_baseline = 0.0, size = 0.0;
  double lo = 0.0, hi = 0.0;  // 가로 범위 (잉크)
  double first_right = 0.0, first_center = 0.0;
  bool aligned = false;  // 둘째 줄에서 정렬을 정했다 (가운데·오른쪽 통과)
  bool closed = false;
};

// 1차 통과 (#248): 왼쪽 정렬선. 닫을 때 문단 끝 줄에서 나눈다 (#353)
std::vector<AnalyzedParagraph> find_left_paragraphs(const PageAnalysis& analysis,
                                                    const std::vector<bool>& eligible) {
  const auto& lines = analysis.lines;
  std::vector<OpenParagraph> open;
  std::vector<AnalyzedParagraph> out;
  const auto close = [&](OpenParagraph& p) {
    if (p.closed) return;
    p.closed = true;
    if (p.para.lines.size() < 2) return;
    for (auto& para : split_left_paragraph(lines, p.para)) out.push_back(std::move(para));
  };
  for (const int i : reading_order(analysis)) {
    const auto& l = lines[static_cast<std::size_t>(i)];
    const bool ok = i < static_cast<int>(eligible.size()) && eligible[static_cast<std::size_t>(i)];
    const double em = std::max(l.size, 1.0);
    OpenParagraph* taken = nullptr;
    for (auto& p : open) {
      if (p.closed || p.container != l.container) continue;
      const bool overlaps = l.ink_left < p.hi && l.ink_right > p.lo;
      const double delta = p.last_baseline - l.baseline;
      if (delta > 2.5 * std::max(p.size, em)) {  // 너무 멀다 — 이 문단은 끝났다
        close(p);
        continue;
      }
      bool fits = ok && taken == nullptr && delta > 0.0 && overlaps &&
                  std::abs(l.size - p.size) <= 0.1 * p.size;
      if (fits) {
        if (p.para.lines.size() == 1) {
          const double indent = p.para.first_left - l.ink_left;
          fits = delta >= 1.0 * p.size && indent >= -0.5 * em && indent <= 4.0 * em;
        } else {
          fits = std::abs(delta - p.para.leading) <= 0.1 * p.para.leading &&
                 std::abs(l.ink_left - p.para.left) <= 0.5 * em;
        }
      }
      if (fits) {
        taken = &p;
      } else if (overlaps && delta > 0.0) {
        close(p);  // 가로로 겹치는 다른 줄이 사이에 끼었다
      }
    }
    if (taken != nullptr) {
      auto& p = *taken;
      const double delta = p.last_baseline - l.baseline;
      const std::size_t n = p.para.lines.size();
      if (n == 1) {
        p.para.left = std::min(l.ink_left, p.para.first_left);
        p.para.leading = delta;
      } else {
        p.para.left = std::min(p.para.left, l.ink_left);
        p.para.leading =
            (p.para.leading * static_cast<double>(n - 1) + delta) / static_cast<double>(n);
      }
      p.para.lines.push_back(i);
      p.para.right = std::max(p.para.right, l.ink_right);
      p.last_baseline = l.baseline;
      p.lo = std::min(p.lo, l.ink_left);
      p.hi = std::max(p.hi, l.ink_right);
      continue;
    }
    if (!ok) continue;
    OpenParagraph p;
    p.para.lines = {i};
    p.para.first_left = p.para.left = l.ink_left;
    p.para.right = l.ink_right;
    p.container = l.container;
    p.last_baseline = l.baseline;
    p.size = l.size;
    p.lo = l.ink_left;
    p.hi = l.ink_right;
    open.push_back(std::move(p));
  }
  for (auto& p : open) close(p);
  return out;
}

// 2차 통과 (#252): 왼쪽 문단에 들지 않은 줄을 오른쪽 끝선(우선) 또는 가운데선으로. 정렬은 둘째
// 줄에서 정하고 이후 줄은 첫 줄의 그 선 ±0.5em. 왼쪽 문단 줄은 끼어든 "다른 줄" 로만 쓰인다.
// 산문 확인(aligned_paragraph_is_prose)으로 제목 + 다음 줄, 표 머리 같은 우연한 가운데 정렬을
// 거른다
std::vector<AnalyzedParagraph> find_aligned_paragraphs(const PageAnalysis& analysis,
                                                       const std::vector<bool>& eligible,
                                                       const std::vector<bool>& in_left) {
  const auto& lines = analysis.lines;
  std::vector<OpenParagraph> open;
  std::vector<AnalyzedParagraph> out;
  const auto close = [&](OpenParagraph& p) {
    if (p.closed) return;
    p.closed = true;
    if (p.para.lines.size() >= 2 && aligned_paragraph_is_prose(lines, p.para) &&
        !looks_like_table_cells(lines, p.para))
      out.push_back(p.para);
  };
  const auto at = [](const std::vector<bool>& v, int i) {
    return i < static_cast<int>(v.size()) && v[static_cast<std::size_t>(i)];
  };
  for (const int i : reading_order(analysis)) {
    const auto& l = lines[static_cast<std::size_t>(i)];
    const bool ok = at(eligible, i) && !at(in_left, i);
    const double em = std::max(l.size, 1.0);
    const double center = 0.5 * (l.ink_left + l.ink_right);
    OpenParagraph* taken = nullptr;
    AnalyzedAlign chosen = AnalyzedAlign::kLeft;
    for (auto& p : open) {
      if (p.closed || p.container != l.container) continue;
      const bool overlaps = l.ink_left < p.hi && l.ink_right > p.lo;
      const double delta = p.last_baseline - l.baseline;
      if (delta > 2.5 * std::max(p.size, em)) {
        close(p);
        continue;
      }
      bool fits = ok && taken == nullptr && delta > 0.0 && overlaps &&
                  std::abs(l.size - p.size) <= 0.1 * p.size;
      AnalyzedAlign align = p.para.align;
      if (fits) {
        const bool right_ok = std::abs(l.ink_right - p.first_right) <= 0.5 * em;
        const bool center_ok = std::abs(center - p.first_center) <= 0.5 * em;
        if (!p.aligned) {
          fits = delta >= 1.0 * p.size && (right_ok || center_ok);
          align = right_ok ? AnalyzedAlign::kRight : AnalyzedAlign::kCenter;
        } else {
          fits = std::abs(delta - p.para.leading) <= 0.1 * p.para.leading &&
                 (p.para.align == AnalyzedAlign::kRight ? right_ok : center_ok);
        }
      }
      if (fits) {
        taken = &p;
        chosen = align;
      } else if (overlaps && delta > 0.0) {
        close(p);
      }
    }
    if (taken != nullptr) {
      auto& p = *taken;
      const double delta = p.last_baseline - l.baseline;
      const std::size_t n = p.para.lines.size();
      p.para.leading =
          n == 1 ? delta
                 : (p.para.leading * static_cast<double>(n - 1) + delta) / static_cast<double>(n);
      p.para.align = chosen;
      p.aligned = true;
      p.para.lines.push_back(i);
      p.para.left = std::min(p.para.left, l.ink_left);
      p.para.first_left = p.para.left;
      p.para.right = std::max(p.para.right, l.ink_right);
      p.last_baseline = l.baseline;
      p.lo = std::min(p.lo, l.ink_left);
      p.hi = std::max(p.hi, l.ink_right);
      continue;
    }
    if (!ok) continue;
    OpenParagraph p;
    p.para.lines = {i};
    p.para.first_left = p.para.left = l.ink_left;
    p.para.right = l.ink_right;
    p.container = l.container;
    p.last_baseline = l.baseline;
    p.size = l.size;
    p.lo = l.ink_left;
    p.hi = l.ink_right;
    p.first_right = l.ink_right;
    p.first_center = center;
    open.push_back(std::move(p));
  }
  for (auto& p : open) close(p);
  return out;
}

}  // namespace

std::vector<AnalyzedParagraph> find_paragraphs(const PageAnalysis& analysis,
                                               const std::vector<bool>& eligible) {
  std::vector<AnalyzedParagraph> out = find_left_paragraphs(analysis, eligible);
  // 두 줄인데 첫 줄이 들어가 있고 두 줄의 오른쪽 끝이 같으면 들여쓴 왼쪽 문단이 아니라 오른쪽
  // 맞춤의 앞 두 줄이다 (오른쪽 맞춤 셋째 줄은 왼쪽이 달라 1차에서 끊긴다) — 2차 통과에 넘긴다. 세
  // 줄 이상은 마지막 줄이 우연히 오른쪽 끝에 닿은 양쪽 맞춤일 수 있어 그대로 둔다
  std::erase_if(out, [&](const AnalyzedParagraph& para) {
    if (para.lines.size() != 2) return false;
    const auto& first = analysis.lines[static_cast<std::size_t>(para.lines.front())];
    const double em = std::max(first.size, 1.0);
    if (para.first_left - para.left <= 0.5 * em) return false;
    for (const int i : para.lines)
      if (std::abs(analysis.lines[static_cast<std::size_t>(i)].ink_right - para.right) > 0.5 * em)
        return false;
    return true;
  });
  std::vector<bool> in_left(analysis.lines.size(), false);
  for (const auto& para : out)
    for (const int i : para.lines) in_left[static_cast<std::size_t>(i)] = true;
  for (auto& para : find_aligned_paragraphs(analysis, eligible, in_left))
    out.push_back(std::move(para));
  std::sort(out.begin(), out.end(),
            [&](const auto& a, const auto& b) { return a.lines.front() < b.lines.front(); });
  return out;
}

std::vector<GlyphInfo> collect_glyphs(FPDF_TEXTPAGE tp, const PageAnalysis& analysis) {
  std::vector<GlyphInfo> out;
  std::map<FPDF_PAGEOBJECT, int> object_of;
  for (int i = 0; i < static_cast<int>(analysis.objects.size()); ++i)
    object_of[analysis.objects[static_cast<std::size_t>(i)].handle] = i;
  std::map<int, int> next_index;  // 객체 → 다음 코드 순번
  std::map<int, std::pair<double, double>> first_origin;
  const int n = FPDFText_CountChars(tp);
  for (int i = 0; i < n; ++i) {
    const char32_t c = static_cast<char32_t>(FPDFText_GetUnicode(tp, i));
    if (c == U'\r' || c == U'\n') continue;
    if (FPDFText_IsGenerated(tp, i)) continue;
    FPDF_PAGEOBJECT handle = FPDFText_GetTextObject(tp, i);
    if (handle == nullptr) continue;
    GlyphInfo g;
    const auto it = object_of.find(handle);
    g.object = it == object_of.end() ? -1 : it->second;
    double ox = 0, oy = 0;
    if (!FPDFText_GetCharOrigin(tp, i, &ox, &oy)) continue;
    g.char_index = i;
    g.origin_x = ox;
    g.origin_y = oy;
    g.space = c == U' ';
    double l = 0, r = 0, b = 0, t = 0;
    if (FPDFText_GetCharBox(tp, i, &l, &r, &b, &t) && r > l && t > b) {
      g.has_box = true;
      g.left = l;
      g.right = r;
      g.bottom = b;
      g.top = t;
    }
    // 조각 글자(한 코드 → 여러 유니코드): 같은 객체에서 원점이 직전 글리프와 같으면 합친다.
    // /ActualText 객체는 글자 전부를 한 조각으로(객체 사각형 전체가 상자) — 코드와 대응이 없다
    const bool actual_text =
        g.object >= 0 && analysis.objects[static_cast<std::size_t>(g.object)].actual_text;
    if (!out.empty() && out.back().object == g.object && g.object >= 0 &&
        (actual_text || (std::abs(out.back().origin_x - ox) < 1e-6 &&
                         std::abs(out.back().origin_y - oy) < 1e-6))) {
      if (g.has_box && !out.back().has_box) {
        out.back().has_box = true;
        out.back().left = g.left;
        out.back().right = g.right;
        out.back().bottom = g.bottom;
        out.back().top = g.top;
      } else if (g.has_box && actual_text) {
        out.back().left = std::min(out.back().left, g.left);
        out.back().right = std::max(out.back().right, g.right);
        out.back().bottom = std::min(out.back().bottom, g.bottom);
        out.back().top = std::max(out.back().top, g.top);
      }
      out.back().space = out.back().space && g.space;
      ++out.back().char_count;
      continue;
    }
    if (g.object >= 0) {
      g.index = next_index[g.object]++;
      const auto& o = analysis.objects[static_cast<std::size_t>(g.object)];
      auto f = first_origin.find(g.object);
      if (f == first_origin.end()) f = first_origin.emplace(g.object, std::make_pair(ox, oy)).first;
      const double ax = o.matrix[0], ay = o.matrix[1];
      const double len2 = ax * ax + ay * ay;
      g.pos = len2 > 0 ? ((ox - f->second.first) * ax + (oy - f->second.second) * ay) / len2 : 0.0;
    }
    out.push_back(g);
  }
  return out;
}

std::vector<LineChar> line_chars(FPDF_TEXTPAGE text_page, const PageAnalysis& analysis,
                                 const AnalyzedLine& line, const std::vector<GlyphInfo>& glyphs) {
  std::set<FPDF_PAGEOBJECT> members;
  for (const int k : line.members)
    members.insert(analysis.objects[static_cast<std::size_t>(k)].handle);
  std::vector<int> source;
  const std::u32string text = line_text(extract(text_page), members, &source);
  std::map<int, int> glyph_at;  // 추출 순번 → 글리프
  for (std::size_t g = 0; g < glyphs.size(); ++g)
    glyph_at[glyphs[g].char_index] = static_cast<int>(g);
  std::vector<LineChar> out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto it = source[i] < 0 ? glyph_at.end() : glyph_at.find(source[i]);
    out.push_back({text[i], it == glyph_at.end() ? -1 : it->second});
  }
  return out;
}

int glyph_count_of(const std::vector<GlyphInfo>& glyphs, int object) {
  int n = 0;
  for (const GlyphInfo& g : glyphs)
    if (g.object == object) ++n;
  return n;
}

std::string line_id_of(const PageAnalysis& analysis, const AnalyzedLine& line) {
  const auto& first = analysis.objects[static_cast<std::size_t>(line.members.front())];
  std::string id = first.container < 0 ? "p" : "f" + std::to_string(first.container);
  id += "/" + std::to_string(first.index) + "/";
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx",
                static_cast<unsigned long long>(onpdf::fnv1a64(line.text)));
  return id + hex;
}

bool font_covers(FPDF_FONT font, const std::u32string& chars) {
  if (font == nullptr) return false;
  // 없는 글자의 서명(.notdef): 사용자 정의 영역(U+E000)과 cmap 에 거의 없는 U+10FFFD 두 곳을 찍는다
  // — PUA 에 진짜 글리프가 있는 글꼴(기호·옛 한글)에서도 하나는 .notdef 가 된다 (리뷰 I4)
  const GlyphSig probes[2] = {glyph_signature(font, 0xE000), glyph_signature(font, 0x10FFFD)};
  for (char32_t c : chars) {
    if (is_space(c) || c == U'\n' || c == U'\r') continue;
    const GlyphSig s = glyph_signature(font, c);
    if (s.segments <= 0) return false;
    for (const GlyphSig& notdef : probes) {
      if (notdef.segments > 0 && s == notdef) return false;
    }
  }
  return true;
}

std::string utf32_to_utf8(const std::u32string& s) {
  std::string out;
  for (char32_t cp : s) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }
  return out;
}

std::u32string utf8_to_utf32(std::string_view s) {
  std::u32string out;
  for (std::size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    char32_t cp = 0;
    std::size_t n = 1;
    if (c < 0x80) {
      cp = c;
    } else if ((c & 0xE0) == 0xC0) {
      cp = c & 0x1F;
      n = 2;
    } else if ((c & 0xF0) == 0xE0) {
      cp = c & 0x0F;
      n = 3;
    } else {
      cp = c & 0x07;
      n = 4;
    }
    for (std::size_t k = 1; k < n && i + k < s.size(); ++k)
      cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += n;
    out += cp;
  }
  return out;
}

}  // namespace onpdf::engine::detail

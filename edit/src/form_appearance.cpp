#include "onpdf/edit/form_appearance.h"

#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

namespace onpdf::edit {
namespace detail {
namespace {

// PDFium cpvt_variabletext.cpp kFontSizeSteps — 여러 줄은 앞 1/4 (최대 12pt)
constexpr std::array<int, 25> kFontSizeSteps{4,  6,  8,  9,  10, 12, 14, 18,  20,  25,  30,  35, 40,
                                             45, 50, 55, 60, 70, 80, 90, 100, 110, 120, 130, 144};

// 글리프 전진폭 캐시 — FontFace::advance_1000 은 호출마다 hb_font 를 만든다. 자동 크기는 단계 ×
// 글자 수만큼 묻는다
class Advances {
 public:
  explicit Advances(const FontFace& face) : face_(face) {}
  int operator()(std::uint32_t gid) {
    auto [it, inserted] = cache_.try_emplace(gid, 0);
    if (inserted) it->second = face_.advance_1000(gid);
    return it->second;
  }
  double width(const std::vector<ShapedGlyph>& glyphs, double size) {
    double units = 0.0;
    for (const ShapedGlyph& g : glyphs) units += (*this)(g.gid);
    return units * size / 1000.0;
  }

 private:
  const FontFace& face_;
  std::unordered_map<std::uint32_t, int> cache_;
};

// 단계표에서 "넘치지 않는 가장 큰 값" — PDFium GetAutoFontSize 와 같은 경계 처리
template <typename Bigger>
double auto_size(std::size_t steps, Bigger&& bigger) {
  for (std::size_t i = 0; i < steps; ++i) {
    if (bigger(static_cast<double>(kFontSizeSteps[i])))
      return static_cast<double>(kFontSizeSteps[i == 0 ? 0 : i - 1]);
  }
  return static_cast<double>(kFontSizeSteps[steps - 1]);
}

double align_x(int quadding, double left, double width, double text_width) {
  if (quadding == 1) return left + (width - text_width) / 2.0;
  if (quadding == 2) return left + width - text_width;
  return left;
}

}  // namespace

std::string pdf_number(double value) {
  long long thousandths = std::llround(value * 1000.0);
  std::string out;
  if (thousandths < 0) {
    out += '-';
    thousandths = -thousandths;
  }
  out += std::to_string(thousandths / 1000);
  long long frac = thousandths % 1000;
  if (frac != 0) {
    char digits[4];
    std::snprintf(digits, sizeof digits, "%03lld", frac);  // 정수만 — 로캘 무관
    std::string f = digits;
    while (!f.empty() && f.back() == '0') f.pop_back();
    out += '.' + f;
  }
  return out == "-0" ? "0" : out;
}

BodyLayout layout_body(const FontFace& face, const engine::FormAppearanceRequest& r) {
  BodyLayout out;
  Advances advance(face);
  double inset = std::max(r.inset, 0.0);
  if (r.width - 2 * inset <= 0.0 || r.height - 2 * inset <= 0.0) inset = 0.0;
  out.clip_x = r.origin_x + inset;
  out.clip_y = r.origin_y + inset;
  out.clip_w = std::max(r.width - 2 * inset, 0.0);
  out.clip_h = std::max(r.height - 2 * inset, 0.0);
  const FontMetrics m = face.metrics({});
  const double asc1 = m.ascent / 1000.0;  // 크기 1 당
  const double desc1 = -m.descent / 1000.0;
  const double line1 = asc1 + desc1;

  if (r.multiline) {
    auto lay = [&](double size) {
      return layout_text(face, r.value, size, {0.0, 0.0}, line1, out.clip_w);
    };
    double size = r.font_size;
    if (size <= 0.0) {
      size = auto_size(kFontSizeSteps.size() / 4, [&](double s) {
        const TextLayout t = lay(s);
        double widest = 0.0;
        for (const auto& l : t.lines) widest = std::max(widest, advance.width(l.glyphs, s));
        return widest > out.clip_w || static_cast<double>(t.lines.size()) * line1 * s > out.clip_h;
      });
    }
    out.size = size;
    const TextLayout t = lay(size);
    double baseline = out.clip_y + out.clip_h - asc1 * size;
    for (const LaidOutLine& l : t.lines) {
      BodyLine line;
      line.y = baseline;
      double x = align_x(r.quadding, out.clip_x, out.clip_w, advance.width(l.glyphs, size));
      for (const ShapedGlyph& g : l.glyphs) {
        line.glyphs.push_back({g.gid, g.text, x});
        x += advance(g.gid) * size / 1000.0;
      }
      if (!line.glyphs.empty()) out.lines.push_back(std::move(line));
      baseline -= line1 * size;
    }
    return out;
  }

  // 한 줄 칸은 줄바꿈을 그리지 않는다 → 공백
  std::string text = r.value;
  std::replace(text.begin(), text.end(), '\n', ' ');
  ShapedText shaped = face.shape(text, 1000.0);
  if (r.comb && static_cast<int>(shaped.glyphs.size()) > r.max_len)
    shaped.glyphs.resize(static_cast<std::size_t>(r.max_len));
  const double cell = r.comb ? out.clip_w / r.max_len : 0.0;
  double size = r.font_size;
  if (size <= 0.0) {
    size = auto_size(kFontSizeSteps.size(), [&](double s) {
      if (line1 * s > out.clip_h) return true;
      if (r.comb) {
        for (const ShapedGlyph& g : shaped.glyphs)
          if (advance(g.gid) * s / 1000.0 > cell) return true;
        return false;
      }
      return advance.width(shaped.glyphs, s) > out.clip_w;
    });
  }
  out.size = size;
  BodyLine line;
  line.y = out.clip_y + (out.clip_h - line1 * size) / 2.0 + desc1 * size;
  if (r.comb) {
    for (std::size_t i = 0; i < shaped.glyphs.size(); ++i) {
      const ShapedGlyph& g = shaped.glyphs[i];
      const double w = advance(g.gid) * size / 1000.0;
      line.glyphs.push_back(
          {g.gid, g.text, out.clip_x + cell * static_cast<double>(i) + (cell - w) / 2.0});
    }
  } else {
    double x = align_x(r.quadding, out.clip_x, out.clip_w, advance.width(shaped.glyphs, size));
    for (const ShapedGlyph& g : shaped.glyphs) {
      line.glyphs.push_back({g.gid, g.text, x});
      x += advance(g.gid) * size / 1000.0;
    }
  }
  if (!line.glyphs.empty()) out.lines.push_back(std::move(line));
  return out;
}

}  // namespace detail

FontFormAppearanceBuilder::FontFormAppearanceBuilder(std::shared_ptr<const FontFace> face)
    : face_(std::move(face)) {}

Result<engine::FormAppearancePlan> FontFormAppearanceBuilder::build(
    std::span<const engine::FormAppearanceRequest> requests) const {
  if (face_ == nullptr) return make_error(ErrorCode::kInvalidArgument, "no font");
  if (face_->is_cff())
    return make_error(ErrorCode::kUnsupported, "form appearances need a TrueType font");
  struct Laid {
    std::size_t request;
    detail::BodyLayout layout;
  };
  std::vector<Laid> laid;
  std::set<std::uint32_t> used;
  for (std::size_t i = 0; i < requests.size(); ++i) {
    if (!face_->missing(requests[i].value).empty()) continue;  // 그 칸은 PDFium AP 그대로
    detail::BodyLayout layout = detail::layout_body(*face_, requests[i]);
    bool notdef = false;
    for (const auto& line : layout.lines)
      for (const auto& g : line.glyphs) {
        if (g.gid == 0) notdef = true;
        used.insert(g.gid);
      }
    if (notdef || layout.lines.empty()) continue;
    laid.push_back({i, std::move(layout)});
  }
  engine::FormAppearancePlan plan;
  if (laid.empty()) return plan;
  detail::Advances advance(*face_);
  const std::vector<std::uint32_t> gids(used.begin(), used.end());
  auto subset = face_->subset(gids);
  if (!subset) return std::unexpected(subset.error());
  const std::string font_name = std::string(engine::kFormAppearanceFont);
  std::vector<std::pair<std::uint32_t, std::u32string>> to_unicode;
  for (const Laid& l : laid) {
    const engine::FormAppearanceRequest& r = requests[l.request];
    const detail::BodyLayout& b = l.layout;
    std::string s = "/Tx BMC\nq\n";
    s += detail::pdf_number(b.clip_x) + " " + detail::pdf_number(b.clip_y) + " " +
         detail::pdf_number(b.clip_w) + " " + detail::pdf_number(b.clip_h) + " re W n\nBT\n";
    s += (r.color_ops.empty() ? std::string("0 g") : r.color_ops) + "\n";
    s += "/" + font_name + " " + detail::pdf_number(b.size) + " Tf\n";
    for (const detail::BodyLine& line : b.lines) {
      // 기본 전진폭으로 이어진 줄은 한 Tj (뷰어가 /W 로 같은 자리에 놓는다 — 복사·검색도 한
      // 덩어리), 콤처럼 칸마다 놓인 글자는 글자마다 Tm
      std::string hex;
      double expect_x = line.glyphs.front().x;
      bool contiguous = true;
      for (const detail::BodyGlyph& g : line.glyphs) {
        if (std::abs(g.x - expect_x) > 0.001) contiguous = false;
        expect_x = g.x + advance(g.gid) * b.size / 1000.0;
      }
      auto cid_hex = [&](std::uint32_t gid) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "%04X", subset->old_to_new.at(gid));
        return std::string(buf);
      };
      if (contiguous) {
        for (const detail::BodyGlyph& g : line.glyphs) hex += cid_hex(g.gid);
        s += "1 0 0 1 " + detail::pdf_number(line.glyphs.front().x) + " " +
             detail::pdf_number(line.y) + " Tm <" + hex + "> Tj\n";
      } else {  // 콤: 칸마다
        for (const detail::BodyGlyph& g : line.glyphs)
          s += "1 0 0 1 " + detail::pdf_number(g.x) + " " + detail::pdf_number(line.y) + " Tm <" +
               cid_hex(g.gid) + "> Tj\n";
      }
      for (const detail::BodyGlyph& g : line.glyphs)
        to_unicode.emplace_back(subset->old_to_new.at(g.gid), g.text);
    }
    s += "ET\nQ\nEMC\n";
    plan.bodies.push_back({l.request, std::move(s)});
  }
  engine::FormAppearanceFont& font = plan.font;
  font.font_file = subset->ttf;
  font.to_unicode = make_to_unicode_cmap(std::move(to_unicode));
  std::map<std::uint32_t, int> widths;
  for (const std::uint32_t gid : gids) widths[subset->old_to_new.at(gid)] = advance(gid);
  font.widths.assign(widths.begin(), widths.end());
  const FontMetrics m = face_->metrics(gids);
  font.ascent = m.ascent;
  font.descent = m.descent;
  font.cap_height = m.cap_height;
  font.bbox = m.bbox;
  // 서브셋 태그(대문자 6자, 규격 9.6.4) — 내용 해시에서 결정적으로
  std::string tag;
  for (std::size_t i = 0; i < 6; ++i) {
    const char c = i < subset->key.size() ? subset->key[i] : '0';
    const int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : 0;
    tag += static_cast<char>('A' + v);
  }
  std::string name = face_->family_name();
  if (const std::string style = face_->style_name(); !style.empty()) name += "-" + style;
  std::erase_if(name, [](char c) {  // PDF 이름에 쓸 수 없는 글자·공백 제거
    return c <= ' ' || c > '~' || c == '/' || c == '(' || c == ')' || c == '<' || c == '>' ||
           c == '[' || c == ']' || c == '{' || c == '}' || c == '%' || c == '#';
  });
  font.base_font = tag + "+" + (name.empty() ? std::string("OnPdf") : name);
  return plan;
}

}  // namespace onpdf::edit

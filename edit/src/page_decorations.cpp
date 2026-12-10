#include "onpdf/edit/page_decorations.h"

#include "onpdf/core/fnv.h"
#include "onpdf/core/page_ranges.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <span>

namespace onpdf::edit {

namespace {

constexpr double kPi = 3.14159265358979323846;

const char* role_of(DecoAnchor anchor) {
  return static_cast<int>(anchor) < 3 ? "header" : "footer";
}

std::string escape(std::string_view text) {
  std::string out;
  for (char c : text) {
    if (c == '\\')
      out += "\\\\";
    else if (c == '\n')
      out += "\\n";
    else
      out += c;
  }
  return out;
}

std::string unescape(std::string_view text) {
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size()) {
      out += text[i + 1] == 'n' ? '\n' : text[i + 1];
      ++i;
    } else {
      out += text[i];
    }
  }
  return out;
}

// 로캘과 무관한 숫자 (리뷰 C1): snprintf("%f") 는 LC_NUMERIC 을 따라 쉼표 소수점 로캘에서 "10,5" 를
// 쓰고, 부동소수 from_chars 는 macOS 13 배포 대상에서 쓸 수 없다(LLVM 20 런타임) — 천분의 일 정수로
std::string number_text(double value) {
  const long long milli = std::llround(std::abs(value) * 1000.0);
  std::string s = (value < 0 && milli != 0 ? "-" : "") + std::to_string(milli / 1000);
  if (const long long frac = milli % 1000; frac != 0) {
    char digits[4];
    std::snprintf(digits, sizeof digits, "%03lld", frac);
    std::string f = digits;
    while (!f.empty() && f.back() == '0') f.pop_back();
    s += "." + f;
  }
  return s;
}

std::string color_text(engine::Color c) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
  return buf;
}

bool parse_color(std::string_view text, engine::Color& out) {
  if (text.size() != 8) return false;
  unsigned v[4];
  for (int i = 0; i < 4; ++i) {
    auto [p, ec] = std::from_chars(text.data() + 2 * i, text.data() + 2 * i + 2, v[i], 16);
    if (ec != std::errc() || p != text.data() + 2 * i + 2) return false;
  }
  out = engine::Color{static_cast<std::uint8_t>(v[0]), static_cast<std::uint8_t>(v[1]),
                      static_cast<std::uint8_t>(v[2]), static_cast<std::uint8_t>(v[3])};
  return true;
}

// number_text 의 짝: [-]정수[.소수(1~3자리)] 만
bool parse_double(std::string_view text, double& out) {
  const bool negative = !text.empty() && text.front() == '-';
  if (negative) text.remove_prefix(1);
  const std::size_t dot = text.find('.');
  const std::string_view whole_part = text.substr(0, dot);
  long long whole = 0;
  auto [p, ec] = std::from_chars(whole_part.data(), whole_part.data() + whole_part.size(), whole);
  if (whole_part.empty() || ec != std::errc() || p != whole_part.data() + whole_part.size())
    return false;
  long long milli = whole * 1000;
  if (dot != std::string_view::npos) {
    std::string_view frac = text.substr(dot + 1);
    if (frac.empty() || frac.size() > 3) return false;
    long long f = 0;
    auto [q, ec2] = std::from_chars(frac.data(), frac.data() + frac.size(), f);
    if (ec2 != std::errc() || q != frac.data() + frac.size()) return false;
    for (std::size_t i = frac.size(); i < 3; ++i) f *= 10;
    milli += f;
  }
  out = static_cast<double>(negative ? -milli : milli) / 1000.0;
  return true;
}

bool parse_int(std::string_view text, int& out) {
  auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
  return ec == std::errc() && p == text.data() + text.size();
}

// 한 줄 글 (머리말·꼬리말·번호는 한 줄 — 줄바꿈은 공백)
std::string one_line(std::string text) {
  std::replace(text.begin(), text.end(), '\n', ' ');
  return text;
}

// 줄 잉크 상자의 중심 (기준선 원점에서 글 방향 거리, 위 방향 거리 — pt). 외곽을 모르면 em 상자
std::pair<double, double> ink_center(const ShapedText& shaped, double size, const FontFace& face) {
  const double em = size / 1000.0;
  double pen = 0.0, left = 1e300, right = -1e300, bottom = 1e300, top = -1e300;
  for (const auto& g : shaped.glyphs) {
    const auto m = face.metrics({g.gid});  // 1000 단위 외곽
    if (m.bbox[2] > m.bbox[0]) {
      left = std::min(left, pen + m.bbox[0] * em);
      right = std::max(right, pen + m.bbox[2] * em);
      bottom = std::min(bottom, m.bbox[1] * em);
      top = std::max(top, m.bbox[3] * em);
    }
    pen += g.x_advance;
  }
  if (!(right > left)) return {shaped.width / 2.0, (shaped.ascent - shaped.descent) / 2.0};
  return {(left + right) / 2.0, (bottom + top) / 2.0};
}

}  // namespace

std::string image_fingerprint(const DecorationImageSource& source) {
  if (const auto* pixels = std::get_if<engine::ImagePixels>(&source)) {
    return fnv1a_hex(std::span<const std::uint8_t>(pixels->bgra)) + ":" +
           std::to_string(pixels->width) + "x" + std::to_string(pixels->height);
  }
  const auto& jpeg = std::get<engine::JpegBytes>(source);
  return fnv1a_hex(std::span<const std::uint8_t>(jpeg.bytes)) + ":" + std::to_string(jpeg.width) +
         "x" + std::to_string(jpeg.height);
}

std::string to_roman(int value, bool upper) {
  if (value < 1 || value > 3999) return std::to_string(value);
  static constexpr std::pair<int, const char*> kTable[] = {
      {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"},
      {40, "xl"},  {10, "x"},   {9, "ix"},  {5, "v"},    {4, "iv"},  {1, "i"}};
  std::string out;
  for (const auto& [n, s] : kTable) {
    while (value >= n) {
      out += s;
      value -= n;
    }
  }
  if (upper)
    for (char& c : out) c = static_cast<char>(c - 'a' + 'A');
  return out;
}

bool PageDecorationSpec::empty() const {
  // 공백·줄바꿈만인 글은 넣을 것이 없다 (리뷰 W1 — 적용하면 "바꿀 것 없음" 오류였다)
  const auto blank = [](const std::string& s) {
    return std::all_of(s.begin(), s.end(),
                       [](char c) { return c == ' ' || c == '\n' || c == '\t'; });
  };
  if (number && !blank(number_format)) return false;
  if (image) return false;
  if (!blank(watermark)) return false;
  return std::all_of(texts.begin(), texts.end(), blank);
}

std::string serialize_decorations(const PageDecorationSpec& s) {
  std::string out = "v=2\n";
  auto put = [&](const char* key, const std::string& value) {
    out += key;
    out += '=';
    out += escape(value);
    out += '\n';
  };
  put("ranges", s.ranges);
  put("subset", s.subset == PageSubset::kOdd    ? "odd"
                : s.subset == PageSubset::kEven ? "even"
                                                : "all");
  put("number", s.number ? "1" : "0");
  put("nfmt", s.number_format);
  put("start", std::to_string(s.start));
  put("nanchor", std::to_string(static_cast<int>(s.number_anchor)));
  for (int i = 0; i < kDecoAnchorCount; ++i)
    put(("t" + std::to_string(i)).c_str(), s.texts[static_cast<std::size_t>(i)]);
  put("size", number_text(s.size));
  put("color", color_text(s.color));
  put("margin", number_text(s.margin));
  put("wm", s.watermark);
  put("wsize", number_text(s.watermark_size));
  put("wangle", number_text(s.watermark_angle));
  put("wcolor", color_text(s.watermark_color));
  if (s.image) {  // (#268) 지문만 — 바이트·경로는 넣지 않는다
    put("img", s.image->fingerprint);
    put("isize", number_text(s.image->size_percent));
    put("iangle", number_text(s.image->angle));
    put("iop", std::to_string(s.image->opacity));
  }
  return out;
}

Result<PageDecorationSpec> parse_decorations(std::string_view text) {
  PageDecorationSpec s;
  bool versioned = false;
  std::map<std::string, std::string> pending_image;  // img 보다 먼저 와도 되게
  auto bad = [](std::string_view key) {
    return make_error(ErrorCode::kInvalidFormat, "decoration config: bad " + std::string(key));
  };
  while (!text.empty()) {
    const auto end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (line.empty()) continue;
    const auto eq = line.find('=');
    if (eq == std::string_view::npos) return bad(line);
    const std::string_view key = line.substr(0, eq);
    const std::string value = unescape(line.substr(eq + 1));
    if (key == "v") {
      if (value != "1" && value != "2")  // v=1(#260)도 읽는다
        return make_error(ErrorCode::kInvalidFormat, "decoration config version");
      versioned = true;
    } else if (key == "ranges") {
      s.ranges = value;
    } else if (key == "subset") {
      s.subset = value == "odd"    ? PageSubset::kOdd
                 : value == "even" ? PageSubset::kEven
                                   : PageSubset::kAll;
    } else if (key == "number") {
      s.number = value == "1";
    } else if (key == "nfmt") {
      s.number_format = value;
    } else if (key == "start") {
      if (!parse_int(value, s.start)) return bad(key);
    } else if (key == "nanchor") {
      int a = 0;
      if (!parse_int(value, a) || a < 0 || a >= kDecoAnchorCount) return bad(key);
      s.number_anchor = static_cast<DecoAnchor>(a);
    } else if (key.size() == 2 && key[0] == 't' && key[1] >= '0' &&
               key[1] < '0' + kDecoAnchorCount) {
      s.texts[static_cast<std::size_t>(key[1] - '0')] = value;
    } else if (key == "size") {
      if (!parse_double(value, s.size) || s.size <= 0) return bad(key);
    } else if (key == "color") {
      if (!parse_color(value, s.color)) return bad(key);
    } else if (key == "margin") {
      if (!parse_double(value, s.margin)) return bad(key);
    } else if (key == "wm") {
      s.watermark = value;
    } else if (key == "wsize") {
      if (!parse_double(value, s.watermark_size) || s.watermark_size < 0) return bad(key);
    } else if (key == "wangle") {
      if (!parse_double(value, s.watermark_angle)) return bad(key);
    } else if (key == "wcolor") {
      if (!parse_color(value, s.watermark_color)) return bad(key);
    } else if (key == "img") {
      if (!value.empty()) {
        DecorationImageRef ref;
        ref.fingerprint = value;
        const auto colon = value.rfind(':');
        const auto x = value.rfind('x');
        if (colon == std::string::npos || x == std::string::npos || x < colon) return bad(key);
        if (!parse_int(std::string_view(value).substr(colon + 1, x - colon - 1), ref.width_px) ||
            !parse_int(std::string_view(value).substr(x + 1), ref.height_px) || ref.width_px <= 0 ||
            ref.height_px <= 0)
          return bad(key);
        s.image = ref;
      }
    } else if (key == "isize" || key == "iangle" || key == "iop") {
      pending_image[std::string(key)] = value;
    }  // 모르는 키는 무시 (뒤 판의 설정)
  }
  if (!versioned) return make_error(ErrorCode::kInvalidFormat, "decoration config: no version");
  if (s.image) {
    for (const auto& [key, value] : pending_image) {
      if (key == "isize" &&
          (!parse_double(value, s.image->size_percent) || s.image->size_percent < 0))
        return bad(key);
      if (key == "iangle" && !parse_double(value, s.image->angle)) return bad(key);
      if (key == "iop" &&
          (!parse_int(value, s.image->opacity) || s.image->opacity < 1 || s.image->opacity > 100))
        return bad(key);
    }
  }
  return s;
}

Result<std::vector<int>> select_decoration_pages(const PageDecorationSpec& spec, int page_count) {
  std::vector<int> pages;
  if (page_count <= 0) return pages;
  std::vector<bool> in(static_cast<std::size_t>(page_count), spec.ranges.empty());
  if (!spec.ranges.empty()) {
    auto ranges = parse_page_ranges(spec.ranges, page_count);
    if (!ranges) return std::unexpected(ranges.error());
    for (const PageRange& r : *ranges)
      for (int p = r.first; p <= r.last; ++p) in[static_cast<std::size_t>(p - 1)] = true;
  }
  for (int p = 0; p < page_count; ++p) {
    if (!in[static_cast<std::size_t>(p)]) continue;
    const bool odd = (p + 1) % 2 == 1;  // 문서 쪽 번호의 홀짝
    if (spec.subset == PageSubset::kOdd && !odd) continue;
    if (spec.subset == PageSubset::kEven && odd) continue;
    pages.push_back(p);
  }
  return pages;
}

std::string expand_placeholders(std::string_view text, int page_number, int last_number,
                                const DecorationContext& context) {
  std::string out;
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '{') {
      const auto close = text.find('}', i);
      if (close != std::string_view::npos) {
        const std::string_view name = text.substr(i + 1, close - i - 1);
        if (name == "page") {
          out += std::to_string(page_number);
        } else if (name == "pages") {
          out += std::to_string(last_number);
        } else if (name == "page:roman" || name == "page:ROMAN") {  // (#268)
          out += to_roman(page_number, name == "page:ROMAN");
        } else if (name == "pages:roman" || name == "pages:ROMAN") {
          out += to_roman(last_number, name == "pages:ROMAN");
        } else if (name == "date") {
          out += context.date;
        } else if (name == "file") {
          out += context.file;
        } else {
          out += text.substr(i, close - i + 1);
        }
        i = close + 1;
        continue;
      }
    }
    out += text[i++];
  }
  return out;
}

std::vector<DecoratedLine> layout_page_decorations(const PageDecorationSpec& spec,
                                                   engine::PageSize page, int page_number,
                                                   int last_number,
                                                   const DecorationContext& context,
                                                   const FontFace& face) {
  std::vector<DecoratedLine> lines;
  // 6칸 글 (쪽 번호는 그 칸 글 뒤에 공백으로 잇는다)
  std::array<std::string, kDecoAnchorCount> texts;
  std::array<bool, kDecoAnchorCount> has_number{};
  for (int i = 0; i < kDecoAnchorCount; ++i) {
    texts[static_cast<std::size_t>(i)] = one_line(expand_placeholders(
        spec.texts[static_cast<std::size_t>(i)], page_number, last_number, context));
  }
  if (spec.number) {
    const auto a = static_cast<std::size_t>(spec.number_anchor);
    const std::string number =
        one_line(expand_placeholders(spec.number_format, page_number, last_number, context));
    texts[a] = texts[a].empty() ? number : texts[a] + " " + number;
    has_number[a] = true;
  }
  for (int i = 0; i < kDecoAnchorCount; ++i) {
    const std::string& text = texts[static_cast<std::size_t>(i)];
    if (text.empty()) continue;
    DecoratedLine line;
    line.role =
        has_number[static_cast<std::size_t>(i)] ? "number" : role_of(static_cast<DecoAnchor>(i));
    line.text = text;
    line.size = spec.size;
    line.color = spec.color;
    line.shaped = face.shape(text, spec.size);
    const bool top = i < 3;
    const int column = i % 3;
    const double y =
        top ? spec.margin + line.shaped.ascent : page.height - spec.margin - line.shaped.descent;
    const double x = column == 0   ? spec.margin
                     : column == 1 ? (page.width - line.shaped.width) / 2.0
                                   : page.width - spec.margin - line.shaped.width;
    line.origin = Point{x, y};
    lines.push_back(std::move(line));
  }
  if (!spec.watermark.empty()) {
    std::vector<std::string> rows;
    for (std::size_t start = 0;;) {
      const auto end = spec.watermark.find('\n', start);
      rows.push_back(
          spec.watermark.substr(start, end == std::string::npos ? std::string::npos : end - start));
      if (end == std::string::npos) break;
      start = end + 1;
    }
    double size = spec.watermark_size;
    if (!(size > 0.0)) {  // 자동: 가장 긴 줄이 쪽 대각선의 60%
      double widest = 0.0;
      for (const auto& row : rows) widest = std::max(widest, face.shape(row, 100.0).width);
      const double diagonal = std::hypot(page.width, page.height);
      size = widest > 0.0 ? 100.0 * 0.6 * diagonal / widest : 72.0;
      size = std::clamp(size, 8.0, 200.0);
    }
    const double theta = spec.watermark_angle * kPi / 180.0;
    const double ux = std::cos(theta), uy = -std::sin(theta);   // 글 방향 (쪽 포인트, y 아래)
    const double vx = -std::sin(theta), vy = -std::cos(theta);  // 위 방향
    const double cx = page.width / 2.0, cy = page.height / 2.0;
    const double leading = size * 1.2;
    const double n = static_cast<double>(rows.size());
    for (std::size_t k = 0; k < rows.size(); ++k) {
      if (rows[k].empty()) continue;
      DecoratedLine line;
      line.role = "watermark";
      line.text = rows[k];
      line.size = size;
      line.color = spec.watermark_color;
      line.angle = spec.watermark_angle;
      line.shaped = face.shape(rows[k], size);
      // 줄 k 의 중심: 가운데에서 아래 방향(−위)으로 (k − (n−1)/2)·행간
      const double offset = (static_cast<double>(k) - (n - 1.0) / 2.0) * leading;
      const double lx = cx - vx * offset, ly = cy - vy * offset;
      // 잉크 상자의 중심을 맞춘다 (글자 외곽 — 대문자만이면 기준선 위 캡 높이의 절반, 앞뒤 옆
      // 여백을 뺀 폭): em 상자로 맞추면 45° 큰 글씨에서 10pt 넘게 어긋났다
      const auto [along, up] = ink_center(line.shaped, size, face);
      line.origin = Point{lx - ux * along - vx * up, ly - uy * along - vy * up};
      lines.push_back(std::move(line));
    }
  }
  return lines;
}

engine::DecorationImagePlacement layout_page_image(const DecorationImageRef& image,
                                                   engine::PageSize page) {
  engine::DecorationImagePlacement out;
  const double aspect =
      image.width_px > 0 ? static_cast<double>(image.height_px) / image.width_px : 1.0;
  double width = image.size_percent > 0.0 ? page.width * image.size_percent / 100.0
                                          : std::min(page.width, page.height) * 0.5;
  out.width = width;
  out.height = width * aspect;
  out.angle = image.angle;
  const double theta = image.angle * kPi / 180.0;
  const double ux = std::cos(theta), uy = -std::sin(theta);   // 가로 방향 (쪽 포인트, y 아래)
  const double vx = -std::sin(theta), vy = -std::cos(theta);  // 위 방향
  const double cx = page.width / 2.0, cy = page.height / 2.0;
  out.origin = Point{cx - ux * out.width / 2.0 - vx * out.height / 2.0,
                     cy - uy * out.width / 2.0 - vy * out.height / 2.0};
  return out;
}

Result<DecorationPlan> plan_decorations(
    const PageDecorationSpec& spec, int page_count,
    const std::function<Result<engine::PageSize>(int)>& page_size,
    const std::function<bool(int)>& refused, const FontFace& face,
    const DecorationContext& context) {
  auto pages = select_decoration_pages(spec, page_count);
  if (!pages) return std::unexpected(pages.error());
  DecorationPlan plan;
  plan.set = engine::make_decoration_set_id();
  plan.targets = *pages;
  if (spec.empty() || pages->empty()) return plan;
  const int last_number = spec.start + static_cast<int>(pages->size()) - 1;
  // 1) 쪽마다 줄 배치 (번호는 대상 쪽 순서 — 건너뛴 위험 쪽도 번호는 센다)
  std::vector<std::pair<int, std::vector<DecoratedLine>>> laid;
  std::u32string missing;
  for (std::size_t k = 0; k < pages->size(); ++k) {
    const int p = (*pages)[k];
    if (refused(p)) {
      ++plan.skipped;
      continue;
    }
    auto size = page_size(p);
    if (!size) return std::unexpected(size.error());
    if (spec.image) {  // 이미지 워터마크 자리 (#268)
      auto placement = layout_page_image(*spec.image, *size);
      placement.page = p;
      plan.images.push_back(placement);
    }
    auto lines = layout_page_decorations(spec, *size, spec.start + static_cast<int>(k), last_number,
                                         context, face);
    for (const auto& line : lines)
      for (char32_t c : face.missing(line.text))
        if (missing.find(c) == std::u32string::npos) missing += c;
    if (!lines.empty()) laid.emplace_back(p, std::move(lines));
  }
  if (!missing.empty()) {
    std::string utf8;
    for (char32_t c : missing) {  // 메시지용 UTF-8
      if (c < 0x80) {
        utf8 += static_cast<char>(c);
      } else if (c < 0x800) {
        utf8 += static_cast<char>(0xC0 | (c >> 6));
        utf8 += static_cast<char>(0x80 | (c & 0x3F));
      } else if (c < 0x10000) {
        utf8 += static_cast<char>(0xE0 | (c >> 12));
        utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        utf8 += static_cast<char>(0x80 | (c & 0x3F));
      } else {
        utf8 += static_cast<char>(0xF0 | (c >> 18));
        utf8 += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        utf8 += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        utf8 += static_cast<char>(0x80 | (c & 0x3F));
      }
    }
    return make_error(ErrorCode::kInvalidArgument, "missing: " + utf8);
  }
  if (laid.empty()) return plan;
  // 2) 글리프 합집합 → 서브셋 하나
  std::vector<std::uint32_t> gids;
  std::map<std::uint32_t, std::u32string> unicode;
  for (const auto& [p, lines] : laid) {
    for (const auto& line : lines) {
      for (const auto& g : line.shaped.glyphs) {
        if (unicode.emplace(g.gid, g.text).second) gids.push_back(g.gid);
      }
    }
  }
  auto subset = face.subset(gids);
  if (!subset) return std::unexpected(subset.error());
  std::vector<std::pair<std::uint32_t, std::u32string>> cid_unicode;
  for (const auto& [gid, text] : unicode)
    cid_unicode.emplace_back(subset->old_to_new.at(gid), text);
  auto font = std::make_shared<engine::EmbeddedFontSpec>();
  font->key = subset->key;
  font->ttf = std::move(subset->ttf);
  font->to_unicode_cmap = make_to_unicode_cmap(std::move(cid_unicode));
  font->cid_to_gid = std::move(subset->cid_to_gid);
  plan.font = font;
  // 3) 쪽마다 엔진 스펙 (설정 원문은 첫 쪽 첫 객체가 아니라 쪽마다 첫 객체 — 쪽을 지워도 남게)
  const std::string config = serialize_decorations(spec);
  for (auto& [p, lines] : laid) {
    engine::TextObjectsSpec page_spec;
    page_spec.shared_font = plan.font;
    engine::DecorationMark mark;
    mark.set = plan.set;
    mark.config = config;
    for (auto& line : lines) {
      engine::TextLineSpec out;
      for (const auto& g : line.shaped.glyphs) out.cids.push_back(subset->old_to_new.at(g.gid));
      out.origin = line.origin;
      out.font_size = line.size;
      out.color = line.color;
      out.angle = line.angle;
      out.text = line.text;
      page_spec.lines.push_back(std::move(out));
      mark.roles.push_back(line.role);
    }
    page_spec.decoration = std::move(mark);
    plan.pages.emplace_back(p, std::move(page_spec));
  }
  return plan;
}

}  // namespace onpdf::edit

#include "onpdf/edit/stamp_appearance.h"

#include "onpdf/edit/appearance_ops.h"
#include "onpdf/edit/form_appearance.h"  // detail::pdf_number
#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace onpdf::edit {
namespace {

using detail::append_glyph_path;
using detail::pdf_number;
using detail::rgb_operands;

constexpr double kKappa = 0.5522847498;  // 4분원 베지어 상수

// 둥근 사각형 경로 (x, y, w, h, 반지름 r) — 시계 반대 방향, 닫는다
std::string rounded_rect_path(double x, double y, double w, double h, double r) {
  r = std::max(0.0, std::min(r, std::min(w, h) / 2.0));  // w·h 가 음수여도 UB 없이 (리뷰 W2)
  const double k = r * kKappa;
  const double x1 = x + w, y1 = y + h;
  std::string s;
  s += pdf_number(x + r) + " " + pdf_number(y) + " m\n";
  s += pdf_number(x1 - r) + " " + pdf_number(y) + " l\n";
  s += pdf_number(x1 - r + k) + " " + pdf_number(y) + " " + pdf_number(x1) + " " +
       pdf_number(y + r - k) + " " + pdf_number(x1) + " " + pdf_number(y + r) + " c\n";
  s += pdf_number(x1) + " " + pdf_number(y1 - r) + " l\n";
  s += pdf_number(x1) + " " + pdf_number(y1 - r + k) + " " + pdf_number(x1 - r + k) + " " +
       pdf_number(y1) + " " + pdf_number(x1 - r) + " " + pdf_number(y1) + " c\n";
  s += pdf_number(x + r) + " " + pdf_number(y1) + " l\n";
  s += pdf_number(x + r - k) + " " + pdf_number(y1) + " " + pdf_number(x) + " " +
       pdf_number(y1 - r + k) + " " + pdf_number(x) + " " + pdf_number(y1 - r) + " c\n";
  s += pdf_number(x) + " " + pdf_number(y + r) + " l\n";
  s += pdf_number(x) + " " + pdf_number(y + r - k) + " " + pdf_number(x + r - k) + " " +
       pdf_number(y) + " " + pdf_number(x + r) + " " + pdf_number(y) + " c\n";
  s += "h\n";
  return s;
}

// 글 한 줄의 배치 (크기·폭·ascent·descent)
struct Measured {
  TextLayout layout;
  double size = 0.0;
};

Measured measure(const FontFace& face, std::string_view utf8, double size) {
  Measured m;
  m.size = size;
  m.layout = layout_text(face, utf8, size, Point{0.0, 0.0}, 1.0);
  return m;
}

double label_size(const engine::StampTextStyle& style, double h) {
  return h * (style.subtitle.empty() ? kStampLabelRatio : kStampLabelWithSubRatio);
}

// 한 줄을 (가운데 x, 기준선 y) 에 그린다 — 상자 로컬(y 위)
void append_line(std::string& out, const FontFace& face, const Measured& m, double center_x,
                 double baseline_y) {
  if (m.layout.lines.empty()) return;
  const LaidOutLine& line = m.layout.lines.front();
  const double scale = m.size / static_cast<double>(face.upem());
  double pen = center_x - line.width / 2.0;
  for (const ShapedGlyph& g : line.glyphs) {
    append_glyph_path(out, face.glyph_outline(g.gid), pen, baseline_y, scale);
    pen += g.x_advance;
  }
}

std::string mark_int(double v) {
  return std::to_string(static_cast<long long>(std::llround(v * engine::stamp_mark::kScale)));
}

}  // namespace

const std::array<StampPreset, 5>& stamp_presets() noexcept {
  static const std::array<StampPreset, 5> kPresets{{
      {"approved", "Approved", "APPROVED", engine::Color{0x2E, 0x7D, 0x32, 255}},
      {"draft", "Draft", "DRAFT", engine::Color{0x15, 0x65, 0xC0, 255}},
      {"confidential", "Confidential", "CONFIDENTIAL", engine::Color{0xC6, 0x28, 0x28, 255}},
      {"reviewed", "Reviewed", "REVIEWED", engine::Color{0x00, 0x69, 0x5C, 255}},
      {"final", "Final", "FINAL", engine::Color{0x28, 0x35, 0x93, 255}},
  }};
  return kPresets;
}

const StampPreset* stamp_preset(std::string_view key) noexcept {
  for (const StampPreset& p : stamp_presets())
    if (p.key == key) return &p;
  return nullptr;
}

std::string stamp_safe_name(std::string_view name) {
  std::string out;
  for (const char c : name) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (ok) out.push_back(c);
  }
  return out;
}

double normalize_stamp_angle(double angle_deg) noexcept {
  if (!std::isfinite(angle_deg)) return 0.0;
  double deg = std::remainder(angle_deg, 360.0);  // [−180, 180]
  if (deg <= -180.0) deg = 180.0;
  if (std::abs(deg) < 1e-9) deg = 0.0;
  return deg;
}

std::pair<double, double> stamp_bounds(double base_w, double base_h, double angle_deg) noexcept {
  return engine::stamp_rotated_size(base_w, base_h, angle_deg);
}

Result<double> text_stamp_natural_width(const engine::StampTextStyle& style, double height_pt,
                                        const FontFace& face) {
  if (!(height_pt > 0.0)) return make_error(ErrorCode::kInvalidArgument, "stamp has no height");
  if (const std::u32string missing = face.missing(style.label + style.subtitle); !missing.empty())
    return make_error(ErrorCode::kInvalidArgument, "missing: " + encode_utf8(missing));
  const double h = height_pt;
  double text_w = 0.0;
  if (!style.label.empty())
    text_w = std::max(text_w, measure(face, style.label, label_size(style, h)).layout.bbox.w);
  if (!style.subtitle.empty())
    text_w = std::max(text_w, measure(face, style.subtitle, h * kStampSubtitleRatio).layout.bbox.w);
  return std::max(h * kStampMinWidthRatio, text_w + 2.0 * h * kStampPaddingRatio);
}

Result<std::string> build_text_stamp_appearance(const engine::StampTextStyle& style,
                                                double base_w, double base_h, double angle_deg,
                                                std::uint8_t opacity, const FontFace& face) {
  if (!(base_w > 0.0) || !(base_h > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "stamp has no size");
  if (!std::isfinite(angle_deg)) return make_error(ErrorCode::kInvalidArgument, "invalid angle");
  // 테두리 두 겹보다 작은 상자는 그릴 수 없다 (리뷰 W2 — rounded_rect_path 의 w−lw 가 음수가 된다)
  if (std::min(base_w, base_h) <= 2.0 * std::max(kStampMinBorderPt, base_h * kStampBorderRatio))
    return make_error(ErrorCode::kInvalidArgument, "stamp too small");
  if (const std::u32string missing = face.missing(style.label + style.subtitle); !missing.empty())
    return make_error(ErrorCode::kInvalidArgument, "missing: " + encode_utf8(missing));

  angle_deg = normalize_stamp_angle(angle_deg);  // 마크·cm 에 같은 값 (리뷰 W3)
  const double w = base_w, h = base_h;
  const auto [bounds_w, bounds_h] = stamp_bounds(w, h, angle_deg);
  std::string body;
  body.reserve(512 + (style.label.size() + style.subtitle.size()) * 64);
  // 매개변수 마크 — 엔진이 다시 연 문서에서 PDFium 마크 API 로 되읽는다 (정수·ASCII 만)
  using namespace engine::stamp_mark;
  body += "/";
  body += kTag;
  body += " << /";
  body += kKind;
  body += " (";
  body += kText;
  body += ") /";
  body += kAngle;
  body += " " + mark_int(angle_deg) + " /";
  body += kWidth;
  body += " " + mark_int(w) + " /";
  body += kHeight;
  body += " " + mark_int(h) + " /";
  body += kAlpha;
  body += " " + std::to_string(static_cast<int>(opacity)) + " /";
  body += kColor;
  body += " (" + engine::stamp_color_hex(style.color) + ")";
  if (const std::string name = stamp_safe_name(style.name); !name.empty()) {
    body += " /";
    body += kName;
    body += " (" + name + ")";
  }
  body += " /";
  body += kLabel;
  body += " (" + engine::stamp_hex_encode(style.label) + ") /";
  body += kSubtitle;
  body += " (" + engine::stamp_hex_encode(style.subtitle) + ") >> BDC\n";
  // 불투명도: 엔진이 SetColor(알파) 뒤 SetAP 를 부르면 PDFium 이 /ExtGState /GS 를 넣어 준다 (#390)
  if (opacity < 255) body += "/GS gs\n";
  // 회전: 경계 상자 가운데 기준 R(θ), 회전 전 상자의 왼쪽 아래가 원점이 되게 옮긴다
  const double th = angle_deg * std::numbers::pi / 180.0;
  const double c = std::cos(th), s = std::sin(th);
  const double cx = bounds_w / 2.0, cy = bounds_h / 2.0;
  const double e = cx - (c * w / 2.0 - s * h / 2.0);
  const double f = cy - (s * w / 2.0 + c * h / 2.0);
  body += "q " + pdf_number(c) + " " + pdf_number(s) + " " + pdf_number(-s) + " " + pdf_number(c) +
          " " + pdf_number(e) + " " + pdf_number(f) + " cm\n";
  // 테두리: 선 중심을 안쪽으로 굵기/2 들여 상자 안에 꽉 차게
  const double lw = std::max(kStampMinBorderPt, h * kStampBorderRatio);
  body += rgb_operands(style.color) + " RG " + pdf_number(lw) + " w 1 J 1 j\n";
  body += rounded_rect_path(lw / 2.0, lw / 2.0, w - lw, h - lw, h * kStampCornerRatio) + "S\n";
  // 글: 라벨(+ 부제) 세로 가운데, 가로 가운데
  body += rgb_operands(style.color) + " rg\n";
  const double center_x = w / 2.0;
  if (!style.label.empty() && style.subtitle.empty()) {
    const Measured label = measure(face, style.label, label_size(style, h));
    const double baseline = h / 2.0 - (label.layout.ascent - label.layout.descent) / 2.0;
    append_line(body, face, label, center_x, baseline);
  } else if (!style.label.empty()) {
    const Measured label = measure(face, style.label, label_size(style, h));
    const Measured sub = measure(face, style.subtitle, h * kStampSubtitleRatio);
    const double gap = h * 0.06;
    const double total = (label.layout.ascent + label.layout.descent) + gap +
                         (sub.layout.ascent + sub.layout.descent);
    const double top = h / 2.0 + total / 2.0;
    const double label_baseline = top - label.layout.ascent;
    const double sub_baseline = label_baseline - label.layout.descent - gap - sub.layout.ascent;
    append_line(body, face, label, center_x, label_baseline);
    append_line(body, face, sub, center_x, sub_baseline);
  } else if (!style.subtitle.empty()) {
    const Measured sub = measure(face, style.subtitle, h * kStampSubtitleRatio);
    const double baseline = h / 2.0 - (sub.layout.ascent - sub.layout.descent) / 2.0;
    append_line(body, face, sub, center_x, baseline);
  }
  body += "Q\nEMC";
  return body;
}

}  // namespace onpdf::edit

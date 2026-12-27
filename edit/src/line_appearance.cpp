#include "onpdf/edit/line_appearance.h"

#include "onpdf/edit/form_appearance.h"  // detail::pdf_number

#include <algorithm>
#include <cmath>
#include <numbers>

namespace onpdf::edit {
namespace {

using detail::pdf_number;

std::string unit_color(std::uint8_t v) { return pdf_number(static_cast<double>(v) / 255.0); }

std::string rgb_operands(const engine::Color& c) {
  return unit_color(c.r) + " " + unit_color(c.g) + " " + unit_color(c.b);
}

struct Vec {
  double x = 0.0, y = 0.0;
};

Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y}; }
Vec operator*(Vec a, double k) { return {a.x * k, a.y * k}; }
Vec perp(Vec v) { return {-v.y, v.x}; }  // 반시계 90°
Vec rotate(Vec v, double radians) {
  const double c = std::cos(radians), s = std::sin(radians);
  return {v.x * c - v.y * s, v.x * s + v.y * c};
}

std::string pt(Vec p) { return pdf_number(p.x) + " " + pdf_number(p.y); }

// 열린 화살표 반각 30°
constexpr double kArrowHalfAngle = 30.0 * std::numbers::pi / 180.0;
// 원 베지어 상수 (4분원)
constexpr double kKappa = 0.5522847498;

// 끝 하나의 머리 경로와 "선이 끝나야 할 점". tip = 끝점, dir = 선에서 바깥으로 향하는 단위 벡터
struct Ending {
  std::string path;
  Vec line_end;
};

Ending ending_path(Vec tip, Vec dir, double lh, engine::LineEnding kind) {
  Ending out{{}, tip};
  const Vec back = dir * -1.0;  // 선 쪽으로
  const Vec side = perp(dir);
  switch (kind) {
    case engine::LineEnding::kNone:
      break;
    case engine::LineEnding::kOpenArrow: {
      const Vec a = tip + rotate(back, kArrowHalfAngle) * lh;
      const Vec b = tip + rotate(back, -kArrowHalfAngle) * lh;
      out.path = pt(a) + " m\n" + pt(tip) + " l\n" + pt(b) + " l\nS\n";
      break;
    }
    case engine::LineEnding::kROpenArrow: {
      const Vec a = tip + rotate(dir, kArrowHalfAngle) * lh;
      const Vec b = tip + rotate(dir, -kArrowHalfAngle) * lh;
      out.path = pt(a) + " m\n" + pt(tip) + " l\n" + pt(b) + " l\nS\n";
      break;
    }
    case engine::LineEnding::kClosedArrow: {
      const double half = lh * std::tan(kArrowHalfAngle);
      const Vec base = tip + back * lh;
      out.path = pt(tip) + " m\n" + pt(base + side * half) + " l\n" + pt(base - side * half) +
                 " l\nh\nB\n";
      out.line_end = base;  // 밑동까지만 — 삼각형 채움 위로 선이 비치지 않게
      break;
    }
    case engine::LineEnding::kRClosedArrow: {
      const double half = lh * std::tan(kArrowHalfAngle);
      const Vec apex = tip + back * lh;
      out.path = pt(apex) + " m\n" + pt(tip + side * half) + " l\n" + pt(tip - side * half) +
                 " l\nh\nB\n";
      break;
    }
    case engine::LineEnding::kCircle: {
      const double r = lh / 2.0;
      const double k = r * kKappa;
      const Vec c = tip;
      out.path = pt({c.x + r, c.y}) + " m\n" + pt({c.x + r, c.y + k}) + " " +
                 pt({c.x + k, c.y + r}) + " " + pt({c.x, c.y + r}) + " c\n" +
                 pt({c.x - k, c.y + r}) + " " + pt({c.x - r, c.y + k}) + " " +
                 pt({c.x - r, c.y}) + " c\n" + pt({c.x - r, c.y - k}) + " " +
                 pt({c.x - k, c.y - r}) + " " + pt({c.x, c.y - r}) + " c\n" +
                 pt({c.x + k, c.y - r}) + " " + pt({c.x + r, c.y - k}) + " " +
                 pt({c.x + r, c.y}) + " c\nB\n";
      out.line_end = tip + back * r;
      break;
    }
    case engine::LineEnding::kSquare: {
      const double h = lh / 2.0;
      out.path = pt(tip + dir * h + side * h) + " m\n" + pt(tip + dir * h - side * h) + " l\n" +
                 pt(tip + back * h - side * h) + " l\n" + pt(tip + back * h + side * h) +
                 " l\nh\nB\n";
      out.line_end = tip + back * h;
      break;
    }
    case engine::LineEnding::kDiamond: {
      const double h = lh / 2.0;
      out.path = pt(tip + dir * h) + " m\n" + pt(tip + side * h) + " l\n" + pt(tip + back * h) +
                 " l\n" + pt(tip - side * h) + " l\nh\nB\n";
      out.line_end = tip + back * h;
      break;
    }
    case engine::LineEnding::kButt: {
      const double h = lh / 2.0;
      out.path = pt(tip + side * h) + " m\n" + pt(tip - side * h) + " l\nS\n";
      break;
    }
    case engine::LineEnding::kSlash: {
      const double h = lh / 2.0;
      const Vec s = rotate(side, -kArrowHalfAngle);  // 직각에서 30° 기울임
      out.path = pt(tip + s * h) + " m\n" + pt(tip - s * h) + " l\nS\n";
      break;
    }
  }
  return out;
}

}  // namespace

double line_end_length(double width) noexcept {
  const double w = width > 0.0 ? width : 1.0;
  return kLineEndPerWidth * w + kLineEndBase;
}

double line_rect_margin(double width, const engine::LineStyle& style) noexcept {
  const double w = width > 0.0 ? width : 1.0;
  const bool has_ending =
      style.start != engine::LineEnding::kNone || style.end != engine::LineEnding::kNone;
  const double head = has_ending ? line_end_length(w) + w / 2.0 : 0.0;
  return std::max(w / 2.0, head) + kLineRectPad;
}

Rect line_rect(std::span<const Point> points_pt, double width,
               const engine::LineStyle& style) noexcept {
  if (points_pt.empty()) return {};
  double min_x = points_pt[0].x, max_x = points_pt[0].x;
  double min_y = points_pt[0].y, max_y = points_pt[0].y;
  for (const Point& p : points_pt) {
    min_x = std::min(min_x, p.x);
    max_x = std::max(max_x, p.x);
    min_y = std::min(min_y, p.y);
    max_y = std::max(max_y, p.y);
  }
  const double m = line_rect_margin(width, style);
  return Rect{min_x - m, min_y - m, (max_x - min_x) + 2.0 * m, (max_y - min_y) + 2.0 * m};
}

std::string build_line_appearance(const LineAppearanceInput& input) {
  if (input.points_pt.size() < 2) return {};
  const double w = input.width > 0.0 ? input.width : 1.0;
  const Rect& r = input.rect_pt;
  // 쪽 포인트(좌상 원점, y 아래) → 상자 로컬(좌하 원점, y 위)
  std::vector<Vec> local;
  local.reserve(input.points_pt.size());
  for (const Point& p : input.points_pt) local.push_back({p.x - r.x, r.y + r.h - p.y});

  const auto unit_from = [](Vec from, Vec to) -> Vec {
    const Vec d = to - from;
    const double len = std::hypot(d.x, d.y);
    if (!(len > 1e-9)) return {1.0, 0.0};  // 겹친 점: 오른쪽
    return {d.x / len, d.y / len};
  };
  const double lh = line_end_length(w);
  const Ending start =
      ending_path(local.front(), unit_from(local[1], local[0]), lh, input.style.start);
  const Ending end = ending_path(local.back(), unit_from(local[local.size() - 2], local.back()),
                                 lh, input.style.end);

  std::string s;
  if (input.color.a < 255) s += "/GS gs\n";
  s += rgb_operands(input.color) + " RG\n";
  s += rgb_operands(input.style.interior.value_or(input.color)) + " rg\n";
  s += pdf_number(w) + " w 0 J 0 j\n";
  // 점선: 다른 프로그램의 /BS /D 가 전부 0 이면(규격 8.4.3.6 금지) 실선으로 그린다
  const bool dashed = std::ranges::any_of(input.style.dash, [](double d) { return d > 0.0; });
  if (dashed) {
    s += "[";
    for (std::size_t i = 0; i < input.style.dash.size(); ++i) {
      if (i > 0) s += " ";
      s += pdf_number(std::max(0.0, input.style.dash[i]));
    }
    s += "] 0 d\n";
  }
  // 선분: 첫 점은 시작 머리의 밑동, 끝 점은 끝 머리의 밑동
  s += pt(start.line_end) + " m\n";
  for (std::size_t i = 1; i + 1 < local.size(); ++i) s += pt(local[i]) + " l\n";
  s += pt(end.line_end) + " l\nS\n";
  if (!start.path.empty() || !end.path.empty()) {
    if (dashed) s += "[] 0 d\n";  // 머리는 실선
    s += start.path;
    s += end.path;
  }
  return s;
}

}  // namespace onpdf::edit

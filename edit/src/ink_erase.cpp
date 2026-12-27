#include "onpdf/edit/ink_erase.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace onpdf::edit {

namespace {

struct Interval {
  double s;
  double e;
};

[[nodiscard]] double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
[[nodiscard]] Point sub(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
[[nodiscard]] Point lerp(Point a, Point b, double t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}

// 선분 a→b 위의 점 p(t) 가 중심 c·반지름 r 의 원 안에 드는 t 구간 ([0,1] 로 잘라서)
void add_circle(std::vector<Interval>& out, Point a, Point b, Point c, double r) {
  const Point d = sub(b, a);
  const Point ac = sub(a, c);
  const double qa = dot(d, d);
  const double qb = 2.0 * dot(d, ac);
  const double qc = dot(ac, ac) - r * r;
  if (qa <= 0.0) {  // 길이 0 선분: 점이 안이면 전부
    if (qc <= 0.0) out.push_back({0.0, 1.0});
    return;
  }
  const double disc = qb * qb - 4.0 * qa * qc;
  if (disc < 0.0) return;
  const double root = std::sqrt(disc);
  const double t0 = std::max(0.0, (-qb - root) / (2.0 * qa));
  const double t1 = std::min(1.0, (-qb + root) / (2.0 * qa));
  if (t0 <= t1) out.push_back({t0, t1});
}

// 선형식 g(t) = g0 + g1·t 가 [lo, hi] 에 드는 t 구간으로 [s, e] 를 좁힌다. 비면 false
bool clamp_linear(double g0, double g1, double lo, double hi, double& s, double& e) {
  if (std::abs(g1) < 1e-12) return g0 >= lo && g0 <= hi;
  double ta = (lo - g0) / g1;
  double tb = (hi - g0) / g1;
  if (ta > tb) std::swap(ta, tb);
  s = std::max(s, ta);
  e = std::min(e, tb);
  return s <= e;
}

// 선분 a→b 위의 점이 지우개 선분 e0→e1 의 캡슐 몸통(양 끝 원을 뺀 직사각형) 안에 드는 t 구간
void add_body(std::vector<Interval>& out, Point a, Point b, Point e0, Point e1, double r) {
  const Point axis = sub(e1, e0);
  const double len = std::sqrt(dot(axis, axis));
  if (len <= 0.0) return;  // 원이 덮는다
  const Point u{axis.x / len, axis.y / len};
  const Point n{-u.y, u.x};
  const Point d = sub(b, a);
  const Point rel = sub(a, e0);
  double s = 0.0, e = 1.0;
  if (!clamp_linear(dot(rel, u), dot(d, u), 0.0, len, s, e)) return;
  if (!clamp_linear(dot(rel, n), dot(d, n), -r, r, s, e)) return;
  out.push_back({s, e});
}

// 선분 a→b 에서 지우개 안에 드는 t 구간들 (겹침을 합쳐 오름차순)
std::vector<Interval> erased_intervals(Point a, Point b, const std::vector<Point>& eraser,
                                       double r) {
  std::vector<Interval> parts;
  for (std::size_t i = 0; i < eraser.size(); ++i) {
    add_circle(parts, a, b, eraser[i], r);
    if (i + 1 < eraser.size()) add_body(parts, a, b, eraser[i], eraser[i + 1], r);
  }
  std::sort(parts.begin(), parts.end(), [](const Interval& x, const Interval& y) {
    return x.s < y.s;
  });
  std::vector<Interval> merged;
  for (const Interval& p : parts) {
    if (!merged.empty() && p.s <= merged.back().e)
      merged.back().e = std::max(merged.back().e, p.e);
    else
      merged.push_back(p);
  }
  return merged;
}

[[nodiscard]] bool inside(Point p, const std::vector<Point>& eraser, double r) {
  for (std::size_t i = 0; i < eraser.size(); ++i) {
    const Point q = i + 1 < eraser.size() ? eraser[i + 1] : eraser[i];
    if (point_segment_distance(p, eraser[i], q) <= r) return true;
  }
  return false;
}

}  // namespace

double point_segment_distance(Point p, Point a, Point b) {
  const Point d = sub(b, a);
  const double len2 = dot(d, d);
  double t = len2 > 0.0 ? dot(sub(p, a), d) / len2 : 0.0;
  t = std::clamp(t, 0.0, 1.0);
  const Point q = lerp(a, b, t);
  return std::hypot(p.x - q.x, p.y - q.y);
}

bool ink_hit(const InkStrokes& strokes, Point pt, double tolerance) {
  for (const auto& stroke : strokes) {
    if (stroke.empty()) continue;
    if (stroke.size() == 1) {
      if (std::hypot(pt.x - stroke[0].x, pt.y - stroke[0].y) <= tolerance) return true;
      continue;
    }
    for (std::size_t i = 0; i + 1 < stroke.size(); ++i)
      if (point_segment_distance(pt, stroke[i], stroke[i + 1]) <= tolerance) return true;
  }
  return false;
}

InkStrokes erase_ink(const InkStrokes& strokes, const std::vector<Point>& eraser, double radius) {
  if (eraser.empty() || !(radius > 0.0)) return strokes;
  InkStrokes out;
  out.reserve(strokes.size());
  std::vector<Point> cur;
  const auto flush = [&] {
    if (cur.size() >= 2) out.push_back(std::move(cur));
    cur.clear();
  };
  for (const auto& stroke : strokes) {
    if (stroke.empty()) continue;
    if (stroke.size() == 1) {  // 점 하나짜리 획은 닿지 않았을 때만 그대로
      if (!inside(stroke[0], eraser, radius)) out.push_back(stroke);
      continue;
    }
    cur.clear();
    for (std::size_t i = 0; i + 1 < stroke.size(); ++i) {
      const Point a = stroke[i];
      const Point b = stroke[i + 1];
      // 남는 구간 = [0,1] 에서 지워진 구간을 뺀 것
      double pos = 0.0;
      std::vector<Interval> kept;
      for (const Interval& gone : erased_intervals(a, b, eraser, radius)) {
        if (gone.s > pos) kept.push_back({pos, gone.s});
        pos = std::max(pos, gone.e);
      }
      if (pos < 1.0) kept.push_back({pos, 1.0});
      for (const Interval& k : kept) {
        if (k.s <= 0.0) {
          if (cur.empty()) cur.push_back(a);  // 앞 선분이 끝에서 끊겼거나 첫 선분
        } else {
          flush();
          cur.push_back(lerp(a, b, k.s));
        }
        if (k.e >= 1.0) {
          cur.push_back(b);
        } else {
          cur.push_back(lerp(a, b, k.e));
          flush();
        }
      }
      if (kept.empty()) flush();
    }
    flush();
  }
  return out;
}

}  // namespace onpdf::edit

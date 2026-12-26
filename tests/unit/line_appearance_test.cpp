// 선·화살표 외형 본문 빌더 (#391, PDFium 없음): 끝 모양 10종의 연산자, /Rect 여백 공식, 점선,
// 불투명도, 폴리라인, 결정성, 회전 대칭(수평·수직·대각)
#include "onpdf/edit/line_appearance.h"

#include <cmath>
#include <gtest/gtest.h>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace onpdf::edit {
namespace {

using engine::Color;
using engine::LineEnding;
using engine::LineStyle;

int count(const std::string& body, const std::string& needle) {
  int n = 0;
  for (std::size_t pos = body.find(needle); pos != std::string::npos;
       pos = body.find(needle, pos + needle.size()))
    ++n;
  return n;
}

// 경로 연산자(m·l·c)의 좌표 전부
std::vector<std::pair<double, double>> path_points(const std::string& body) {
  std::vector<std::pair<double, double>> out;
  std::istringstream in(body);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    const char op = line.back();
    if (op != 'm' && op != 'l' && op != 'c') continue;
    std::istringstream nums(line.substr(0, line.size() - 1));
    std::vector<double> v;
    double d = 0;
    while (nums >> d) v.push_back(d);
    for (std::size_t i = 0; i + 1 < v.size(); i += 2) out.emplace_back(v[i], v[i + 1]);
  }
  return out;
}

LineAppearanceInput input(std::vector<Point> points, LineStyle style, double width,
                          Color color = {255, 0, 0, 255}) {
  LineAppearanceInput in;
  in.points_pt = std::move(points);
  in.style = std::move(style);
  in.width = width;
  in.color = color;
  in.rect_pt = line_rect(in.points_pt, width, in.style);
  return in;
}

TEST(LineAppearance, HeadLengthAndRectMargin) {
  EXPECT_DOUBLE_EQ(line_end_length(1.0), 9.0);
  EXPECT_DOUBLE_EQ(line_end_length(4.0), 18.0);
  EXPECT_DOUBLE_EQ(line_end_length(0.0), 9.0) << "굵기 0 은 1";
  LineStyle plain;
  EXPECT_DOUBLE_EQ(line_rect_margin(2.0, plain), 1.0 + kLineRectPad);
  LineStyle arrow;
  arrow.end = LineEnding::kOpenArrow;
  EXPECT_DOUBLE_EQ(line_rect_margin(2.0, arrow), 12.0 + 1.0 + kLineRectPad);
  // 상자 = 점 경계 + 여백 (쪽 포인트)
  const Rect r = line_rect(std::vector<Point>{{100, 200}, {300, 150}}, 2.0, arrow);
  const double m = line_rect_margin(2.0, arrow);
  EXPECT_DOUBLE_EQ(r.x, 100 - m);
  EXPECT_DOUBLE_EQ(r.y, 150 - m);
  EXPECT_DOUBLE_EQ(r.w, 200 + 2 * m);
  EXPECT_DOUBLE_EQ(r.h, 50 + 2 * m);
  EXPECT_TRUE(line_rect(std::vector<Point>{}, 1.0, plain).empty());
}

TEST(LineAppearance, PlainLineBody) {
  const auto in = input({{100, 200}, {300, 200}}, {}, 2.0);
  const std::string body = build_line_appearance(in);
  EXPECT_EQ(body.find("/GS"), std::string::npos) << "불투명하면 /GS 없음";
  EXPECT_NE(body.find("1 0 0 RG\n"), std::string::npos);
  EXPECT_NE(body.find("1 0 0 rg\n"), std::string::npos) << "내부색 없으면 선 색으로 채운다";
  EXPECT_NE(body.find("2 w 0 J 0 j\n"), std::string::npos);
  EXPECT_EQ(body.find(" d\n"), std::string::npos) << "실선";
  EXPECT_EQ(count(body, "S\n"), 1);
  EXPECT_EQ(count(body, "B\n"), 0);
  // 상자 로컬: 왼쪽 아래 원점, y 위. 수평선은 같은 y
  const auto pts = path_points(body);
  ASSERT_EQ(pts.size(), 2u);
  const double m = line_rect_margin(2.0, {});
  EXPECT_NEAR(pts[0].first, m, 1e-6);
  EXPECT_NEAR(pts[1].first, 200 + m, 1e-6);
  EXPECT_NEAR(pts[0].second, pts[1].second, 1e-6);
  EXPECT_NEAR(pts[0].second, m, 1e-6);
  // 모든 좌표가 상자 안
  for (const auto& [x, y] : pts) {
    EXPECT_GE(x, 0.0);
    EXPECT_LE(x, in.rect_pt.w);
    EXPECT_GE(y, 0.0);
    EXPECT_LE(y, in.rect_pt.h);
  }
  EXPECT_EQ(build_line_appearance(in), body) << "결정적";
  EXPECT_TRUE(build_line_appearance(input({{1, 1}}, {}, 1.0)).empty()) << "점 하나는 빈 본문";
}

TEST(LineAppearance, EveryEndingDrawsInsideRectAtBothWidths) {
  for (const LineEnding e : engine::kAllLineEndings) {
    for (const double w : {1.0, 4.0}) {
      LineStyle style;
      style.start = e;
      style.end = e;
      const auto in = input({{100, 300}, {250, 220}}, style, w);
      const std::string body = build_line_appearance(in);
      SCOPED_TRACE(std::string(engine::line_ending_name(e)) + " w=" + std::to_string(w));
      const int strokes = count(body, "S\n"), fills = count(body, "B\n");
      switch (e) {
        case LineEnding::kNone:
          EXPECT_EQ(strokes, 1);
          EXPECT_EQ(fills, 0);
          break;
        case LineEnding::kOpenArrow:
        case LineEnding::kROpenArrow:
        case LineEnding::kButt:
        case LineEnding::kSlash:
          EXPECT_EQ(strokes, 3) << "선 + 머리 둘";
          EXPECT_EQ(fills, 0);
          break;
        case LineEnding::kClosedArrow:
        case LineEnding::kRClosedArrow:
        case LineEnding::kSquare:
        case LineEnding::kDiamond:
          EXPECT_EQ(strokes, 1);
          EXPECT_EQ(fills, 2);
          EXPECT_EQ(count(body, "h\n"), 2);
          break;
        case LineEnding::kCircle:
          EXPECT_EQ(strokes, 1);
          EXPECT_EQ(fills, 2);
          EXPECT_EQ(count(body, " c\n"), 8) << "원마다 베지어 4개";
          break;
      }
      // 머리 좌표 전부가 상자 안 (여백 공식이 머리를 덮는다)
      for (const auto& [x, y] : path_points(body)) {
        EXPECT_GE(x, -1e-6);
        EXPECT_LE(x, in.rect_pt.w + 1e-6);
        EXPECT_GE(y, -1e-6);
        EXPECT_LE(y, in.rect_pt.h + 1e-6);
      }
    }
  }
}

TEST(LineAppearance, ClosedArrowShortensLineToBase) {
  LineStyle style;
  style.end = LineEnding::kClosedArrow;
  const auto in = input({{100, 200}, {300, 200}}, style, 2.0);
  const std::string body = build_line_appearance(in);
  const auto pts = path_points(body);
  ASSERT_GE(pts.size(), 5u);
  const double lh = line_end_length(2.0);
  const double tip_x = 200 + line_rect_margin(2.0, style);
  EXPECT_NEAR(pts[1].first, tip_x - lh, 1e-6) << "선은 밑동까지";
  EXPECT_NEAR(pts[2].first, tip_x, 1e-6) << "삼각형 꼭짓점 = 끝점";
  // 열린 화살표는 끝점까지 간다
  style.end = LineEnding::kOpenArrow;
  const auto open = path_points(build_line_appearance(input({{100, 200}, {300, 200}}, style, 2.0)));
  EXPECT_NEAR(open[1].first, tip_x, 1e-6);
  // 밑동의 두 점은 끝점에서 Lh 뒤, 직각으로 ±Lh·tan30
  const double half = lh * std::tan(30.0 * std::numbers::pi / 180.0);
  EXPECT_NEAR(pts[3].first, tip_x - lh, 1e-6);
  EXPECT_NEAR(std::abs(pts[3].second - pts[4].second), 2 * half, 2e-3) << "pdf_number 소수 셋째 자리";
}

TEST(LineAppearance, DashOpacityInteriorAndPolyline) {
  LineStyle style;
  style.dash = {6, 3};
  style.interior = Color{0, 0, 255, 255};
  style.end = LineEnding::kSquare;
  const auto in = input({{10, 10}, {50, 60}, {90, 10}}, style, 1.5, Color{255, 0, 0, 128});
  const std::string body = build_line_appearance(in);
  EXPECT_EQ(body.rfind("/GS gs\n", 0), 0u) << "반투명이면 맨 앞에 /GS";
  EXPECT_NE(body.find("[6 3] 0 d\n"), std::string::npos);
  EXPECT_NE(body.find("[] 0 d\n"), std::string::npos) << "머리는 실선";
  EXPECT_NE(body.find("0 0 1 rg\n"), std::string::npos) << "내부색";
  EXPECT_NE(body.find("1 0 0 RG\n"), std::string::npos);
  EXPECT_NE(body.find("1.5 w"), std::string::npos);
  // 폴리라인: m l l S (끝은 사각 밑동이라 마지막 l 은 끝점에서 Lh/2 뒤)
  const std::string::size_type s = body.find("S\n");
  ASSERT_NE(s, std::string::npos);
  const std::string segment = body.substr(0, s);
  EXPECT_EQ(count(segment, " m\n"), 1);
  EXPECT_EQ(count(segment, " l\n"), 2);
}

// 다른 프로그램 /BS /D 가 전부 0 이면(규격 금지) 실선으로 그린다 — d 연산자를 쓰지 않는다
TEST(LineAppearance, AllZeroDashIsSolid) {
  LineStyle style;
  style.dash = {0, 0};
  style.end = LineEnding::kOpenArrow;
  const std::string body =
      build_line_appearance(input({{10, 10}, {90, 10}}, style, 2.0, Color{0, 0, 0, 255}));
  EXPECT_EQ(body.find(" d\n"), std::string::npos) << body;
}

TEST(LineAppearance, OrientationIsSymmetric) {
  // 같은 길이의 수평·수직·대각선은 상자 안 좌표만 다르고 연산자 구조는 같다; 끝점은 상자 모서리에서
  // 여백만큼 안쪽
  LineStyle style;
  style.start = LineEnding::kCircle;
  style.end = LineEnding::kOpenArrow;
  const double w = 3.0, m = line_rect_margin(w, style);
  const auto h = path_points(build_line_appearance(input({{100, 100}, {200, 100}}, style, w)));
  const auto v = path_points(build_line_appearance(input({{100, 100}, {100, 200}}, style, w)));
  const auto d = path_points(build_line_appearance(input({{100, 100}, {200, 200}}, style, w)));
  ASSERT_EQ(h.size(), v.size());
  ASSERT_EQ(h.size(), d.size());
  // 선의 끝점(열린 화살표는 끝점까지): 수평 (100+m, m)… — 쪽 포인트 y 아래 → 로컬 y 위
  const double r = line_end_length(w) / 2.0;  // 원 반지름: 시작은 원 가장자리에서
  EXPECT_NEAR(h[0].first, m + r, 1e-6);
  EXPECT_NEAR(h[0].second, m, 1e-6);
  EXPECT_NEAR(h[1].first, 100 + m, 1e-6);
  EXPECT_NEAR(v[0].first, m, 1e-6);
  EXPECT_NEAR(v[0].second, 100 + m - r, 1e-6) << "쪽 포인트 (100,100) 은 상자 위쪽 → 로컬 y 큰 쪽";
  EXPECT_NEAR(v[1].second, m, 1e-6);
  EXPECT_NEAR(d[1].first, 100 + m, 1e-6);
  EXPECT_NEAR(d[1].second, m, 1e-6);
}

}  // namespace
}  // namespace onpdf::edit

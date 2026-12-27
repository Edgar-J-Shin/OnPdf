#pragma once

// 선·화살표(Line·PolyLine) 주석의 외형 본문 (#391, PDFium 없음, 순수 함수). PDFium 은 /Line 을
// 만들지도 그리지도 못하므로 엔진은 /Square 운반체에 **우리가 만든 경로 연산자 AP** 를 건다. 좌표는
// 텍스트 상자(#390)와 같은 **상자 로컬**(원점 = 화면 기준 상자 왼쪽 아래, y 위, pt): 엔진이
// `q a b c d e f cm … Q` 로 쪽 사용자 좌표로 옮긴다(`PageSpace::user_matrix_at`). 본문 순서:
// [/GS gs](불투명도 < 255) → `RG`(선 색) → `rg`(내부색 또는 선 색) → `w w 0 J 0 j` → [점선 `d`] →
// 선분 `m l … S`(닫힌 머리 쪽은 머리 밑동까지) → 끝마다 머리(열린 화살표 `S`, 닫힌 화살표·사각·
// 마름모 `h B`, 원 베지어 4개 `B`, Butt·Slash 선분 `S`).
// 머리 크기 Lh = kLineEndPerWidth·굵기 + kLineEndBase (Acrobat 근사 — 스파이크 tests/spike/line_spike.cpp)

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/geometry.h"

#include <span>
#include <string>
#include <vector>

namespace onpdf::edit {

inline constexpr double kLineEndBase = 6.0;      // 머리 길이 상수항 (pt)
inline constexpr double kLineEndPerWidth = 3.0;  // 머리 길이의 굵기 비례항
inline constexpr double kLineRectPad = 1.0;      // /Rect 여유 (pt)

// 머리 길이 Lh (pt). 굵기 ≤ 0 은 1 로 본다
[[nodiscard]] double line_end_length(double width) noexcept;

// 점 경계 상자 바깥 여백: max(굵기/2, 머리가 있으면 Lh + 굵기/2) + kLineRectPad
[[nodiscard]] double line_rect_margin(double width, const engine::LineStyle& style) noexcept;

// /Rect(쪽 포인트) = 점 경계 상자 + 여백. Command·뷰(핸들·hit-test)가 같은 함수를 쓴다. 점이 없으면 빈 상자
[[nodiscard]] Rect line_rect(std::span<const Point> points_pt, double width,
                             const engine::LineStyle& style) noexcept;

struct LineAppearanceInput {
  std::vector<Point> points_pt;  // 쪽 포인트, 2개 이상
  Rect rect_pt;                  // 본문의 기준 상자 (보통 line_rect)
  engine::LineStyle style;
  engine::Color color;  // 선 색, a = 불투명도
  double width = 1.0;
};

// 상자 로컬 본문. 같은 입력은 같은 바이트(로캘 무관 pdf_number). 점이 2개 미만이면 빈 문자열
[[nodiscard]] std::string build_line_appearance(const LineAppearanceInput& input);

}  // namespace onpdf::edit

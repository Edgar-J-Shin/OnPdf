#pragma once

// 텍스트 도장(Stamp) 주석의 외형 본문 (#392, PDFium 없음). Acrobat 표준 도장을 닮은 둥근 사각
// 테두리 + 라벨(+ 부제: 작성자·날짜) — 글은 텍스트 상자(#390)처럼 **글리프 외곽선 경로**로 그려
// 글꼴 자원·저장 후처리가 없다. 좌표는 **상자 로컬**(원점 = 회전 경계 상자의 화면 기준 왼쪽 아래,
// y 위, pt): 엔진이 `q … cm … Q` 로 쪽 사용자 좌표로 옮긴다. 회전은 본문 안에서 상자 가운데 기준
// `cm` 으로 굽는다 — PDFium 은 /Stamp 의 AP 를 만들지 못하고, /Rect 만 옮기는 이동·크기가 세
// 엔진에서 같으려면 그림이 AP 안에 완결돼야 한다.
//
// 본문 순서: `/OnPdf << 매개변수 >> BDC` → [/GS gs](불투명도 < 255) → `q R(θ) cm` → 테두리 `S` →
// 라벨·부제 글리프 `f` → `Q` → `EMC`. 마크 사전(stamp_mark)은 다시 연 문서에서 PDFium 마크 API 로
// 되읽혀 각도·회전 전 크기·색·글을 복원한다 — 값은 정수(×100)·ASCII 만(비ASCII 는 깨진다)

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/error.h"
#include "onpdf/edit/font_face.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace onpdf::edit {

// 기본 높이(회전 전, pt) — 끌지 않고 찍을 때
constexpr double kStampDefaultHeightPt = 40.0;
// 높이 비율 치수 (Acrobat 표준 도장 근사, 스파이크 S11)
constexpr double kStampBorderRatio = 0.06;      // 테두리 굵기 (≥ kStampMinBorderPt)
constexpr double kStampMinBorderPt = 0.75;
constexpr double kStampCornerRatio = 0.18;      // 모서리 반지름
constexpr double kStampPaddingRatio = 0.35;     // 좌우 여백
constexpr double kStampLabelRatio = 0.52;       // 라벨 글 크기 (부제 없음)
constexpr double kStampLabelWithSubRatio = 0.42;  // 라벨 글 크기 (부제 있음)
constexpr double kStampSubtitleRatio = 0.16;    // 부제 글 크기
constexpr double kStampMinWidthRatio = 1.6;     // 최소 폭 (높이 배수)

// 표준 도장 5종 (규격 /Name 과 Acrobat 색). label 은 영어 원문 — 앱이 tr() 로 바꾼다
struct StampPreset {
  std::string_view key;    // 설정·objectName 조각 ("approved")
  std::string_view name;   // /Name ("Approved")
  std::string_view label;  // 기본 라벨 ("APPROVED")
  engine::Color color;
};
[[nodiscard]] const std::array<StampPreset, 5>& stamp_presets() noexcept;
// key 로 찾기 (없으면 nullptr)
[[nodiscard]] const StampPreset* stamp_preset(std::string_view key) noexcept;

// 라벨·부제를 높이 h 로 그릴 때의 자연 폭(회전 전, pt): max(최소 폭, 가장 긴 글 + 2·여백).
// 글꼴에 없는 글자가 있으면 kInvalidArgument "missing: <글자들>"
[[nodiscard]] Result<double> text_stamp_natural_width(const engine::StampTextStyle& style,
                                                      double height_pt, const FontFace& face);

// 각도를 (−180, 180] 로 정규화 (리뷰 W3): 마크·cm·엔진 표가 같은 값을 쓰게 Command 와 빌더가 먼저 부른다.
// 유한하지 않으면 0
[[nodiscard]] double normalize_stamp_angle(double angle_deg) noexcept;

// 회전 전 크기 w×h 를 angle 만큼 돌린 경계 상자 크기 (engine::stamp_rotated_size 와 같다)
[[nodiscard]] std::pair<double, double> stamp_bounds(double base_w, double base_h,
                                                     double angle_deg) noexcept;

// 본문을 만든다. base_w·base_h 는 회전 전 크기, angle 은 반시계 도, opacity 는 /CA(엔진이 /GS 로).
// 같은 입력은 같은 바이트. 글꼴에 없는 글자가 있으면 kInvalidArgument "missing: …"
[[nodiscard]] Result<std::string> build_text_stamp_appearance(const engine::StampTextStyle& style,
                                                              double base_w, double base_h,
                                                              double angle_deg,
                                                              std::uint8_t opacity,
                                                              const FontFace& face);

// 마크 사전에 들어갈 /Name 값: 영숫자만 남긴다 (PDF 이름 토큰·ASCII 문자열 파라미터 안전)
[[nodiscard]] std::string stamp_safe_name(std::string_view name);

}  // namespace onpdf::edit

#pragma once

// 여러 줄 텍스트 배치 (PDFium 없음). 줄 = '\n' 분리, 기준선 = origin.y + ascent + i × line_spacing
// × size. 자동 줄바꿈 없음(P1). 좌표는 쪽 포인트

#include "onpdf/core/engine/text_object.h"  // ParagraphAlign
#include "onpdf/core/geometry.h"
#include "onpdf/edit/font_face.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::edit {

struct LaidOutLine {
  std::vector<ShapedGlyph> glyphs;  // 비어 있으면 빈 줄 (자리만 차지)
  Point baseline_origin;            // 기준선 왼쪽 끝 (쪽 포인트)
  double width = 0.0;
  std::string text;  // 이 줄의 원문 (줄바꿈으로 나뉜 조각, UTF-8)
};

struct TextLayout {
  std::vector<LaidOutLine> lines;
  Rect bbox;            // 전체 (쪽 포인트)
  double ascent = 0.0;  // pt
  double descent = 0.0;
};

// max_width > 0 이면 그 폭 안에서 줄을 나눈다 (#49): 공백 경계 우선(줄 끝 공백은 버림), 한 단어가
// 넘치면 글자 단위. 가운데·오른쪽 정렬(#331)의 기준 폭은 max_width, 0 이면 가장 긴 줄
[[nodiscard]] TextLayout layout_text(const FontFace& face, std::string_view utf8, double size_pt,
                                     Point origin_pt, double line_spacing = 1.2,
                                     double max_width = 0.0,
                                     engine::ParagraphAlign align = engine::ParagraphAlign::kLeft);

// 코드 포인트 → UTF-8
[[nodiscard]] std::string encode_utf8(std::u32string_view text);

// layout_text 의 줄 글(LaidOutLine::text)을 순서대로 text 에 맞춰 줄마다 시작 글자(코드 포인트)
// 위치 (#342 — 제자리 편집기). 빈 줄은 앞 '\n' 바로 뒤. 맞출 수 없으면 빈 벡터
[[nodiscard]] std::vector<int> text_line_starts(std::u32string_view text,
                                                const std::vector<std::string>& line_texts);

namespace detail {
// (줄 번호, 조각 글) 을 순서대로 text 에 맞춘다. 조각의 공백이 text 에 없으면(끼운 간격) 건너뛰고,
// text 의 공백이 조각에 없으면(줄 경계) 건너뛴다. 줄 번호가 바뀌는 조각의 맞춘 첫 자리가 줄 시작
[[nodiscard]] std::vector<int> align_line_starts(
    std::u32string_view text, const std::vector<std::pair<int, std::u32string>>& pieces);
}  // namespace detail

// '\n' 으로 나누고 '\r' 을 버린다. 끝의 빈 줄은 유지하지 않는다
[[nodiscard]] std::vector<std::string> split_lines(std::string_view utf8);

}  // namespace onpdf::edit

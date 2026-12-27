#pragma once

// FreeText(텍스트 상자) 주석의 외형 본문 (#390, PDFium 없음). 글은 글꼴 자원 없이 **글리프 외곽선
// 경로**(FontFace::glyph_outline)로 그린다 — PDFium·Poppler·CoreGraphics 가 같은 그림을 내고 저장
// 후처리가 필요 없다. 좌표는 **상자 로컬**(원점 = 화면 기준 상자 왼쪽 아래, y 위, pt): 엔진이
// `q a b c d e f cm … Q` 로 쪽 사용자 좌표로 옮기므로(`PageSpace::user_matrix_at`) 회전 쪽에서도
// 화면 기준으로 바로 선다. 본문 순서: [/GS gs](불투명도 < 255) → 채움 `re f` → 테두리 `re S` →
// 클립 `re W n` → 글 `rg` + 글리프 경로 `f`. 불투명도는 채움이 있을 때만 뜻이 있다(/CA 는 /C 와 함께
// 써진다 — engine::normalized_freetext_style)

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/text_object.h"  // ParagraphAlign
#include "onpdf/core/error.h"
#include "onpdf/core/geometry.h"
#include "onpdf/edit/font_face.h"

#include <string>
#include <string_view>

namespace onpdf::edit {

// 테두리 안쪽 여백 (pt). 글 영역 = 상자 − 테두리 폭 − 여백
constexpr double kFreeTextPaddingPt = 2.0;
// 줄 간격 (크기 배수) — 텍스트 상자(#45)와 같다
constexpr double kFreeTextLineSpacing = 1.2;

[[nodiscard]] engine::ParagraphAlign to_paragraph_align(engine::TextAlign align) noexcept;
[[nodiscard]] engine::TextAlign to_text_align(engine::ParagraphAlign align) noexcept;

// 글 영역의 한쪽 안쪽 거리 (테두리 폭 + 여백)
[[nodiscard]] double freetext_inset(const engine::FreeTextStyle& style) noexcept;

// 본문을 만든다. width_pt·height_pt 는 상자 크기(쪽 포인트, 화면 기준). 글이 비면 글 부분만 없다.
// 글꼴에 없는 글자가 있으면 kInvalidArgument "missing: <글자들>"(UTF-8). 같은 입력은 같은 바이트
// (로캘 무관 pdf_number)
[[nodiscard]] Result<std::string> build_freetext_appearance(const engine::FreeTextStyle& style,
                                                            double width_pt, double height_pt,
                                                            std::string_view utf8,
                                                            const FontFace& face);

// 타자기 상자: 글에 꼭 맞는 크기 (폭 = 가장 긴 줄 + 2·inset, 높이 = 줄 수 × 줄 간격 + 2·inset).
// top_left 는 클릭한 점(쪽 포인트). 빈 글은 한 줄 높이·최소 폭
[[nodiscard]] Rect typewriter_rect(const engine::FreeTextStyle& style, Point top_left,
                                   std::string_view utf8, const FontFace& face);

}  // namespace onpdf::edit

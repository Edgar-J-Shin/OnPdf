#pragma once

// 우리 AP 본문 빌더들(텍스트 상자 #390·선 #391·도장 #392)이 함께 쓰는 연산자 조각 (PDFium 없음).
// 숫자는 로캘 무관 pdf_number — 같은 입력은 같은 바이트

#include "onpdf/core/engine/annotation.h"
#include "onpdf/edit/font_face.h"

#include <cstdint>
#include <string>
#include <vector>

namespace onpdf::edit::detail {

// 0~255 → "0.xxx" (PDF 색 피연산자)
[[nodiscard]] std::string unit_color(std::uint8_t v);
// "r g b" (0~1)
[[nodiscard]] std::string rgb_operands(const engine::Color& c);
// 글리프 외곽선을 (x, y) 에 scale 배로 놓은 경로 + "f". 비어 있으면 아무것도 덧붙이지 않는다
void append_glyph_path(std::string& out, const std::vector<OutlineOp>& ops, double x, double y,
                       double scale);

}  // namespace onpdf::edit::detail

#pragma once

// 어두운 종이 (#479): 렌더한 쪽의 휘도를 뒤집는다. 순수 C++ (Qt·PDFium 없음)

#include "onpdf/core/bitmap.h"
#include "onpdf/core/engine/render_types.h"

#include <array>
#include <cstdint>
#include <span>

namespace onpdf::image {

// 비트맵 좌표 사각형, 반열림 [x0, x1) × [y0, y1)
struct PixelRect {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// 한 픽셀의 변환: Y = (77R + 150G + 29B + 128) >> 8 (Rec.601) 를 뒤집는 만큼(k = 255 − 2Y) 세
// 채널에 같이 더하고(0~255 로 자름), [colors.background, colors.text] 사이로 채널마다 선형으로
// 옮긴다. 흰색 → background, 검정 → text, 색상은 대체로 남는다. 결과는 {R, G, B}
[[nodiscard]] std::array<std::uint8_t, 3> dark_paper_rgb(std::uint8_t r, std::uint8_t g,
                                                         std::uint8_t b,
                                                         const engine::DarkPaper& colors);

// BGRA 비트맵 전체에 dark_paper_rgb 를 적용한다. keep 안의 픽셀은 그대로 둔다 (비트맵 밖·겹침·
// 빈 사각형 허용). 알파는 바꾸지 않는다
void apply_dark_paper(Bitmap& bitmap, const engine::DarkPaper& colors,
                      std::span<const PixelRect> keep);

}  // namespace onpdf::image

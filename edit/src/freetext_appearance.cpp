#include "onpdf/edit/freetext_appearance.h"

#include "onpdf/edit/appearance_ops.h"
#include "onpdf/edit/form_appearance.h"  // detail::pdf_number
#include "onpdf/edit/text_layout.h"

#include <algorithm>
#include <string>

namespace onpdf::edit {

using detail::append_glyph_path;
using detail::pdf_number;
using detail::rgb_operands;

engine::ParagraphAlign to_paragraph_align(engine::TextAlign align) noexcept {
  switch (align) {
    case engine::TextAlign::kCenter:
      return engine::ParagraphAlign::kCenter;
    case engine::TextAlign::kRight:
      return engine::ParagraphAlign::kRight;
    case engine::TextAlign::kLeft:
      break;
  }
  return engine::ParagraphAlign::kLeft;
}

engine::TextAlign to_text_align(engine::ParagraphAlign align) noexcept {
  switch (align) {
    case engine::ParagraphAlign::kCenter:
      return engine::TextAlign::kCenter;
    case engine::ParagraphAlign::kRight:
      return engine::TextAlign::kRight;
    case engine::ParagraphAlign::kLeft:
    case engine::ParagraphAlign::kJustified:
      break;
  }
  return engine::TextAlign::kLeft;
}

double freetext_inset(const engine::FreeTextStyle& style) noexcept {
  return std::max(0.0, style.border_width) + kFreeTextPaddingPt;
}

Result<std::string> build_freetext_appearance(const engine::FreeTextStyle& style, double width_pt,
                                              double height_pt, std::string_view utf8,
                                              const FontFace& face) {
  if (!(width_pt > 0.0) || !(height_pt > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "text box has no size");
  if (!(style.font_size > 0.0))
    return make_error(ErrorCode::kInvalidArgument, "text box font size must be positive");
  if (const std::u32string missing = face.missing(utf8); !missing.empty())
    return make_error(ErrorCode::kInvalidArgument, "missing: " + encode_utf8(missing));

  const double w = width_pt;
  const double h = height_pt;
  const double bw = std::max(0.0, style.border_width);
  std::string body;
  body.reserve(256 + utf8.size() * 64);
  // 불투명도: 엔진이 SetColor(알파) 뒤 SetAP 를 부르면 PDFium 이 /Resources /ExtGState /GS 에 /CA·/ca
  // 를 넣어 준다(스파이크 E6). 본문이 그 이름을 써야 적용된다
  // 채움이 없으면 /CA 가 써지지 않아 /GS 도 불투명이다 — 본문도 쓰지 않는다 (normalized_freetext_style)
  if (style.opacity < 255 && style.fill) body += "/GS gs\n";
  if (style.fill) {
    body += rgb_operands(*style.fill) + " rg\n";
    body += "0 0 " + pdf_number(w) + " " + pdf_number(h) + " re f\n";
  }
  if (bw > 0.0) {
    // 선 중심을 안쪽으로 bw/2 들여 상자 안에 꽉 차게 (클립 밖으로 반이 잘리지 않는다)
    body += rgb_operands(style.text_color) + " RG " + pdf_number(bw) + " w\n";
    body += pdf_number(bw / 2) + " " + pdf_number(bw / 2) + " " + pdf_number(w - bw) + " " +
            pdf_number(h - bw) + " re S\n";
  }
  const double inset = freetext_inset(style);
  const double inner_w = w - 2 * inset;
  const double inner_h = h - 2 * inset;
  if (utf8.empty() || inner_w <= 0.0 || inner_h <= 0.0) return body;

  // 클립: 글이 상자를 넘치면 잘린다
  body += pdf_number(inset) + " " + pdf_number(inset) + " " + pdf_number(inner_w) + " " +
          pdf_number(inner_h) + " re W n\n";
  body += rgb_operands(style.text_color) + " rg\n";
  // 배치는 "쪽 포인트" 규칙(왼쪽 위 원점, y 아래)로 상자 왼쪽 위를 (0,0) 삼아 하고, 로컬 y(위로)는
  // h − y 로 바꾼다
  const TextLayout layout = layout_text(face, utf8, style.font_size, Point{inset, inset},
                                        kFreeTextLineSpacing, inner_w, to_paragraph_align(style.align));
  const double scale = style.font_size / static_cast<double>(face.upem());
  for (const LaidOutLine& line : layout.lines) {
    double pen = line.baseline_origin.x;
    const double y = h - line.baseline_origin.y;
    for (const ShapedGlyph& g : line.glyphs) {
      append_glyph_path(body, face.glyph_outline(g.gid), pen, y, scale);
      pen += g.x_advance;
    }
  }
  return body;
}

Rect typewriter_rect(const engine::FreeTextStyle& style, Point top_left, std::string_view utf8,
                     const FontFace& face) {
  const double inset = freetext_inset(style);
  const double size = std::max(1.0, style.font_size);
  const TextLayout layout = layout_text(face, utf8, size, Point{0.0, 0.0}, kFreeTextLineSpacing);
  const std::size_t lines = std::max<std::size_t>(1, layout.lines.size());
  // 높이: 첫 줄 ascent + descent + 나머지 줄 간격 (layout_text 의 기준선 규칙과 같다)
  const double text_h = layout.ascent + layout.descent +
                        static_cast<double>(lines - 1) * kFreeTextLineSpacing * size;
  const double text_w = std::max(layout.bbox.w, size);  // 빈 글도 최소 한 글자 폭
  return Rect{top_left.x, top_left.y, text_w + 2 * inset, text_h + 2 * inset};
}

}  // namespace onpdf::edit

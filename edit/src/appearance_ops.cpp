#include "onpdf/edit/appearance_ops.h"

#include "onpdf/edit/form_appearance.h"  // detail::pdf_number

namespace onpdf::edit::detail {

std::string unit_color(std::uint8_t v) { return pdf_number(static_cast<double>(v) / 255.0); }

std::string rgb_operands(const engine::Color& c) {
  return unit_color(c.r) + " " + unit_color(c.g) + " " + unit_color(c.b);
}

void append_glyph_path(std::string& out, const std::vector<OutlineOp>& ops, double x, double y,
                       double scale) {
  if (ops.empty()) return;
  const auto px = [&](double v) { return pdf_number(x + v * scale); };
  const auto py = [&](double v) { return pdf_number(y + v * scale); };
  for (const OutlineOp& op : ops) {
    switch (op.kind) {
      case OutlineOp::Kind::kMove:
        out += px(op.x[0]) + " " + py(op.y[0]) + " m\n";
        break;
      case OutlineOp::Kind::kLine:
        out += px(op.x[0]) + " " + py(op.y[0]) + " l\n";
        break;
      case OutlineOp::Kind::kCubic:
        out += px(op.x[0]) + " " + py(op.y[0]) + " " + px(op.x[1]) + " " + py(op.y[1]) + " " +
               px(op.x[2]) + " " + py(op.y[2]) + " c\n";
        break;
      case OutlineOp::Kind::kClose:
        out += "h\n";
        break;
    }
  }
  out += "f\n";
}

}  // namespace onpdf::edit::detail

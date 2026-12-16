#include "selection_layout.h"

namespace onpdf::app {

std::vector<SelectionEntry> selection_layout(SelectionTarget target) {
  using enum SelectionItem;
  switch (target) {
    case SelectionTarget::kGlyphs:
      return {{kHighlight, 0, 0}, {kUnderline, 0, 2}, {kStrikeOut, 0, 1}, {kCopy, 1, 3}};
    case SelectionTarget::kText:
      return {{kTextSize, 0, 2}, {kColor, 0, 0}, {kCompare, 1, 1}};
    case SelectionTarget::kImage:
      return {{kDelete, 0, 0}};
    case SelectionTarget::kMarkup:
      return {{kColor, 0, 0}, {kOpacity, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kShape:
      return {{kColor, 0, 0}, {kWidth, 0, 2}, {kOpacity, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kNone:
    case SelectionTarget::kLockedImage:
      break;
  }
  return {};
}

}  // namespace onpdf::app

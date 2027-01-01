#include "selection_layout.h"

namespace onpdf::app {

std::vector<SelectionEntry> selection_layout(SelectionTarget target) {
  using enum SelectionItem;
  switch (target) {
    case SelectionTarget::kGlyphs:
      return {{kHighlight, 0, 0}, {kUnderline, 0, 2}, {kStrikeOut, 0, 1}, {kCopy, 1, 3}};
    case SelectionTarget::kText:
      return {{kFont, 0, 4},      {kTextSize, 0, 5},   {kColor, 0, 0},  {kAlign, 0, 3},
              {kCopyStyle, 1, 2}, {kPasteStyle, 1, 2}, {kCompare, 1, 1}};
    case SelectionTarget::kImage:
      return {{kReplaceImage, 0, 4},
              {kRotateImage, 0, 3},
              {kSendToBack, 0, 2},
              {kExportImage, 1, 1},
              {kDelete, 1, 0}};
    case SelectionTarget::kMarkup:
      return {{kColor, 0, 0}, {kOpacity, 0, 1}, {kReply, 0, 2}, {kReviewState, 0, 1},
              {kDelete, 1, 0}};
    case SelectionTarget::kShape:
      return {{kColor, 0, 0}, {kWidth, 0, 2},       {kOpacity, 0, 1},
              {kReply, 0, 3}, {kReviewState, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kFreeText:  // (#390)
      return {{kTextSize, 0, 3}, {kColor, 0, 0},  {kFill, 0, 1},
              {kWidth, 0, 4},    {kOpacity, 0, 2}, {kDelete, 1, 0}};
    case SelectionTarget::kLine:  // (#391)
      return {{kColor, 0, 0},      {kWidth, 0, 2}, {kOpacity, 0, 1}, {kLineEnding, 0, 3},
              {kDash, 0, 4},       {kReply, 0, 5}, {kReviewState, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kStamp:  // (#392) — 색은 우리 텍스트 도장, 회전·불투명도는 우리 도장에만
                                   // (MainWindow 가 뺀다)
      return {{kColor, 0, 0}, {kOpacity, 0, 1},     {kRotate, 0, 2},
              {kReply, 0, 3}, {kReviewState, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kOriginalImage:
      return {{kExportImage, 0, 1}, {kDelete, 1, 0}};
    case SelectionTarget::kLockedImage:
      return {{kExportImage, 0, 0}};  // 바꿀 수는 없어도 꺼낼 수는 있다
    case SelectionTarget::kNone:
      break;
  }
  return {};
}

}  // namespace onpdf::app

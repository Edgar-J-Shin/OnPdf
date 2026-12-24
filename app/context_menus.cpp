#include "context_menus.h"

namespace onpdf::app {

MenuLayout menu_layout(MenuTarget target) {
  using enum MenuItem;
  switch (target) {
    case MenuTarget::kTextSelection:
      return {{kCopy, kSeparator, kEditText, kHighlight, kAddNote},
              {kUnderline, kStrikeOut, kSeparator, kSelectAll, kZoomIn, kZoomOut}};
    case MenuTarget::kTextBox:
      return {{kCut, kCopy, kPaste, kSeparator, kEditText, kSeparator, kDelete},
              {kCopyStyle, kPasteStyle, kSeparator, kSelectAll, kZoomIn, kZoomOut}};
    case MenuTarget::kImage:
      return {{kReplaceImage, kRotateImage, kExportImage, kSeparator, kBringToFront, kSendToBack,
               kSeparator, kDelete},
              {kPaste, kZoomIn, kZoomOut}};
    case MenuTarget::kLockedImage:
      // 스캔본은 쪽 전체가 이 이미지다 → 빈 곳의 일(메모·회전 등)도 할 수 있어야 한다
      return {
          {kLockedNotice, kExportImage, kSeparator, kPaste, kEditText, kAddNote, kSeparator,
           kRotateRight, kRotateLeft},
          {kSelectAll, kZoomIn, kZoomOut, kFitWidth, kFitPage, kSeparator, kFullScreen, kPrint}};
    case MenuTarget::kAnnotation:
      // 답글·검토 상태(#389)가 앞자리를 차지해 서식 복사·붙여넣기는 "더 보기" 로
      return {{kEditNote, kReply, kReviewState, kColor, kOpacity, kWidth, kSeparator, kDelete},
              {kCopyStyle, kPasteStyle, kSeparator, kSelectAll, kZoomIn, kZoomOut, kFitWidth,
               kFitPage}};
    case MenuTarget::kPage:
      return {{kPaste, kEditText, kAddNote, kSeparator, kRotateRight, kRotateLeft, kSeparator,
               kSelectAll},
              {kZoomIn, kZoomOut, kFitWidth, kFitPage, kSeparator, kFullScreen, kPrint}};
    case MenuTarget::kThumbnail:
      return {{kRotateRight, kRotateLeft, kDuplicate, kSeparator, kExtract, kSeparator, kDelete},
              {kInsertBefore, kInsertAfter, kInsertBlank}};
  }
  return {};
}

}  // namespace onpdf::app

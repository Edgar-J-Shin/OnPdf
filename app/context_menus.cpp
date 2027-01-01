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
    case MenuTarget::kOriginalImage:
      return {{kExportImage, kSeparator, kPaste, kAddNote, kSeparator, kDelete},
              {kZoomIn, kZoomOut, kFitWidth, kFitPage}};
    case MenuTarget::kLockedImage:
      // 스캔본은 쪽 전체가 이 이미지다 → 빈 곳의 일(메모·회전 등)도 할 수 있어야 한다
      return {
          {kLockedNotice, kExportImage, kSeparator, kPaste, kEditText, kAddNote, kSeparator,
           kRotateRight, kRotateLeft},
          {kSelectAll, kZoomIn, kZoomOut, kFitWidth, kFitPage, kSeparator, kFullScreen, kPrint}};
    case MenuTarget::kAnnotation:
      // 답글·검토 상태(#389)가 앞자리를 차지해 서식 복사·붙여넣기는 "더 보기" 로
      // 텍스트 상자(#390)는 kEditText 가 앞에 (다른 주석에서는 MainWindow 가 뺀다), 선(#391)의 끝
      // 모양·점선은 "더 보기" 맨 앞 (선이 아니면 MainWindow 가 뺀다)
      // 도장(#392)의 회전은 선 항목 다음 (도장이 아니면 MainWindow 가 뺀다)
      return {{kEditText, kEditNote, kReply, kReviewState, kColor, kOpacity, kSeparator, kDelete},
              {kWidth, kLineEnding, kDash, kRotate, kCopyStyle, kPasteStyle, kSeparator, kSelectAll,
               kZoomIn, kZoomOut, kFitWidth, kFitPage}};
    case MenuTarget::kPage:
      return {{kPaste, kEditText, kAddNote, kSeparator, kRotateRight, kRotateLeft, kSeparator,
               kSelectAll},
              {kSnapshot, kZoomIn, kZoomOut, kFitWidth, kFitPage, kSeparator, kFullScreen,
               kPrint}};
    case MenuTarget::kThumbnail:
      return {{kRotateRight, kRotateLeft, kDuplicate, kSeparator, kExtract, kSeparator, kDelete},
              {kInsertBefore, kInsertAfter, kInsertBlank}};
  }
  return {};
}

}  // namespace onpdf::app

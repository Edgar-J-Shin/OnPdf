#pragma once

// 오른쪽 클릭 메뉴의 배치 표 (#328, Figma 시안 "오른쪽 클릭 메뉴"). 누른 대상마다 무엇을 어떤
// 순서로 보일지만 정한다 — 동작을 잇는 일은 MainWindow 가 한다. Qt 를 쓰지 않아 표만 따로
// 테스트한다. 아직 할 수 없는 일(쪽 복제 등)은 표에 넣지 않는다.

#include <vector>

namespace onpdf::app {

enum class MenuTarget {
  kTextSelection,  // 글자 선택
  kTextBox,        // OnPdf 텍스트 상자
  kImage,          // OnPdf 가 넣은 이미지
  kOriginalImage,  // 원래 문서에 있던 이미지 (#463): 옮기기·크기·삭제
  kLockedImage,    // 원래 문서의 이미지 가운데 바꿀 수 없는 것 (#57)
  kAnnotation,
  kPage,  // 빈 곳·선택 없는 글자
  kThumbnail,
};
inline constexpr int kMenuTargetCount = 8;

enum class MenuItem {
  kSeparator,
  kCut,
  kCopy,
  kPaste,
  kEditText,
  kHighlight,
  kUnderline,
  kStrikeOut,
  kAddNote,
  kEditNote,
  kReply,        // 답글 달기 (#389)
  kReviewState,  // 검토 상태 ▸
  kColor,
  kOpacity,
  kWidth,
  kLineEnding,  // 선 끝 모양 ▸ (#391, 선만)
  kDash,        // 실선·점선 ▸ (#391, 선만)
  kRotate,      // 도장 회전 ▸ (#392, 우리 도장만)
  kCopyStyle,
  kPasteStyle,
  kLockedNotice,
  kReplaceImage,  // (#331)
  kRotateImage,
  kExportImage,
  kBringToFront,
  kSendToBack,
  kRotateRight,
  kRotateLeft,
  kExtract,
  kDuplicate,    // (#336)
  kInsertBlank,  // (#336)
  kInsertBefore,
  kInsertAfter,
  kDelete,
  kSelectAll,
  kZoomIn,
  kZoomOut,
  kFitWidth,
  kFitPage,
  kSnapshot,  // 영역을 그림으로 복사 도구 (#395, 빈 쪽만)
  kFullScreen,
  kPrint,
};

struct MenuLayout {
  std::vector<MenuItem> primary;  // 구분선을 뺀 7개 이하
  std::vector<MenuItem> more;     // "더 보기" 하위 메뉴
};

[[nodiscard]] MenuLayout menu_layout(MenuTarget target);

}  // namespace onpdf::app

#pragma once

// 선택 막대의 배치 표 (#330, Figma 시안 "선택한 대상에 따라 바뀌는 UI"). 고른 대상마다 무엇을 어떤
// 순서로 보일지만 정한다 — 동작을 잇는 일은 MainWindow 가 한다. Qt 를 쓰지 않아 표만 따로
// 테스트한다. 아직 할 수 없는 일(굵게·자르기·대체 텍스트 등)은 표에 넣지 않는다 — 누를 수 없는
// 버튼을 늘어놓지 않는다.

#include <vector>

namespace onpdf::app {

enum class SelectionTarget {
  kNone,           // 선택 없음·폼 칸·수정할 수 없는 줄
  kGlyphs,         // 글자 선택 (마크업)
  kText,           // 고칠 수 있는 줄·문단, OnPdf 텍스트 상자
  kImage,          // OnPdf 가 넣은 이미지
  kOriginalImage,  // 원래 문서에 있던 이미지 (#463): 옮기기·크기·삭제
  kLockedImage,    // 원래 문서의 이미지 가운데 바꿀 수 없는 것 (#57)
  kMarkup,         // 두께가 없는 주석 (형광펜·밑줄·취소선·메모)
  kShape,          // 두께가 있는 주석 (사각형·원·펜)
  kFreeText,  // 텍스트 상자 (#390): 글자 크기·글자색·채움·테두리·불투명도
  kLine,      // 선·화살표 (#391): 색·굵기·불투명도·끝 모양·점선
  kStamp,  // 도장 (#392): 색(우리 텍스트 도장)·불투명도·회전(우리 도장)·답글·삭제
};
inline constexpr int kSelectionTargetCount = 11;

enum class SelectionItem {
  kHighlight,
  kUnderline,
  kStrikeOut,
  kCopy,
  kFont,  // (#331)
  kTextSize,
  kColor,  // 텍스트·주석 색
  kAlign,
  kCopyStyle,
  kPasteStyle,  // 복사한 스타일이 있을 때만 MainWindow 가 넣는다
  kCompare,
  kReplaceImage,
  kRotateImage,
  kSendToBack,
  kExportImage,
  kWidth,
  kOpacity,
  kFill,        // 텍스트 상자 채움 (#390)
  kLineEnding,  // 선 끝 모양 ▾ (#391)
  kDash,        // 실선·점선 ▾ (#391)
  kRotate,      // 도장 회전 ▾ (#392)
  kReply,       // 답글 (#389)
  kReviewState,  // 검토 상태 ▾ — Figma 시안의 "완료 표시" (#475)
  kDelete,
};

struct SelectionEntry {
  SelectionItem item;
  int group = 0;      // 묶음이 바뀌는 곳에 구분선
  int hide_from = 0;  // 좁을 때 이 단계부터 "⋯" 로 (0 = 늘 보임)
  friend bool operator==(const SelectionEntry&, const SelectionEntry&) = default;
};

[[nodiscard]] std::vector<SelectionEntry> selection_layout(SelectionTarget target);

}  // namespace onpdf::app

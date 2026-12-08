#pragma once

// 목차(책갈피) 편집 타입 (#256). PDFium 없음 — edit/ 의 Command 가 쓴다.
// 편집 결과는 메모리 문서를 바꾸지 않고 엔진 오버레이에 쌓이며, 비증분 저장의 qpdf 재작성이
// /Outlines 를 다시 쓴다(OutlinePlan).

#include "onpdf/core/engine/text_object.h"
#include "onpdf/core/geometry.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace onpdf::engine {

inline constexpr std::size_t kOutlineTitleMaxBytes = 4096;

// 책갈피 대상: 쪽 index + 쪽 포인트(좌상단 원점, 회전 반영). 엔진이 사용자 좌표로 바꿔 보관한다
struct OutlineTarget {
  int page = 0;
  Point at_pt;
};

struct OutlineInsert {
  std::string parent_id;  // 빈 값 = 최상위
  int index = -1;         // 부모 아래 자리, -1 = 끝
  std::string title;      // UTF-8
  OutlineTarget target;
  std::string id;  // 빈 값 = 새로 만든다 (다시 실행은 같은 id 로 reattach)
};

// 덮어쓴 대상의 이전 값 (되돌리기용 — 쪽이 지워져 있어도 쪽 id 로 그대로 되돌린다)
struct OutlineTargetToken {
  bool overridden = false;
  std::uint64_t page_id = 0;
  double user_x = 0.0;
  double user_y = 0.0;
};

// 항목의 자리 (떼어 두기·옮기기 되돌리기용)
struct OutlinePosition {
  std::string id;
  std::string parent_id;  // 빈 값 = 최상위
  int index = 0;
};

struct OutlineItemState {
  std::string title;                             // 현재 제목
  bool title_overridden = false;                 // 원본 제목을 덮어썼다 (새 항목은 항상 true)
  std::optional<OutlineTarget> target_override;  // 덮어쓴 대상 (nullopt = 원래 대상)
  bool target_lost = false;                      // 덮어쓴 대상의 쪽이 지금 문서에 없다
  OutlinePosition position;
};

// ---- 저장 계획 (qpdf 재작성 입력) ----
struct OutlinePlanDest {
  int page = 0;  // 저장 시점 쪽 index
  double left = 0.0;
  double top = 0.0;  // 사용자 좌표
};

struct OutlinePlanItem {
  int source = -1;                   // 원본 전위 순번, -1 = 새 항목
  std::optional<std::string> title;  // 덮어쓴 제목 (원본은 nullopt = 그대로)
  bool clear_target = false;         // 덮어쓴 대상의 쪽이 없다: /Dest·/A 를 지운다
  std::optional<OutlinePlanDest> dest;
  bool open = false;
  std::vector<int> children;  // items index
};

struct OutlinePlan {
  std::vector<OutlinePlanItem> items;
  std::vector<int> roots;
  // 원본 전위 순회 제목 (PDFium 이 읽은 값 — ' ' 이하 코드는 공백). 재작성이 저장본을 같은 규칙으로
  // 다시 읽어 대조한다 (다르면 실패)
  std::vector<std::string> source_titles;
};

// "onpdf-bm-<16진 16자>"
[[nodiscard]] inline std::string make_outline_item_id() {
  return make_onpdf_id("onpdf-bm-");
}

// 제목 정리: ' ' 이하 코드 포인트(제어 문자)를 공백으로, kOutlineTitleMaxBytes 에서 UTF-8 경계로
// 자른다 (PDFium 이 읽을 때 같은 치환을 하므로 저장 검증과 일치한다)
[[nodiscard]] std::string sanitize_outline_title(std::string_view utf8);

}  // namespace onpdf::engine

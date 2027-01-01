#pragma once

// 기존 텍스트 줄 단위 수정 (#65, M4). PDFium 없음 — edit·app 이 쓴다.
// 다른 프로그램이 만든 텍스트 객체를 줄로 묶어 보여 주고(TextLineInfo), 한 줄을 지우거나 바꾼다.
// 지우기는 qpdf 콘텐츠 스트림 수술(그 줄의 표시 연산자만 삭제)이라 문서를 다시 여는데, 엔진이 수술
// 전 바이트를 상태 토큰(DocumentStateId)으로 보관해 취소는 토큰 복원으로 한다. Command 는 토큰만
// 쥔다(스냅샷 규칙과 같다).

#include "onpdf/core/engine/text_object.h"
#include "onpdf/core/geometry.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace onpdf::engine {

// 줄 안의 서식 구간 (#239): 진행 방향으로 이웃한 객체 가운데 글꼴·유효 크기·채움 색이 같은 것.
// 수정은 구간마다 자기 서식으로 다시 넣는다
struct TextRunInfo {
  std::string text;           // 구간 글 (추출 순서. 줄 앞뒤 공백은 뗀다)
  std::string font_name;      // BaseFont (서브셋 태그 제거)
  int weight = 400;           // 굵기 (FPDFFont_GetWeight → Flags ForceBold → 이름)
  bool italic = false;        // ItalicAngle ≠ 0 또는 이름
  double font_size = 0.0;     // 유효 크기 (pt)
  Color color{0, 0, 0, 255};  // 채움 색 (알파 = 객체 알파 — 대체 글꼴 구간도 같은 불투명도로)
  bool font_embedded = false;
  bool font_subset = false;  // BaseFont 에 서브셋 태그(ABCDEF+)가 있다 (#334 속성 패널)
  bool font_type3 = false;
  bool original_font = false;  // OnPdf 상자 구간: 원본 글꼴로 넣은 객체 (마크 ofont)
  Point baseline_origin;       // 첫 객체 기준선 시작 (쪽 포인트)
  double gap_after = 0.0;     // 다음 구간 경계 상자까지 진행 방향 거리(pt). 마지막은 0, 겹치면 음수
  bool gap_is_space = false;  // 다음 구간과의 사이를 추출이 공백 하나로 본다 (위치 간격 = 공백)
  double letter_spacing =
      0.0;  // 구간 자간(pt) — 줄 letter_spacing 과 같은 규칙, 구간 글꼴로 (#242)
};

struct TextParagraphInfo;

struct TextLineInfo {
  std::string
      id;  // "<p|fN>/<첫 객체 index>/<fnv>" — 같은 문서 바이트에서만 안정 (편집 뒤에는 다시 받는다)
  Rect bbox;               // 쪽 포인트
  std::string text;        // 추출 원문 (앞뒤 공백 제거)
  std::string font_name;   // 첫 객체 BaseFont (서브셋 태그 제거)
  double font_size = 0.0;  // 첫 객체의 쪽 좌표 유효 크기 (pt)
  Color color{0, 0, 0, 255};
  bool font_embedded = false;
  bool font_subset = false;  // (#334)
  bool font_type3 = false;
  bool mixed_fonts = false;   // 줄 안에 글꼴·크기가 섞여 있다 (수정은 첫 객체 글꼴 하나로 — 안내)
  bool mixed_colors = false;  // 줄 안에 채움 색이 섞여 있다 (수정은 첫 객체 색 하나로 — 안내, #238)
  bool editable = true;       // false 면 reason
  bool upright = true;  // 화면에서 가로로 읽힌다(쪽 /Rotate 0 + 글 방향 +x) — 제자리 편집기 (#342)
  std::string reason;   // "nested-form" | "multi-line-object" | "vertical" | "no-objects"
  // 그대로 옮길 수 있다 (#465): 고칠 수 있는 줄과, 글자를 다시 만들지 않으므로 세로 방향 줄도
  [[nodiscard]] bool movable() const { return editable || reason == "vertical"; }
  int object_count = 0;
  double text_width = 0.0;        // 잉크 폭(앞뒤 공백 제외, 쪽 포인트) (#77)
  double letter_spacing = 0.0;    // 원 줄의 글자당 추가 간격(pt) = (잉크 폭 − 같은 글꼴 자연
                                  // 폭)/(글자 수−1). 수정 때 TJ 커닝으로 보존 (#77)
  std::vector<TextRunInfo> runs;  // 서식 구간 (≥ 1). 구간 글을 이으면 text 가 된다 (#239)
  bool runs_consistent = true;  // false 면 구간 글이 추출 순서와 맞지 않아 구간 수정을 하지 않는다
  // 이 줄이 속한 문단 (#248). 같은 문단의 줄들이 공유한다 (불변). 문단이 아니면 nullptr
  std::shared_ptr<const TextParagraphInfo> paragraph;
};

// 문단 (#248): 정렬선(왼쪽 — 첫 줄 들여쓰기 허용 — 또는 오른쪽·가운데, #252)·일정한 행간·비슷한
// 크기로 이어진 2줄 이상의 가로 줄. 글을 고치면 문단 폭 안에서 다시 줄바꿈해 같은 정렬로 놓는다.
// 거리는 쪽 포인트(진행 방향·직각 방향)
struct TextParagraphInfo {
  std::string
      id;  // "q:<첫 줄 id>/<줄 수>" 또는 문단으로 고친 OnPdf 상자 id (같은 문서 바이트에서만)
  std::vector<std::string> line_ids;
  Rect bbox;                      // 쪽 포인트
  std::string text;               // 줄을 공백으로 이은 글 (강제 줄바꿈은 '\n' — 고친 상자만)
  std::vector<TextRunInfo> runs;  // 문단 구간 (줄 경계에서 같은 서식이면 하나로)
  double width = 0.0;             // 문단 폭 (가장 왼쪽 → 가장 긴 줄의 잉크 끝)
  double first_indent = 0.0;      // 첫 줄 들여쓰기 (음수 없음, 왼쪽·양쪽 맞춤만)
  double leading = 0.0;           // 행간 (기준선 사이)
  ParagraphAlign alignment = ParagraphAlign::kLeft;
  int line_count = 0;
  std::string font_name;  // 첫 구간 (콤보·안내용)
  double font_size = 0.0;
  Color color{0, 0, 0, 255};
};

// 구간 수정의 한 구간 (#239). source 는 TextLineInfo::runs(상자면 상자 구간) index
struct RunReplacement {
  int source = 0;
  std::string utf8;
  double gap_before =
      0.0;  // 앞 구간 경계 상자와의 진행 방향 거리(pt, 크기 비율 적용 전). 첫 구간은 무시
  bool gap_is_space = false;    // 앞 구간과의 간격이 추출에서 공백 하나 (상자 재수정이 다시 읽는다)
  double letter_spacing = 0.0;  // 이 구간에 넣을 자간(pt, 크기 비율 적용 전) — Tc 와 마크 ls (#242)
  std::optional<TextObjectsSpec> fallback;  // 원본 글꼴이 못 그릴 때 (기준선 origin 은 구간 것)
};

// 줄 교체 내용. fallback 이 없으면 원본 글꼴만 쓴다(없는 글자가 있으면 실패). 있으면 원본 글꼴이 못
// 그릴 때 그 스펙(번들 글꼴 서브셋, edit 가 만든 것)으로 넣는다
struct LineReplacement {
  std::string utf8;
  std::optional<TextObjectsSpec> fallback;
  std::optional<double> size;  // 쪽 포인트 유효 크기 (TextLineInfo::font_size 와 같은 단위). 원본
                               // 글꼴 경로는 기준선을 유지한다 (#69)
  std::optional<Color> color;  // RGB 만 (알파는 원본). 대체 경로는 fallback 스펙이 이미 반영한 값
  // 비어 있지 않으면 구간 수정 (#239): 구간마다 자기 글꼴·크기·색으로 다시 넣고 이어 배치한다.
  // utf8·fallback 은 쓰지 않는다. size 는 첫 구간 기준 비율로 모든 구간에, color 는 모든 구간에
  std::vector<RunReplacement> runs{};
  // 글꼴 바꾸기 (#331): 원본 글꼴이 그릴 수 있어도 fallback 스펙으로 넣는다
  bool force_fallback = false;
};

// 문단 교체의 조각 하나 (#248): 문단 왼쪽·첫 줄 기준선에서 line 번째 줄, 진행 방향 x(pt) 자리에
// source 구간 서식으로 utf8 을 넣는다. fallback_line ≥ 0 이면 fallback_specs[source] 의 그 줄
// (원점은 엔진이 덮어쓴다) — 구간마다 서브셋 글꼴 하나를 조각들이 함께 쓴다
struct ParagraphPiece {
  int line = 0;
  int source = 0;
  std::string utf8;
  double x = 0.0;
  bool forced_break = false;  // 강제 줄바꿈 뒤 줄의 첫 조각 (상자 재수정이 '\n' 으로 읽는다)
  int fallback_line = -1;
};
struct ParagraphReplacement {
  std::vector<ParagraphPiece> pieces;
  std::map<int, TextObjectsSpec> fallback_specs;  // source → 조각마다 한 줄인 대체 글꼴 스펙
  int line_count = 0;
  std::vector<double> line_tc;          // 줄마다 더할 자간(pt) — 공백 없는 양쪽 맞춤 줄 (≤ 0.1em)
  std::optional<double> size;           // 첫 구간 기준 유효 크기 (모든 구간에 같은 비율)
  std::optional<Color> color;           // RGB (모든 구간)
  std::optional<ParagraphAlign> align;  // 정렬 바꾸기 (#331). 가운데·오른쪽이면 들여쓰기는 0
  bool allow_overlap =
      false;  // false 면 새로 늘어난 영역이 다른 내용과 겹칠 때 kParagraphOverlaps (아래 참고)
  // 문단이 아래로 늘어난 만큼 같은 단의 아래 내용(쪽 직속 글·이미지·Form·경로·셰이딩)을 함께
  // 내린다 (#252). 원본 콘텐츠는 제자리 수술(Td 보정·q cm Q 감싸기)이라 그대로 그려진다. 못 하면
  // kUnsupported "paragraph-push:<사유>"
  bool push_below = false;
  std::string text;  // 문단 전체 글 (box_text)
};

// 문단 겹침 오류 (kInvalidState): "paragraph-overlaps" 이면 아래 내용 내리기(push_below)가
// 가능하고, "paragraph-overlaps:<사유>" 이면 불가 (#252). 사유: push-no-growth(아래로 늘지 않았다)
// · push-overflows-page · push-annotations(옮길 띠에 주석·폼 칸) · push-collides(옮긴 내용이 다른
// 내용과 새로 겹친다) · push-unsupported(옮길 수 없는 콘텐츠)
inline constexpr std::string_view kParagraphOverlaps = "paragraph-overlaps";
inline constexpr std::string_view kParagraphPushPrefix = "paragraph-push:";
struct ParagraphOverlap {
  bool push_possible = false;
  std::string push_refusal;  // push_possible 이 false 일 때
};
[[nodiscard]] inline std::optional<ParagraphOverlap> parse_paragraph_overlap(
    std::string_view message) {
  if (!message.starts_with(kParagraphOverlaps)) return std::nullopt;
  const std::string_view rest = message.substr(kParagraphOverlaps.size());
  if (rest.empty()) return ParagraphOverlap{true, {}};
  if (rest.front() != ':') return std::nullopt;
  return ParagraphOverlap{false, std::string(rest.substr(1))};
}

using DocumentStateId = std::uint64_t;  // 0 = 없음. 수술 전 문서 바이트를 가리킨다

// move_original_text 오류의 머리말 (#465)
inline constexpr std::string_view kOriginalTextRefused = "original text: ";

struct LineEditResult {
  DocumentStateId before = 0;      // 수술을 했으면 수술 전 상태 토큰 (OnPdf 상자 재수정은 0)
  bool used_fallback = false;      // 대체 글꼴로 넣었다
  std::string box;  // 새 텍스트 상자 id (삭제이거나 코드만 바꿨으면(#394) 빈 문자열)
  std::vector<std::string> ids;    // 새 줄 객체 id
  bool fitted = false;             // 새 객체에 원 줄 자간(TJ 커닝)을 넣었다 (#77)
  std::vector<int> fallback_runs;  // 구간 수정에서 대체 글꼴로 넣은 source 구간 (#239)
  // 원래 글꼴(임베딩·비Type3)에 글리프가 없어 대체한 글자 (#334 글꼴 대체 카드). 중복 없이 처음
  // 나온 순서, 16자 상한. 원래 글꼴이 임베딩되지 않아 대체했거나 사용자가 글꼴을 골랐으면 비어 있다
  std::string missing_text;
};

}  // namespace onpdf::engine

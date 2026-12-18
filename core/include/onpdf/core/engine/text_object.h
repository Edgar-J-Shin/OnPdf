#pragma once

// 텍스트 객체(쪽 콘텐츠) 값 타입 — PDFium 없음. edit/ 의 AddTextCommand 가 만들고 엔진이 쓴다.
// 좌표는 쪽 포인트(좌상단 원점, 회전 반영). 글자 배치·서브셋·ToUnicode 는 edit(HarfBuzz)가 만들고,
// 엔진은 받은 바이트를 FPDFText_LoadCidType2Font 로 넣는다 (#43: PDFium 자동 ToUnicode·전체 임베딩
// 금지).

#include "onpdf/core/engine/annotation.h"  // Color
#include "onpdf/core/geometry.h"

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace onpdf::engine {

// 임베딩할 서브셋 폰트. key 는 ttf 바이트의 해시 — 문서가 같은 key 의 FPDF_FONT 를 재사용한다(두 번
// 임베딩 방지)
struct EmbeddedFontSpec {
  std::string key;
  std::vector<std::uint8_t> ttf;         // 정적 TrueType(서브셋, GID 재배치됨)
  std::string to_unicode_cmap;           // CID → 유니코드 (bfchar CMap 텍스트)
  std::vector<std::uint8_t> cid_to_gid;  // 2바이트 big-endian × 글리프 수 (Identity)
};

// 텍스트 객체 하나 = 한 줄. cids 는 서브셋 폰트의 GID(= CID, Identity-H)
struct TextLineSpec {
  std::vector<std::uint32_t> cids;
  Point origin;             // 기준선 왼쪽 끝 (쪽 포인트)
  double font_size = 24.0;  // pt
  Color color{0, 0, 0, 255};
  std::string
      text;  // 줄 원문(UTF-8) — 마크 블롭 "text" 로 보관해 수정 때 되읽는다 (#47). 비면 쓰지 않는다
  // 기준선 원점을 중심으로 반시계 회전(°, 보이는 쪽 방향 기준 — #260 워터마크). color.a < 255 면
  // 채움 알파(PDFium 이 ExtGState /ca 로 쓴다)
  double angle = 0.0;
};

// 쪽 꾸밈 표시 (#260): 쪽 번호·머리말·꼬리말·워터마크 객체의 마크. 있으면 box 계열 마크 대신
// "deco"(묶음 id)·"role" 을, 첫 객체에는 설정 원문 블롭 "config" 를 쓴다. 꾸밈은 텍스트 상자로
// 고르거나 옮기지 않는다 (text_objects·page_objects 에서 빠진다)
struct DecorationMark {
  std::string set;                 // "onpdf-deco-<16진 16자>"
  std::vector<std::string> roles;  // 줄마다 "number" | "header" | "footer" | "watermark"
  std::string config;              // 첫 객체만 (비면 쓰지 않는다)
};

// 문서의 쪽 꾸밈 (#260, 대화상자를 채울 때): 첫 설정 원문. 설정을 찾으면 더 훑지 않는다 (#264 — 큰
// 문서에서 대화상자가 늦게 열렸다). pages 는 그때까지 본 꾸밈 쪽 수 — 0 이면 꾸밈 없음
struct PageDecorationsInfo {
  std::string config;
  int pages = 0;
};

struct DecorationObjectInfo {
  std::string id;
  std::string set;
  std::string role;
  std::string config;  // 블롭이 있는 객체만
};

// 문단 정렬 (#248 왼쪽·양쪽, #252 가운데·오른쪽). 마크 align = l|j|c|r.
// 텍스트 상자(#331)는 왼쪽·가운데·오른쪽만
enum class ParagraphAlign { kLeft, kJustified, kCenter, kRight };

struct TextObjectsSpec {
  EmbeddedFontSpec font;
  std::vector<TextLineSpec> lines;
  std::vector<std::string>
      ids;          // 줄별 객체 id. 비어 있으면 엔진이 만든다 (재실행은 같은 id 를 준다)
  std::string box;  // 상자 id("onpdf-box-<16진 16자>"): 줄들을 묶는다. 비면 엔진이 만든다 (#47)
  std::string box_text;  // 상자 원문 전체(빈 줄 포함, '\n' 구분) — 첫 줄 객체의 블롭 "box_text". 빈
                         // 줄은 객체가 없어 줄 원문만으로는 복원이 안 된다
  double width = 0.0;    // 상자 폭(pt, 0 = 줄바꿈 없음) — 첫 줄 마크 "width" (#49)
  bool write_box = true;  // 테스트용: false 면 box·box_text 마크를 쓰지 않는다 (#47 이전 파일 흉내)
  // 상자 정렬 (#331): 첫 줄 마크 "align"(왼쪽이면 쓰지 않는다)과 "px"(첫 줄 시작의 상자 안 x, pt —
  // 상자 왼쪽 끝을 되읽는 데 쓴다)
  ParagraphAlign align = ParagraphAlign::kLeft;
  double first_offset = 0.0;
  double letter_spacing = 0.0;  // 원 줄 자간(pt) — 첫 줄 마크 "ls" (#77, 재수정 때 같은 자간)
  // 여러 쪽이 함께 쓰는 서브셋 (#260): 있으면 font 대신 이것 — 1,000쪽에 같은 바이트를 복사하지
  // 않는다
  std::shared_ptr<const EmbeddedFontSpec> shared_font;
  std::optional<DecorationMark> decoration;  // (#260)
};

struct TextObjectsResult {
  std::vector<std::string> ids;
  std::string box;
};

// 텍스트 객체·상자 id ("onpdf-text-<16진 16자>" / "onpdf-box-…"). 엔진과 edit 가 같은 형식을 쓴다
[[nodiscard]] inline std::string make_onpdf_id(const char* prefix) {
  std::random_device random;
  const std::uint64_t nonce =
      (static_cast<std::uint64_t>(random()) << 32) ^ static_cast<std::uint64_t>(random());
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(nonce));
  return std::string(prefix) + hex;
}
[[nodiscard]] inline std::string make_text_object_id() {
  return make_onpdf_id("onpdf-text-");
}
[[nodiscard]] inline std::string make_text_box_id() {
  return make_onpdf_id("onpdf-box-");
}
[[nodiscard]] inline std::string make_decoration_set_id() {  // (#260)
  return make_onpdf_id("onpdf-deco-");
}

// 조회용: OnPdf 가 만든(마크가 있는) 텍스트 객체
struct TextObjectInfo {
  std::string id;    // 마크 "OnPdf" 의 id 파라미터 ("onpdf-text-<16진 16자>")
  std::string box;   // 상자 id (마크가 없는 옛 객체는 id 와 같다)
  std::string text;  // 줄 원문(마크 블롭). 없으면 ToUnicode 추출로 대체 (공유 글리프 한계)
  std::string
      box_text;  // 상자 원문 전체 (첫 줄 객체에만, 빈 줄 포함). 없으면 호출자가 줄 원문을 잇는다
  double width = 0.0;  // 상자 폭 (첫 줄 객체에만, 0 = 줄바꿈 없음)
  double font_size = 0.0;
  Color color{0, 0, 0, 255};
  Point baseline_origin;  // 기준선 왼쪽 끝 (쪽 포인트)
  Rect bbox;              // 쪽 포인트
  int index = -1;         // 쪽 객체 순서 (z 순서)
  bool original_font =
      false;  // 기존 줄을 원본 글꼴로 고친 객체 (마크 ofont, #65) — 재수정도 원본 글꼴 경로로
  std::string font_name;     // 객체 글꼴의 BaseFont (서브셋 태그 제거) — 재수정 때 같은 계열의 대체
  bool font_subset = false;  // BaseFont 에 서브셋 태그가 있다 (#334 속성 패널)
                             // 글꼴을 고른다 (#73)
  double letter_spacing = 0.0;  // 마크 "ls": 원 줄 자간(pt) (#77)
  int run = -1;  // 마크 "run": 서식 구간을 지켜 고친 줄의 구간 순서 (#239). -1 = 구간 없음
  ParagraphAlign align = ParagraphAlign::kLeft;  // 마크 "align" (첫 줄 객체에만)
  double first_offset = 0.0;  // 마크 "px": 첫 줄 시작의 상자 안 x (#331, 문단 상자는 0)
  bool paragraph = false;     // 마크 "para": 문단으로 고친 상자의 첫 객체 (#248)
  bool upright =
      true;  // 화면에서 가로로 읽힌다(쪽 /Rotate 0 + 행렬 회전 없음) — 제자리 편집기 (#342)
};

}  // namespace onpdf::engine

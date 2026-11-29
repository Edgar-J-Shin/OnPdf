#pragma once

// 폼 값 외형의 임베딩 글꼴 재작성 (#163). PDFium·qpdf·HarfBuzz 없는 타입만 둔다.
//
// PDFium 은 /DA 글꼴(보통 /Helv)로 표현할 수 없는 값(한글 등)의 텍스트 칸·콤보 AP 를 비임베딩 CJK
// CID 글꼴로 만든다. 비증분 저장의 qpdf 재작성이 그 AP 의 `/Tx BMC … EMC` 본문만 임베딩 서브셋
// 글꼴로 다시 그린다(배경·테두리·콤 칸 선·콤보 버튼·BBox·Matrix 는 PDFium 것을 둔다). 배치와
// 서브셋은 HarfBuzz 가 필요해 edit 가 FormAppearanceBuilder 를 구현하고 앱이 저장 옵션으로 넘긴다

#include "onpdf/core/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::engine {

// 다시 그릴 위젯 하나. 좌표는 AP 스트림 공간(/BBox — 회전 칸은 PDFium 이 가로·세로를 바꿔 둔다)
struct FormAppearanceRequest {
  std::string field;      // 전체 이름
  std::string value;      // UTF-8, CR/CRLF → LF. 콤보는 표시 문자열
  double origin_x = 0.0;  // /BBox 왼쪽 아래
  double origin_y = 0.0;
  double width = 0.0;  // /BBox 크기
  double height = 0.0;
  double inset = 1.0;      // 테두리 폭 (/BS /S 가 B·I 면 ×2 반영 — PDFium GetClientRect)
  double font_size = 0.0;  // /DA 크기, 0 = 자동
  std::string color_ops;   // /DA 의 색 연산자 그대로 ("0 g", "1 0 0 rg", "0 0 0 1 k")
  int quadding = 0;        // 0 왼쪽 · 1 가운데 · 2 오른쪽
  bool multiline = false;
  bool comb = false;  // /Ff 비트 25 + max_len > 0
  int max_len = 0;
};

// 본문이 쓰는 글꼴 자원 이름 (`/OnPdfKR <size> Tf`)
inline constexpr std::string_view kFormAppearanceFont = "OnPdfKR";

// CIDFontType2 + Identity-H 로 넣을 서브셋 (CID = 서브셋 GID). 수치는 1000 단위
struct FormAppearanceFont {
  std::vector<std::uint8_t> font_file;                // TrueType (FontFile2)
  std::string to_unicode;                             // CMap
  std::vector<std::pair<std::uint32_t, int>> widths;  // CID → 폭 (CID 오름차순)
  int ascent = 0;
  int descent = 0;  // 음수
  int cap_height = 0;
  std::array<int, 4> bbox{};
  std::string base_font;  // "ABCDEF+NotoSansKR-Regular"
};

struct FormAppearanceBody {
  std::size_t request = 0;  // requests 의 index
  std::string content;      // "/Tx BMC\n … EMC\n" 전체
};

struct FormAppearancePlan {
  FormAppearanceFont font;
  std::vector<FormAppearanceBody> bodies;  // 그릴 수 없는 요청(글리프 없음)은 빠진다
};

class FormAppearanceBuilder {
 public:
  virtual ~FormAppearanceBuilder() = default;
  // 저장(워커) 스레드에서 호출된다. 하나도 못 그리면 bodies 가 빈 계획 또는 오류
  [[nodiscard]] virtual Result<FormAppearancePlan> build(
      std::span<const FormAppearanceRequest> requests) const = 0;
};

}  // namespace onpdf::engine

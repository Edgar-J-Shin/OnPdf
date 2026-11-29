#pragma once

// OpenType name 표 읽기·쓰기 (#175). 서브셋 글꼴의 PostScript 이름(ID 6)에 서브셋 태그를 넣는다 —
// PDFium FPDFText_LoadCidType2Font 는 이 이름으로 /BaseFont·/FontName 을 만든다. 표준 라이브러리만
// (HarfBuzz 는 font_face.cpp 가 표를 꺼내고 다시 조립한다)

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace onpdf::edit::detail {

struct NameRecord {
  std::uint16_t platform = 0;
  std::uint16_t encoding = 0;
  std::uint16_t language = 0;
  std::uint16_t name_id = 0;
  std::vector<std::uint8_t> bytes;  // 원시 문자열 (플랫폼 0·3 = UTF-16BE, 1 = 1바이트)

  [[nodiscard]] std::string ascii() const;  // 7비트 글자만 (다른 글자는 '?')
};

inline constexpr std::uint16_t kPostScriptNameId = 6;

// format 0·1 name 표의 레코드 (format 1 의 언어 태그 레코드 — 언어 ≥ 0x8000 — 는 버린다). 표가
// 잘렸거나 범위를 벗어나면 nullopt
[[nodiscard]] std::optional<std::vector<NameRecord>> parse_name_table(
    std::span<const std::uint8_t> table);

// format 0 name 표 (레코드는 플랫폼·인코딩·언어·ID 순으로 정렬해 쓴다)
[[nodiscard]] std::vector<std::uint8_t> build_name_table(std::vector<NameRecord> records);

// 모든 ID 6 레코드를 ps_name(ASCII)으로 바꾼 표. (3,1,0x409) ID 6 이 없으면 더한다. table 을 읽을
// 수 없으면 ID 6 하나만 든 표
[[nodiscard]] std::vector<std::uint8_t> rename_postscript(std::span<const std::uint8_t> table,
                                                          std::string_view ps_name);

// PostScript 이름에 쓸 수 있는 글자(ASCII 33~126, `[](){}<>/%#` 제외)만 남기고 max_length 로 자른다
[[nodiscard]] std::string sanitize_postscript_name(std::string_view name,
                                                   std::size_t max_length = 63);

// 변형 글꼴 인스턴스 이름 (Adobe 기술 노트 5902: 접두 + "-" + 인스턴스 이름의 허용 글자).
// 접두가 비면 빈 문자열
[[nodiscard]] std::string instance_postscript_name(std::string_view prefix,
                                                   std::string_view subfamily);

}  // namespace onpdf::edit::detail

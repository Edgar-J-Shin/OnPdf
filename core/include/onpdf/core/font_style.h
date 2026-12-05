#pragma once

// 글꼴 스타일(굵기·기울임) 값과 이름 추정 (#239). PDFium·Qt 없음 — 엔진(구간 정보)과 edit(대체 글꼴
// 고르기)가 같은 규칙을 쓴다. BaseFont 이름("Helvetica-Bold", "Arial,BoldItalic",
// "ABCDEF+NotoSansKR-SemiBold")의 스타일 단어로 굵기(OS/2 usWeightClass 단위)와 기울임을 추정한다

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace onpdf {

struct FontStyle {
  int weight = 400;  // 100~900
  bool italic = false;
  bool operator==(const FontStyle&) const = default;
};

namespace detail {
inline std::string fold_style_name(std::string_view name) {
  std::string out;
  for (const char ch : name) {
    if (ch == ' ' || ch == '-' || ch == '_' || ch == ',') continue;
    out += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}
}  // namespace detail

// 이름의 스타일 단어로 추정. 단어가 없으면 {400, false}. 서브셋 태그("ABCDEF+")는 무시한다
[[nodiscard]] inline FontStyle style_from_name(std::string_view name) {
  if (const auto plus = name.find('+'); plus == 6) name.remove_prefix(7);
  const std::string s = detail::fold_style_name(name);
  FontStyle out;
  // 긴 단어부터 (semibold 가 bold 로, extralight 가 light 로 잡히지 않게)
  static constexpr std::array<std::pair<std::string_view, int>, 14> kWeights = {{
      {"extrabold", 800},
      {"ultrabold", 800},
      {"demibold", 600},
      {"semibold", 600},
      {"extralight", 200},
      {"ultralight", 200},
      {"hairline", 100},
      {"black", 900},
      {"heavy", 900},
      {"bold", 700},
      {"medium", 500},
      {"light", 300},
      {"thin", 100},
      {"book", 400},
  }};
  for (const auto& [word, weight] : kWeights) {
    if (s.find(word) != std::string::npos) {
      out.weight = weight;
      break;
    }
  }
  out.italic = s.find("italic") != std::string::npos || s.find("oblique") != std::string::npos;
  return out;
}

}  // namespace onpdf

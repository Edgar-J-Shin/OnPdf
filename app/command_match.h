#pragma once

// 명령 팔레트의 이름 일치 (UX 개선 계획 1번). Qt 와 떼어 두어 단위 테스트한다.
//
// 질의의 글자가 이름에 차례대로 나오면 일치다(사이에 다른 글자가 있어도 된다). 대소문자·띄어쓰기·
// 메뉴 니모닉 '&'·말줄임표는 무시한다. 질의의 한글 자음(호환 자모 ㄱ~ㅎ)은 이름 글자의 초성과도
// 맞는다 — "ㅉㅂㅎ" 는 "쪽 번호" 와 일치한다.

#include <optional>
#include <string_view>

namespace onpdf::app {

// 일치하면 점수(클수록 앞에 둔다), 아니면 nullopt. 빈 질의는 모든 이름과 점수 0 으로 일치한다.
// 점수는 이어진 글자·단어 첫 글자·앞쪽 일치에 가산점을 주고, 초성으로만 맞은 글자는 조금 낮다.
[[nodiscard]] std::optional<int> match_command(std::u32string_view query,
                                               std::u32string_view label);

// 한글 음절의 초성을 호환 자모(U+3131~)로. 음절이 아니면 0.
[[nodiscard]] char32_t hangul_initial(char32_t syllable);

// 질의가 초성으로만 되어 있는가 — 공백을 뺀 글자가 하나 이상이고 전부 ㄱ~ㅎ ("초성 검색" 표시용)
[[nodiscard]] bool is_initials_query(std::u32string_view query);

}  // namespace onpdf::app

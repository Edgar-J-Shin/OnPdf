#include "command_match.h"

#include <string>

namespace onpdf::app {

namespace {

constexpr char32_t kSyllableFirst = 0xAC00;
constexpr char32_t kSyllableLast = 0xD7A3;
constexpr char32_t kSyllablesPerInitial = 21 * 28;  // 중성 21 × 종성 28

// 초성 19자의 호환 자모 (ㄱ ㄲ ㄴ ㄷ ㄸ ㄹ ㅁ ㅂ ㅃ ㅅ ㅆ ㅇ ㅈ ㅉ ㅊ ㅋ ㅌ ㅍ ㅎ)
constexpr char32_t kInitials[19] = {0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141,
                                    0x3142, 0x3143, 0x3145, 0x3146, 0x3147, 0x3148, 0x3149,
                                    0x314A, 0x314B, 0x314C, 0x314D, 0x314E};

constexpr int kExact = 10;
constexpr int kInitialOnly = 8;
constexpr int kConsecutive = 6;
constexpr int kWordStart = 8;

bool is_initial_jamo(char32_t c) {
  for (char32_t j : kInitials)
    if (j == c) return true;
  return false;
}

char32_t fold(char32_t c) {
  if (c >= U'A' && c <= U'Z') return c - U'A' + U'a';
  return c;
}

bool ignored(char32_t c) {
  return c == U'&' || c == U'.' || c == U'…' || c == U' ' || c == U'\t';
}

// 질의에서 무시할 글자를 빼고 대소문자를 접는다
std::u32string strip(std::u32string_view s) {
  std::u32string out;
  for (char32_t c : s)
    if (!ignored(c)) out.push_back(fold(c));
  return out;
}

}  // namespace

char32_t hangul_initial(char32_t syllable) {
  if (syllable < kSyllableFirst || syllable > kSyllableLast) return 0;
  return kInitials[(syllable - kSyllableFirst) / kSyllablesPerInitial];
}

bool is_initials_query(std::u32string_view query) {
  const std::u32string q = strip(query);
  if (q.empty()) return false;
  for (char32_t c : q)
    if (!is_initial_jamo(c)) return false;
  return true;
}

std::optional<int> match_command(std::u32string_view query, std::u32string_view label) {
  const std::u32string q = strip(query);
  if (q.empty()) return 0;

  std::u32string glyphs;
  std::u32string word_starts;  // 1 이면 단어 첫 글자
  bool boundary = true;
  for (char32_t c : label) {
    if (c == U'&') continue;  // 니모닉은 단어를 나누지 않는다 ("Rotate &Right")
    if (ignored(c)) {
      boundary = true;
      continue;
    }
    glyphs.push_back(fold(c));
    word_starts.push_back(boundary ? 1 : 0);
    boundary = false;
  }

  int score = 0;
  std::size_t qi = 0;
  std::size_t previous = std::u32string::npos;
  for (std::size_t li = 0; li < glyphs.size() && qi < q.size(); ++li) {
    const char32_t want = q[qi];
    const char32_t have = glyphs[li];
    int gain = 0;
    if (want == have) {
      gain = kExact;
    } else if (is_initial_jamo(want) && hangul_initial(have) == want) {
      gain = kInitialOnly;
    } else {
      continue;
    }
    if (previous != std::u32string::npos && previous + 1 == li) gain += kConsecutive;
    if (word_starts[li] != 0) gain += kWordStart;
    if (qi == 0) gain -= static_cast<int>(li);  // 앞쪽에서 시작할수록 좋다
    score += gain;
    previous = li;
    ++qi;
  }
  if (qi < q.size()) return std::nullopt;
  return score;
}

}  // namespace onpdf::app

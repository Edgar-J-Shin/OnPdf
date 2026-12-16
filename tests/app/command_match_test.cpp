// 명령 팔레트 이름 일치 (UX 개선 계획 1번). 일치 로직은 Qt 를 쓰지 않는다

#include "command_match.h"

#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

TEST(CommandMatchTest, EmptyQueryMatchesEverything) {
  EXPECT_EQ(match_command(U"", U"Rotate Right"), 0);
  EXPECT_EQ(match_command(U"  ", U"쪽 번호"), 0);
}

TEST(CommandMatchTest, SubsequenceIgnoresCaseSpacesAndMnemonics) {
  EXPECT_TRUE(match_command(U"rotright", U"Rotate &Right").has_value());
  EXPECT_TRUE(match_command(U"ROT R", U"Rotate &Right").has_value());
  EXPECT_TRUE(match_command(U"pref", U"&Preferences...").has_value());
  EXPECT_FALSE(match_command(U"rightrot", U"Rotate &Right").has_value());
  EXPECT_FALSE(match_command(U"zoomx", U"Zoom &In").has_value());
}

TEST(CommandMatchTest, HangulInitialsMatchSyllables) {
  EXPECT_EQ(hangul_initial(U'쪽'), U'ㅉ');
  EXPECT_EQ(hangul_initial(U'가'), U'ㄱ');
  EXPECT_EQ(hangul_initial(U'힣'), U'ㅎ');
  EXPECT_EQ(hangul_initial(U'A'), U'\0');
  EXPECT_TRUE(match_command(U"ㅉㅂㅎ", U"쪽 번호, 머리말 및 워터마크...").has_value());
  EXPECT_TRUE(match_command(U"ㅇㄹㅉ회전", U"오른쪽으로 회전").has_value());
  EXPECT_FALSE(match_command(U"ㅎㅈㅇ", U"쪽 번호").has_value());
}

TEST(CommandMatchTest, MixedSyllablesAndInitials) {
  EXPECT_TRUE(match_command(U"쪽ㅂ", U"쪽 번호").has_value());
  EXPECT_FALSE(match_command(U"쪽반", U"쪽 번호").has_value());  // 음절은 그 글자와만
}

TEST(CommandMatchTest, PrefersWordStartsAndContiguousRuns) {
  // "rr" 은 두 이름 모두에 들어 있지만 단어 첫 글자 둘이 맞는 쪽이 앞선다
  EXPECT_GT(*match_command(U"rr", U"Rotate Right"), *match_command(U"rr", U"Mirror"));
  // 이어진 글자가 흩어진 글자보다 앞선다
  EXPECT_GT(*match_command(U"save", U"Save As..."), *match_command(U"save", U"Select Above"));
  // 정확한 음절이 초성보다 조금 앞선다
  EXPECT_GT(*match_command(U"쪽", U"쪽 번호"), *match_command(U"ㅉ", U"쪽 번호"));
}

TEST(CommandMatchTest, InitialsQueryIsConsonantsOnly) {
  EXPECT_TRUE(is_initials_query(U"ㅎㅈ"));
  EXPECT_TRUE(is_initials_query(U"ㅉ ㅂㅎ"));
  EXPECT_FALSE(is_initials_query(U"회전"));
  EXPECT_FALSE(is_initials_query(U"ㅎ전"));
  EXPECT_FALSE(is_initials_query(U"ㅏ"));
  EXPECT_FALSE(is_initials_query(U"rotate"));
  EXPECT_FALSE(is_initials_query(U""));
  EXPECT_FALSE(is_initials_query(U"  "));
}

}  // namespace
}  // namespace onpdf::app

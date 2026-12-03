// 문서 암호 SASLprep (#204): 매핑·NFKC·금지 문자·양방향, 열기 후보 순서
#include "password_prep.h"

#include <QString>
#include <QStringList>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

QString prep(const QString& s) {
  const auto r = saslprep(s);
  return r ? *r : QStringLiteral("<error>");
}

TEST(PasswordPrep, LeavesAsciiAndHangulSyllablesAlone) {
  EXPECT_EQ(prep(QStringLiteral("abc 123!")), QStringLiteral("abc 123!"));
  EXPECT_EQ(prep(QStringLiteral("한글암호")), QStringLiteral("한글암호"));
  EXPECT_EQ(prep(QString()), QString());
}

TEST(PasswordPrep, ComposesAndFoldsCompatibilityCharacters) {
  // macOS 입력기의 NFD 한글 → 음절 (NFKC 가 NFC 를 포함)
  EXPECT_EQ(prep(QStringLiteral("한글").normalized(QString::NormalizationForm_D)),
            QStringLiteral("한글"));
  EXPECT_EQ(prep(QStringLiteral("ＡＢＣ１")), QStringLiteral("ABC1")) << "전각";
  EXPECT_EQ(prep(QStringLiteral("ﬁsh")), QStringLiteral("fish")) << "합자";
  EXPECT_EQ(prep(QStringLiteral("ㄱ")), QStringLiteral("ᄀ")) << "호환 자모 → 첫소리 자모";
}

TEST(PasswordPrep, MapsSpacesAndDropsInvisibleCharacters) {
  EXPECT_EQ(prep(QStringLiteral("a b　c")), QStringLiteral("a b c")) << "NBSP·전각 공백";
  EXPECT_EQ(prep(QStringLiteral("a­b‍c﻿")), QStringLiteral("abc"))
      << "소프트 하이픈·ZWJ·BOM 제거";
  EXPECT_EQ(prep(QStringLiteral("a​b")), QStringLiteral("a b")) << "ZWSP 는 공백 (C.1.2 우선)";
}

TEST(PasswordPrep, RejectsProhibitedCharacters) {
  const auto error = [](const QString& s) {
    const auto r = saslprep(s);
    return r ? std::optional<PasswordPrepError>() : std::optional(r.error());
  };
  EXPECT_EQ(error(QStringLiteral("a\u0001b")), PasswordPrepError::kProhibited) << "제어";
  EXPECT_EQ(error(QStringLiteral("a‎b")), PasswordPrepError::kProhibited) << "LRM (C.8)";
  EXPECT_EQ(error(QStringLiteral("ab")), PasswordPrepError::kProhibited) << "사용자 영역";
  EXPECT_EQ(error(QStringLiteral("a�b")), PasswordPrepError::kProhibited) << "U+FFFD (C.6)";
  EXPECT_EQ(error(QString::fromUcs4(U"a\U000E0041b")), PasswordPrepError::kProhibited) << "태그";
  EXPECT_EQ(error(QString::fromUcs4(U"a\U0010FFFFb")), PasswordPrepError::kProhibited) << "비문자";
  EXPECT_EQ(error(QStringLiteral("a\u007Fb")), PasswordPrepError::kProhibited) << "DEL";
  EXPECT_FALSE(error(QStringLiteral("café 😀"))) << "이모지는 된다";
}

TEST(PasswordPrep, ChecksBidi) {
  EXPECT_EQ(prep(QStringLiteral("שלום")), QStringLiteral("שלום")) << "RTL 만";
  EXPECT_EQ(prep(QStringLiteral("ש12ם")), QStringLiteral("ש12ם")) << "양끝이 RTL 이면 숫자는 된다";
  const auto bidi = [](const QString& s) {
    const auto r = saslprep(s);
    return !r && r.error() == PasswordPrepError::kBidi;
  };
  EXPECT_TRUE(bidi(QStringLiteral("שלום abc"))) << "RTL + LTR";
  EXPECT_TRUE(bidi(QStringLiteral("1שלום"))) << "첫 글자가 RTL 이 아니다";
  EXPECT_TRUE(bidi(QStringLiteral("שלום!"))) << "끝 글자가 RTL 이 아니다";
}

TEST(PasswordPrep, IsIdempotent) {
  for (const QString& s : {QStringLiteral("ＡＢＣ"), QStringLiteral("ﬁ x"),
                           QStringLiteral("한글").normalized(QString::NormalizationForm_D)}) {
    const QString once = prep(s);
    EXPECT_EQ(prep(once), once) << s.toStdString();
  }
}

TEST(PasswordPrep, CandidatesTryPreparedThenRaw) {
  EXPECT_EQ(password_candidates(QStringLiteral("abc")), QStringList{QStringLiteral("abc")})
      << "같으면 하나";
  EXPECT_EQ(password_candidates(QString()), QStringList{QString()}) << "빈 암호";
  EXPECT_EQ(password_candidates(QStringLiteral("ＡＢＣ")),
            (QStringList{QStringLiteral("ABC"), QStringLiteral("ＡＢＣ")}));
  // NFD 입력: SASLprep 결과 = NFC 원문이라 하나
  EXPECT_EQ(password_candidates(QStringLiteral("한글").normalized(QString::NormalizationForm_D)),
            QStringList{QStringLiteral("한글")});
  // 금지 문자가 들면 원문만 (다른 도구가 그런 암호를 만들었을 수 있다)
  EXPECT_EQ(password_candidates(QStringLiteral("a\u0001")), QStringList{QStringLiteral("a\u0001")});
  // 매핑으로 비면 원문만
  EXPECT_EQ(password_candidates(QStringLiteral("­")), QStringList{QStringLiteral("­")});
}

}  // namespace
}  // namespace onpdf::app

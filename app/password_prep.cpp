#include "password_prep.h"

#include <QChar>
#include <algorithm>
#include <cstdint>

namespace onpdf::app {
namespace {

// RFC 3454 표 (SASLprep 이 쓰는 부분). 범위는 [first, last]
struct Range {
  char32_t first;
  char32_t last;
};

constexpr bool in(const Range* table, std::size_t n, char32_t c) {
  return std::any_of(table, table + n, [c](const Range& r) { return r.first <= c && c <= r.last; });
}

// C.1.2 ASCII 밖 공백 → U+0020 (RFC 4013 2.1)
constexpr Range kNonAsciiSpace[] = {{0x00A0, 0x00A0}, {0x1680, 0x1680}, {0x2000, 0x200B},
                                    {0x202F, 0x202F}, {0x205F, 0x205F}, {0x3000, 0x3000}};
// B.1 흔히 없는 것으로 매핑 → 제거
constexpr Range kMapToNothing[] = {{0x00AD, 0x00AD}, {0x034F, 0x034F}, {0x1806, 0x1806},
                                   {0x180B, 0x180D}, {0x200B, 0x200D}, {0x2060, 0x2060},
                                   {0xFE00, 0xFE0F}, {0xFEFF, 0xFEFF}};
// 금지 출력 (RFC 4013 2.3): C.1.2(매핑 뒤 남지 않음)·C.2.1·C.2.2·C.3·C.4·C.5·C.6·C.7·C.8·C.9
constexpr Range kProhibited[] = {
    {0x0000, 0x001F},   {0x007F, 0x007F},                        // C.2.1 ASCII 제어
    {0x0080, 0x009F},   {0x06DD, 0x06DD},     {0x070F, 0x070F},  // C.2.2 ASCII 밖 제어
    {0x180E, 0x180E},   {0x200C, 0x200D},     {0x2028, 0x2029},
    {0x2060, 0x2063},   {0x206A, 0x206F},     {0xFEFF, 0xFEFF},
    {0xFFF9, 0xFFFC},   {0x1D173, 0x1D17A},   {0xE000, 0xF8FF},
    {0xF0000, 0xFFFFD}, {0x100000, 0x10FFFD},                      // C.3 사용자 영역
    {0xFDD0, 0xFDEF},   {0xFFFE, 0xFFFF},     {0x1FFFE, 0x1FFFF},  // C.4 비문자
    {0x2FFFE, 0x2FFFF}, {0x3FFFE, 0x3FFFF},   {0x4FFFE, 0x4FFFF},
    {0x5FFFE, 0x5FFFF}, {0x6FFFE, 0x6FFFF},   {0x7FFFE, 0x7FFFF},
    {0x8FFFE, 0x8FFFF}, {0x9FFFE, 0x9FFFF},   {0xAFFFE, 0xAFFFF},
    {0xBFFFE, 0xBFFFF}, {0xCFFFE, 0xCFFFF},   {0xDFFFE, 0xDFFFF},
    {0xEFFFE, 0xEFFFF}, {0xFFFFE, 0xFFFFF},   {0x10FFFE, 0x10FFFF},
    {0xD800, 0xDFFF},                                            // C.5 서러게이트
    {0xFFF9, 0xFFFD},                                            // C.6 평문에 부적합
    {0x2FF0, 0x2FFB},                                            // C.7 정규 표현에 부적합
    {0x0340, 0x0341},   {0x200E, 0x200F},     {0x202A, 0x202E},  // C.8 표시 속성 변경·폐기
    {0xE0001, 0xE0001}, {0xE0020, 0xE007F},                      // C.9 태그 문자
};

constexpr std::size_t count(const auto& table) {
  return sizeof(table) / sizeof(table[0]);
}

bool prohibited(char32_t c) {
  if (in(kProhibited, count(kProhibited), c)) return true;
  // A.1 미할당 (저장 문자열은 금지 — RFC 4013 2.5). Qt 의 유니코드 표 기준
  return QChar::unicodeVersion(c) == QChar::Unicode_Unassigned;
}

}  // namespace

std::expected<QString, PasswordPrepError> saslprep(const QString& input) {
  // 1. 매핑 (RFC 4013 2.1): C.1.2 공백 → U+0020, B.1 → 제거
  QString mapped;
  mapped.reserve(input.size());
  for (const char32_t c : input.toStdU32String()) {
    if (in(kNonAsciiSpace, count(kNonAsciiSpace), c)) {
      mapped.append(QLatin1Char(' '));
    } else if (in(kMapToNothing, count(kMapToNothing), c)) {
      continue;
    } else {
      mapped.append(QString::fromUcs4(&c, 1));
    }
  }
  // 2. 정규화 (2.2): NFKC
  const QString normalized = mapped.normalized(QString::NormalizationForm_KC);
  // 3. 금지 출력 (2.3) · 4. 양방향 (2.4 = RFC 3454 §6: RTL 글자가 있으면 LTR 글자가 없어야 하고
  //    첫·끝 글자가 RTL 이어야 한다)
  const std::u32string chars = normalized.toStdU32String();
  bool any_rtl = false;
  bool any_ltr = false;
  for (const char32_t c : chars) {
    if (prohibited(c)) return std::unexpected(PasswordPrepError::kProhibited);
    switch (QChar::direction(c)) {
      case QChar::DirR:
      case QChar::DirAL:
        any_rtl = true;
        break;
      case QChar::DirL:
        any_ltr = true;
        break;
      default:
        break;
    }
  }
  if (any_rtl) {
    const auto rtl = [](char32_t c) {
      const QChar::Direction d = QChar::direction(c);
      return d == QChar::DirR || d == QChar::DirAL;
    };
    if (any_ltr || !rtl(chars.front()) || !rtl(chars.back()))
      return std::unexpected(PasswordPrepError::kBidi);
  }
  return normalized;
}

QStringList password_candidates(const QString& typed) {
  // macOS 입력기는 한글을 NFD 로 줄 수 있다 — 원문도 NFC 로 (다른 기기에서 같은 암호로 열리도록)
  const QString raw = typed.normalized(QString::NormalizationForm_C);
  QStringList candidates;
  if (const auto prepped = saslprep(typed); prepped && *prepped != raw && !prepped->isEmpty())
    candidates.append(*prepped);
  candidates.append(raw);
  return candidates;
}

}  // namespace onpdf::app

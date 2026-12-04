#pragma once

// 문서 암호의 SASLprep (#204): ISO 32000-2 7.6.4.3.3 은 AES-256(R6) 암호를 SASLprep(RFC 4013,
// stringprep RFC 3454 의 프로필) 으로 처리한 UTF-8 로 쓴다 — 공백 매핑·NFKC·금지 문자·양방향 검사.
// Acrobat 은 이대로 하고 qpdf·PDFium·Poppler 는 바이트를 그대로 쓰므로, 전각·호환 자모·합자가 든
// 암호는 도구마다 키가 달라진다. 앱은 새 암호를 SASLprep 결과로 만들고, 입력한 암호로 열 때는
// SASLprep 결과 → 원문(NFC) 순으로 시도한다(password_candidates). NFKC 는 Qt 가 하므로 app 에 둔다.
// CLI 는 바이트 그대로(qpdf 와 같다).

#include <QString>
#include <QStringList>
#include <expected>

namespace onpdf::app {

enum class PasswordPrepError {
  kProhibited,  // 제어·서식·사용자 영역·비문자·미할당 글자 (RFC 3454 C.2~C.9, A.1)
  kBidi,        // 오른쪽→왼쪽 글자와 왼쪽→오른쪽 글자가 섞였거나 RTL 글자가 양끝이 아니다 (§6)
};

// SASLprep: C.1.2 공백 → U+0020, B.1 → 제거, NFKC, 금지 문자·양방향 검사. 결과는 멱등이다
[[nodiscard]] std::expected<QString, PasswordPrepError> saslprep(const QString& input);

// 입력한 암호로 문서를 열 때 시도할 후보: SASLprep 결과(가능하고 원문과 다르면) → NFC 원문.
// 빈 입력은 [""] 하나
[[nodiscard]] QStringList password_candidates(const QString& typed);

}  // namespace onpdf::app

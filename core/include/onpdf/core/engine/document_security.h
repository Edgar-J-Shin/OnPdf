#pragma once

// 문서 보안 (#181): 열기 암호(사용자 암호)·권한 암호(소유자 암호)·권한. 저장 출력 설정이다 —
// 메모리 안 PDFium 문서의 암호화는 바꾸지 않고 저장 후처리(qpdf, AES-256 R6)가 출력에만 건다.
// PDFium·qpdf 없음 (app·cli 가 쓴다)

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace onpdf::engine {

enum class PrintPermission { kNone, kLowResolution, kFull };

struct SecurityPermissions {
  PrintPermission print = PrintPermission::kFull;  // 비트 3(인쇄)·12(고품질)
  bool copy = true;        // 비트 5: 복사·추출 (접근성 비트 10 은 항상 허용)
  bool modify = true;      // 비트 4: 내용 편집
  bool annotate = true;    // 비트 6: 주석 (폼 포함)
  bool fill_forms = true;  // 비트 9: 폼 채우기
  bool assemble = true;    // 비트 11: 쪽 삽입·삭제·회전

  [[nodiscard]] bool all() const noexcept;
  bool operator==(const SecurityPermissions&) const = default;
  // PDF /P 의 권한 비트 (R≥3 의미). 쓰지 않는 비트는 규격대로 1(7~8, 13~32), 1·2 는 0
  [[nodiscard]] std::uint32_t bits() const noexcept;
  // /P 를 풀어 읽는다 (R≥3)
  [[nodiscard]] static SecurityPermissions from_bits(std::uint32_t p) noexcept;
};

// 저장 때 적용할 보안. 두 암호가 모두 비면 평문(암호 해제)
struct DocumentSecurity {
  std::string user_password;   // 열기 암호 (UTF-8, 비면 누구나 연다)
  std::string owner_password;  // 권한 암호 (UTF-8)
  SecurityPermissions permissions;

  [[nodiscard]] bool encrypted() const noexcept {
    return !user_password.empty() || !owner_password.empty();
  }
  // 실제로 쓸 권한 암호: 비면 열기 암호. R6 에서 빈 권한 암호는 빈 암호로 소유자 권한이 열려 열기
  // 암호를 무력화한다
  [[nodiscard]] const std::string& effective_owner() const noexcept {
    return owner_password.empty() ? user_password : owner_password;
  }
  // 저장 뒤 디스크 파일을 소유자 권한으로 다시 열 암호 (평문이면 빈 문자열)
  [[nodiscard]] const std::string& reopen_password() const noexcept { return effective_owner(); }
  bool operator==(const DocumentSecurity&) const = default;
};

// R6 암호 길이 상한 (규격 7.6.4.3.3: UTF-8 127 바이트)
inline constexpr std::size_t kMaxPasswordBytes = 127;

// 규칙 위반 이유 (영어 짧은 문구). 없으면 nullopt
//  - 권한을 제한하는데 권한 암호가 없다 (제한을 누구나 풀 수 있다)
//  - 권한 암호가 열기 암호와 같다 (열기 암호로 소유자 권한이 열린다)
//  - 암호가 127 바이트를 넘는다
[[nodiscard]] std::optional<std::string> security_problem(const DocumentSecurity& security);

// 열린 문서의 현재 보안 (DocumentInfo)
struct SecurityInfo {
  bool encrypted = false;
  int revision = -1;  // 표준 보안 핸들러 R (암호화되지 않았으면 -1)
  // 암호화되지 않았거나 권한(소유자) 암호로 열었다 — qpdf 로 판정(#185, 권한 암호가 따로 있으면
  // 열기 암호로는 거짓). qpdf 가 못 여는 문서만 PDFium 의 "모든 권한 비트" 로 추정
  bool owner_access = true;
  bool requires_open_password = false;   // 빈 암호로는 열리지 않는다
  SecurityPermissions user_permissions;  // 문서에 적힌 사용자 권한 (소유자로 열어도)
};

}  // namespace onpdf::engine

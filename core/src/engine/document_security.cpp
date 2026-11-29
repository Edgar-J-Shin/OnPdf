#include "onpdf/core/engine/document_security.h"

namespace onpdf::engine {
namespace {

constexpr std::uint32_t bit(int n) {
  return 1U << (n - 1);
}

}  // namespace

bool SecurityPermissions::all() const noexcept {
  return print == PrintPermission::kFull && copy && modify && annotate && fill_forms && assemble;
}

std::uint32_t SecurityPermissions::bits() const noexcept {
  // 1·2 는 0, 7·8·13~32 는 1 (규격 표 22). 10(접근성 추출)은 항상 허용
  std::uint32_t p = 0xFFFFFFFFU & ~(bit(1) | bit(2) | bit(3) | bit(4) | bit(5) | bit(6) | bit(9) |
                                    bit(11) | bit(12));
  if (print != PrintPermission::kNone) p |= bit(3);
  if (print == PrintPermission::kFull) p |= bit(12);
  if (modify) p |= bit(4);
  if (copy) p |= bit(5);
  if (annotate) p |= bit(6);
  if (fill_forms) p |= bit(9);
  if (assemble) p |= bit(11);
  return p;
}

SecurityPermissions SecurityPermissions::from_bits(std::uint32_t p) noexcept {
  SecurityPermissions s;
  s.print = (p & bit(3)) == 0    ? PrintPermission::kNone
            : (p & bit(12)) == 0 ? PrintPermission::kLowResolution
                                 : PrintPermission::kFull;
  s.modify = (p & bit(4)) != 0;
  s.copy = (p & bit(5)) != 0;
  s.annotate = (p & bit(6)) != 0;
  s.fill_forms = (p & bit(9)) != 0;
  s.assemble = (p & bit(11)) != 0;
  return s;
}

std::optional<std::string> security_problem(const DocumentSecurity& security) {
  if (security.user_password.size() > kMaxPasswordBytes ||
      security.owner_password.size() > kMaxPasswordBytes)
    return "password longer than 127 bytes";
  if (!security.encrypted()) return std::nullopt;  // 평문 (권한은 무시된다)
  if (!security.permissions.all() && security.owner_password.empty())
    return "restricted permissions need a permissions password";
  if (!security.owner_password.empty() && security.owner_password == security.user_password)
    return "permissions password must differ from the open password";
  return std::nullopt;
}

}  // namespace onpdf::engine

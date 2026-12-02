#include "onpdf/core/engine/structure.h"

#include "onpdf/core/platform/path.h"

#include <string>

namespace onpdf::engine {
namespace {

Error verify_error(const std::string& what) {
  return Error{ErrorCode::kSaveVerifyFailed, what};
}

// 암호 입력을 소유자(권한) 암호 없이 열었는데 그 보안을 풀거나 바꾸는 결과를 만들면 제한 우회다
// (#185 규칙). 평문·새 보안이면 모든 입력, 원본 복사면 복사 원본(병합의 첫 파일·분할 원본)이 아닌
// 입력만 본다 — 그 입력의 보안은 결과에 남지 않는다. kSecurityError (추출 금지 kPermissionDenied 와
// 구별)
Result<void> check_owner(const StructureInput& input, bool security_kept) {
  if (security_kept) return {};
  auto access = QpdfTools::password_access(input.path, input.password);
  if (!access) {
    Error e = access.error();
    e.message = path_to_utf8(input.path) + ": " + e.message;
    return std::unexpected(e);
  }
  if (access->encrypted && !access->owner)
    return make_error(ErrorCode::kSecurityError,
                      path_to_utf8(input.path) +
                          ": removing or changing security needs the permissions password");
  return {};
}

Result<void> check_security(const OutputSecurity& security) {
  if (security.kind != OutputSecurity::Kind::kSet) return {};
  if (auto problem = security_problem(security.security))
    return make_error(ErrorCode::kInvalidArgument, *problem);
  return {};
}

// 결과 검증: 결과를 여는 암호로 구조 검사 + 쪽 수. 새 보안이면 빈 암호로 열리지 않고(열기 암호가
// 있으면), 권한 암호는 소유자 키에 맞고 열기 암호는 맞지 않으며(따로 있으면), 복사 권한이 요청과
// 같다. 평문이면 암호화가 없다
Result<void> verify_output(const std::filesystem::path& temp, const OutputSecurity& security,
                           int expected_pages) {
  const std::string password = security.reopen_password();
  if (auto checked = QpdfTools::check(temp, password); !checked)
    return std::unexpected(checked.error());
  auto pages = QpdfTools::page_count(temp, password);
  if (!pages) return std::unexpected(pages.error());
  if (*pages != expected_pages) return std::unexpected(verify_error("page count mismatch"));
  const bool encrypting =
      security.kind == OutputSecurity::Kind::kSet && security.security.encrypted();
  if (security.kind == OutputSecurity::Kind::kPlain ||
      (security.kind == OutputSecurity::Kind::kSet && !encrypting)) {
    auto access = QpdfTools::password_access(temp);
    if (!access || access->encrypted) return std::unexpected(verify_error("output is encrypted"));
    return {};
  }
  if (!encrypting) return {};  // kCopy: 원본과 같은 암호로 열렸다
  const DocumentSecurity& s = security.security;
  if (!s.user_password.empty() && QpdfTools::page_count(temp, ""))
    return std::unexpected(verify_error("opens without the open password"));
  auto owner = QpdfTools::password_access(temp, s.effective_owner());
  if (!owner || !owner->encrypted || !owner->owner)
    return std::unexpected(verify_error("permissions password does not match the owner key"));
  if (s.effective_owner() != s.user_password) {
    auto user = QpdfTools::password_access(temp, s.user_password);
    if (!user || user->owner)
      return std::unexpected(verify_error("open password matches the permissions key"));
    auto copy = QpdfTools::allows_extraction(temp, s.user_password);
    if (!copy || *copy != s.permissions.copy)
      return std::unexpected(verify_error("copy permission differs from the request"));
  }
  return {};
}

}  // namespace

Result<SaveResult> merge_files_safely(const std::vector<StructureInput>& inputs,
                                      const std::filesystem::path& output,
                                      const OutputSecurity& security, const ProgressFn& progress,
                                      std::vector<std::string>* warnings) {
  if (inputs.empty()) return make_error(ErrorCode::kInvalidArgument, "no input files");
  if (auto ok = check_security(security); !ok) return std::unexpected(ok.error());
  int expected = 0;
  for (const auto& in : inputs) {
    auto n = QpdfTools::page_count(in.path, in.password);
    if (!n) {
      Error e = n.error();
      e.message = path_to_utf8(in.path) + ": " + e.message;
      return std::unexpected(e);
    }
    expected += *n;
  }
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    const bool kept = security.kind == OutputSecurity::Kind::kCopy && i == 0;
    if (auto ok = check_owner(inputs[i], kept); !ok) return std::unexpected(ok.error());
  }
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    auto r = QpdfTools::merge(inputs, temps.front(), progress, security);
    if (!r) return std::unexpected(r.error());
    if (warnings) warnings->insert(warnings->end(), r->warnings.begin(), r->warnings.end());
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&, const std::filesystem::path& temp) {
    return verify_output(temp, security, expected);
  };
  auto results = write_files_safely({output}, hooks);
  if (!results) return std::unexpected(results.error());
  return results->front();
}

Result<std::vector<SaveResult>> split_file_safely(const StructureInput& input,
                                                  const std::vector<PageRange>& ranges,
                                                  const std::vector<std::filesystem::path>& outputs,
                                                  const OutputSecurity& security,
                                                  const ProgressFn& progress,
                                                  std::vector<std::string>* warnings) {
  if (ranges.empty() || ranges.size() != outputs.size())
    return make_error(ErrorCode::kInvalidArgument, "ranges and outputs differ");
  if (auto ok = check_security(security); !ok) return std::unexpected(ok.error());
  if (auto ok = check_owner(input, security.kind == OutputSecurity::Kind::kCopy); !ok)
    return std::unexpected(ok.error());
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    for (std::size_t i = 0; i < temps.size(); ++i) {
      auto r = QpdfTools::extract(input, ranges[i], temps[i], {}, security);
      if (!r) return std::unexpected(r.error());
      if (warnings) warnings->insert(warnings->end(), r->warnings.begin(), r->warnings.end());
      if (progress) progress(static_cast<int>((i + 1) * 100 / temps.size()));
    }
    return {};
  };
  hooks.verify = [&](std::size_t i, const std::filesystem::path&,
                     const std::filesystem::path& temp) {
    return verify_output(temp, security, ranges[i].last - ranges[i].first + 1);
  };
  return write_files_safely(outputs, hooks);
}

}  // namespace onpdf::engine

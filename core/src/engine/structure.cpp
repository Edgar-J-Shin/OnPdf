#include "onpdf/core/engine/structure.h"

#include "onpdf/core/engine/compress.h"

#include "onpdf/core/platform/path.h"

#include <string>
#include <system_error>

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
// 같다. 평문이면 암호화가 없다. require_clean (#281): 복구 사본은 경고까지 깨끗해야 한다.
// expected_pages < 0 이면 쪽 수 비교 생략 — 손상 원본은 쪽 수를 못 셀 수 있다
Result<void> verify_output(const std::filesystem::path& temp, const OutputSecurity& security,
                           int expected_pages, bool require_clean = false) {
  const std::string password = security.reopen_password();
  auto checked = QpdfTools::check(temp, password);
  if (!checked) return std::unexpected(checked.error());
  if (require_clean && !checked->warnings.empty())
    return std::unexpected(verify_error("copy still has qpdf warnings"));
  auto pages = QpdfTools::page_count(temp, password);
  if (!pages) return std::unexpected(pages.error());
  if (expected_pages >= 0 && *pages != expected_pages)
    return std::unexpected(verify_error("page count mismatch"));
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

// 복구·용량 줄이기 사본 (#281·#473) 의 공통 검사: 출력 ≠ 입력, kCopy 는 입력 자신만, 새 보안 규칙,
// 소유자 검사. 소유자 검사는 check_owner 와 같은 규칙이되 입력을 열 수 없을 때(kJobFailed)는 판단을
// 미룬다 — rewrite 가 같은 열기를 하므로 그때 kInvalidFormat 으로 끝난다 (못 여는 입력을 소유자
// 검사가 먼저 다른 코드로 가리지 않게)
Result<void> check_copy_rules(const StructureInput& input, const std::filesystem::path& output,
                              const OutputSecurity& security, const char* what) {
  const std::string name = what;
  std::error_code ec;
  if (input.path.lexically_normal() == output.lexically_normal() ||
      (std::filesystem::exists(output, ec) && std::filesystem::equivalent(input.path, output, ec)))
    return make_error(ErrorCode::kInvalidArgument, name + " output must differ from the input");
  if (security.kind == OutputSecurity::Kind::kCopy) {
    // kCopy 는 rewrite 의 "보안 미지정 = 입력 암호화 유지" 로만 구현한다 — 다른 파일의 보안을
    // 복사하려면 또 한 번의 열기가 필요해 실패 조합만 늘린다
    std::error_code copy_ec;
    const bool same_file = security.copy_from.lexically_normal() == input.path.lexically_normal() ||
                           std::filesystem::equivalent(security.copy_from, input.path, copy_ec);
    if (!same_file || security.copy_password != input.password)
      return make_error(ErrorCode::kInvalidArgument,
                        name + " copies security from the input only");
  }
  if (auto ok = check_security(security); !ok) return std::unexpected(ok.error());
  if (security.kind != OutputSecurity::Kind::kCopy) {
    auto access = QpdfTools::password_access(input.path, input.password);
    if (access) {
      if (access->encrypted && !access->owner)
        return make_error(ErrorCode::kSecurityError,
                          path_to_utf8(input.path) +
                              ": removing or changing security needs the permissions password");
    } else if (access.error().code == ErrorCode::kPasswordRequired ||
               access.error().code == ErrorCode::kFileNotFound) {
      Error e = access.error();
      e.message = path_to_utf8(input.path) + ": " + e.message;
      return std::unexpected(e);
    }
  }
  return {};
}

// RewriteOptions 의 출력 보안: kCopy 는 비워 입력 암호화 유지, kPlain 은 빈 보안(= 평문)
void apply_output_security(RewriteOptions& options, const OutputSecurity& security) {
  if (security.kind == OutputSecurity::Kind::kPlain)
    options.security = DocumentSecurity{};
  else if (security.kind == OutputSecurity::Kind::kSet)
    options.security = security.security;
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

Result<SaveResult> extract_pages_safely(const StructureInput& input,
                                        const std::vector<PageRange>& ranges,
                                        const std::filesystem::path& output,
                                        const OutputSecurity& security, const ProgressFn& progress,
                                        std::vector<std::string>* warnings) {
  if (ranges.empty()) return make_error(ErrorCode::kInvalidArgument, "no pages to extract");
  int count = 0;
  for (const PageRange& range : ranges) count += range.last - range.first + 1;
  if (auto ok = check_security(security); !ok) return std::unexpected(ok.error());
  if (auto ok = check_owner(input, security.kind == OutputSecurity::Kind::kCopy); !ok)
    return std::unexpected(ok.error());
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    auto r = QpdfTools::extract(input, ranges, temps.front(), progress, security);
    if (!r) return std::unexpected(r.error());
    if (warnings) warnings->insert(warnings->end(), r->warnings.begin(), r->warnings.end());
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&, const std::filesystem::path& temp) {
    return verify_output(temp, security, count);
  };
  auto saved = write_files_safely({output}, hooks);
  if (!saved) return std::unexpected(saved.error());
  return saved->front();
}

Result<SaveResult> repair_file_safely(const StructureInput& input,
                                      const std::filesystem::path& output,
                                      const OutputSecurity& security, const ProgressFn& progress,
                                      std::vector<std::string>* warnings) {
  if (auto ok = check_copy_rules(input, output, security, "repair"); !ok)
    return std::unexpected(ok.error());
  // 손상 원본은 쪽 수를 못 셀 수 있다 — 세어지면 사본과 비교하고, 아니면 생략(-1)
  int expected = -1;
  if (auto n = QpdfTools::page_count(input.path, input.password)) expected = *n;
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    RewriteOptions options;
    options.repair = true;  // 옵션이 모두 비어도 객체 모델 경로로 (#264 암호 재시도·경고 수집)
    apply_output_security(options, security);
    if (progress) progress(10);
    auto r = QpdfTools::rewrite(input.path, temps.front(), input.password, options);
    if (!r) return std::unexpected(r.error());
    if (warnings) warnings->insert(warnings->end(), r->warnings.begin(), r->warnings.end());
    if (progress) progress(90);
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&, const std::filesystem::path& temp) {
    return verify_output(temp, security, expected, /*require_clean=*/true);
  };
  auto results = write_files_safely({output}, hooks);
  if (!results) return std::unexpected(results.error());
  return results->front();
}


Result<CompressResult> compress_file_safely(const StructureInput& input,
                                            const std::filesystem::path& output,
                                            const CompressOptions& options,
                                            const OutputSecurity& security,
                                            const ProgressFn& progress) {
  if (auto ok = check_copy_rules(input, output, security, "compress"); !ok)
    return std::unexpected(ok.error());
  std::error_code ec;
  const auto input_bytes = std::filesystem::file_size(input.path, ec);
  if (ec)
    return make_error(ErrorCode::kFileNotFound, "file not found: " + path_to_utf8(input.path));
  int expected = -1;
  if (options.expected_pages) {
    expected = *options.expected_pages;
  } else if (auto n = QpdfTools::page_count(input.path, input.password)) {
    expected = *n;
  }
  auto cancelled = [&] { return options.should_cancel && options.should_cancel(); };
  CompressResult result;
  result.report.input_bytes = input_bytes;
  bool not_smaller = false;
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    if (cancelled()) return make_error(ErrorCode::kCancelled, "compress cancelled");
    RewriteOptions rewrite;
    apply_output_security(rewrite, security);
    rewrite.compress = ImagePass{compress_level_params(options.level), options.should_cancel,
                                 progress};
    if (progress) progress(5);
    auto r = QpdfTools::rewrite(input.path, temps.front(), input.password, rewrite);
    if (!r) return std::unexpected(r.error());
    if (r->compress) result.report = std::move(*r->compress);
    result.report.input_bytes = input_bytes;
    result.report.warnings = r->warnings;
    std::error_code size_ec;
    result.report.output_bytes = std::filesystem::file_size(temps.front(), size_ec);
    if (size_ec) return make_error(ErrorCode::kIoError, "cannot read the size of the copy");
    if (progress) progress(90);
    if (result.report.output_bytes >= input_bytes) {
      // write_files_safely 가 임시 파일을 지우고 대상을 건드리지 않게 실패로 돌려보낸다
      not_smaller = true;
      return make_error(ErrorCode::kCancelled, "compress-not-smaller");
    }
    if (cancelled()) return make_error(ErrorCode::kCancelled, "compress cancelled");
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&, const std::filesystem::path& temp) {
    if (auto ok = verify_output(temp, security, expected, result.report.warnings.empty()); !ok)
      return ok;
    auto pages = QpdfTools::page_count(temp, security.reopen_password());
    if (!pages || *pages <= 0)
      return Result<void>(std::unexpected(verify_error("copy has no pages")));
    return Result<void>{};
  };
  auto saved = write_files_safely({output}, hooks);
  if (!saved) {
    if (not_smaller) return result;
    return std::unexpected(saved.error());
  }
  result.saved = saved->front();
  if (progress) progress(100);
  return result;
}

}  // namespace onpdf::engine

#pragma once

// 병합·분할 내보내기 (#37·#195): 현재 문서를 바꾸지 않는 qpdf 작업을 "임시 → 검증 → 교체"
// (write_files_safely) 로 한다. 앱(StructureJob 스레드)과 CLI 가 같은 함수를 쓴다. 결과 보안은
// OutputSecurity — 평문 / 원본 암호화 복사 / 새 보안(AES-256 R6). 검증은 결과를 여는 암호로
// qpdf check + 쪽 수, 새 보안이면 암호·소유자 키·복사 권한까지. PDFium 없음 (어느 스레드든)

#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/error.h"
#include "onpdf/core/page_ranges.h"

#include <filesystem>
#include <string>
#include <vector>

namespace onpdf::engine {

// inputs[0] 이 주 입력(목차·폼 보존). 모든 입력은 추출 권한이 필요하다(kPermissionDenied).
// 암호 입력을 소유자(권한) 암호 없이 열었으면 그 보안을 풀거나 바꾸는 결과는 kSecurityError — 첫
// 파일이고 원본 복사(첫 파일과 같게)면 된다.
// 새 보안이 규칙(security_problem)에 어긋나면 kInvalidArgument. warnings 가 있으면 qpdf 경고(손상
// 복구 등)를 덧붙인다
[[nodiscard]] Result<SaveResult> merge_files_safely(const std::vector<StructureInput>& inputs,
                                                    const std::filesystem::path& output,
                                                    const OutputSecurity& security = {},
                                                    const ProgressFn& progress = {},
                                                    std::vector<std::string>* warnings = nullptr);

// ranges[i] 쪽을 outputs[i] 로. 전부-또는-없음. 암호 문서를 소유자(권한) 암호 없이 연 입력에서
// 평문·새 보안으로 만들면 제한 우회라 kSecurityError — 원본 보안 복사(kCopy)는 된다
[[nodiscard]] Result<std::vector<SaveResult>> split_file_safely(
    const StructureInput& input, const std::vector<PageRange>& ranges,
    const std::vector<std::filesystem::path>& outputs, const OutputSecurity& security = {},
    const ProgressFn& progress = {}, std::vector<std::string>* warnings = nullptr);

}  // namespace onpdf::engine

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

// 쪽 추출 (#313): ranges 의 쪽을 차례로 output 하나로. 보안 규칙은 분할과 같다
[[nodiscard]] Result<SaveResult> extract_pages_safely(const StructureInput& input,
                                                      const std::vector<PageRange>& ranges,
                                                      const std::filesystem::path& output,
                                                      const OutputSecurity& security = {},
                                                      const ProgressFn& progress = {},
                                                      std::vector<std::string>* warnings = nullptr);

// 복구 저장 (#281): 손상 입력을 qpdf 복구 재작성으로 깨끗한 사본으로. 현재 문서·원본을 바꾸지
// 않는다. output 은 input 과 달라야 한다(제자리 복구 없음, kInvalidArgument). kCopy 는 rewrite 의
// "보안 미지정 = 입력 암호화 유지" 로 매핑되므로 copy_from 은 input 자신이어야 한다(아니면
// kInvalidArgument). qpdf 가 복구로도 못 열면 kInvalidFormat. 소유자 암호 없이 연 암호 문서를
// kPlain/kSet 으로 바꾸면 kSecurityError(#185·#195 규칙). 사본은 qpdf 검사가 경고까지 깨끗해야
// 성공이다(kSaveVerifyFailed) — 손상 원본은 쪽 수를 못 셀 수 있어 그때만 쪽 수 비교를 생략한다.
// warnings 에 복구 경고 원문을 덧붙인다
[[nodiscard]] Result<SaveResult> repair_file_safely(const StructureInput& input,
                                                    const std::filesystem::path& output,
                                                    const OutputSecurity& security = {},
                                                    const ProgressFn& progress = {},
                                                    std::vector<std::string>* warnings = nullptr);

}  // namespace onpdf::engine

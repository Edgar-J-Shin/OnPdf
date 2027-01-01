#pragma once

// 용량 줄인 사본 (#473): 복구 사본(#281)과 같은 내보내기 — 현재 문서·원본을 바꾸지 않고 qpdf 로
// 다시 써서 새 파일로. 앱(StructureJob 스레드)과 CLI 가 같은 함수를 쓴다. PDFium 없음

#include "onpdf/core/engine/compress_plan.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/error.h"

#include <filesystem>
#include <functional>
#include <optional>

namespace onpdf::engine {

struct CompressOptions {
  CompressLevel level = CompressLevel::kBalanced;
  // 사본이 가져야 할 쪽 수. 앱은 PDFium 이 센 값을 넘긴다. 비면 qpdf 가 센 입력 쪽 수(못 세면 비교
  // 생략 — 그래도 0쪽 사본은 거절한다)
  std::optional<int> expected_pages;
  // 그림 사이·쓰기 전에 본다 (작업 스레드에서 불린다). 참이면 kCancelled
  std::function<bool()> should_cancel;
};

struct CompressResult {
  std::optional<SaveResult> saved;  // 비면 "줄일 것 없음" — 대상 파일을 쓰지 않았다
  CompressReport report;
};

// output ≠ input (아니면 kInvalidArgument). 보안 규칙은 repair_file_safely 와 같다 — kCopy 는 입력
// 자신만(입력 암호화 유지), kPlain·kSet 은 암호 입력을 소유자 암호로 열었을 때만(kSecurityError).
// 손실 단계는 수정 권한 없이(소유자 아님) 연 암호 문서면 kPermissionDenied. qpdf 가 입력을 못
// 열면 kInvalidFormat. 사본 크기 ≥ 입력 크기면 쓰지 않고 성공(saved = nullopt, 대상 불변). 취소면
// kCancelled(대상 불변). 검증: 사본의 qpdf 검사 오류 없음(입력을 읽을 때 경고가 없었으면 경고도
// 없어야), 쪽 수, 보안(merge·split 과 같은 검사)
[[nodiscard]] Result<CompressResult> compress_file_safely(const StructureInput& input,
                                                          const std::filesystem::path& output,
                                                          const CompressOptions& options,
                                                          const OutputSecurity& security = {},
                                                          const ProgressFn& progress = {});

}  // namespace onpdf::engine

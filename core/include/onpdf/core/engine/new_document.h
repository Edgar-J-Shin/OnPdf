#pragma once

// 새 PDF 만들기 (#351): 빈 쪽·이미지 쪽으로 된 새 문서를 대상 파일에 "임시 → 검증 → 교체"
// (write_files_safely) 로 쓴다. 현재 문서를 바꾸지 않는 내보내기라 Command 가 아니다.
// PDFium 을 쓰므로 PDFium 워커 스레드(앱) 또는 PdfiumLibrary 를 만든 스레드(CLI·테스트)에서만

#include "onpdf/core/engine/page_object.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/error.h"
#include "onpdf/core/geometry.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

namespace onpdf::engine {

struct NewPageSpec {
  PageSize size;                     // 쪽 포인트 (각 변 1~14400)
  std::optional<ImageSource> image;  // 있으면 image_rect 에 넣는다
  Rect image_rect{};                 // 쪽 포인트 (좌상단 원점 — add_image_object 와 같다)
};

inline constexpr int kMaxNewPages = 100;

using NewDocumentProgress = std::function<void(int done, int total)>;  // 호출 스레드에서

// pages 를 차례로 쪽으로 만들어 target 에 쓴다. pages 는 소비한다(쪽에 넣은 이미지는 바로
// 놓는다). 실패면 target 은 그대로다(없던 파일은 생기지 않는다). 쪽 수가 1~kMaxNewPages 밖이거나
// 크기가 범위 밖이면 kInvalidArgument. 이미지를 넣지 못하면 "page k: …" 와 원래 코드(PDFium 이
// 거절한 JPEG = kInvalidFormat). 검증: 다시 열어 쪽 수·크기 + qpdf 구조 검사
[[nodiscard]] Result<SaveResult> create_document_safely(const std::filesystem::path& target,
                                                        std::vector<NewPageSpec> pages,
                                                        const NewDocumentProgress& progress = {});

}  // namespace onpdf::engine

#pragma once

// 새 PDF 의 쪽 계획 (#351): 용지 표, 이미지 쪽 크기, 요청 → engine::NewPageSpec 목록. 순수 함수
// (PDFium·Qt 없음). 파일 쓰기는 engine::create_document_safely

#include "onpdf/core/engine/new_document.h"
#include "onpdf/core/engine/page_object.h"
#include "onpdf/edit/image_pages.h"

#include <vector>

namespace onpdf::edit {

enum class Paper { kA4, kLetter, kLegal, kA5, kA3 };
inline constexpr Paper kPapers[] = {Paper::kA4, Paper::kLetter, Paper::kLegal, Paper::kA5,
                                    Paper::kA3};

// 쪽 포인트. landscape 면 가로·세로를 바꾼다 (A4 595.276×841.890 …)
[[nodiscard]] engine::PageSize paper_size(Paper paper, bool landscape);

enum class ImageFit {
  kPaper,    // 용지에 맞춤: 용지를 이미지 방향으로 돌리고 비율 맞춤 가운데 (#349 와 같다)
  kNatural,  // 이미지 크기 그대로: kNaturalDpi 로 pt 환산, 쪽 = 이미지
};
inline constexpr double kNaturalDpi = 96.0;

// 이미지 크기 그대로의 쪽: px × 72/96 pt. 긴 변이 14400pt 를 넘으면 비율대로 줄이고, 짧은 변은
// 1pt 이상. 이미지는 쪽 전체. 잘못된 크기는 A4 세로 + 쪽 전체
[[nodiscard]] ImagePageLayout natural_image_page(int pixel_width, int pixel_height);

// 빈 쪽 count 장 (1~kMaxNewPages 는 create_document_safely 가 검사한다)
[[nodiscard]] std::vector<engine::NewPageSpec> blank_pages(Paper paper, bool landscape, int count);
// 이미지마다 쪽 하나. 소스는 쪽 스펙으로 옮긴다
[[nodiscard]] std::vector<engine::NewPageSpec> image_pages(std::vector<engine::ImageSource> images,
                                                           Paper paper, ImageFit fit);

}  // namespace onpdf::edit

#pragma once

// 그림 축소 (#473 용량 줄이기): 영역 평균(상자 필터, 비정수 비율). 순수 C++

#include <cstdint>
#include <span>
#include <vector>

namespace onpdf::image {

// src: 행 우선, 성분 comps 개가 섞인 표본. bits 는 8 또는 16(큰 끝 — PDF 표본 순서). 결과는 늘
// 8비트 new_w × new_h × comps. 16비트 값은 (v + 128) / 257 로 반올림해 8비트로 바꾼다. 같은 크기면
// 16→8 변환만 한다. new_w > w·new_h > h·크기 0·src 가 짧음·bits 가 8·16 이 아니면 빈 벡터
[[nodiscard]] std::vector<std::uint8_t> box_downsample(std::span<const std::uint8_t> src, int w,
                                                       int h, int comps, int bits, int new_w,
                                                       int new_h);

}  // namespace onpdf::image

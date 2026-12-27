#pragma once

// 이미지 소스 값 타입 — PDFium 없음. 이미지 객체(#49)·꾸밈 워터마크(#268)·이미지 도장(#392)이 함께
// 쓴다. 디코딩은 앱(Qt)이 하고 core 는 BGRA 픽셀 또는 JPEG 원본 바이트만 받는다 (원칙 1). 작은 헤더로
// 떼어 둔 이유: annotation.h(도장 소스)와 page_object.h 가 서로를 끌어오지 않게

#include <cstdint>
#include <variant>
#include <vector>

namespace onpdf::engine {

// 직선(사전 곱셈 아님) 알파 BGRA, stride = width * 4. 투명도는 PDFium 이 SMask 로 넣는다 (#49
// 프로브 A)
struct ImagePixels {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> bgra;
};

// JPEG 원본 바이트: 재압축 없이 /DCTDecode 로 넣는다. 크기는 앱이 헤더에서 읽어 둔다
struct JpegBytes {
  std::vector<std::uint8_t> bytes;
  int width = 0;
  int height = 0;
};

using ImageSource = std::variant<ImagePixels, JpegBytes>;

}  // namespace onpdf::engine

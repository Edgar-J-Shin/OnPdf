#pragma once

// 용량 줄이기 (#473) 의 단계·그림 판정·보고. 순수 C++ (qpdf·PDFium·Qt 없음) — qpdf_tools 의 그림
// 단계가 읽은 사실(ImageFacts)을 plan_image_action 에 넘겨 할 일을 정한다. 테스트는 qpdf 없이
// 판정만 본다

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::engine {

enum class CompressLevel { kLossless, kBalanced, kSmall };

struct CompressLevelParams {
  double threshold_dpi = 0;  // 그리는 해상도가 이보다 크면 줄인다. 0 = 그림을 건드리지 않음
  double target_dpi = 0;     // 줄일 때의 목표 해상도
  int quality = 0;           // JPEG 품질 (1~100)
  friend bool operator==(const CompressLevelParams&, const CompressLevelParams&) = default;
};

// 무손실 {0,0,0} / 균형 {225,150,80} / 최소 {144,96,60} — 스파이크 측정(#473 설계 0절)으로 정했다
[[nodiscard]] CompressLevelParams compress_level_params(CompressLevel level);
[[nodiscard]] std::string_view compress_level_name(CompressLevel level);  // "lossless"…
[[nodiscard]] std::optional<CompressLevel> parse_compress_level(std::string_view name);

// 그림을 건드리지 않은 이유. 이름(image_skip_name)은 보고·CLI 출력에 쓰는 안정된 문자열
enum class ImageSkip {
  kNone,              // 다시 부호화한다
  kImageMask,         // /ImageMask true (1비트 스텐실)
  kMask,              // /Mask 배열(색 키) 또는 스트림(스텐실 마스크)
  kFilter,            // 해독할 수 없는 필터 조합
  kBilevel,           // JBIG2·CCITT
  kJpx,               // JPEG 2000
  kColorSpace,        // Indexed·Separation·DeviceN·Lab 등
  kBitsPerComponent,  // 8·16 이 아님
  kDecodeArray,       // 기본이 아닌 /Decode
  kTooLarge,          // 해독 상한 초과
  kNotDrawn,          // 어디서도 그리지 않음 (썸네일·미사용)
  kUnknownPlace,      // 패턴·Type3·SMask 그룹 안 등 그리는 크기를 모름
  kAdobeCmyk,         // Adobe APP14 표식이 있는 DCT CMYK (반전 관례 — 엔진마다 해석이 다르다)
  kSmask,             // SMask 를 다룰 수 없다 (형식·/Matte·여러 그림이 공유)
  kDecodeFailed,      // 해독 실패·길이 부족·부호화 왕복 불일치
  kResolutionOk,      // 이미 기준 해상도 이하
  kNotSmaller,        // 다시 부호화해도 작아지지 않는다
};
[[nodiscard]] std::string_view image_skip_name(ImageSkip skip);

// 해독한 그림 한 장의 바이트 상한 (w × h × 성분 × 바이트). 넘으면 kTooLarge
inline constexpr std::uint64_t kMaxDecodeBytes = 512ull * 1024 * 1024;
inline constexpr std::int64_t kMaxCompressPixels = 100'000'000;

struct ImageFacts {
  int width = 0, height = 0;
  int components = 0;  // 1·3·4, 0 = 다루지 않는 색 공간
  int bits = 0;        // /BitsPerComponent
  bool image_mask = false;
  bool mask = false;  // /Mask 가 있다 (배열이든 스트림이든)
  bool default_decode = true;
  enum class Codec { kRaw, kDct, kJpx, kBilevel, kOther } codec = Codec::kRaw;
  bool adobe_cmyk = false;  // DCT + 4 성분 + APP14 "Adobe"
  bool smask_ok = true;     // SMask 없음, 또는 8·16비트 Gray·기본 Decode·/Matte 없음·공유 아님
  // 그리는 자리마다 단위 정사각형이 놓이는 폭·높이 (pt, UserUnit 반영)
  std::vector<std::pair<double, double>> places;
  bool unknown_place = false;
};

struct ImageAction {
  ImageSkip skip = ImageSkip::kNone;  // kNone 이면 다시 부호화
  int new_width = 0, new_height = 0;  // 줄이지 않으면 원래 크기
  int quality = 0;
  [[nodiscard]] bool downsample(const ImageFacts& f) const {
    return new_width < f.width || new_height < f.height;
  }
};

// 첫 해당에서 멈춘다: 마스크 → 코덱 → 색 공간 → 비트 → Decode → Adobe CMYK → SMask → 크기 상한
// → 모르는 자리 → 자리 없음 → 해상도. 해상도 = 모든 자리·두 축의 px ÷ (pt/72) 가운데 가장 작은 값
// (가장 크게 그린 곳). 크기 ≤ 1e-6 pt 인 자리는 무시한다. 기준 이하면 형식과 관계없이 그대로 둔다
// (Flate 선화를 JPEG 으로 바꾸지 않는다 — 측정 0.13% 이득). params.threshold_dpi == 0 이면 늘
// kResolutionOk
[[nodiscard]] ImageAction plan_image_action(const ImageFacts& facts,
                                            const CompressLevelParams& params);

struct CompressReport {
  std::uintmax_t input_bytes = 0, output_bytes = 0;
  int images = 0;        // 본 그림 수 (SMask 제외)
  int recompressed = 0;  // 다시 부호화한 그림
  int downsampled = 0;   // 그 가운데 줄인 그림
  std::uintmax_t image_bytes_before = 0, image_bytes_after = 0;  // 원시 스트림 길이 합
  std::map<std::string, int> skipped;                            // image_skip_name → 개수
  bool walk_over_budget = false;  // 그림 자리를 다 세지 못해 그림을 건드리지 않았다
  std::vector<std::string> warnings;  // 입력을 읽을 때 qpdf 경고
};

}  // namespace onpdf::engine

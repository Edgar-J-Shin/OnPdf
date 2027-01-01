// 용량 줄이기 (#473) 의 순수 판정: 단계 표·이름, 그림마다 할 일(건너뛴 이유·줄일 크기)
#include "onpdf/core/engine/compress_plan.h"

#include <gtest/gtest.h>

namespace onpdf::engine {
namespace {

ImageFacts photo(int w, int h, double w_pt, double h_pt) {
  ImageFacts f;
  f.width = w;
  f.height = h;
  f.components = 3;
  f.bits = 8;
  f.places = {{w_pt, h_pt}};
  return f;
}

const CompressLevelParams kBalanced = compress_level_params(CompressLevel::kBalanced);

TEST(CompressPlan, LevelTableAndNames) {
  EXPECT_EQ(compress_level_params(CompressLevel::kLossless), (CompressLevelParams{0, 0, 0}));
  EXPECT_EQ(kBalanced, (CompressLevelParams{225, 150, 80}));
  EXPECT_EQ(compress_level_params(CompressLevel::kSmall), (CompressLevelParams{144, 96, 60}));
  for (const auto level :
       {CompressLevel::kLossless, CompressLevel::kBalanced, CompressLevel::kSmall}) {
    EXPECT_EQ(parse_compress_level(compress_level_name(level)), level);
  }
  EXPECT_FALSE(parse_compress_level("tiny"));
  EXPECT_FALSE(parse_compress_level(""));
  EXPECT_EQ(image_skip_name(ImageSkip::kResolutionOk), "resolution-ok");
}

TEST(CompressPlan, DownsamplesToTargetResolution) {
  // 600px 를 1인치에 = 600dpi → 150dpi 면 150px
  const auto a = plan_image_action(photo(600, 300, 72, 36), kBalanced);
  EXPECT_EQ(a.skip, ImageSkip::kNone);
  EXPECT_EQ(a.new_width, 150);
  EXPECT_EQ(a.new_height, 75);
  EXPECT_EQ(a.quality, 80);
  EXPECT_TRUE(a.downsample(photo(600, 300, 72, 36)));
}

TEST(CompressPlan, LargestPlaceDecides) {
  // 같은 그림을 2인치·0.5인치로: 큰 자리(2인치 = 300dpi) 기준
  auto f = photo(600, 600, 144, 144);
  f.places.emplace_back(36, 36);
  const auto a = plan_image_action(f, kBalanced);
  EXPECT_EQ(a.new_width, 300);
}

TEST(CompressPlan, AnisotropicPlaceUsesLowerAxis) {
  // 가로 1인치(600dpi), 세로 4인치(150dpi) — 낮은 쪽이 기준이라 기준 이하
  EXPECT_EQ(plan_image_action(photo(600, 600, 72, 288), kBalanced).skip, ImageSkip::kResolutionOk);
}

TEST(CompressPlan, ThresholdBoundary) {
  EXPECT_EQ(plan_image_action(photo(225, 225, 72, 72), kBalanced).skip, ImageSkip::kResolutionOk);
  const auto a = plan_image_action(photo(226, 226, 72, 72), kBalanced);
  EXPECT_EQ(a.skip, ImageSkip::kNone);
  EXPECT_EQ(a.new_width, 150);
}

TEST(CompressPlan, LosslessNeverTouchesImages) {
  EXPECT_EQ(plan_image_action(photo(6000, 6000, 72, 72), compress_level_params(
                                                             CompressLevel::kLossless))
                .skip,
            ImageSkip::kResolutionOk);
}

TEST(CompressPlan, DegenerateAndMissingPlaces) {
  auto f = photo(600, 600, 0, 0);
  EXPECT_EQ(plan_image_action(f, kBalanced).skip, ImageSkip::kNotDrawn);
  f.places.clear();
  EXPECT_EQ(plan_image_action(f, kBalanced).skip, ImageSkip::kNotDrawn);
  f.places = {{0, 0}, {72, 72}};  // 0 크기 자리는 무시
  EXPECT_EQ(plan_image_action(f, kBalanced).new_width, 150);
  f.unknown_place = true;  // 크기 모르는 자리가 하나라도 있으면 줄이지 않는다
  EXPECT_EQ(plan_image_action(f, kBalanced).skip, ImageSkip::kUnknownPlace);
  f.places.clear();  // 패턴 안에만 있는 그림: 그리지 않음이 아니라 크기 모름
  EXPECT_EQ(plan_image_action(f, kBalanced).skip, ImageSkip::kUnknownPlace);
}

TEST(CompressPlan, SkipReasonsInOrder) {
  auto base = photo(600, 600, 72, 72);
  auto check = [&](auto change, ImageSkip expected) {
    ImageFacts f = base;
    change(f);
    EXPECT_EQ(plan_image_action(f, kBalanced).skip, expected) << image_skip_name(expected);
  };
  check([](ImageFacts& f) { f.image_mask = true; }, ImageSkip::kImageMask);
  check([](ImageFacts& f) { f.mask = true; }, ImageSkip::kMask);
  check([](ImageFacts& f) { f.codec = ImageFacts::Codec::kJpx; }, ImageSkip::kJpx);
  check([](ImageFacts& f) { f.codec = ImageFacts::Codec::kBilevel; }, ImageSkip::kBilevel);
  check([](ImageFacts& f) { f.codec = ImageFacts::Codec::kOther; }, ImageSkip::kFilter);
  check([](ImageFacts& f) { f.components = 0; }, ImageSkip::kColorSpace);
  check([](ImageFacts& f) { f.bits = 4; }, ImageSkip::kBitsPerComponent);
  check([](ImageFacts& f) { f.default_decode = false; }, ImageSkip::kDecodeArray);
  check([](ImageFacts& f) { f.adobe_cmyk = true; }, ImageSkip::kAdobeCmyk);
  check([](ImageFacts& f) { f.smask_ok = false; }, ImageSkip::kSmask);
  check(
      [](ImageFacts& f) {
        f.width = 20000;
        f.height = 10000;
      },
      ImageSkip::kTooLarge);
  check([](ImageFacts& f) { f.width = 0; }, ImageSkip::kDecodeFailed);
  // 마스크가 코덱보다 먼저
  check(
      [](ImageFacts& f) {
        f.image_mask = true;
        f.codec = ImageFacts::Codec::kJpx;
      },
      ImageSkip::kImageMask);
}

TEST(CompressPlan, SixteenBitCountsTwiceTowardTheByteLimit) {
  auto f = photo(10000, 9000, 72, 72);  // 9천만 px × 3 = 270MB (8비트 통과)
  EXPECT_NE(plan_image_action(f, kBalanced).skip, ImageSkip::kTooLarge);
  f.bits = 16;  // 540MB > 512MiB
  EXPECT_EQ(plan_image_action(f, kBalanced).skip, ImageSkip::kTooLarge);
}

TEST(CompressPlan, NewSizeIsAtLeastOnePixel) {
  const auto a = plan_image_action(photo(300, 2, 1, 0.005), kBalanced);
  EXPECT_EQ(a.skip, ImageSkip::kNone);
  EXPECT_GE(a.new_height, 1);
  EXPECT_LE(a.new_width, 300);
}

}  // namespace
}  // namespace onpdf::engine

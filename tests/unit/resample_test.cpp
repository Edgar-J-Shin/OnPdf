// 그림 축소 (#473): 영역 평균, 16→8 비트 변환, 잘못된 입력
#include "onpdf/core/image/resample.h"

#include <gtest/gtest.h>

#include <numeric>

namespace onpdf::image {
namespace {

TEST(Resample, UniformImageStaysUniform) {
  const std::vector<std::uint8_t> src(7 * 5 * 3, 77);
  const auto out = box_downsample(src, 7, 5, 3, 8, 3, 2);
  ASSERT_EQ(out.size(), 3u * 2u * 3u);
  for (const auto v : out) EXPECT_EQ(v, 77);
}

TEST(Resample, TwoByTwoAveragesToOne) {
  const std::vector<std::uint8_t> src{0, 100, 200, 44};
  const auto out = box_downsample(src, 2, 2, 1, 8, 1, 1);
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0], 86);  // (0 + 100 + 200 + 44) / 4
}

TEST(Resample, NonIntegerRatioKeepsMean) {
  std::vector<std::uint8_t> src(10 * 10);
  for (std::size_t i = 0; i < src.size(); ++i) src[i] = static_cast<std::uint8_t>(i * 7 % 256);
  const auto out = box_downsample(src, 10, 10, 1, 8, 3, 3);
  ASSERT_EQ(out.size(), 9u);
  const double in_mean =
      std::accumulate(src.begin(), src.end(), 0.0) / static_cast<double>(src.size());
  const double out_mean =
      std::accumulate(out.begin(), out.end(), 0.0) / static_cast<double>(out.size());
  EXPECT_NEAR(out_mean, in_mean, 0.6);
}

TEST(Resample, ChannelsStaySeparate) {
  std::vector<std::uint8_t> src;
  for (int i = 0; i < 16; ++i) src.insert(src.end(), {10, 20, 30, 40});
  const auto out = box_downsample(src, 4, 4, 4, 8, 2, 2);
  ASSERT_EQ(out.size(), 16u);
  for (std::size_t i = 0; i < out.size(); i += 4) {
    EXPECT_EQ(out[i], 10);
    EXPECT_EQ(out[i + 1], 20);
    EXPECT_EQ(out[i + 2], 30);
    EXPECT_EQ(out[i + 3], 40);
  }
}

TEST(Resample, SixteenBitRoundsToEightBit) {
  // 큰 끝 16비트: 0xFFFF → 255, 0x8080 → 128, 0x0000 → 0
  const std::vector<std::uint8_t> src{0xFF, 0xFF, 0x80, 0x80, 0x00, 0x00};
  const auto out = box_downsample(src, 3, 1, 1, 16, 3, 1);  // 같은 크기 = 변환만
  ASSERT_EQ(out.size(), 3u);
  EXPECT_EQ(out[0], 255);
  EXPECT_EQ(out[1], 128);
  EXPECT_EQ(out[2], 0);
}

TEST(Resample, RejectsBadInput) {
  const std::vector<std::uint8_t> src(4 * 4, 1);
  EXPECT_TRUE(box_downsample(src, 4, 4, 1, 8, 5, 4).empty()) << "키우기는 하지 않는다";
  EXPECT_TRUE(box_downsample(src, 4, 4, 1, 8, 0, 4).empty());
  EXPECT_TRUE(box_downsample(src, 4, 4, 1, 4, 2, 2).empty()) << "8·16 비트만";
  EXPECT_TRUE(box_downsample(src, 4, 4, 2, 8, 2, 2).empty()) << "표본이 모자라다";
  EXPECT_FALSE(box_downsample(src, 4, 4, 1, 8, 4, 4).empty());
}

}  // namespace
}  // namespace onpdf::image

#include "onpdf/core/engine/compress_plan.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace onpdf::engine {

CompressLevelParams compress_level_params(CompressLevel level) {
  switch (level) {
    case CompressLevel::kLossless:
      return {};
    case CompressLevel::kBalanced:
      return {225, 150, 80};
    case CompressLevel::kSmall:
      return {144, 96, 60};
  }
  return {};
}

std::string_view compress_level_name(CompressLevel level) {
  switch (level) {
    case CompressLevel::kLossless:
      return "lossless";
    case CompressLevel::kBalanced:
      return "balanced";
    case CompressLevel::kSmall:
      return "small";
  }
  return "balanced";
}

std::optional<CompressLevel> parse_compress_level(std::string_view name) {
  for (const auto level : {CompressLevel::kLossless, CompressLevel::kBalanced,
                           CompressLevel::kSmall}) {
    if (compress_level_name(level) == name) return level;
  }
  return std::nullopt;
}

std::string_view image_skip_name(ImageSkip skip) {
  switch (skip) {
    case ImageSkip::kNone:
      return "none";
    case ImageSkip::kImageMask:
      return "image-mask";
    case ImageSkip::kMask:
      return "mask";
    case ImageSkip::kFilter:
      return "filter";
    case ImageSkip::kBilevel:
      return "bilevel";
    case ImageSkip::kJpx:
      return "jpx";
    case ImageSkip::kColorSpace:
      return "color-space";
    case ImageSkip::kBitsPerComponent:
      return "bits";
    case ImageSkip::kDecodeArray:
      return "decode-array";
    case ImageSkip::kTooLarge:
      return "too-large";
    case ImageSkip::kNotDrawn:
      return "not-drawn";
    case ImageSkip::kUnknownPlace:
      return "unknown-place";
    case ImageSkip::kAdobeCmyk:
      return "adobe-cmyk";
    case ImageSkip::kSmask:
      return "smask";
    case ImageSkip::kDecodeFailed:
      return "decode-failed";
    case ImageSkip::kResolutionOk:
      return "resolution-ok";
    case ImageSkip::kNotSmaller:
      return "not-smaller";
  }
  return "none";
}

ImageAction plan_image_action(const ImageFacts& f, const CompressLevelParams& params) {
  auto skip = [](ImageSkip s) { return ImageAction{s, 0, 0, 0}; };
  if (f.image_mask) return skip(ImageSkip::kImageMask);
  if (f.mask) return skip(ImageSkip::kMask);
  switch (f.codec) {
    case ImageFacts::Codec::kJpx:
      return skip(ImageSkip::kJpx);
    case ImageFacts::Codec::kBilevel:
      return skip(ImageSkip::kBilevel);
    case ImageFacts::Codec::kOther:
      return skip(ImageSkip::kFilter);
    case ImageFacts::Codec::kRaw:
    case ImageFacts::Codec::kDct:
      break;
  }
  if (f.components != 1 && f.components != 3 && f.components != 4)
    return skip(ImageSkip::kColorSpace);
  if (f.bits != 8 && f.bits != 16) return skip(ImageSkip::kBitsPerComponent);
  if (!f.default_decode) return skip(ImageSkip::kDecodeArray);
  if (f.adobe_cmyk) return skip(ImageSkip::kAdobeCmyk);
  if (!f.smask_ok) return skip(ImageSkip::kSmask);
  if (f.width <= 0 || f.height <= 0) return skip(ImageSkip::kDecodeFailed);
  const auto pixels = static_cast<std::int64_t>(f.width) * f.height;
  const auto bytes = static_cast<std::uint64_t>(pixels) * static_cast<std::uint64_t>(f.components) *
                     static_cast<std::uint64_t>(f.bits / 8);
  if (pixels > kMaxCompressPixels || bytes > kMaxDecodeBytes) return skip(ImageSkip::kTooLarge);
  if (f.unknown_place) return skip(ImageSkip::kUnknownPlace);
  double dpi = std::numeric_limits<double>::infinity();
  for (const auto& [w_pt, h_pt] : f.places) {
    if (!(w_pt > 1e-6) || !(h_pt > 1e-6)) continue;  // NaN 도 거른다
    dpi = std::min({dpi, f.width / (w_pt / 72.0), f.height / (h_pt / 72.0)});
  }
  if (!std::isfinite(dpi)) return skip(ImageSkip::kNotDrawn);
  if (params.threshold_dpi <= 0 || dpi <= params.threshold_dpi)
    return skip(ImageSkip::kResolutionOk);
  const double factor = params.target_dpi / dpi;
  ImageAction action;
  action.new_width = std::clamp(static_cast<int>(std::lround(f.width * factor)), 1, f.width);
  action.new_height = std::clamp(static_cast<int>(std::lround(f.height * factor)), 1, f.height);
  action.quality = params.quality;
  return action;
}

}  // namespace onpdf::engine

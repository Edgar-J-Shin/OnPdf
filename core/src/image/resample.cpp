#include "onpdf/core/image/resample.h"

#include <algorithm>
#include <cmath>

namespace onpdf::image {
namespace {

// 목적지 칸 하나가 덮는 원본 칸과 겹친 길이 (원본 단위)
struct Tap {
  int index;
  double weight;
};

std::vector<std::vector<Tap>> taps_for(int src, int dst) {
  std::vector<std::vector<Tap>> out(static_cast<std::size_t>(dst));
  const double scale = static_cast<double>(src) / dst;
  for (int i = 0; i < dst; ++i) {
    const double a = i * scale, b = (i + 1) * scale;
    const int last = std::min(src, static_cast<int>(std::ceil(b)));
    for (int s = static_cast<int>(a); s < last; ++s) {
      const double w = std::min<double>(s + 1, b) - std::max<double>(s, a);
      if (w > 0) out[static_cast<std::size_t>(i)].push_back({s, w});
    }
  }
  return out;
}

}  // namespace

std::vector<std::uint8_t> box_downsample(std::span<const std::uint8_t> src, int w, int h,
                                         int comps, int bits, int new_w, int new_h) {
  const auto n = static_cast<std::size_t>(comps > 0 ? comps : 0);
  if (w <= 0 || h <= 0 || comps <= 0 || new_w <= 0 || new_h <= 0 || new_w > w || new_h > h)
    return {};
  if (bits != 8 && bits != 16) return {};
  const std::size_t bytes = static_cast<std::size_t>(bits / 8);
  const std::size_t row = static_cast<std::size_t>(w) * static_cast<std::size_t>(comps);
  if (src.size() < row * static_cast<std::size_t>(h) * bytes) return {};
  auto sample = [&](std::size_t i) -> double {
    if (bytes == 1) return src[i];
    return (src[2 * i] << 8) | src[2 * i + 1];
  };
  const double full = bits == 8 ? 255.0 : 65535.0;
  const std::size_t out_row = static_cast<std::size_t>(new_w) * n;
  std::vector<std::uint8_t> out(out_row * static_cast<std::size_t>(new_h));
  const auto xs = taps_for(w, new_w);
  const auto ys = taps_for(h, new_h);
  std::vector<double> acc(out_row);
  std::vector<double> line(out_row);
  for (int y = 0; y < new_h; ++y) {
    std::fill(acc.begin(), acc.end(), 0.0);
    double total = 0;
    for (const Tap& ty : ys[static_cast<std::size_t>(y)]) {
      total += ty.weight;
      const std::size_t base = static_cast<std::size_t>(ty.index) * row;
      for (std::size_t x = 0; x < static_cast<std::size_t>(new_w); ++x) {
        for (std::size_t c = 0; c < n; ++c) {
          double v = 0;
          for (const Tap& tx : xs[x])
            v += tx.weight * sample(base + static_cast<std::size_t>(tx.index) * n + c);
          line[x * n + c] = v;
        }
      }
      for (std::size_t i = 0; i < out_row; ++i) acc[i] += ty.weight * line[i];
    }
    const double area = total * (static_cast<double>(w) / new_w);
    std::uint8_t* dst = out.data() + static_cast<std::size_t>(y) * out_row;
    for (std::size_t i = 0; i < out_row; ++i) {
      const double v = acc[i] / area * 255.0 / full;
      dst[i] = static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 255L));
    }
  }
  return out;
}

}  // namespace onpdf::image

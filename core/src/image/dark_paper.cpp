#include "onpdf/core/image/dark_paper.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace onpdf::image {
namespace {

struct Luts {
  std::array<std::uint8_t, 256> r{}, g{}, b{};
};

int channel(std::uint32_t argb, int shift) { return static_cast<int>((argb >> shift) & 0xFFu); }

Luts make_luts(const engine::DarkPaper& colors) {
  Luts l;
  const int br = channel(colors.background, 16), bg = channel(colors.background, 8),
            bb = channel(colors.background, 0);
  const int tr = channel(colors.text, 16), tg = channel(colors.text, 8),
            tb = channel(colors.text, 0);
  for (int v = 0; v < 256; ++v) {
    // 반올림 나눗셈 (음수 차이 포함)
    const auto lerp = [v](int from, int to) {
      const int num = (to - from) * v;
      return static_cast<std::uint8_t>(from + (num >= 0 ? (num + 127) / 255 : (num - 127) / 255));
    };
    l.r[static_cast<std::size_t>(v)] = lerp(br, tr);
    l.g[static_cast<std::size_t>(v)] = lerp(bg, tg);
    l.b[static_cast<std::size_t>(v)] = lerp(bb, tb);
  }
  return l;
}

inline int shift_of(int r, int g, int b) {
  return 255 - 2 * ((77 * r + 150 * g + 29 * b + 128) >> 8);
}

inline std::size_t idx(int v) { return static_cast<std::size_t>(std::clamp(v, 0, 255)); }

}  // namespace

std::array<std::uint8_t, 3> dark_paper_rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                                           const engine::DarkPaper& colors) {
  const Luts l = make_luts(colors);
  const int k = shift_of(r, g, b);
  return {l.r[idx(r + k)], l.g[idx(g + k)], l.b[idx(b + k)]};
}

void apply_dark_paper(Bitmap& bitmap, const engine::DarkPaper& colors,
                      std::span<const PixelRect> keep) {
  if (bitmap.empty() || bitmap.stride < bitmap.width * 4) return;
  const Luts l = make_luts(colors);
  std::vector<std::pair<int, int>> spans;
  for (int y = 0; y < bitmap.height; ++y) {
    spans.clear();
    for (const PixelRect& k : keep) {
      if (y < k.y0 || y >= k.y1) continue;
      const int s = std::max(0, k.x0), e = std::min(bitmap.width, k.x1);
      if (s < e) spans.emplace_back(s, e);
    }
    std::sort(spans.begin(), spans.end());
    std::uint8_t* row = bitmap.pixels.data() +
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.stride);
    int x = 0;
    std::size_t si = 0;
    while (x < bitmap.width) {
      // 다음 보존 구간 전까지 변환한다 (겹친 구간은 합쳐 건너뛴다)
      while (si < spans.size() && spans[si].second <= x) ++si;
      const int stop = si < spans.size() ? std::max(x, spans[si].first) : bitmap.width;
      for (; x < stop; ++x) {
        std::uint8_t* p = row + static_cast<std::size_t>(x) * 4;
        const int b = p[0], g = p[1], r = p[2];
        const int k = shift_of(r, g, b);
        p[0] = l.b[idx(b + k)];
        p[1] = l.g[idx(g + k)];
        p[2] = l.r[idx(r + k)];
      }
      if (si < spans.size() && x < bitmap.width) x = std::max(x, spans[si].second);
    }
  }
}

}  // namespace onpdf::image

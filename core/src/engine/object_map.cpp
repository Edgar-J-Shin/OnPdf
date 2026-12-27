#include "onpdf/core/engine/object_map.h"

#include <algorithm>
#include <cmath>

namespace onpdf::engine {

double place_distance(const TextPlace& actual, const ExpectedText& expected) {
  const double dx = expected.x - actual.x, dy = expected.y - actual.y;
  if (actual.exact) return std::hypot(dx, dy);
  return std::abs(dx * actual.dir_y - dy * actual.dir_x);
}

double place_distance(const PlaceBox& actual, const PlaceBox& expected) {
  double worst = 0.0;
  for (std::size_t k = 0; k < 4; ++k) worst = std::max(worst, std::abs(actual[k] - expected[k]));
  return worst;
}

double place_tolerance(const ExpectedText& expected) {
  return std::max(1.5, 0.25 * std::abs(expected.em));
}

double place_tolerance(const PlaceBox& expected) {
  const double span =
      std::max(std::abs(expected[2] - expected[0]), std::abs(expected[3] - expected[1]));
  return 1.5 + 0.01 * span;
}

namespace {

template <typename Place, typename Expected>
std::string first_mismatch(const char* kind, const std::vector<Place>& actual,
                           const std::map<int, Expected>& expected) {
  for (const auto& [ordinal, want] : expected) {
    const std::string name = std::string(kind) + " " + std::to_string(ordinal);
    if (ordinal < 0 || ordinal >= static_cast<int>(actual.size())) return name + ": missing";
    const double off = place_distance(actual[static_cast<std::size_t>(ordinal)], want);
    // !(≤) 라서 비유한 값도 어긋난 것으로 본다
    if (!(off <= place_tolerance(want))) return name + ": " + std::to_string(off) + "pt";
  }
  return {};
}

}  // namespace

std::string find_place_mismatch(const ContentPlaces& actual, const ExpectedPlaces& expected) {
  if (auto why = first_mismatch("text", actual.text, expected.text); !why.empty()) return why;
  if (auto why = first_mismatch("image", actual.images, expected.images); !why.empty()) return why;
  if (auto why = first_mismatch("form", actual.forms, expected.forms); !why.empty()) return why;
  return first_mismatch("path", actual.paths, expected.paths);
}

}  // namespace onpdf::engine

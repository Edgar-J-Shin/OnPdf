#include "onpdf/edit/new_document.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace onpdf::edit {
namespace {

constexpr double kMaxPageSide = 14400.0;

std::pair<int, int> pixel_size(const engine::ImageSource& source) {
  return std::visit([](const auto& s) { return std::pair<int, int>{s.width, s.height}; }, source);
}

}  // namespace

engine::PageSize paper_size(Paper paper, bool landscape) {
  engine::PageSize size{595.276, 841.890};  // A4 (210×297mm)
  switch (paper) {
    case Paper::kA4:
      break;
    case Paper::kLetter:
      size = {612.0, 792.0};
      break;
    case Paper::kLegal:
      size = {612.0, 1008.0};
      break;
    case Paper::kA5:
      size = {419.528, 595.276};
      break;
    case Paper::kA3:
      size = {841.890, 1190.551};
      break;
  }
  if (landscape) std::swap(size.width, size.height);
  return size;
}

ImagePageLayout natural_image_page(int pixel_width, int pixel_height) {
  if (pixel_width <= 0 || pixel_height <= 0) {
    const engine::PageSize a4 = paper_size(Paper::kA4, false);
    return {a4, {0.0, 0.0, a4.width, a4.height}};
  }
  double w = pixel_width * 72.0 / kNaturalDpi;
  double h = pixel_height * 72.0 / kNaturalDpi;
  const double longest = std::max(w, h);
  if (longest > kMaxPageSide) {
    const double scale = kMaxPageSide / longest;
    w *= scale;
    h *= scale;
  }
  w = std::clamp(w, 1.0, kMaxPageSide);
  h = std::clamp(h, 1.0, kMaxPageSide);
  return {{w, h}, {0.0, 0.0, w, h}};
}

std::vector<engine::NewPageSpec> blank_pages(Paper paper, bool landscape, int count) {
  std::vector<engine::NewPageSpec> pages;
  if (count <= 0) return pages;
  pages.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) pages.push_back({paper_size(paper, landscape), {}, {}});
  return pages;
}

std::vector<engine::NewPageSpec> image_pages(std::vector<engine::ImageSource> images, Paper paper,
                                             ImageFit fit) {
  std::vector<engine::NewPageSpec> pages;
  pages.reserve(images.size());
  for (engine::ImageSource& image : images) {
    const auto [w, h] = pixel_size(image);
    const ImagePageLayout layout = fit == ImageFit::kNatural
                                       ? natural_image_page(w, h)
                                       : image_page_layout(paper_size(paper, false), w, h);
    pages.push_back({layout.page, std::move(image), layout.image});
  }
  return pages;
}

}  // namespace onpdf::edit

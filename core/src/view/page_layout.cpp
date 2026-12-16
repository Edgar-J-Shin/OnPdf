#include "onpdf/core/view/page_layout.h"

#include "onpdf/core/view/tile.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace onpdf::view {

PageLayout::PageLayout(std::vector<engine::PageSize> pages_pt, LayoutOptions options)
    : pages_pt_(std::move(pages_pt)), options_(options), columns_(options.columns == 2 ? 2 : 1) {
  for (int row = 0; row < row_count(); ++row)
    max_row_width_pt_ = std::max(max_row_width_pt_, row_width_pt(row));
  rebuild();
}

void PageLayout::set_scale_q(int scale_q) {
  scale_q_ = std::max(kMinScaleQ, scale_q);
  rebuild();
}

double PageLayout::scale() const noexcept {
  return dequantize_scale(scale_q_);
}

int PageLayout::row_count() const noexcept {
  return (page_count() + columns_ - 1) / columns_;
}

double PageLayout::row_width_pt(int row) const noexcept {
  double w = 0.0;
  for (int p = row * columns_; p < std::min(page_count(), (row + 1) * columns_); ++p)
    w += pages_pt_[static_cast<std::size_t>(p)].width;
  return w;
}

void PageLayout::set_top_inset(double inset) {
  inset = std::max(0.0, inset);
  if (top_inset_ == inset) return;
  top_inset_ = inset;
  rebuild();
}

void PageLayout::rebuild() {
  const int rows = row_count();
  row_tops_.assign(static_cast<std::size_t>(rows) + 1, 0.0);
  lefts_.assign(pages_pt_.size(), 0.0);
  // 줄 폭 (간격 포함)
  std::vector<double> row_widths(static_cast<std::size_t>(rows), 0.0);
  max_row_width_px_ = 0.0;
  for (int row = 0; row < rows; ++row) {
    double w = 0.0;
    for (int p = row * columns_; p < std::min(page_count(), (row + 1) * columns_); ++p) {
      if (p > row * columns_) w += options_.gap;
      w += page_pixel_size(pages_pt_[static_cast<std::size_t>(p)], scale_q_).w;
    }
    row_widths[static_cast<std::size_t>(row)] = w;
    max_row_width_px_ = std::max(max_row_width_px_, w);
  }
  double y = top_margin();
  for (int row = 0; row < rows; ++row) {
    row_tops_[static_cast<std::size_t>(row)] = y;
    double x = options_.margin +
               std::floor((max_row_width_px_ - row_widths[static_cast<std::size_t>(row)]) /
                          2.0);  // 정수 px 정렬
    double h = 0.0;
    for (int p = row * columns_; p < std::min(page_count(), (row + 1) * columns_); ++p) {
      const Size px = page_pixel_size(pages_pt_[static_cast<std::size_t>(p)], scale_q_);
      lefts_[static_cast<std::size_t>(p)] = x;
      x += px.w + options_.gap;
      h = std::max(h, px.h);
    }
    y += h + options_.gap;
  }
  row_tops_[static_cast<std::size_t>(rows)] = y;
}

Rect PageLayout::page_rect(int page) const {
  assert(page >= 0 && page < page_count());  // 구조 변경 뒤 옛 쪽 번호로 부르면 미정의 동작이다
  const auto i = static_cast<std::size_t>(page);
  const Size px = page_pixel_size(pages_pt_[i], scale_q_);
  return {lefts_[i], row_tops_[static_cast<std::size_t>(row_of(page))], px.w, px.h};
}

double PageLayout::total_height() const noexcept {
  if (pages_pt_.empty()) return 0.0;
  return row_tops_.back() - options_.gap + options_.margin;
}

double PageLayout::document_width() const noexcept {
  return max_row_width_px_ + 2.0 * options_.margin;
}

int PageLayout::row_at(double doc_y) const noexcept {
  // row_tops_[i] <= y < row_tops_[i+1]  →  i. 범위 밖은 clamp
  auto it = std::upper_bound(row_tops_.begin(), row_tops_.end() - 1, doc_y);
  auto idx = static_cast<long>(it - row_tops_.begin()) - 1;
  return static_cast<int>(std::clamp<long>(idx, 0, static_cast<long>(row_count()) - 1));
}

int PageLayout::page_at(double doc_y) const noexcept {
  if (pages_pt_.empty()) return -1;
  return row_at(doc_y) * columns_;
}

int PageLayout::page_at(Point doc) const noexcept {
  const int first = page_at(doc.y);
  if (first < 0 || columns_ == 1 || first + 1 >= page_count()) return first;
  const Rect left = page_rect(first);
  const Rect right = page_rect(first + 1);
  return doc.x < (left.right() + right.x) / 2.0 ? first : first + 1;
}

std::vector<int> PageLayout::pages_in(const Rect& viewport_doc) const {
  std::vector<int> out;
  if (pages_pt_.empty() || viewport_doc.empty()) return out;
  const int first = page_at(viewport_doc.y);
  const int last = std::min(page_count() - 1, page_at(viewport_doc.bottom()) + columns_ - 1);
  for (int p = first; p <= last; ++p) {
    if (page_rect(p).intersects(viewport_doc)) out.push_back(p);
  }
  return out;
}

Point PageLayout::doc_to_page_px(int page, Point doc) const {
  const Rect r = page_rect(page);
  return {doc.x - r.x, doc.y - r.y};
}

Point PageLayout::page_px_to_doc(int page, Point page_px) const {
  const Rect r = page_rect(page);
  return {page_px.x + r.x, page_px.y + r.y};
}

Point PageLayout::page_px_to_pt(int page, Point page_px) const {
  (void)page;
  const double s = scale();
  return {page_px.x / s, page_px.y / s};
}

namespace {
// 맞춤 배율은 내림으로 양자화한다. 반올림하면 문서가 뷰포트보다 최대 1.6% 커져 불필요한 스크롤바가
// 생긴다. 픽셀 크기는 올림(ceil)이므로 1px 여유를 둔다.
int quantize_floor(double scale) noexcept {
  const long q = static_cast<long>(std::floor(scale * kScaleQuantum));
  return static_cast<int>(q < kMinScaleQ ? kMinScaleQ : q);
}
}  // namespace

int PageLayout::fit_width_scale_q(double viewport_w) const noexcept {
  if (max_row_width_pt_ <= 0.0) return kScaleQuantum;
  const double gaps = columns_ > 1 && page_count() > 1 ? options_.gap : 0.0;
  const double avail = std::max(1.0, viewport_w - 2.0 * options_.margin - gaps - 1.0);
  return quantize_floor(avail / max_row_width_pt_);
}

int PageLayout::fit_page_scale_q(double viewport_w, double viewport_h, int page) const noexcept {
  if (pages_pt_.empty()) return kScaleQuantum;
  const int row = row_of(std::clamp(page, 0, page_count() - 1));
  double height_pt = 0.0;
  for (int p = row * columns_; p < std::min(page_count(), (row + 1) * columns_); ++p)
    height_pt = std::max(height_pt, pages_pt_[static_cast<std::size_t>(p)].height);
  const double width_pt = row_width_pt(row);
  const double gaps = columns_ > 1 && page_count() > 1 ? options_.gap : 0.0;
  const double aw = std::max(1.0, viewport_w - 2.0 * options_.margin - gaps - 1.0);
  const double ah = std::max(1.0, viewport_h - 2.0 * options_.margin - top_inset_ - 1.0);
  // 가장 넓은 줄도 뷰 너비 안에 들어가게 상한을 둔다. 아니면 가로 스크롤바가 생겼다 사라지며
  // 리사이즈 → relayout 진동이 일어난다
  const double cap = max_row_width_pt_ > 0.0 ? aw / max_row_width_pt_ : aw / width_pt;
  return quantize_floor(std::min({aw / width_pt, ah / height_pt, cap}));
}

}  // namespace onpdf::view

#pragma once

// 세로 연속 레이아웃. 모든 좌표는 "문서 픽셀"(배율 적용 후). 쪽은 가장 넓은 줄 기준 가운데 정렬.
// Qt 에 의존하지 않으며 메인 스레드에서만 쓴다.
//
// columns = 2 이면 두 쪽 보기 (UX 계획 2단계): 한 줄에 쪽 2개(0·1, 2·3 …)를 gap 간격으로 나란히
// 두고 줄 위쪽에 맞춘다. 마지막 줄이 한 쪽이면 그 쪽만 가운데. 줄 높이는 두 쪽 중 높은 쪽.
//
//   y=0 ┌─ margin ─┐
//       │  page 0  │  tops_[0]
//       │   gap    │
//       │  page 1  │  tops_[1]
//       └─ margin ─┘  total_height()

#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/geometry.h"

#include <vector>

namespace onpdf::view {

struct LayoutOptions {
  double gap = 12.0;     // 쪽 사이 간격 (문서 px)
  double margin = 16.0;  // 문서 가장자리 여백 (문서 px)
  int columns = 1;       // 1 = 한 쪽씩, 2 = 두 쪽 보기
};

class PageLayout {
 public:
  explicit PageLayout(std::vector<engine::PageSize> pages_pt, LayoutOptions options = {});

  void set_scale_q(int scale_q);
  // 첫 줄 위에 더 두는 여백 (문서 px): 문서 위에 떠 있는 도구 줄이 쪽 윗부분을 가리지 않게 (#330)
  void set_top_inset(double inset);
  [[nodiscard]] double top_margin() const noexcept { return options_.margin + top_inset_; }
  [[nodiscard]] int scale_q() const noexcept { return scale_q_; }
  [[nodiscard]] double scale() const noexcept;
  [[nodiscard]] const LayoutOptions& options() const noexcept { return options_; }

  [[nodiscard]] int page_count() const noexcept { return static_cast<int>(pages_pt_.size()); }
  [[nodiscard]] engine::PageSize page_size_pt(int page) const {
    return pages_pt_[static_cast<std::size_t>(page)];
  }
  [[nodiscard]] Rect page_rect(int page) const;          // 문서 px
  [[nodiscard]] double total_height() const noexcept;    // 여백 포함
  [[nodiscard]] double document_width() const noexcept;  // 가장 넓은 줄 + 양쪽 여백
  [[nodiscard]] int columns() const noexcept { return columns_; }

  // y 가 속한 줄의 첫 쪽 (간격은 위쪽 줄에 귀속). 범위 밖은 0 / 마지막 줄로 clamp. 쪽이 없으면 -1
  [[nodiscard]] int page_at(double doc_y) const noexcept;
  // 점이 속한 쪽: 두 쪽 보기면 두 쪽 사이 간격의 가운데를 기준으로 왼쪽·오른쪽을 고른다
  [[nodiscard]] int page_at(Point doc) const noexcept;
  // 뷰포트와 교차하는 쪽 번호 (오름차순)
  [[nodiscard]] std::vector<int> pages_in(const Rect& viewport_doc) const;

  [[nodiscard]] Point doc_to_page_px(int page, Point doc) const;
  [[nodiscard]] Point page_px_to_doc(int page, Point page_px) const;
  [[nodiscard]] Point page_px_to_pt(int page,
                                    Point page_px) const;  // 쪽 포인트 (좌상단 원점, y 아래)

  // 뷰포트 너비에 가장 넓은 줄을 맞추는 배율
  [[nodiscard]] int fit_width_scale_q(double viewport_w) const noexcept;
  // 특정 쪽(두 쪽 보기면 그 쪽의 줄) 전체가 뷰포트에 들어가는 배율
  [[nodiscard]] int fit_page_scale_q(double viewport_w, double viewport_h, int page) const noexcept;

 private:
  void rebuild();
  [[nodiscard]] int row_count() const noexcept;
  [[nodiscard]] int row_of(int page) const noexcept { return page / columns_; }
  [[nodiscard]] int row_at(double doc_y) const noexcept;
  [[nodiscard]] double row_width_pt(int row) const noexcept;  // 간격 제외

  std::vector<engine::PageSize> pages_pt_;
  LayoutOptions options_;
  int columns_ = 1;
  int scale_q_ = 64;
  double top_inset_ = 0.0;
  std::vector<double> row_tops_;  // 크기 rows+1, row_tops_[rows] = 마지막 줄 bottom + gap
  std::vector<double> lefts_;     // 쪽마다 x (문서 px)
  double max_row_width_px_ = 0.0;
  double max_row_width_pt_ = 0.0;  // 두 쪽 보기면 간격을 뺀 두 쪽 폭의 합
};

}  // namespace onpdf::view

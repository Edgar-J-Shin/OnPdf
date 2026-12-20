#include "onpdf/core/view/page_layout.h"

#include "onpdf/core/view/tile.h"

#include <cmath>
#include <gtest/gtest.h>

namespace onpdf::view {
namespace {

// mixed-sizes.pdf 와 같은 7쪽 (A4, A4 가로, Letter, A5, 명함, A4 회전(가로), Letter 회전(가로))
std::vector<engine::PageSize> mixed() {
  return {{595.276, 841.89}, {841.89, 595.276}, {612, 792}, {419.528, 595.276},
          {252, 144},        {841.89, 595.276}, {792, 612}};
}

TEST(PageLayout, EmptyLayout) {
  PageLayout layout({});
  EXPECT_EQ(layout.page_count(), 0);
  EXPECT_DOUBLE_EQ(layout.total_height(), 0.0);
  EXPECT_EQ(layout.page_at(10), -1);
  EXPECT_TRUE(layout.pages_in({0, 0, 100, 100}).empty());
}

TEST(PageLayout, StacksPagesVerticallyWithGapsAndCentering) {
  PageLayout layout(mixed(), {12, 16});
  layout.set_scale_q(64);  // 1 px/pt
  const Rect p0 = layout.page_rect(0);
  const Rect p1 = layout.page_rect(1);
  EXPECT_DOUBLE_EQ(p0.y, 16);
  EXPECT_DOUBLE_EQ(p0.h, 842);  // ceil(841.89)
  EXPECT_DOUBLE_EQ(p1.y, 16 + 842 + 12);
  // 가장 넓은 쪽(842px) 기준 가운데 정렬
  EXPECT_DOUBLE_EQ(layout.document_width(), 842 + 32);
  EXPECT_DOUBLE_EQ(p1.x, 16);
  EXPECT_DOUBLE_EQ(p0.x, 16 + (842 - 596) / 2.0);
  const Rect card = layout.page_rect(4);
  EXPECT_DOUBLE_EQ(card.x, 16 + (842 - 252) / 2.0);
  EXPECT_DOUBLE_EQ(layout.total_height(), layout.page_rect(6).bottom() + 16);
}

TEST(PageLayout, PageAtHandlesGapsAndBounds) {
  PageLayout layout(mixed(), {12, 16});
  layout.set_scale_q(64);
  EXPECT_EQ(layout.page_at(-100), 0);
  EXPECT_EQ(layout.page_at(0), 0);
  EXPECT_EQ(layout.page_at(16 + 842), 0);       // 간격은 위쪽 쪽에 귀속
  EXPECT_EQ(layout.page_at(16 + 842 + 12), 1);  // 다음 쪽 시작
  EXPECT_EQ(layout.page_at(1e9), 6);
}

TEST(PageLayout, PagesInViewport) {
  PageLayout layout(mixed(), {12, 16});
  layout.set_scale_q(64);
  EXPECT_EQ(layout.pages_in({0, 0, 900, 100}), (std::vector<int>{0}));
  EXPECT_EQ(layout.pages_in({0, 800, 900, 100}), (std::vector<int>{0, 1}));
  // 간격 안에만 걸치면 어느 쪽도 포함하지 않는다
  EXPECT_TRUE(layout.pages_in({0, 16 + 842 + 1, 900, 5}).empty());
  EXPECT_TRUE(layout.pages_in({0, 0, 900, 0}).empty());
}

TEST(PageLayout, CoordinateRoundTrip) {
  PageLayout layout(mixed(), {12, 16});
  layout.set_scale_q(128);  // 2 px/pt
  const Point doc{100, 1000};
  const int page = layout.page_at(doc.y);
  const Point in_page = layout.doc_to_page_px(page, doc);
  const Point back = layout.page_px_to_doc(page, in_page);
  EXPECT_DOUBLE_EQ(back.x, doc.x);
  EXPECT_DOUBLE_EQ(back.y, doc.y);
  const Point pt = layout.page_px_to_pt(page, {200, 400});
  EXPECT_DOUBLE_EQ(pt.x, 100);
  EXPECT_DOUBLE_EQ(pt.y, 200);
}

TEST(PageLayout, FitScales) {
  PageLayout layout(mixed(), {12, 16});
  // 뷰포트 875px - 32 여백 - 1 여유 = 842 → 가장 넓은 쪽 841.89pt 에 1.0 배율 (내림)
  EXPECT_EQ(layout.fit_width_scale_q(875), 64);
  EXPECT_EQ(layout.fit_width_scale_q(874), 63);       // 841/841.89 < 1.0 → 내림
  EXPECT_EQ(layout.fit_width_scale_q(437 + 33), 33);  // 437/841.89 ≈ 0.519 → floor(33.2)
  // Letter(612×792) 를 400×400 에 맞추면 높이 기준은 (400-33)/792 ≈ 0.4634 이지만, 가장 넓은
  // 쪽(841.89pt) 도 뷰 너비에 들어가야 하므로 (400-33)/841.89 ≈ 0.4359 → floor(27.9) = 27 로
  // 상한된다 (가로 스크롤바 진동 방지)
  EXPECT_EQ(layout.fit_page_scale_q(400, 400, 2), 27);
  // 높이 제한이 더 빡빡한 경우: 세로 200px → (200-33)/792 ≈ 0.2109 → 13
  EXPECT_EQ(layout.fit_page_scale_q(2000, 200, 2), 13);
  // 맞춤 결과로 배치한 문서는 뷰포트보다 넓지 않다
  layout.set_scale_q(layout.fit_width_scale_q(700));
  EXPECT_LE(layout.document_width(), 700.0);
  // 배율을 바꾸면 레이아웃이 다시 계산된다
  layout.set_scale_q(32);
  EXPECT_DOUBLE_EQ(layout.page_rect(0).h, 421);  // ceil(841.89 * 0.5)
}

// 두 쪽 보기 (UX 계획 2단계): 0·1, 2·3 … 을 한 줄에, 줄 위쪽 맞춤, 가장 넓은 줄 기준 가운데
TEST(PageLayout, TwoColumnsPlacePagesSideBySide) {
  PageLayout layout(mixed(), {12, 16, 2});
  layout.set_scale_q(64);  // 1 px/pt
  EXPECT_EQ(layout.columns(), 2);
  const Rect p0 = layout.page_rect(0);  // 596 × 842
  const Rect p1 = layout.page_rect(1);  // 842 × 596
  EXPECT_DOUBLE_EQ(p0.y, 16);
  EXPECT_DOUBLE_EQ(p1.y, 16);  // 같은 줄, 위쪽 맞춤
  EXPECT_DOUBLE_EQ(p1.x, p0.right() + 12);
  // 가장 넓은 줄은 0·1 쪽 (596 + 12 + 842). 다른 줄은 그 폭 안에서 가운데
  EXPECT_DOUBLE_EQ(layout.document_width(), 596 + 12 + 842 + 32);
  EXPECT_DOUBLE_EQ(p0.x, 16);
  // 2·3 쪽 줄: 612 + 12 + 420
  EXPECT_DOUBLE_EQ(layout.page_rect(2).x, 16 + std::floor((1450 - 1044) / 2.0));
  // 혼자인 6쪽(792)
  EXPECT_DOUBLE_EQ(layout.page_rect(6).x, 16 + std::floor((1450 - 792) / 2.0));
  // 둘째 줄은 첫 줄의 높은 쪽(842) 아래
  EXPECT_DOUBLE_EQ(layout.page_rect(2).y, 16 + 842 + 12);
  EXPECT_DOUBLE_EQ(layout.page_rect(3).y, layout.page_rect(2).y);
  // 홀수 쪽 수: 마지막 줄(6쪽)은 혼자 가운데
  PageLayout odd({{100, 200}, {100, 200}, {100, 200}}, {10, 20, 2});
  odd.set_scale_q(64);
  EXPECT_DOUBLE_EQ(odd.document_width(), 210 + 40);
  EXPECT_DOUBLE_EQ(odd.page_rect(2).x, 20 + 55);
  EXPECT_DOUBLE_EQ(odd.total_height(), 20 + 200 + 10 + 200 + 20);
}

TEST(PageLayout, TwoColumnsHitTestPicksLeftOrRightPage) {
  PageLayout layout({{100, 200}, {100, 200}, {100, 200}, {100, 200}}, {10, 20, 2});
  layout.set_scale_q(64);
  // 첫 줄: 0쪽 x 20~120, 1쪽 x 130~230. 간격 가운데는 125
  EXPECT_EQ(layout.page_at(50.0), 0);  // y 만 주면 줄의 첫 쪽
  EXPECT_EQ(layout.page_at(Point{60, 50}), 0);
  EXPECT_EQ(layout.page_at(Point{124, 50}), 0);
  EXPECT_EQ(layout.page_at(Point{126, 50}), 1);
  EXPECT_EQ(layout.page_at(Point{200, 300}), 3);
  // 뷰포트가 둘째 줄의 오른쪽 쪽만 덮어도 그 쪽이 보인다
  const auto visible = layout.pages_in({150, 260, 50, 50});
  ASSERT_EQ(visible.size(), 1u);
  EXPECT_EQ(visible[0], 3);
  EXPECT_EQ(layout.pages_in({0, 0, 400, 1000}), (std::vector<int>{0, 1, 2, 3}));
}

TEST(PageLayout, TwoColumnsFitUsesTheWholeRow) {
  PageLayout layout({{100, 200}, {100, 200}}, {10, 20, 2});
  // 폭 맞춤: (뷰 - 여백 2개 - 간격 - 1) / 두 쪽 폭 합
  EXPECT_EQ(layout.fit_width_scale_q(20 + 20 + 10 + 1 + 400), 2 * kScaleQuantum);
  // 쪽 맞춤: 높이로 제한되면 높이 기준
  EXPECT_EQ(layout.fit_page_scale_q(10000, 20 + 20 + 1 + 200, 1), kScaleQuantum);
  PageLayout single({{100, 200}, {100, 200}}, {10, 20});
  EXPECT_EQ(single.fit_width_scale_q(20 + 20 + 1 + 200), 2 * kScaleQuantum);
}

}  // namespace
// 위에 떠 있는 도구 줄의 자리 (#330): 첫 줄만 내려가고 간격·폭은 그대로, 쪽 맞춤은 남은 높이로
TEST(PageLayout, TopInsetShiftsRowsAndShrinksFitPage) {
  PageLayout layout({{100, 200}, {100, 200}}, {10, 20});
  const double height = layout.total_height();
  const double gap = layout.page_rect(1).y - layout.page_rect(0).y;
  layout.set_top_inset(50);
  EXPECT_DOUBLE_EQ(layout.top_margin(), 70.0);
  EXPECT_DOUBLE_EQ(layout.page_rect(0).y, 70.0);
  EXPECT_DOUBLE_EQ(layout.page_rect(1).y - layout.page_rect(0).y, gap);
  EXPECT_DOUBLE_EQ(layout.total_height(), height + 50);
  EXPECT_EQ(layout.page_at(0.0), 0);
  EXPECT_EQ(layout.fit_page_scale_q(10000, 50 + 20 + 20 + 1 + 200, 1), kScaleQuantum);
  EXPECT_EQ(layout.fit_width_scale_q(20 + 20 + 1 + 100), kScaleQuantum);
  layout.set_scale_q(2 * kScaleQuantum);
  EXPECT_DOUBLE_EQ(layout.page_rect(0).y, 70.0) << "배율과 무관한 화면 여백";
  layout.set_top_inset(0);
  EXPECT_DOUBLE_EQ(layout.page_rect(0).y, 20.0);
}

}  // namespace onpdf::view

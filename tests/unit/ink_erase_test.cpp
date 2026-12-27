// 잉크 지우개 기하 (#395): 캡슐 합집합과 획의 교차·경계 보간·조각 버리기
#include "onpdf/edit/ink_erase.h"

#include <cmath>
#include <gtest/gtest.h>

namespace onpdf::edit {
namespace {

InkStrokes one_line() { return {{{0, 0}, {100, 0}}}; }

TEST(InkErase, UntouchedStrokesComeBackIdentical) {
  const InkStrokes in = {{{0, 0}, {50, 10}, {100, 0}}, {{0, 50}, {100, 50}}};
  const auto out = erase_ink(in, {{200, 200}, {210, 210}}, 5.0);
  ASSERT_EQ(out.size(), 2u);
  EXPECT_EQ(out[0], in[0]);
  EXPECT_EQ(out[1], in[1]);
  EXPECT_EQ(erase_ink(in, {}, 5.0), in) << "지우개 경로가 비면 그대로";
  EXPECT_EQ(erase_ink(in, {{50, 0}}, 0.0), in) << "반지름 0 은 아무것도 지우지 않는다";
}

TEST(InkErase, CuttingTheMiddleLeavesTwoFragmentsEndingAtTheBoundary) {
  // 지우개 점 (50, 0), 반지름 5 → [45, 55] 가 사라진다
  const auto out = erase_ink(one_line(), {{50, 0}}, 5.0);
  ASSERT_EQ(out.size(), 2u);
  ASSERT_EQ(out[0].size(), 2u);
  ASSERT_EQ(out[1].size(), 2u);
  EXPECT_DOUBLE_EQ(out[0][0].x, 0.0);
  EXPECT_NEAR(out[0][1].x, 45.0, 1e-9);
  EXPECT_NEAR(out[1][0].x, 55.0, 1e-9);
  EXPECT_DOUBLE_EQ(out[1][1].x, 100.0);
}

TEST(InkErase, DraggedEraserCoversACapsule) {
  // 지우개를 (30,0) → (60,0) 으로 끌면 [25, 65] 가 사라진다 (몸통 + 양 끝 원)
  const auto out = erase_ink(one_line(), {{30, 0}, {60, 0}}, 5.0);
  ASSERT_EQ(out.size(), 2u);
  EXPECT_NEAR(out[0][1].x, 25.0, 1e-9);
  EXPECT_NEAR(out[1][0].x, 65.0, 1e-9);
  // 획을 가로지르는 끌기 (50,-20) → (50,20): 몸통이 x ∈ [45, 55] 를 덮는다
  const auto across = erase_ink(one_line(), {{50, -20}, {50, 20}}, 5.0);
  ASSERT_EQ(across.size(), 2u);
  EXPECT_NEAR(across[0][1].x, 45.0, 1e-9);
  EXPECT_NEAR(across[1][0].x, 55.0, 1e-9);
}

TEST(InkErase, ErasingEverythingReturnsNoStrokes) {
  EXPECT_TRUE(erase_ink(one_line(), {{-10, 0}, {110, 0}}, 5.0).empty());
  EXPECT_TRUE(erase_ink(one_line(), {{50, 0}}, 60.0).empty());
}

TEST(InkErase, FragmentsWithFewerThanTwoPointsAreDropped) {
  // 끝만 살짝 남는 경우: 지우개가 [2, 100] 을 덮으면 [0, 2] 조각은 남는다(2점), 반지름이 끝까지
  // 닿으면 아무것도 안 남는다
  const auto tail = erase_ink(one_line(), {{51, 0}}, 49.0);
  ASSERT_EQ(tail.size(), 1u);
  EXPECT_NEAR(tail[0][1].x, 2.0, 1e-9);
  EXPECT_TRUE(erase_ink(one_line(), {{50, 0}}, 50.0).empty());
  // 점 하나짜리 획: 닿지 않으면 그대로, 닿으면 사라진다
  const InkStrokes dot = {{{10, 10}}};
  EXPECT_EQ(erase_ink(dot, {{50, 50}}, 5.0), dot);
  EXPECT_TRUE(erase_ink(dot, {{12, 10}}, 5.0).empty());
}

TEST(InkErase, OnlyTouchedStrokesChangeAndOrderIsKept) {
  const InkStrokes in = {{{0, 0}, {100, 0}}, {{0, 50}, {100, 50}}, {{0, 100}, {100, 100}}};
  const auto out = erase_ink(in, {{50, 50}}, 5.0);
  ASSERT_EQ(out.size(), 4u);
  EXPECT_EQ(out[0], in[0]);
  EXPECT_NEAR(out[1][1].x, 45.0, 1e-9);
  EXPECT_NEAR(out[2][0].x, 55.0, 1e-9);
  EXPECT_EQ(out[3], in[2]);
}

TEST(InkErase, PolylineCornerInsideTheEraserJoinsFragmentsAcrossSegments) {
  // 꺾인 획 (0,0)-(50,0)-(50,50): 꼭짓점을 지우면 두 조각, 꼭짓점 밖을 지우면 중간 점이 유지된다
  const InkStrokes bent = {{{0, 0}, {50, 0}, {50, 50}}};
  const auto corner = erase_ink(bent, {{50, 0}}, 5.0);
  ASSERT_EQ(corner.size(), 2u);
  EXPECT_NEAR(corner[0][1].x, 45.0, 1e-9);
  EXPECT_NEAR(corner[1][0].y, 5.0, 1e-9);
  const auto side = erase_ink(bent, {{50, 30}}, 5.0);
  ASSERT_EQ(side.size(), 2u);
  ASSERT_EQ(side[0].size(), 3u) << "꼭짓점 (50,0) 은 첫 조각에 남는다";
  EXPECT_NEAR(side[0][2].y, 25.0, 1e-9);
  EXPECT_NEAR(side[1][0].y, 35.0, 1e-9);
}

TEST(InkErase, HitTestUsesStrokeDistance) {
  const InkStrokes in = {{{0, 0}, {100, 0}}, {{200, 200}}};
  EXPECT_TRUE(ink_hit(in, {50, 3}, 4.0));
  EXPECT_FALSE(ink_hit(in, {50, 5}, 4.0));
  EXPECT_TRUE(ink_hit(in, {103, 0}, 4.0)) << "끝점 너머도 반지름 안이면";
  EXPECT_FALSE(ink_hit(in, {50, 100}, 4.0)) << "/Rect 안이라도 획에서 멀면 아니다";
  EXPECT_TRUE(ink_hit(in, {202, 200}, 4.0)) << "점 하나짜리 획";
  EXPECT_NEAR(point_segment_distance({50, 10}, {0, 0}, {100, 0}), 10.0, 1e-12);
  EXPECT_NEAR(point_segment_distance({-30, 40}, {0, 0}, {100, 0}), 50.0, 1e-12);
}

}  // namespace
}  // namespace onpdf::edit

#pragma once

// 잉크 지우개 기하 (#395, 순수 함수 — PDFium·Qt 없음). 좌표는 쪽 포인트.
// 지우개 = 끈 경로(점 열)를 중심으로 한 반지름 r 의 캡슐 합집합. 펜 획에서 그 안에 든 부분을 잘라
// 내고 남은 조각을 돌려준다.

#include "onpdf/core/geometry.h"

#include <vector>

namespace onpdf::edit {

using InkStrokes = std::vector<std::vector<Point>>;

// 지우개에 닿는 부분을 잘라 낸 획 목록. 선분이 지우개 경계를 지나는 자리는 보간한 점으로 끝내고,
// 점 2개 미만 조각은 버린다. 아무것도 닿지 않으면 입력과 같은 목록(호출자가 == 로 비교해 Command
// 를 만들지 않는다). eraser 가 비었거나 radius ≤ 0 이면 입력 그대로. eraser 가 한 점이면 원 하나
[[nodiscard]] InkStrokes erase_ink(const InkStrokes& strokes, const std::vector<Point>& eraser,
                                   double radius);

// 점이 어느 획(폴리라인)에서든 tolerance 안이면 true — 뷰의 hover·누름 판정과 같은 규칙.
// 점 하나짜리 획은 그 점과의 거리로 본다
[[nodiscard]] bool ink_hit(const InkStrokes& strokes, Point pt, double tolerance);

// 점에서 선분 ab 까지의 거리 (테스트·뷰 공용)
[[nodiscard]] double point_segment_distance(Point p, Point a, Point b);

}  // namespace onpdf::edit

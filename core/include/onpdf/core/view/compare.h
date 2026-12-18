#pragma once

// 편집 전후 비교 (#344): 원본·현재 두 쪽의 바뀐 곳 찾기. 모두 순수 함수 — 렌더·조회는 호출자가
// 하고(앱은 워커에서), 여기서는 그림 차이를 영역으로 모으고, 쪽을 맞추고, 변경에 이름을 붙인다.
// Qt·PDFium 없음

#include "onpdf/core/bitmap.h"
#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/page_object.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/geometry.h"

#include <optional>
#include <vector>

namespace onpdf::view {

// ---- 그림 차이 ----

struct DiffOptions {
  int cell = 8;        // 칸 크기 (px)
  int threshold = 48;  // 채널 차 최대값이 이보다 커야 바뀐 픽셀 (안티에일리어싱·렌더 경로 차 무시)
  int min_pixels = 3;  // 칸 안에 바뀐 픽셀이 이만큼 있어야 칸을 켠다 (1px 잡음 무시)
  int merge_gap = 2;   // 켠 칸 사이가 이 칸 수 이하면 한 영역
};

struct PixelRect {
  int x = 0, y = 0, w = 0, h = 0;
  friend bool operator==(const PixelRect&, const PixelRect&) = default;
};

struct DiffResult {
  std::vector<PixelRect> regions;  // 위→아래, 왼→오
  bool size_mismatch = false;      // 두 그림 크기가 다르다 — 쪽 단위 변경으로 본다
};

// 같은 배율로 그린 두 쪽(BGRA)의 바뀐 영역
[[nodiscard]] DiffResult diff_regions(const Bitmap& a, const Bitmap& b, const DiffOptions& options = {});

// 찾기용 배율: 1pt 1px, 쪽 넓이가 max_pixels 를 넘으면 줄인다
[[nodiscard]] float scan_scale_for(engine::PageSize size_pt, double max_pixels = 2'000'000.0);

// px 영역 → 쪽 포인트
[[nodiscard]] std::vector<Rect> to_page_rects(const std::vector<PixelRect>& regions, float scale);

// ---- 쪽 대응 ----

enum class PageChange { kSame, kAdded, kRemoved, kMoved };

struct PagePair {
  int before = -1;  // 원본 쪽 (kAdded 면 −1)
  int after = -1;   // 현재 쪽 (kRemoved 면 −1)
  PageChange change = PageChange::kSame;
  friend bool operator==(const PagePair&, const PagePair&) = default;
};

// origin_of_after[i] = 현재 쪽 i 의 원본 쪽 번호(새 쪽은 −1). 없으면(대응을 모른다) 같은 번호끼리.
// 결과는 현재 쪽 순서이고, 지운 원본 쪽은 바로 앞 원본 쪽의 짝 뒤에 끼운다. 원본 순서가 유지된
// 가장 긴 부분열 밖의 쪽이 kMoved, 같은 원본을 두 번 가리키면(복제) 둘째부터 kAdded
[[nodiscard]] std::vector<PagePair> match_pages(
    int before_count, int after_count, const std::optional<std::vector<int>>& origin_of_after);

// ---- 변경 분류 ----

enum class ChangeKind {
  kAnnotationAdded,
  kAnnotationRemoved,
  kAnnotationChanged,
  kText,     // OnPdf 텍스트 객체(텍스트 상자·줄 수정 결과) 자리
  kImage,    // OnPdf 이미지 객체 자리
  kContent,  // 그 밖의 그림 변화
};

struct ChangeItem {
  ChangeKind kind = ChangeKind::kContent;
  engine::AnnotationKind annotation = engine::AnnotationKind::kOther;  // 주석 항목만
  std::optional<Rect> before_rect;  // 원본 쪽 위 자리 (쪽 포인트)
  std::optional<Rect> after_rect;   // 현재 쪽 위 자리
};

// 쪽 하나: 그림 차이 영역(쪽 포인트, 원본·현재 같은 자리) + 두 쪽 주석 + 현재 쪽 객체 → 항목.
// 주석과 겹치는 영역은 그 주석 항목에 흡수한다(한 변경을 두 번 세지 않는다). 결과는 sort_items 순서
[[nodiscard]] std::vector<ChangeItem> classify_changes(
    const std::vector<Rect>& regions_pt, const std::vector<engine::AnnotationInfo>& before,
    const std::vector<engine::AnnotationInfo>& after,
    const std::vector<engine::PageObjectInfo>& after_objects);

// 위→아래, 왼→오 (현재 자리 우선, 없으면 원본 자리)
void sort_items(std::vector<ChangeItem>& items);

}  // namespace onpdf::view

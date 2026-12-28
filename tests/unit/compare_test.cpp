#include "onpdf/core/view/compare.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <gtest/gtest.h>
#include <vector>

namespace onpdf::view {
namespace {

// 흰 바탕 BGRA
Bitmap white(int w, int h) {
  Bitmap b;
  b.width = w;
  b.height = h;
  b.stride = w * 4;
  b.pixels.assign(static_cast<std::size_t>(b.stride) * static_cast<std::size_t>(h), 255);
  return b;
}

void fill(Bitmap& b, int x, int y, int w, int h, std::uint8_t v = 0) {
  for (int yy = y; yy < y + h; ++yy)
    for (int xx = x; xx < x + w; ++xx) {
      std::uint8_t* p = b.pixels.data() + static_cast<std::size_t>(yy * b.stride + xx * 4);
      p[0] = p[1] = p[2] = v;
    }
}

bool covers(const PixelRect& r, int x, int y, int w, int h) {
  return r.x <= x && r.y <= y && r.x + r.w >= x + w && r.y + r.h >= y + h;
}

// ---- 그림 차이 ----

TEST(DiffRegions, IdenticalImagesHaveNoRegions) {
  const Bitmap a = white(200, 300);
  EXPECT_TRUE(diff_regions(a, a).regions.empty());
}

TEST(DiffRegions, OnePaintedBoxIsOneRegionCoveringIt) {
  const Bitmap a = white(200, 300);
  Bitmap b = a;
  fill(b, 50, 60, 40, 12);
  const auto result = diff_regions(a, b);
  ASSERT_EQ(result.regions.size(), 1u);
  const PixelRect r = result.regions.front();
  EXPECT_TRUE(covers(r, 50, 60, 40, 12));
  EXPECT_LE(r.w, 40 + 16) << "칸 하나 이상 넘치지 않는다";
  EXPECT_LE(r.h, 12 + 16);
}

TEST(DiffRegions, FarApartChangesAreSeparateAndSortedTopDown) {
  const Bitmap a = white(400, 400);
  Bitmap b = a;
  fill(b, 300, 300, 20, 10);  // 아래
  fill(b, 20, 20, 20, 10);    // 위
  const auto result = diff_regions(a, b);
  ASSERT_EQ(result.regions.size(), 2u);
  EXPECT_LT(result.regions[0].y, result.regions[1].y);
  EXPECT_TRUE(covers(result.regions[0], 20, 20, 20, 10));
  EXPECT_TRUE(covers(result.regions[1], 300, 300, 20, 10));
}

TEST(DiffRegions, NearbyChangesMerge) {
  const Bitmap a = white(400, 200);
  Bitmap b = a;
  fill(b, 40, 40, 16, 8);
  fill(b, 72, 40, 16, 8);  // 칸 하나 띄움 (merge_gap 2 안)
  EXPECT_EQ(diff_regions(a, b).regions.size(), 1u);
}

TEST(DiffRegions, NoiseBelowThresholdsIsIgnored) {
  const Bitmap a = white(100, 100);
  Bitmap b = a;
  fill(b, 10, 10, 1, 1);           // 1px — min_pixels 미만
  fill(b, 50, 50, 30, 30, 240);    // 옅은 차 (15) — 문턱 미만
  EXPECT_TRUE(diff_regions(a, b).regions.empty());
}

TEST(DiffRegions, DifferentSizesAreAMismatch) {
  const auto result = diff_regions(white(100, 200), white(200, 100));
  EXPECT_TRUE(result.size_mismatch);
  EXPECT_TRUE(result.regions.empty());
}

TEST(DiffRegions, LargePageIsFast) {
  // 찾기 배율의 상한(200만 px) — 메인 스레드에서 돈다 (설계 목표 4ms). 세 번 재어 가장 짧은 값으로
  // 본다: ctest 가 앱·코퍼스 샤드와 코어를 나눠 쓰는 CI 에서 한 번의 스케줄링 지연이 실패가 되지
  // 않게 (#437). 디버그 빌드는 MSVC 검사 반복자로 몇십 배 느려(Windows CI 200ms 관측) 상한이 넓다
#ifdef NDEBUG
  constexpr long long kLimitMs = 50;
#else
  constexpr long long kLimitMs = 500;
#endif
  const Bitmap a = white(1250, 1600);
  Bitmap b = a;
  fill(b, 100, 100, 300, 20);
  long long best = std::numeric_limits<long long>::max();
  for (int i = 0; i < 3; ++i) {
    const auto start = std::chrono::steady_clock::now();
    const auto result = diff_regions(a, b);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count();
    EXPECT_EQ(result.regions.size(), 1u);
    best = std::min<long long>(best, ms);
  }
  EXPECT_LT(best, kLimitMs);
  RecordProperty("diff_ms", static_cast<int>(best));
}

TEST(DiffRegions, ScanScaleCapsArea) {
  EXPECT_FLOAT_EQ(scan_scale_for({612, 792}), 1.0f);
  const float s = scan_scale_for({4000, 4000});
  EXPECT_LE(4000.0 * s * 4000.0 * s, 2'000'000.0 + 1.0);
  const auto rects = to_page_rects({{10, 20, 30, 40}}, 2.0f);
  ASSERT_EQ(rects.size(), 1u);
  EXPECT_EQ(rects[0], (Rect{5, 10, 15, 20}));
}

// ---- 쪽 대응 ----

using V = std::vector<int>;

TEST(MatchPages, UnchangedDocument) {
  const auto pairs = match_pages(3, 3, V{0, 1, 2});
  ASSERT_EQ(pairs.size(), 3u);
  for (int i = 0; i < 3; ++i)
    EXPECT_EQ(pairs[static_cast<std::size_t>(i)], (PagePair{i, i, PageChange::kSame}));
}

TEST(MatchPages, DeletedPageSitsAfterItsPredecessor) {
  const auto pairs = match_pages(4, 3, V{0, 2, 3});  // 원본 1쪽(0부터) 지움
  ASSERT_EQ(pairs.size(), 4u);
  EXPECT_EQ(pairs[0], (PagePair{0, 0, PageChange::kSame}));
  EXPECT_EQ(pairs[1], (PagePair{1, -1, PageChange::kRemoved}));
  EXPECT_EQ(pairs[2], (PagePair{2, 1, PageChange::kSame}));
  EXPECT_EQ(pairs[3], (PagePair{3, 2, PageChange::kSame}));
}

TEST(MatchPages, DeletedFirstPageComesFirst) {
  const auto pairs = match_pages(2, 1, V{1});
  ASSERT_EQ(pairs.size(), 2u);
  EXPECT_EQ(pairs[0], (PagePair{0, -1, PageChange::kRemoved}));
  EXPECT_EQ(pairs[1], (PagePair{1, 0, PageChange::kSame}));
}

TEST(MatchPages, InsertedPages) {
  const auto pairs = match_pages(2, 4, V{0, -1, 1, -1});
  ASSERT_EQ(pairs.size(), 4u);
  EXPECT_EQ(pairs[1], (PagePair{-1, 1, PageChange::kAdded}));
  EXPECT_EQ(pairs[2], (PagePair{1, 2, PageChange::kSame}));
  EXPECT_EQ(pairs[3], (PagePair{-1, 3, PageChange::kAdded}));
}

TEST(MatchPages, MovedPageIsTheOneOutOfOrder) {
  // 원본 4쪽(번호 3)을 맨 앞으로: 나머지 0·1·2 는 순서 그대로
  const auto pairs = match_pages(4, 4, V{3, 0, 1, 2});
  ASSERT_EQ(pairs.size(), 4u);
  EXPECT_EQ(pairs[0], (PagePair{3, 0, PageChange::kMoved}));
  EXPECT_EQ(pairs[1], (PagePair{0, 1, PageChange::kSame}));
  EXPECT_EQ(pairs[3], (PagePair{2, 3, PageChange::kSame}));
}

TEST(MatchPages, DeleteMoveAndDuplicateTogether) {
  // 원본 0..4: 1 지움, 4 를 앞으로, 0 을 복제(바로 뒤)
  const auto pairs = match_pages(5, 5, V{4, 0, 0, 2, 3});
  ASSERT_EQ(pairs.size(), 6u);
  EXPECT_EQ(pairs[0], (PagePair{4, 0, PageChange::kMoved}));
  EXPECT_EQ(pairs[1], (PagePair{0, 1, PageChange::kSame}));
  EXPECT_EQ(pairs[2], (PagePair{1, -1, PageChange::kRemoved}));
  EXPECT_EQ(pairs[3], (PagePair{-1, 2, PageChange::kAdded})) << "복제의 둘째는 새 쪽";
  EXPECT_EQ(pairs[4], (PagePair{2, 3, PageChange::kSame}));
  EXPECT_EQ(pairs[5], (PagePair{3, 4, PageChange::kSame}));
}

TEST(MatchPages, UnknownOrderPairsByNumber) {
  const auto fewer = match_pages(3, 2, std::nullopt);
  ASSERT_EQ(fewer.size(), 3u);
  EXPECT_EQ(fewer[2], (PagePair{2, -1, PageChange::kRemoved}));
  const auto more = match_pages(1, 2, std::nullopt);
  ASSERT_EQ(more.size(), 2u);
  EXPECT_EQ(more[1], (PagePair{-1, 1, PageChange::kAdded}));
  // 개수가 맞지 않는 대응 목록도 번호로
  EXPECT_EQ(match_pages(2, 2, V{0}).size(), 2u);
}

// ---- 변경 분류 ----

engine::AnnotationInfo annot(std::string id, engine::AnnotationKind kind, Rect rect) {
  engine::AnnotationInfo a;
  a.id = std::move(id);
  a.kind = kind;
  a.rect = rect;
  a.editable = true;
  return a;
}

engine::PageObjectInfo object(engine::ObjectKind kind, Rect bbox, bool marked = true) {
  engine::PageObjectInfo o;
  o.kind = kind;
  o.bbox = bbox;
  o.marked = marked;
  o.id = marked ? "onpdf-x" : "#obj0";
  return o;
}

TEST(ClassifyChanges, NewHighlightAbsorbsItsPixels) {
  const Rect hl{100, 100, 80, 12};
  const auto items = classify_changes(
      {Rect{98, 99, 84, 14}}, {}, {annot("onpdf-1", engine::AnnotationKind::kHighlight, hl)}, {});
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items[0].kind, ChangeKind::kAnnotationAdded);
  EXPECT_EQ(items[0].annotation, engine::AnnotationKind::kHighlight);
  EXPECT_FALSE(items[0].before_rect.has_value());
  EXPECT_EQ(items[0].after_rect, hl);
}

TEST(ClassifyChanges, RemovedNoteAndChangedSquare) {
  auto square_before = annot("onpdf-s", engine::AnnotationKind::kSquare, {10, 10, 50, 50});
  auto square_after = square_before;
  square_before.has_color = square_after.has_color = true;
  square_after.color = {255, 0, 0, 255};
  const auto note = annot("#3", engine::AnnotationKind::kText, {200, 300, 20, 20});
  const auto items = classify_changes({}, {square_before, note}, {square_after}, {});
  ASSERT_EQ(items.size(), 2u);
  EXPECT_EQ(items[0].kind, ChangeKind::kAnnotationChanged);
  EXPECT_TRUE(items[0].before_rect && items[0].after_rect);
  EXPECT_EQ(items[1].kind, ChangeKind::kAnnotationRemoved);
  EXPECT_EQ(items[1].annotation, engine::AnnotationKind::kText);
}

TEST(ClassifyChanges, NoteContentsChangeWithoutPixels) {
  auto before = annot("onpdf-n", engine::AnnotationKind::kText, {10, 10, 20, 20});
  auto after = before;
  after.contents = "new";
  const auto items = classify_changes({}, {before}, {after}, {});
  ASSERT_EQ(items.size(), 1u);
  EXPECT_EQ(items[0].kind, ChangeKind::kAnnotationChanged);
}

TEST(ClassifyChanges, UnnamedAnnotationsMatchByKindAndPlace) {
  const auto a = annot("#0", engine::AnnotationKind::kInk, {10, 10, 30, 30});
  auto b = a;
  b.id = "#1";  // 순번은 다르지만 같은 자리·종류
  EXPECT_TRUE(classify_changes({}, {a}, {b}, {}).empty());
}

TEST(ClassifyChanges, RegionsOverObjectsAreTextOrImage) {
  const Rect text{50, 50, 200, 14};
  const Rect image{50, 300, 100, 100};
  const auto items = classify_changes(
      {Rect{60, 52, 100, 10}, Rect{70, 320, 20, 20}, Rect{400, 600, 30, 10}}, {}, {},
      {object(engine::ObjectKind::kText, text), object(engine::ObjectKind::kImage, image),
       object(engine::ObjectKind::kText, {400, 600, 30, 10}, /*marked=*/false)});
  ASSERT_EQ(items.size(), 3u);
  EXPECT_EQ(items[0].kind, ChangeKind::kText);
  EXPECT_EQ(items[1].kind, ChangeKind::kImage);
  EXPECT_EQ(items[2].kind, ChangeKind::kContent) << "원래 있던 객체는 이름을 붙이지 않는다";
  EXPECT_EQ(items[2].before_rect, items[2].after_rect);
}

TEST(ClassifyChanges, LinksAndWidgetsAreNotAnnotationItems) {
  auto link = annot("#0", engine::AnnotationKind::kLink, {0, 0, 10, 10});
  auto widget = annot("#1", engine::AnnotationKind::kOther, {0, 20, 10, 10});
  EXPECT_TRUE(classify_changes({}, {link}, {widget}, {}).empty());
}

}  // namespace
}  // namespace onpdf::view

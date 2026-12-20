#include "onpdf/core/view/compare.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <string_view>

namespace onpdf::view {

// ---- 그림 차이 ----

DiffResult diff_regions(const Bitmap& a, const Bitmap& b, const DiffOptions& options) {
  DiffResult out;
  if (a.width != b.width || a.height != b.height) {
    out.size_mismatch = true;
    return out;
  }
  if (a.empty()) return out;
  const int cell = std::max(1, options.cell);
  const int cols = (a.width + cell - 1) / cell;
  const int rows = (a.height + cell - 1) / cell;
  std::vector<int> counts(static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows), 0);
  for (int y = 0; y < a.height; ++y) {
    const std::uint8_t* ra = a.row(y);
    const std::uint8_t* rb = b.row(y);
    const std::size_t row_base = static_cast<std::size_t>(y / cell) * static_cast<std::size_t>(cols);
    for (int x = 0; x < a.width; ++x) {
      const int i = x * 4;
      // B·G·R (알파는 불투명 렌더라 보지 않는다)
      const int d = std::max({std::abs(ra[i] - rb[i]), std::abs(ra[i + 1] - rb[i + 1]),
                              std::abs(ra[i + 2] - rb[i + 2])});
      if (d > options.threshold) ++counts[row_base + static_cast<std::size_t>(x / cell)];
    }
  }
  std::vector<std::uint8_t> on(counts.size(), 0);
  for (std::size_t i = 0; i < counts.size(); ++i) on[i] = counts[i] >= options.min_pixels ? 1 : 0;
  // 켠 칸의 연결 요소 (merge_gap 칸 간격까지 이웃)
  const int reach = std::max(0, options.merge_gap) + 1;
  std::vector<std::uint8_t> seen(on.size(), 0);
  std::deque<int> queue;
  for (int start = 0; start < static_cast<int>(on.size()); ++start) {
    if (!on[static_cast<std::size_t>(start)] || seen[static_cast<std::size_t>(start)]) continue;
    int min_c = cols, min_r = rows, max_c = -1, max_r = -1;
    seen[static_cast<std::size_t>(start)] = 1;
    queue.push_back(start);
    while (!queue.empty()) {
      const int cur = queue.front();
      queue.pop_front();
      const int c = cur % cols;
      const int r = cur / cols;
      min_c = std::min(min_c, c);
      max_c = std::max(max_c, c);
      min_r = std::min(min_r, r);
      max_r = std::max(max_r, r);
      for (int dr = -reach; dr <= reach; ++dr) {
        const int nr = r + dr;
        if (nr < 0 || nr >= rows) continue;
        for (int dc = -reach; dc <= reach; ++dc) {
          const int nc = c + dc;
          if (nc < 0 || nc >= cols) continue;
          const auto n = static_cast<std::size_t>(nr) * static_cast<std::size_t>(cols) +
                         static_cast<std::size_t>(nc);
          if (!on[n] || seen[n]) continue;
          seen[n] = 1;
          queue.push_back(static_cast<int>(n));
        }
      }
    }
    PixelRect rect;
    rect.x = min_c * cell;
    rect.y = min_r * cell;
    rect.w = std::min(a.width, (max_c + 1) * cell) - rect.x;
    rect.h = std::min(a.height, (max_r + 1) * cell) - rect.y;
    out.regions.push_back(rect);
  }
  std::sort(out.regions.begin(), out.regions.end(), [](const PixelRect& l, const PixelRect& r) {
    return l.y != r.y ? l.y < r.y : l.x < r.x;
  });
  return out;
}

float scan_scale_for(engine::PageSize size_pt, double max_pixels) {
  const double area = std::max(1.0, size_pt.width) * std::max(1.0, size_pt.height);
  if (area <= max_pixels) return 1.0f;
  return static_cast<float>(std::sqrt(max_pixels / area));
}

std::vector<Rect> to_page_rects(const std::vector<PixelRect>& regions, float scale) {
  std::vector<Rect> out;
  out.reserve(regions.size());
  const double s = scale > 0.0f ? scale : 1.0;
  for (const auto& r : regions) out.push_back({r.x / s, r.y / s, r.w / s, r.h / s});
  return out;
}

// ---- 쪽 대응 ----

namespace {

// 값 목록에서 가장 긴 (엄격) 증가 부분열의 위치들 (O(n log n))
std::vector<std::size_t> longest_increasing(const std::vector<int>& values) {
  std::vector<std::size_t> tails;  // 길이 k+1 인 부분열의 끝 위치
  std::vector<std::size_t> prev(values.size(), static_cast<std::size_t>(-1));
  for (std::size_t i = 0; i < values.size(); ++i) {
    const auto it = std::lower_bound(tails.begin(), tails.end(), values[i],
                                     [&](std::size_t pos, int v) { return values[pos] < v; });
    if (it != tails.begin()) prev[i] = *(it - 1);
    if (it == tails.end())
      tails.push_back(i);
    else
      *it = i;
  }
  std::vector<std::size_t> out;
  if (tails.empty()) return out;
  for (std::size_t i = tails.back(); i != static_cast<std::size_t>(-1); i = prev[i]) out.push_back(i);
  std::reverse(out.begin(), out.end());
  return out;
}

}  // namespace

std::vector<PagePair> match_pages(int before_count, int after_count,
                                  const std::optional<std::vector<int>>& origin_of_after) {
  before_count = std::max(0, before_count);
  after_count = std::max(0, after_count);
  std::vector<PagePair> out;
  if (!origin_of_after || static_cast<int>(origin_of_after->size()) != after_count) {
    // 같은 번호끼리
    const int n = std::max(before_count, after_count);
    for (int i = 0; i < n; ++i) {
      if (i < before_count && i < after_count)
        out.push_back({i, i, PageChange::kSame});
      else if (i < after_count)
        out.push_back({-1, i, PageChange::kAdded});
      else
        out.push_back({i, -1, PageChange::kRemoved});
    }
    return out;
  }
  // 원본 쪽마다 처음 가리킨 현재 쪽 (복제의 둘째부터는 새 쪽)
  std::vector<int> origin(static_cast<std::size_t>(after_count), -1);
  std::vector<std::uint8_t> used(static_cast<std::size_t>(before_count), 0);
  for (int i = 0; i < after_count; ++i) {
    const int o = (*origin_of_after)[static_cast<std::size_t>(i)];
    if (o < 0 || o >= before_count || used[static_cast<std::size_t>(o)]) continue;
    used[static_cast<std::size_t>(o)] = 1;
    origin[static_cast<std::size_t>(i)] = o;
  }
  // 원본 순서가 유지된 쪽 = 짝 있는 쪽 중 가장 긴 증가 부분열
  std::vector<int> values;
  std::vector<int> positions;
  for (int i = 0; i < after_count; ++i)
    if (origin[static_cast<std::size_t>(i)] >= 0) {
      values.push_back(origin[static_cast<std::size_t>(i)]);
      positions.push_back(i);
    }
  std::vector<std::uint8_t> in_order(static_cast<std::size_t>(after_count), 0);
  for (const std::size_t k : longest_increasing(values))
    in_order[static_cast<std::size_t>(positions[k])] = 1;
  // 지운 원본 쪽: 바로 앞 원본 쪽(짝 있는)의 뒤에. 앞이 없으면 맨 앞
  std::vector<std::vector<int>> removed_after(static_cast<std::size_t>(before_count) + 1);
  {
    int last_kept = -1;  // 원본 번호
    for (int b = 0; b < before_count; ++b) {
      if (used[static_cast<std::size_t>(b)]) {
        last_kept = b;
        continue;
      }
      removed_after[static_cast<std::size_t>(last_kept + 1)].push_back(b);
    }
  }
  const auto emit_removed = [&](int slot) {
    for (const int b : removed_after[static_cast<std::size_t>(slot)])
      out.push_back({b, -1, PageChange::kRemoved});
  };
  emit_removed(0);
  for (int i = 0; i < after_count; ++i) {
    const int o = origin[static_cast<std::size_t>(i)];
    if (o < 0) {
      out.push_back({-1, i, PageChange::kAdded});
      continue;
    }
    out.push_back({o, i, in_order[static_cast<std::size_t>(i)] ? PageChange::kSame : PageChange::kMoved});
    emit_removed(o + 1);
  }
  return out;
}

// ---- 변경 분류 ----

namespace {

constexpr double kTouch = 2.0;  // 겹침 판정 여유 (pt) — 얇은 밑줄·취소선 상자

bool touches(const Rect& a, const Rect& b) {
  const Rect grown{a.x - kTouch, a.y - kTouch, a.w + 2 * kTouch, a.h + 2 * kTouch};
  return grown.x < b.right() && b.x < grown.right() && grown.y < b.bottom() && b.y < grown.bottom();
}

bool near(const Rect& a, const Rect& b, double tolerance) {
  return std::abs(a.x - b.x) <= tolerance && std::abs(a.y - b.y) <= tolerance &&
         std::abs(a.w - b.w) <= tolerance && std::abs(a.h - b.h) <= tolerance;
}

bool stable_id(const engine::AnnotationInfo& a) {
  return !a.id.empty() && a.id.front() != '#';
}

bool same_annotation(const engine::AnnotationInfo& a, const engine::AnnotationInfo& b) {
  if (stable_id(a) || stable_id(b)) return stable_id(a) && stable_id(b) && a.id == b.id;
  return a.kind == b.kind && near(a.rect, b.rect, 1.0);  // "#n": 종류 + 자리
}

bool annotation_changed(const engine::AnnotationInfo& a, const engine::AnnotationInfo& b) {
  if (!near(a.rect, b.rect, 0.5)) return true;
  if (a.has_color && b.has_color && !(a.color == b.color)) return true;
  if (std::abs(a.opacity - b.opacity) > 0.01f) return true;
  if (std::abs(a.border_width - b.border_width) > 0.01f) return true;
  return a.contents != b.contents;
}

bool hidden(const engine::AnnotationInfo& a) {
  // 링크·폼 칸·팝업 등(kOther)은 주석 항목으로 세지 않는다 — 폼 값처럼 모양이 바뀌면 그림
  // 차이로 "내용 변경" 이 된다
  return a.kind == engine::AnnotationKind::kLink || a.kind == engine::AnnotationKind::kOther;
}

}  // namespace

std::vector<ChangeItem> classify_changes(const std::vector<Rect>& regions_pt,
                                         const std::vector<engine::AnnotationInfo>& before,
                                         const std::vector<engine::AnnotationInfo>& after,
                                         const std::vector<engine::PageObjectInfo>& after_objects) {
  std::vector<ChangeItem> items;
  std::vector<std::uint8_t> matched_before(before.size(), 0);
  for (const auto& a : after) {
    if (hidden(a)) continue;
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < before.size(); ++i)
      if (!matched_before[i] && !hidden(before[i]) && same_annotation(before[i], a)) {
        found = i;
        break;
      }
    if (!found) {
      items.push_back({ChangeKind::kAnnotationAdded, a.kind, std::nullopt, a.rect});
      continue;
    }
    matched_before[*found] = 1;
    if (annotation_changed(before[*found], a))
      items.push_back({ChangeKind::kAnnotationChanged, a.kind, before[*found].rect, a.rect});
  }
  for (std::size_t i = 0; i < before.size(); ++i)
    if (!matched_before[i] && !hidden(before[i]))
      items.push_back({ChangeKind::kAnnotationRemoved, before[i].kind, before[i].rect, std::nullopt});
  // 남은 그림 영역
  for (const Rect& region : regions_pt) {
    bool absorbed = false;
    for (const auto& item : items) {
      if ((item.before_rect && touches(*item.before_rect, region)) ||
          (item.after_rect && touches(*item.after_rect, region))) {
        absorbed = true;
        break;
      }
    }
    if (absorbed) continue;
    ChangeKind kind = ChangeKind::kContent;
    for (const auto& o : after_objects) {
      if (!o.marked || !touches(o.bbox, region)) continue;
      if (o.kind == engine::ObjectKind::kImage) {
        kind = ChangeKind::kImage;
        break;
      }
      kind = ChangeKind::kText;  // 이미지와 글이 함께 겹치면 이미지 (계속 찾는다)
    }
    items.push_back({kind, engine::AnnotationKind::kOther, region, region});
  }
  sort_items(items);
  return items;
}

void sort_items(std::vector<ChangeItem>& items) {
  const auto key = [](const ChangeItem& item) {
    const Rect r = item.after_rect ? *item.after_rect : item.before_rect.value_or(Rect{});
    return std::pair{r.y, r.x};
  };
  std::stable_sort(items.begin(), items.end(),
                   [&](const ChangeItem& a, const ChangeItem& b) { return key(a) < key(b); });
}

}  // namespace onpdf::view

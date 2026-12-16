// 선택 막대의 배치 표 (#330): 대상마다 할 수 있는 일만, 시안 순서로

#include "selection_layout.h"

#include <algorithm>
#include <gtest/gtest.h>

namespace onpdf::app {
namespace {

std::vector<SelectionItem> items(SelectionTarget target) {
  std::vector<SelectionItem> out;
  for (const SelectionEntry& e : selection_layout(target)) out.push_back(e.item);
  return out;
}

TEST(SelectionLayout, ShowsOnlyWhatTheTargetSupports) {
  using enum SelectionItem;
  using Items = std::vector<SelectionItem>;
  EXPECT_EQ(items(SelectionTarget::kGlyphs), (Items{kHighlight, kUnderline, kStrikeOut, kCopy}));
  EXPECT_EQ(items(SelectionTarget::kText), (Items{kTextSize, kColor, kCompare}));
  EXPECT_EQ(items(SelectionTarget::kImage), (Items{kDelete}));
  EXPECT_EQ(items(SelectionTarget::kMarkup), (Items{kColor, kOpacity, kDelete}));
  EXPECT_EQ(items(SelectionTarget::kShape), (Items{kColor, kWidth, kOpacity, kDelete}));
  EXPECT_TRUE(items(SelectionTarget::kNone).empty());
  EXPECT_TRUE(items(SelectionTarget::kLockedImage).empty()) << "원래 이미지는 아직 할 일이 없다";
}

TEST(SelectionLayout, GroupsAreContiguousAndSomethingAlwaysStays) {
  for (int t = 0; t < kSelectionTargetCount; ++t) {
    SCOPED_TRACE(t);
    const auto entries = selection_layout(static_cast<SelectionTarget>(t));
    if (entries.empty()) continue;
    EXPECT_TRUE(std::is_sorted(entries.begin(), entries.end(),
                               [](const auto& a, const auto& b) { return a.group < b.group; }));
    EXPECT_TRUE(std::any_of(entries.begin(), entries.end(),
                            [](const auto& e) { return e.hide_from == 0; }));
    for (const SelectionEntry& e : entries) {
      if (e.item == SelectionItem::kDelete) {
        EXPECT_EQ(e.hide_from, 0);
      }
    }
  }
}

}  // namespace
}  // namespace onpdf::app

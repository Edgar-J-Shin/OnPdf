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
  EXPECT_EQ(items(SelectionTarget::kText),
            (Items{kFont, kTextSize, kColor, kAlign, kCopyStyle, kPasteStyle, kCompare}));
  EXPECT_EQ(items(SelectionTarget::kImage),
            (Items{kReplaceImage, kRotateImage, kSendToBack, kExportImage, kDelete}));
  EXPECT_EQ(items(SelectionTarget::kMarkup),
            (Items{kColor, kOpacity, kReply, kReviewState, kDelete}));
  EXPECT_EQ(items(SelectionTarget::kShape),
            (Items{kColor, kWidth, kOpacity, kReply, kReviewState, kDelete}));
  EXPECT_TRUE(items(SelectionTarget::kNone).empty());
  EXPECT_EQ(items(SelectionTarget::kOriginalImage), (Items{kExportImage, kDelete})) << "#463";
  EXPECT_EQ(items(SelectionTarget::kLockedImage), (Items{kExportImage})) << "#57: 꺼낼 수만 있다";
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

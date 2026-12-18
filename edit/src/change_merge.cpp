#include "onpdf/edit/change_merge.h"

#include <algorithm>
#include <map>

namespace onpdf::edit {

engine::ChangeSet merge_changes(const std::vector<engine::ChangeSet>& steps) {
  if (steps.size() == 1) return steps.front();
  engine::ChangeSet out;
  std::vector<int> pages;
  std::map<int, engine::PageSize> sizes;  // 마지막 구조 단계 뒤의 크기 변경 (쪽마다 마지막 값)
  for (const engine::ChangeSet& step : steps) {
    out.spacing_lost = out.spacing_lost || step.spacing_lost;
    out.outline_changed = out.outline_changed || step.outline_changed;
    if (step.structural) {
      out.structural = true;
      out.all_sizes = step.all_sizes;
      out.focus_page = step.focus_page;
      out.selected_pages = step.selected_pages;
      sizes.clear();  // 그 앞의 쪽 번호는 새 쪽 목록과 맞지 않는다
      pages.clear();
    } else {
      pages.insert(pages.end(), step.pages.begin(), step.pages.end());
    }
    for (const auto& [page, size] : step.new_sizes) sizes[page] = size;
  }
  if (out.structural) {
    for (const auto& [page, size] : sizes)
      if (page >= 0 && page < static_cast<int>(out.all_sizes.size()))
        out.all_sizes[static_cast<std::size_t>(page)] = size;
    return out;
  }
  std::sort(pages.begin(), pages.end());
  pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
  out.pages = std::move(pages);
  out.new_sizes.assign(sizes.begin(), sizes.end());
  return out;
}

}  // namespace onpdf::edit

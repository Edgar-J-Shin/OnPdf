#include "onpdf/edit/insert_blank_pages.h"

#include "onpdf/edit/page_ops.h"

#include <algorithm>

namespace onpdf::edit {

InsertBlankPagesCommand::InsertBlankPagesCommand(int at, engine::PageSize size, int count)
    : at_(at), size_(size), count_(count) {}

std::vector<int> InsertBlankPagesCommand::block() const {
  std::vector<int> pages(static_cast<std::size_t>(std::max(0, count_)));
  for (int k = 0; k < count_; ++k) pages[static_cast<std::size_t>(k)] = at_ + k;
  return pages;
}

Result<engine::ChangeSet> InsertBlankPagesCommand::execute(engine::EditableDocument& doc) {
  if (auto inserted = doc.insert_blank_pages(at_, size_, count_); !inserted)
    return std::unexpected(inserted.error());
  return structural_change(doc, at_, block());
}

Result<engine::ChangeSet> InsertBlankPagesCommand::undo(engine::EditableDocument& doc) {
  if (auto deleted = doc.delete_pages(block()); !deleted) return std::unexpected(deleted.error());
  return structural_change(doc, std::max(0, at_ - 1));
}

}  // namespace onpdf::edit

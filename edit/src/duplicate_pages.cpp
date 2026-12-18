#include "onpdf/edit/duplicate_pages.h"

#include "onpdf/edit/page_ops.h"

#include <utility>

namespace onpdf::edit {

DuplicatePagesCommand::DuplicatePagesCommand(std::vector<int> pages)
    : pages_(normalize_pages(std::move(pages))) {}

Result<engine::ChangeSet> DuplicatePagesCommand::execute(engine::EditableDocument& doc) {
  if (pages_.empty()) return make_error(ErrorCode::kInvalidArgument, "duplicate: no pages");
  if (pages_.front() < 0 || pages_.back() >= doc.page_count())
    return make_error(ErrorCode::kInvalidArgument, "duplicate: page out of range");
  // 다시 실행이면 지금 상태로 새로 뜬다 (DeletePagesCommand 와 같다)
  discard(doc);
  auto snapshot = doc.copy_pages_to_snapshot(pages_);
  if (!snapshot) return std::unexpected(snapshot.error());
  snapshot_ = *snapshot;
  // 오름차순으로 넣으면 앞서 넣은 사본 k 개만큼 원본이 밀려 k 번째 사본 자리는 pages[k] + k + 1
  std::vector<int> copies;
  copies.reserve(pages_.size());
  for (std::size_t k = 0; k < pages_.size(); ++k) {
    const int at = pages_[k] + static_cast<int>(k) + 1;
    if (auto inserted = doc.insert_from_snapshot(snapshot_, {static_cast<int>(k)}, at); !inserted) {
      if (!copies.empty()) (void)doc.delete_pages(copies);  // 넣은 사본을 되돌린다
      discard(doc);  // 실패한 실행은 스택에 오르지 않으므로 여기서 해제한다
      return std::unexpected(inserted.error());
    }
    copies.push_back(at);
  }
  copies_ = std::move(copies);
  return structural_change(doc, copies_.front(), copies_);
}

Result<engine::ChangeSet> DuplicatePagesCommand::undo(engine::EditableDocument& doc) {
  if (copies_.empty()) return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto deleted = doc.delete_pages(copies_); !deleted) return std::unexpected(deleted.error());
  return structural_change(doc, pages_.front(), pages_);
}

void DuplicatePagesCommand::discard(engine::EditableDocument& doc) noexcept {
  if (snapshot_ != 0) doc.drop_snapshot(snapshot_);
  snapshot_ = 0;
}

}  // namespace onpdf::edit

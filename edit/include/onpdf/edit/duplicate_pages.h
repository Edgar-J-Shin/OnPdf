#pragma once

#include "onpdf/edit/command.h"

#include <vector>

namespace onpdf::edit {

// 쪽 복제 (#336). 고른 쪽마다 사본을 그 원본 바로 뒤에 넣는다 (Acrobat·macOS 미리보기와 같다).
// 실행 결과는 사본을 고른다. 사본은 새 쪽이라 새 쪽 id 를 받는다 — 다시 실행 때마다 새로 받으므로
// 사본을 가리키던 새 책갈피는 취소·다시 실행 뒤 대상이 없다 (쪽 삭제 취소와 같은 성질)
class DuplicatePagesCommand final : public Command {
 public:
  explicit DuplicatePagesCommand(std::vector<int> pages);  // 정렬·중복 제거한다
  [[nodiscard]] std::string_view id() const noexcept override { return "duplicate_pages"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  [[nodiscard]] const std::vector<int>& pages() const noexcept { return pages_; }
  // 마지막 실행에서 사본이 놓인 자리 (오름차순)
  [[nodiscard]] const std::vector<int>& copies() const noexcept { return copies_; }

 private:
  std::vector<int> pages_;
  std::vector<int> copies_;
  engine::SnapshotId snapshot_ = 0;  // execute 때 만들고 discard 때 해제 (워커에서만 접근)
};

}  // namespace onpdf::edit

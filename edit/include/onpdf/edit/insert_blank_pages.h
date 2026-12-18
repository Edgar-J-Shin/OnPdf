#pragma once

#include "onpdf/edit/command.h"

#include <vector>

namespace onpdf::edit {

// 빈 쪽 삽입 (#336). at 자리에 size(쪽 포인트) 빈 쪽 count 개. 실행 결과는 새 쪽을 고른다
class InsertBlankPagesCommand final : public Command {
 public:
  InsertBlankPagesCommand(int at, engine::PageSize size, int count = 1);
  [[nodiscard]] std::string_view id() const noexcept override { return "insert_blank_pages"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] int at() const noexcept { return at_; }
  [[nodiscard]] int count() const noexcept { return count_; }

 private:
  [[nodiscard]] std::vector<int> block() const;
  int at_;
  engine::PageSize size_;
  int count_;
};

}  // namespace onpdf::edit

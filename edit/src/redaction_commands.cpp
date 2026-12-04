#include "onpdf/edit/redaction_commands.h"

#include <algorithm>
#include <utility>

namespace onpdf::edit {

ApplyRedactionsCommand::ApplyRedactionsCommand(std::vector<engine::RedactionMark> marks,
                                               engine::RedactionOptions options)
    : marks_(std::move(marks)), options_(options) {}

engine::ChangeSet ApplyRedactionsCommand::change() const {
  engine::ChangeSet c;
  for (const auto& m : marks_) c.pages.push_back(m.page);
  std::sort(c.pages.begin(), c.pages.end());
  c.pages.erase(std::unique(c.pages.begin(), c.pages.end()), c.pages.end());
  return c;
}

Result<engine::ChangeSet> ApplyRedactionsCommand::execute(engine::EditableDocument& doc) {
  if (marks_.empty()) return make_error(ErrorCode::kInvalidArgument, "no redaction marks");
  if (before_ != 0) {
    doc.drop_document_state(before_);
    before_ = 0;
  }
  auto result = doc.redact(marks_, options_);
  if (!result) return std::unexpected(result.error());
  result_ = std::move(*result);
  before_ = result_.before;
  executed_ = true;
  return change();
}

Result<engine::ChangeSet> ApplyRedactionsCommand::undo(engine::EditableDocument& doc) {
  if (!executed_ || before_ == 0)
    return make_error(ErrorCode::kInvalidState, "undo before execute");
  if (auto restored = doc.restore_document_state(before_); !restored)
    return std::unexpected(restored.error());
  return change();
}

void ApplyRedactionsCommand::discard(engine::EditableDocument& doc) noexcept {
  if (before_ != 0) doc.drop_document_state(before_);
  before_ = 0;
}

}  // namespace onpdf::edit

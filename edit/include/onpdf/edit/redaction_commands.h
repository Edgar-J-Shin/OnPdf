#pragma once

// 리댁션 적용 Command (#207). 표시(RedactionMark)는 앱 세션 상태이고, 적용은 이 Command 하나다:
// 엔진이 qpdf 콘텐츠 수술로 글리프·이미지를 지우고 덮개 사각형을 그린 뒤 문서를 다시 열며, 수술 전
// 바이트를 상태 토큰으로 보관한다. Command 는 토큰만 쥔다(취소 = 토큰 복원, 다시 실행 = 재적용).

#include "onpdf/core/engine/redaction.h"
#include "onpdf/edit/command.h"

#include <string_view>
#include <vector>

namespace onpdf::edit {

class ApplyRedactionsCommand final : public Command {
 public:
  ApplyRedactionsCommand(std::vector<engine::RedactionMark> marks,
                         engine::RedactionOptions options);
  [[nodiscard]] std::string_view id() const noexcept override { return "redact"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  // 마지막 실행 결과 (안내용)
  [[nodiscard]] const engine::RedactionResult& result() const noexcept { return result_; }
  [[nodiscard]] const std::vector<engine::RedactionMark>& marks() const noexcept { return marks_; }

 private:
  [[nodiscard]] engine::ChangeSet change() const;

  std::vector<engine::RedactionMark> marks_;
  engine::RedactionOptions options_;
  engine::RedactionResult result_;
  engine::DocumentStateId before_ = 0;
  bool executed_ = false;
};

}  // namespace onpdf::edit

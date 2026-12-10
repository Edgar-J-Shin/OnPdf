#pragma once

// 쪽 꾸밈 적용·교체·지우기 (#260) — 실행 취소 한 단계. 옛 꾸밈(우리 deco 마크, 묶음 무관)은 쪽마다
// 떼어 두고(detach) 새 꾸밈을 넣는다. 취소 = 새 것을 떼고 옛 것을 다시 붙이기, 다시 실행 = 반대.
// 떼어 둔 객체는 문서가 소유하고 Command 는 DetachedId 와 id 만 쥔다

#include "onpdf/edit/command.h"
#include "onpdf/edit/page_decorations.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace onpdf::edit {

struct DecorationApplyOptions {
  // 이미지 워터마크 원본 (#268). spec.image 가 있는데 비어 있으면 문서 안의 같은 이미지
  // 워터마크(지문· 크기·각도·불투명도가 같은 것)를 떼지 않고 둔다 — 다른 세션에서 다시 열어 글만
  // 고칠 때
  std::shared_ptr<const DecorationImageSource> image_source;
  // 대상 쪽의 옛 꾸밈만 바꾼다 (#268 — 앞부분 로마 숫자 + 본문 아라비아처럼 범위마다 다른 꾸밈).
  // 거짓이면 모든 쪽의 옛 꾸밈을 지운다(#260)
  bool replace_only_targets = false;
};

class ApplyPageDecorationsCommand final : public Command {
 public:
  // spec 이 nullopt 면 모두 지우기 (options 무시)
  ApplyPageDecorationsCommand(std::optional<PageDecorationSpec> spec,
                              std::shared_ptr<const FontFace> face, DecorationContext context,
                              DecorationApplyOptions options = {});
  [[nodiscard]] std::string_view id() const noexcept override { return "page_decorations"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;

  [[nodiscard]] int decorated_pages() const noexcept { return static_cast<int>(added_.size()); }
  [[nodiscard]] int removed_pages() const noexcept { return static_cast<int>(old_ids_.size()); }
  [[nodiscard]] int skipped_pages() const noexcept { return skipped_; }

 private:
  [[nodiscard]] engine::ChangeSet change() const;

  std::optional<PageDecorationSpec> spec_;
  std::shared_ptr<const FontFace> face_;
  DecorationContext context_;
  DecorationApplyOptions options_;
  bool done_ = false;                                // 한 번 실행했다 (다시 실행은 떼고 붙이기만)
  bool applied_ = false;                             // 지금 문서에 새 꾸밈이 붙어 있다
  std::map<int, std::vector<std::string>> old_ids_;  // 쪽 → 옛 꾸밈 객체 id
  std::map<int, engine::DetachedId> old_detached_;   // 실행 상태에서 떼어 둔 옛 꾸밈
  std::map<int, std::vector<std::string>> added_;    // 쪽 → 새 꾸밈 객체 id
  std::map<int, engine::DetachedId> new_detached_;   // 취소 상태에서 떼어 둔 새 꾸밈
  int skipped_ = 0;
};

}  // namespace onpdf::edit

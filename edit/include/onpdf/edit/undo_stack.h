#pragma once

// 실행 취소·다시 실행 스택. 메인 스레드 전용 (Command 실행은 호출자가 워커에서 하고 결과만 알린다).
// 저장 지점(clean)을 추적해 "수정됨" 을 판정한다.

#include "onpdf/edit/command.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace onpdf::edit {

class UndoStack {
 public:
  static constexpr std::size_t kDefaultLimit = 100;
  explicit UndoStack(std::size_t limit = kDefaultLimit);

  // 실행에 성공한 Command 를 올린다. 다시 실행 기록은 지운다. 상한을 넘으면 가장 오래된 것을
  // 버린다. 버린 Command(다시 실행 기록·상한 초과분)를 돌려준다 — 호출자가 워커에서 discard 를 불러
  // 스냅샷을 해제한다
  std::vector<std::shared_ptr<Command>> push(std::shared_ptr<Command> executed);
  [[nodiscard]] std::shared_ptr<Command> undo_target() const;  // 없으면 nullptr
  [[nodiscard]] std::shared_ptr<Command> redo_target() const;
  // 적용된 Command 를 최신순으로 n개까지 (#334 최근 실행). 다시 실행할 수 있는 것은 넣지 않는다
  [[nodiscard]] std::vector<std::shared_ptr<Command>> recent(std::size_t n) const;
  void did_undo();  // undo_target 의 undo 가 성공했다
  void did_redo();  // redo_target 의 execute 가 성공했다

  [[nodiscard]] bool can_undo() const noexcept { return index_ > 0; }
  [[nodiscard]] bool can_redo() const noexcept { return index_ < items_.size(); }
  [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }
  // 이력 (#347): 위치 p = 앞에서 p 개가 적용된 상태 (지금 = position()). 저장 지점의 위치
  [[nodiscard]] std::size_t position() const noexcept { return index_; }
  [[nodiscard]] std::optional<std::size_t> clean_position() const noexcept { return clean_index_; }
  [[nodiscard]] std::shared_ptr<Command> command_at(std::size_t i) const;  // 범위 밖 nullptr
  // 위치 0 이 문서를 연 상태가 아니다 (상한으로 잘렸거나 invalidate 됐다)
  [[nodiscard]] bool trimmed() const noexcept { return trimmed_; }

  void set_clean() noexcept { clean_index_ = index_; }
  // 저장 지점과 같은 위치면 깨끗하다. 저장 지점이 버려졌으면(분기·상한) 다시는 깨끗해지지 않는다
  [[nodiscard]] bool is_clean() const noexcept { return clean_index_ && *clean_index_ == index_; }
  // 저장 지점에서 실행 취소·다시 실행 몇 걸음 떨어졌나 (상태 막대 "저장 안 된 변경 n개"). 저장
  // 지점을 잃었으면 nullopt
  [[nodiscard]] std::optional<std::size_t> distance_from_clean() const noexcept {
    if (!clean_index_) return std::nullopt;
    return *clean_index_ > index_ ? *clean_index_ - index_ : index_ - *clean_index_;
  }
  void clear();       // 새 문서: 비우고 깨끗한 상태
  void invalidate();  // 기록을 믿을 수 없다(실패한 명령이 문서를 반쯤 바꿈): 비우고, 저장할 때까지
                      // 수정됨으로 둔다

 private:
  std::vector<std::shared_ptr<Command>> items_;
  std::size_t index_ = 0;  // 다음 다시 실행 위치 (= 적용된 Command 수)
  std::optional<std::size_t> clean_index_ = 0;
  std::size_t limit_;
  bool trimmed_ = false;
};

}  // namespace onpdf::edit

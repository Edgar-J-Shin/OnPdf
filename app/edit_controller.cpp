#include "edit_controller.h"

#include "onpdf/edit/change_merge.h"
#include "onpdf/edit/page_ops.h"

#include "ui_dispatcher.h"
#include <QPointer>
#include <utility>

namespace onpdf::app {

EditController::EditController(UiDispatcher& dispatcher, QObject* parent)
    : QObject(parent), dispatcher_(dispatcher) {}

void EditController::set_document(engine::DocumentHandle handle) {
  handle_ = std::move(handle);
  stack_.clear();
  pages_.clear();
  busy_ = false;
  ++generation_;
  emit state_changed();
}

void EditController::clear() {
  set_document(engine::DocumentHandle{});
}

bool EditController::run(std::shared_ptr<edit::Command> command) {
  return dispatch(std::move(command), Op::kExecute);
}

bool EditController::undo() {
  return can_undo() && dispatch(stack_.undo_target(), Op::kUndo);
}

bool EditController::redo() {
  return can_redo() && dispatch(stack_.redo_target(), Op::kRedo);
}

std::string_view EditController::undo_id() const {
  const auto target = stack_.undo_target();
  return target ? target->id() : std::string_view{};
}

std::string_view EditController::redo_id() const {
  const auto target = stack_.redo_target();
  return target ? target->id() : std::string_view{};
}

void EditController::mark_saved() {
  stack_.set_clean();
  emit state_changed();
}

void EditController::mark_recovered() {
  stack_.invalidate();
  handle_.apply_change(engine::ChangeSet{});
  emit state_changed();
}

bool EditController::dispatch(std::shared_ptr<edit::Command> command, Op op) {
  if (!command || busy_ || !handle_.valid()) return false;
  if (before_run_ && !before_run_()) return false;
  if (busy_) return false;  // 훅이 다른 편집을 시작했다
  busy_ = true;
  emit state_changed();
  const int generation = generation_;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<EditController> self(this);
  // Command 객체는 이 람다와 스택이 함께 잡는다. execute/undo 는 워커에서만, busy 동안 하나씩
  // 실행된다
  handle_.modify(
      [command, op](engine::EditableDocument& doc) {
        auto result = op == Op::kUndo ? command->undo(doc) : command->execute(doc);
        // 쪽 재생성으로 잃은 자간을 되살린다 (#87). 실패한 명령도 보상 단계에서 재생성했을 수 있다
        const engine::SpacingSettleResult spacing = doc.settle_letter_spacing();
        if (result && spacing.lost) result->spacing_lost = true;
        return result;
      },
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, op, command, generation](Result<engine::ChangeSet> result) {
        auto shared = std::make_shared<Result<engine::ChangeSet>>(std::move(result));
        dispatcher->post_to(self, [op, command, generation, shared](EditController* controller) {
          controller->finish(op, command, generation, std::move(*shared));
        });
      });
  return true;
}

void EditController::finish(Op op, std::shared_ptr<edit::Command> command, int generation,
                            Result<engine::ChangeSet> result) {
  if (generation != generation_) return;  // 그 사이 문서가 바뀌었다
  busy_ = false;
  if (!result) {
    if (op == Op::kExecute)
      discard_on_worker({std::move(command)});  // 스택에 오르지 않으므로 스냅샷을 해제한다
    handle_failure(op, result.error());
    emit state_changed();
    emit failed(result.error().code, QString::fromStdString(result.error().message));
    return;
  }
  handle_.apply_change(*result);  // 메인 스레드에서만 문서 정보를 고친다
  switch (op) {
    case Op::kExecute: {
      const int page = result->structural      ? result->focus_page
                       : result->pages.empty() ? -1
                                               : result->pages.front();
      pages_[command.get()] = page;
      std::vector<std::shared_ptr<edit::Command>> evicted = stack_.push(std::move(command));
      for (const auto& gone : evicted) pages_.erase(gone.get());
      discard_on_worker(std::move(evicted));
      break;
    }
    case Op::kUndo:
      stack_.did_undo();
      break;
    case Op::kRedo:
      stack_.did_redo();
      break;
  }
  emit document_changed(*result);
  emit state_changed();
}

void EditController::handle_failure(Op op, const Error&) {
  // 취소가 실패하면 그 아래 항목도 되돌릴 수 없다 (예: 줄 수정의 상태 토큰이 메모리 상한으로
  // 폐기됨, #65) → 기록을 비운다
  if (op == Op::kUndo) stack_.invalidate();
  resync_after_failure();
}

EditController::History EditController::history() const {
  History out;
  out.position = stack_.position();
  out.clean_position = stack_.clean_position();
  out.trimmed = stack_.trimmed();
  out.entries.reserve(stack_.size());
  for (std::size_t i = 0; i < stack_.size(); ++i) {
    const auto command = stack_.command_at(i);
    const auto it = pages_.find(command.get());
    out.entries.push_back({std::string(command->id()), it != pages_.end() ? it->second : -1});
  }
  return out;
}

// 워커가 쓰고 완료 콜백(post_to) 뒤 메인이 읽는다 — 큐 순서가 happens-before
struct EditController::JumpState {
  int done = 0;                // 성공한 단계
  std::optional<Error> error;  // 멈춘 단계의 오류
};

bool EditController::jump_to(std::size_t position) {
  const std::size_t now = stack_.position();
  if (busy_ || !handle_.valid() || position == now || position > stack_.size()) return false;
  if (before_run_ && !before_run_()) return false;
  if (busy_ || stack_.position() != now) return false;  // 훅이 다른 편집을 시작했다
  const bool undo = position < now;
  // 실행 순서대로: 실행 취소는 now−1 … position, 다시 실행은 now … position−1
  std::vector<std::shared_ptr<edit::Command>> commands;
  if (undo) {
    for (std::size_t i = now; i-- > position;) commands.push_back(stack_.command_at(i));
  } else {
    for (std::size_t i = now; i < position; ++i) commands.push_back(stack_.command_at(i));
  }
  const int total = static_cast<int>(commands.size());
  busy_ = true;
  emit state_changed();
  const int generation = generation_;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<EditController> self(this);
  auto state = std::make_shared<JumpState>();
  handle_.modify(
      [commands = std::move(commands), undo, state, dispatcher, self, generation,
       total](engine::EditableDocument& doc) -> Result<engine::ChangeSet> {
        std::vector<engine::ChangeSet> steps;
        for (const auto& command : commands) {
          auto result = undo ? command->undo(doc) : command->execute(doc);
          // 단계마다 자간 정산 (한 단계 실행과 같은 문서 상태를 거치게, #87)
          const engine::SpacingSettleResult spacing = doc.settle_letter_spacing();
          if (!result) {
            state->error = result.error();
            break;
          }
          if (spacing.lost) result->spacing_lost = true;
          steps.push_back(std::move(*result));
          state->done = static_cast<int>(steps.size());
          if (total >= 2) {
            const int done = state->done;
            dispatcher->post_to(self, [generation, done, total, undo](EditController* c) {
              if (generation == c->generation_) emit c->jump_progress(done, total, undo);
            });
          }
        }
        return edit::merge_changes(steps);
      },
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, undo, total, state, generation](Result<engine::ChangeSet> result) {
        auto shared = std::make_shared<Result<engine::ChangeSet>>(std::move(result));
        dispatcher->post_to(self, [undo, total, state, generation, shared](EditController* c) {
          c->finish_jump(undo, total, state, generation, std::move(*shared));
        });
      });
  return true;
}

void EditController::finish_jump(bool undo, int total, std::shared_ptr<JumpState> state,
                                 int generation, Result<engine::ChangeSet> merged) {
  if (generation != generation_) return;  // 그 사이 문서가 바뀌었다
  busy_ = false;
  const int done = state->done;
  if (done > 0 && merged) {
    handle_.apply_change(*merged);  // 메인 스레드에서만 문서 정보를 고친다
    for (int i = 0; i < done; ++i) {
      if (undo)
        stack_.did_undo();
      else
        stack_.did_redo();
    }
    emit document_changed(*merged);
  }
  std::optional<Error> error = state->error;
  if (!error && !merged) error = merged.error();
  if (error) {
    handle_failure(undo ? Op::kUndo : Op::kRedo, *error);
    emit state_changed();
    emit failed(error->code, QString::fromStdString(error->message));
  } else {
    emit state_changed();
  }
  emit jump_finished(done, total, undo);
}

void EditController::resync_after_failure() {
  if (!handle_.valid()) return;
  const int generation = generation_;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<EditController> self(this);
  handle_.modify([](engine::EditableDocument& doc) { return edit::structural_change(doc); },
                 // 워커 스레드: 메인으로 넘기기만
                 [dispatcher, self, generation](Result<engine::ChangeSet> result) {
                   auto shared = std::make_shared<Result<engine::ChangeSet>>(std::move(result));
                   dispatcher->post_to(self, [generation, shared](EditController* controller) {
                     if (generation != controller->generation_ || !*shared) return;
                     const auto& actual = (*shared)->all_sizes;
                     const auto& known = controller->handle_.info().page_sizes;
                     bool same = actual.size() == known.size();
                     for (std::size_t i = 0; same && i < actual.size(); ++i) {
                       same =
                           actual[i].width == known[i].width && actual[i].height == known[i].height;
                     }
                     if (same) return;  // 문서는 그대로다 (예: 인자 검증 단계 실패)
                     // 문서가 실제로 바뀌었다: 화면을 맞추고, 스택의 기록은 더 믿을 수 없으니
                     // 버린다 (저장할 때까지 수정됨)
                     controller->handle_.apply_change(**shared);
                     controller->stack_.invalidate();
                     emit controller->document_changed(**shared);
                     emit controller->state_changed();
                   });
                 });
}

void EditController::discard_on_worker(std::vector<std::shared_ptr<edit::Command>> evicted) {
  if (evicted.empty() || !handle_.valid()) return;
  handle_.modify(
      [evicted = std::move(evicted)](engine::EditableDocument& doc) -> Result<engine::ChangeSet> {
        for (const auto& command : evicted) command->discard(doc);
        return engine::ChangeSet{};
      },
      [](Result<engine::ChangeSet>) {});
}

}  // namespace onpdf::app

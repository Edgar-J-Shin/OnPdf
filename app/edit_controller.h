#pragma once

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/edit/undo_stack.h"

#include <QObject>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace onpdf::app {

class UiDispatcher;

// 편집 실행기: Command 를 워커(DocumentHandle::modify)로 보내고, 결과를 메인 스레드에서 문서
// 정보·실행 취소 스택에 반영한 뒤 document_changed 로 알린다. 한 번에 하나만 실행한다 (busy 동안
// 다른 요청은 거절).
class EditController : public QObject {
  Q_OBJECT
 public:
  explicit EditController(UiDispatcher& dispatcher, QObject* parent = nullptr);

  void set_document(engine::DocumentHandle handle);  // 새 문서: 스택 비움, 깨끗한 상태
  void clear();

  // false 면 실행하지 않았다 (문서 없음·실행 중)
  bool run(std::shared_ptr<edit::Command> command);
  bool undo();
  bool redo();

  [[nodiscard]] bool busy() const noexcept { return busy_; }
  [[nodiscard]] bool can_undo() const noexcept { return !busy_ && stack_.can_undo(); }
  [[nodiscard]] bool can_redo() const noexcept { return !busy_ && stack_.can_redo(); }
  [[nodiscard]] std::string_view undo_id() const;  // 없으면 빈 문자열
  [[nodiscard]] std::string_view redo_id() const;
  // 다음 실행 취소 대상 (없으면 nullptr). 앱이 안내 문구를 고를 때만 읽는다
  [[nodiscard]] std::shared_ptr<const edit::Command> undo_command() const {
    return stack_.undo_target();
  }
  [[nodiscard]] bool is_modified() const noexcept { return !stack_.is_clean(); }
  // 저장 지점에서 몇 걸음 떨어졌나. 저장 지점을 잃었으면 nullopt (UndoStack::distance_from_clean)
  [[nodiscard]] std::optional<std::size_t> unsaved_steps() const noexcept {
    return stack_.distance_from_clean();
  }
  void mark_saved();  // 현재 상태를 저장 지점으로
  // 복구 파일로 연 문서 (#379): 저장할 때까지 수정됨. 렌더 자식도 메모리 바이트로 옮긴다 — 곧 지울
  // 복구 파일을 재시작 때 다시 열지 않게
  void mark_recovered();

  // 실행·취소·다시 실행 직전에 부른다 (#342 — 문서 위 편집기를 먼저 확정). false 면 실행하지 않는다
  void set_before_run(std::function<bool()> hook) { before_run_ = std::move(hook); }

  // 실행 취소 이력 (#347 — #334 최근 실행을 대신): 스택 순서(오래된 것 먼저)의 Command 와 그
  // Command 가 바꾼 쪽(모르면 -1). 위치 p = 앞에서 p 개가 적용된 상태
  struct HistoryEntry {
    std::string id;
    int page = -1;
  };
  struct History {
    std::vector<HistoryEntry> entries;
    std::size_t position = 0;                   // 지금
    std::optional<std::size_t> clean_position;  // 저장 지점 (잃었으면 nullopt)
    bool trimmed = false;                       // 위치 0 이 연 상태가 아니다
  };
  [[nodiscard]] History history() const;
  // 이력의 위치 p 로 여러 단계 실행 취소·다시 실행을 워커 작업 하나로 (#347). false 면 할 일이
  // 없거나(지금 위치·범위 밖) 실행하지 않았다 (문서 없음·실행 중·훅 거절)
  bool jump_to(std::size_t position);

 signals:
  void document_changed(const onpdf::engine::ChangeSet& change);  // 문서 정보는 이미 갱신된 뒤
  void state_changed();  // 실행 취소 가능·수정 여부·busy 변화
  void failed(onpdf::ErrorCode code, const QString& message);
  // 이력 점프 진행 (#347): done 단계 끝남 / total. 단계마다 (워커 → 메인)
  void jump_progress(int done, int total, bool undo);
  // 점프 끝 (done < total 이면 중간 실패 — failed 가 먼저 왔다). state_changed 뒤
  void jump_finished(int done, int total, bool undo);

 private:
  enum class Op { kExecute, kUndo, kRedo };
  bool dispatch(std::shared_ptr<edit::Command> command, Op op);
  void finish(Op op, std::shared_ptr<edit::Command> command, int generation,
              Result<engine::ChangeSet> result);
  struct JumpState;
  void finish_jump(bool undo, int total, std::shared_ptr<JumpState> state, int generation,
                   Result<engine::ChangeSet> merged);
  // 실패한 실행 취소·다시 실행 뒤 처리 (한 단계·점프 공용)
  void handle_failure(Op op, const Error& error);
  // 스택에서 밀려난 Command 의 discard 를 워커에서 부른다 (문서가 보관한 스냅샷 해제). busy 와
  // 무관, 결과 무시
  void discard_on_worker(std::vector<std::shared_ptr<edit::Command>> evicted);
  // 실패한 명령 뒤: 워커에서 실제 쪽 수·크기를 읽어 문서 정보와 다르면 맞추고(document_changed)
  // 스택을 무효화한다. 쪽 단위로 진행되는 실행 취소가 중간에 실패하면 문서가 반쯤 바뀐 채 남을 수
  // 있다 (PDFium 은 롤백이 없다)
  void resync_after_failure();

  UiDispatcher& dispatcher_;
  std::function<bool()> before_run_;
  engine::DocumentHandle handle_;
  edit::UndoStack stack_;
  // 실행한 Command 가 바꾼 쪽. 스택에서 밀려나면 지운다 (최근 실행)
  std::unordered_map<const edit::Command*, int> pages_;
  bool busy_ = false;
  int generation_ = 0;  // 문서 교체 시 증가: 이전 문서의 늦은 결과를 버린다
};

}  // namespace onpdf::app

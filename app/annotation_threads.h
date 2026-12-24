#pragma once

// 주석 스레드 묶기 (#389): 한 쪽의 주석 목록(AnnotationIndex 가 가진 그대로)을 뿌리 + 답글로
// 묶는다. Qt 를 쓰지 않아 표만 따로 테스트한다. 포인터는 넘겨준 목록을 가리키므로 목록이 바뀌면
// (AnnotationIndex::changed) 다시 만든다 — 펼침·초안 같은 상태는 (쪽, id) 로 따로 둔다.
//
//   뿌리     in_reply_to 가 비었거나 부모를 이 쪽에서 못 찾는 주석 (고아 답글은 최상위로)
//   답글     뿌리의 후손을 전위 순서로 — 검토 상태 주석(/StateModel /Review 또는 Marked 에
//   /State)은
//            답글이 아니라 상태라 목록에서 뺀다
//   상태     후손 가운데 StateModel == "Review" 이고 State 가 있는 것 중 가장 최근(/M, 없으면
//            /CreationDate — "D:" 형식이라 사전식 비교로 충분)

#include "onpdf/core/engine/annotation.h"

#include <string>
#include <vector>

namespace onpdf::app {

struct ThreadReply {
  const engine::AnnotationInfo* info = nullptr;
  int depth = 1;  // 뿌리의 직계 답글 = 1
};

struct AnnotationThread {
  const engine::AnnotationInfo* root = nullptr;
  std::vector<ThreadReply> replies;                        // 전위, 상태 주석 제외
  engine::ReviewState state = engine::ReviewState::kNone;  // 최근 검토 상태
  std::string state_author;                                // 그 상태를 적은 사람
  std::string state_date;                                  // 그 상태 주석의 /M (비교용)
  [[nodiscard]] int reply_count() const noexcept { return static_cast<int>(replies.size()); }
};

// 상태 주석인가 (답글 목록에 보이지 않는다): /StateModel 이 있고 /State 가 있는 Text 주석
[[nodiscard]] bool is_state_annotation(const engine::AnnotationInfo& a);

// 한 쪽의 주석 목록을 스레드로. 뿌리 순서는 목록 순서(= /Annots 순서)
[[nodiscard]] std::vector<AnnotationThread> build_threads(
    const std::vector<engine::AnnotationInfo>& page_list);

// 목록에서 id 의 스레드 (뿌리 id 로). 없으면 nullptr
[[nodiscard]] const AnnotationThread* thread_of(const std::vector<AnnotationThread>& threads,
                                                const std::string& root_id);

}  // namespace onpdf::app

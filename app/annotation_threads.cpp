#include "annotation_threads.h"

#include <functional>
#include <map>
#include <optional>
#include <unordered_map>

namespace onpdf::app {

bool is_state_annotation(const engine::AnnotationInfo& a) {
  return a.kind == engine::AnnotationKind::kText && !a.state_model.empty() && !a.state.empty();
}

std::vector<AnnotationThread> build_threads(const std::vector<engine::AnnotationInfo>& list) {
  // id → 색인, 부모 id → 자식 색인(목록 순서)
  std::unordered_map<std::string, std::size_t> index_of;
  index_of.reserve(list.size());
  for (std::size_t i = 0; i < list.size(); ++i) index_of.emplace(list[i].id, i);
  std::map<std::size_t, std::vector<std::size_t>> children;
  std::vector<bool> is_root(list.size(), false);
  for (std::size_t i = 0; i < list.size(); ++i) {
    const engine::AnnotationInfo& a = list[i];
    const auto parent = a.in_reply_to.empty() ? index_of.end() : index_of.find(a.in_reply_to);
    if (parent == index_of.end() || parent->second == i) {
      is_root[i] = true;  // 뿌리, 또는 부모가 이 쪽에 없는 고아
    } else {
      children[parent->second].push_back(i);
    }
  }
  std::vector<AnnotationThread> threads;
  for (std::size_t i = 0; i < list.size(); ++i) {
    if (!is_root[i]) continue;
    AnnotationThread thread;
    thread.root = &list[i];
    // 전위 순회 — 순환은 생길 수 없다(부모 하나, 뿌리에서만 시작)지만 깊이에 상한을 둔다
    std::vector<bool> visited(list.size(), false);
    visited[i] = true;
    const std::function<void(std::size_t, int)> walk = [&](std::size_t at, int depth) {
      const auto it = children.find(at);
      if (it == children.end() || depth > 64) return;
      for (const std::size_t child : it->second) {
        if (visited[child]) continue;
        visited[child] = true;
        const engine::AnnotationInfo& a = list[child];
        if (is_state_annotation(a)) {
          if (a.state_model == engine::kStateModelReview) {
            const std::optional<engine::ReviewState> state = engine::parse_review_state(a.state);
            const std::string& when = a.modified.empty() ? a.creation_date : a.modified;
            // 더 최근 것만("None" 도 상태를 지운 기록이다). 같은 시각이면 뒤(나중에 붙인) 것
            if (state && when >= thread.state_date) {
              thread.state = *state;
              thread.state_author = a.author;
              thread.state_date = when;
            }
          }
        } else {
          thread.replies.push_back({&a, depth});
        }
        walk(child, depth + 1);
      }
    };
    walk(i, 1);
    threads.push_back(std::move(thread));
  }
  return threads;
}

const AnnotationThread* thread_of(const std::vector<AnnotationThread>& threads,
                                  const std::string& root_id) {
  for (const AnnotationThread& t : threads)
    if (t.root != nullptr && t.root->id == root_id) return &t;
  return nullptr;
}

}  // namespace onpdf::app

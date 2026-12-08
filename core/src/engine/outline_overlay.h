#pragma once

// 목차 편집 오버레이 (#256) — engine 내부, PDFium 없음.
// 메모리 문서의 /Outlines 는 바꾸지 않고 편집 결과 트리를 여기에 둔다. 원본 항목은 PDFium 전위
// 순번(source)으로 가리키고, 저장 때 qpdf 가 같은 순회로 원본 사전을 찾아 링크만 다시 엮는다.

#include "onpdf/core/engine/outline_edit.h"
#include "onpdf/core/error.h"
#include "onpdf/core/view/outline.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace onpdf::engine::detail {

// 덮어쓴 대상: 쪽 id(쪽 구조 편집·취소를 따라간다) + 사용자 좌표
struct OverlayTarget {
  std::uint64_t page_id = 0;
  double user_x = 0.0;
  double user_y = 0.0;
};

struct OverlayNode {
  std::string id;
  int source = -1;                      // 원본 전위 순번, -1 = 새 항목
  std::optional<std::string> title;     // 덮어쓴 제목
  std::optional<OverlayTarget> target;  // 덮어쓴 대상
  bool open = false;
  int parent = -1;  // 노드 index, -1 = 최상위
  std::vector<int> children;
  bool detached = false;  // 이 노드(하위 포함)를 떼어 두었다 — 되돌리기용으로 보관
};

class OutlineOverlay {
 public:
  // 원본 목차(PDFium 전위 순회)를 그대로 복제한다. base.items[i].id 는 "s<i>"
  explicit OutlineOverlay(const view::Outline& base);

  [[nodiscard]] int find(std::string_view id) const;  // 없으면 -1
  [[nodiscard]] const OverlayNode& node(int index) const {
    return nodes_[static_cast<std::size_t>(index)];
  }
  [[nodiscard]] const std::vector<int>& roots() const noexcept { return roots_; }
  [[nodiscard]] const std::vector<std::string>& source_titles() const noexcept {
    return source_titles_;
  }
  // 붙어 있다 = 자신과 모든 조상이 떼어지지 않았다
  [[nodiscard]] bool attached(int index) const;
  [[nodiscard]] int attached_count() const;
  [[nodiscard]] OutlinePosition position(int index) const;
  // 붙어 있는 노드의 전위 순회 (깊이 포함)
  template <typename F>
  void for_each(F&& visit) const {
    walk(roots_, 0, visit);
  }

  [[nodiscard]] Result<int> add(std::string_view parent_id, int index, std::string id,
                                std::string title, OverlayTarget target);
  // 조상이 함께 선택된 것은 빼고 뒤(전위 역순)에서부터 뗀다. 돌려준 순서 그대로 reattach 에 넘긴다
  [[nodiscard]] Result<std::vector<OutlinePosition>> detach(const std::vector<std::string>& ids);
  [[nodiscard]] Result<void> reattach(const std::vector<OutlinePosition>& positions);
  // index = 옮긴 뒤 부모 자식 목록에서의 자리 (자신을 뺀 목록 기준, 범위 밖은 끝). 이전 자리를
  // 돌려준다
  [[nodiscard]] Result<OutlinePosition> move(std::string_view id, std::string_view parent_id,
                                             int index);
  [[nodiscard]] Result<void> set_title(std::string_view id, std::string title);
  [[nodiscard]] Result<void> restore_title(std::string_view id);
  // 이전 덮어쓰기 값을 돌려준다. restore = true 면 새 항목도 nullopt 를 허용한다 (되돌리기 전용
  // 아님 — 새 항목은 항상 대상이 있으므로 nullopt 는 거절)
  [[nodiscard]] Result<std::optional<OverlayTarget>> set_target(
      std::string_view id, std::optional<OverlayTarget> target);

 private:
  template <typename F>
  void walk(const std::vector<int>& list, int depth, F& visit) const {
    for (int i : list) {
      visit(i, depth);
      walk(nodes_[static_cast<std::size_t>(i)].children, depth + 1, visit);
    }
  }
  [[nodiscard]] Result<int> attached_node(std::string_view id) const;
  // 빈 id = 최상위(-1)
  [[nodiscard]] Result<int> parent_node(std::string_view parent_id) const;
  std::vector<int>& children_of(int parent) {
    return parent < 0 ? roots_ : nodes_[static_cast<std::size_t>(parent)].children;
  }
  [[nodiscard]] const std::vector<int>& children_of(int parent) const {
    return parent < 0 ? roots_ : nodes_[static_cast<std::size_t>(parent)].children;
  }
  [[nodiscard]] int depth_of(int index) const;                    // 최상위 0
  [[nodiscard]] int height_of(int index) const;                   // 자신만 0
  [[nodiscard]] bool is_ancestor(int ancestor, int index) const;  // ancestor == index 포함

  std::vector<OverlayNode> nodes_;
  std::vector<int> roots_;
  std::unordered_map<std::string, int> by_id_;
  std::vector<std::string> source_titles_;
};

}  // namespace onpdf::engine::detail

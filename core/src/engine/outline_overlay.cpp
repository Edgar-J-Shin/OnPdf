#include "outline_overlay.h"

#include <algorithm>

namespace onpdf::engine {

std::string sanitize_outline_title(std::string_view utf8) {
  std::string out;
  out.reserve(std::min(utf8.size(), kOutlineTitleMaxBytes));
  for (char c : utf8) {
    const auto byte = static_cast<unsigned char>(c);
    out.push_back(byte < 0x80 && byte <= 0x20 ? ' ' : c);  // PDFium GetTitle 과 같은 치환
  }
  if (out.size() > kOutlineTitleMaxBytes) {
    std::size_t cut = kOutlineTitleMaxBytes;
    // UTF-8 이어지는 바이트(10xxxxxx) 앞에서 자르지 않는다
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
    out.resize(cut);
  }
  return out;
}

namespace detail {

namespace {
Error not_found(std::string_view id) {
  return Error{ErrorCode::kInvalidArgument, "unknown outline item: " + std::string(id)};
}
}  // namespace

OutlineOverlay::OutlineOverlay(const view::Outline& base) {
  nodes_.reserve(base.items.size());
  source_titles_.reserve(base.items.size());
  for (std::size_t i = 0; i < base.items.size(); ++i) {
    const auto& item = base.items[i];
    OverlayNode node;
    node.id = "s" + std::to_string(i);
    node.source = static_cast<int>(i);
    node.open = item.open;
    node.parent = item.parent;
    node.children = item.children;
    by_id_.emplace(node.id, static_cast<int>(i));
    nodes_.push_back(std::move(node));
    source_titles_.push_back(item.title);
  }
  roots_ = base.roots;
}

int OutlineOverlay::find(std::string_view id) const {
  const auto it = by_id_.find(std::string(id));
  return it == by_id_.end() ? -1 : it->second;
}

bool OutlineOverlay::attached(int index) const {
  for (int i = index; i >= 0; i = nodes_[static_cast<std::size_t>(i)].parent)
    if (nodes_[static_cast<std::size_t>(i)].detached) return false;
  return index >= 0;
}

int OutlineOverlay::attached_count() const {
  int count = 0;
  for_each([&](int, int) { ++count; });
  return count;
}

OutlinePosition OutlineOverlay::position(int index) const {
  const OverlayNode& n = node(index);
  OutlinePosition pos;
  pos.id = n.id;
  pos.parent_id = n.parent < 0 ? std::string() : node(n.parent).id;
  const auto& list = children_of(n.parent);
  pos.index = static_cast<int>(std::find(list.begin(), list.end(), index) - list.begin());
  return pos;
}

int OutlineOverlay::depth_of(int index) const {
  int depth = -1;
  for (int i = index; i >= 0; i = nodes_[static_cast<std::size_t>(i)].parent) ++depth;
  return depth;
}

int OutlineOverlay::height_of(int index) const {
  int height = 0;
  for (int c : node(index).children) height = std::max(height, 1 + height_of(c));
  return height;
}

bool OutlineOverlay::is_ancestor(int ancestor, int index) const {
  for (int i = index; i >= 0; i = nodes_[static_cast<std::size_t>(i)].parent)
    if (i == ancestor) return true;
  return false;
}

Result<int> OutlineOverlay::attached_node(std::string_view id) const {
  const int index = find(id);
  if (index < 0 || !attached(index)) return std::unexpected(not_found(id));
  return index;
}

Result<int> OutlineOverlay::parent_node(std::string_view parent_id) const {
  if (parent_id.empty()) return -1;
  return attached_node(parent_id);
}

Result<int> OutlineOverlay::add(std::string_view parent_id, int index, std::string id,
                                std::string title, OverlayTarget target) {
  auto parent = parent_node(parent_id);
  if (!parent) return std::unexpected(parent.error());
  if (find(id) >= 0) return make_error(ErrorCode::kInvalidArgument, "duplicate outline id");
  if (*parent >= 0 && depth_of(*parent) + 1 >= view::Outline::kMaxDepth)
    return make_error(ErrorCode::kInvalidArgument, "outline too deep");
  if (attached_count() >= view::Outline::kMaxItems)
    return make_error(ErrorCode::kInvalidArgument, "outline too large");
  OverlayNode node;
  node.id = std::move(id);
  node.title = std::move(title);
  node.target = target;
  node.parent = *parent;
  const int created = static_cast<int>(nodes_.size());
  by_id_.emplace(node.id, created);
  nodes_.push_back(std::move(node));
  auto& list = children_of(*parent);
  const auto at =
      index < 0 || index > static_cast<int>(list.size()) ? list.end() : list.begin() + index;
  list.insert(at, created);
  return created;
}

Result<std::vector<OutlinePosition>> OutlineOverlay::detach(const std::vector<std::string>& ids) {
  std::vector<int> picked;
  for (const auto& id : ids) {
    auto index = attached_node(id);
    if (!index) return std::unexpected(index.error());
    picked.push_back(*index);
  }
  // 조상이 함께 선택된 것은 뺀다
  std::vector<int> tops;
  for (int i : picked) {
    const bool covered = std::any_of(picked.begin(), picked.end(), [&](int other) {
      return other != i && is_ancestor(other, i);
    });
    if (!covered && std::find(tops.begin(), tops.end(), i) == tops.end()) tops.push_back(i);
  }
  // 전위 순서 → 역순으로 뗀다 (앞 형제의 자리가 밀리지 않게)
  std::vector<int> order;
  for_each([&](int i, int) {
    if (std::find(tops.begin(), tops.end(), i) != tops.end()) order.push_back(i);
  });
  std::vector<OutlinePosition> positions;
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    positions.push_back(position(*it));
    auto& list = children_of(node(*it).parent);
    list.erase(std::find(list.begin(), list.end(), *it));
    nodes_[static_cast<std::size_t>(*it)].detached = true;
  }
  return positions;
}

Result<void> OutlineOverlay::reattach(const std::vector<OutlinePosition>& positions) {
  // 먼저 전부 확인한다 (일부만 붙이지 않게)
  for (const auto& pos : positions) {
    const int index = find(pos.id);
    if (index < 0) return std::unexpected(not_found(pos.id));
    if (!node(index).detached)
      return make_error(ErrorCode::kInvalidState, "outline item is attached");
  }
  for (auto it = positions.rbegin(); it != positions.rend(); ++it) {
    const int index = find(it->id);
    auto parent = parent_node(it->parent_id);
    if (!parent) return make_error(ErrorCode::kInvalidState, "outline parent is detached");
    OverlayNode& n = nodes_[static_cast<std::size_t>(index)];
    n.detached = false;
    n.parent = *parent;
    auto& list = children_of(*parent);
    const int at = std::clamp(it->index, 0, static_cast<int>(list.size()));
    list.insert(list.begin() + at, index);
  }
  return {};
}

Result<OutlinePosition> OutlineOverlay::move(std::string_view id, std::string_view parent_id,
                                             int index) {
  auto moving = attached_node(id);
  if (!moving) return std::unexpected(moving.error());
  auto parent = parent_node(parent_id);
  if (!parent) return std::unexpected(parent.error());
  if (*parent >= 0 && is_ancestor(*moving, *parent))
    return make_error(ErrorCode::kInvalidArgument, "cannot move an outline item into itself");
  const int new_depth = *parent < 0 ? 0 : depth_of(*parent) + 1;
  if (new_depth + height_of(*moving) >= view::Outline::kMaxDepth)
    return make_error(ErrorCode::kInvalidArgument, "outline too deep");
  const OutlinePosition before = position(*moving);
  auto& old_list = children_of(node(*moving).parent);
  old_list.erase(std::find(old_list.begin(), old_list.end(), *moving));
  nodes_[static_cast<std::size_t>(*moving)].parent = *parent;
  auto& list = children_of(*parent);
  const int at =
      index < 0 ? static_cast<int>(list.size()) : std::min(index, static_cast<int>(list.size()));
  list.insert(list.begin() + at, *moving);
  return before;
}

Result<void> OutlineOverlay::set_title(std::string_view id, std::string title) {
  auto index = attached_node(id);
  if (!index) return std::unexpected(index.error());
  nodes_[static_cast<std::size_t>(*index)].title = std::move(title);
  return {};
}

Result<void> OutlineOverlay::restore_title(std::string_view id) {
  auto index = attached_node(id);
  if (!index) return std::unexpected(index.error());
  OverlayNode& n = nodes_[static_cast<std::size_t>(*index)];
  if (n.source < 0)
    return make_error(ErrorCode::kInvalidArgument, "new outline item has no original title");
  n.title.reset();
  return {};
}

Result<std::optional<OverlayTarget>> OutlineOverlay::set_target(
    std::string_view id, std::optional<OverlayTarget> target) {
  auto index = attached_node(id);
  if (!index) return std::unexpected(index.error());
  OverlayNode& n = nodes_[static_cast<std::size_t>(*index)];
  if (!target && n.source < 0)
    return make_error(ErrorCode::kInvalidArgument, "new outline item has no original target");
  std::optional<OverlayTarget> previous = n.target;
  n.target = target;
  return previous;
}

}  // namespace detail
}  // namespace onpdf::engine

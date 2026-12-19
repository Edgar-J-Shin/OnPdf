#include "onpdf/edit/image_pages.h"

#include "onpdf/edit/page_ops.h"

#include <algorithm>
#include <string>
#include <utility>
#include <variant>

namespace onpdf::edit {
namespace {

std::pair<int, int> pixel_size(const engine::ImageSource& source) {
  return std::visit([](const auto& s) { return std::pair<int, int>{s.width, s.height}; }, source);
}

}  // namespace

ImagePageLayout image_page_layout(engine::PageSize neighbor, int pixel_width, int pixel_height) {
  ImagePageLayout out{neighbor, {0.0, 0.0, neighbor.width, neighbor.height}};
  if (pixel_width <= 0 || pixel_height <= 0 || !(neighbor.width > 0) || !(neighbor.height > 0))
    return out;
  const bool image_landscape = pixel_width > pixel_height;
  const bool image_portrait = pixel_height > pixel_width;
  const bool page_landscape = neighbor.width > neighbor.height;
  const bool page_portrait = neighbor.height > neighbor.width;
  if ((image_landscape && page_portrait) || (image_portrait && page_landscape))
    std::swap(out.page.width, out.page.height);
  const double scale = std::min(out.page.width / pixel_width, out.page.height / pixel_height);
  const double w = pixel_width * scale;
  const double h = pixel_height * scale;
  out.image = {(out.page.width - w) / 2.0, (out.page.height - h) / 2.0, w, h};
  return out;
}

InsertImagePagesCommand::InsertImagePagesCommand(int at, engine::PageSize neighbor,
                                                 std::vector<engine::ImageSource> images)
    : at_(at),
      neighbor_(neighbor),
      count_(static_cast<int>(images.size())),
      images_(std::move(images)) {}

std::vector<int> InsertImagePagesCommand::block() const {
  std::vector<int> pages(static_cast<std::size_t>(std::max(0, count_)));
  for (int k = 0; k < count_; ++k) pages[static_cast<std::size_t>(k)] = at_ + k;
  return pages;
}

Result<engine::ChangeSet> InsertImagePagesCommand::first_execute(engine::EditableDocument& doc) {
  std::vector<int> inserted;
  const auto rollback = [&] {
    if (!inserted.empty()) (void)doc.delete_pages(inserted);  // 넣은 쪽을 되돌린다
  };
  for (int k = 0; k < count_; ++k) {
    const engine::ImageSource& source = images_[static_cast<std::size_t>(k)];
    const auto [w, h] = pixel_size(source);
    const ImagePageLayout layout = image_page_layout(neighbor_, w, h);
    const int page = at_ + k;
    if (auto blank = doc.insert_blank_pages(page, layout.page, 1); !blank) {
      rollback();
      return make_error(blank.error().code,
                        "image " + std::to_string(k + 1) + ": " + blank.error().message);
    }
    inserted.push_back(page);
    if (auto image = doc.add_image_object(page, engine::ImageSpec{source, layout.image, {}});
        !image) {
      rollback();
      return make_error(image.error().code,
                        "image " + std::to_string(k + 1) + ": " + image.error().message);
    }
  }
  // 쪽에 들어갔으니 소스를 놓는다 — 사진 여러 장이면 수백 MB 다. 다시 실행은 스냅샷으로
  std::vector<engine::ImageSource>{}.swap(images_);
  executed_ = true;
  return structural_change(doc, at_, block());
}

Result<engine::ChangeSet> InsertImagePagesCommand::execute(engine::EditableDocument& doc) {
  if (count_ < 1 || count_ > kMaxImagePages)
    return make_error(ErrorCode::kInvalidArgument, "image pages: count out of range");
  if (at_ < 0 || at_ > doc.page_count())
    return make_error(ErrorCode::kInvalidArgument, "image pages: position out of range");
  if (!executed_) return first_execute(doc);
  if (snapshot_ == 0) return make_error(ErrorCode::kInvalidState, "image pages: nothing to redo");
  std::vector<int> sources(static_cast<std::size_t>(count_));
  for (int k = 0; k < count_; ++k) sources[static_cast<std::size_t>(k)] = k;
  if (auto inserted = doc.insert_from_snapshot(snapshot_, sources, at_); !inserted)
    return std::unexpected(inserted.error());
  discard(doc);  // 쪽이 문서로 돌아왔다
  return structural_change(doc, at_, block());
}

Result<engine::ChangeSet> InsertImagePagesCommand::undo(engine::EditableDocument& doc) {
  if (!executed_) return make_error(ErrorCode::kInvalidState, "undo before execute");
  discard(doc);
  // 지우기 전에 떠 둔다 — 다시 실행이 같은 쪽(쪽 id·내용)을 되살린다
  auto snapshot = doc.copy_pages_to_snapshot(block());
  if (!snapshot) return std::unexpected(snapshot.error());
  snapshot_ = *snapshot;
  if (auto deleted = doc.delete_pages(block()); !deleted) {
    discard(doc);
    return std::unexpected(deleted.error());
  }
  return structural_change(doc, std::max(0, at_ - 1));
}

void InsertImagePagesCommand::discard(engine::EditableDocument& doc) noexcept {
  if (snapshot_ != 0) doc.drop_snapshot(snapshot_);
  snapshot_ = 0;
}

}  // namespace onpdf::edit

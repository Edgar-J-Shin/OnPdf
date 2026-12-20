#pragma once

// 이미지 파일을 새 쪽으로 넣기 (#349): 쪽 크기·배치 계산(순수)과 Command. 디코딩은 앱이 한다
// (edit 는 Qt 를 모른다) — Command 는 픽셀·JPEG 바이트(engine::ImageSource)만 받는다.

#include "onpdf/core/engine/page_object.h"
#include "onpdf/core/geometry.h"
#include "onpdf/edit/command.h"

#include <vector>

namespace onpdf::edit {

inline constexpr int kMaxImagePages = 100;  // 한 번에 넣는 쪽 상한 (빈 쪽 삽입과 같다)

struct ImagePageLayout {
  engine::PageSize page;  // 새 쪽 크기 (쪽 포인트)
  Rect image;             // 이미지 자리 (쪽 포인트, 좌상단 원점)
};

// 쪽 = 이웃 쪽 크기. 이미지 방향(가로·세로)이 쪽과 다르면 쪽의 가로·세로를 바꾼다. 이미지는 비율
// 유지로 쪽에 꽉 맞춰 가운데. 픽셀·쪽 크기가 비정상이면 이웃 쪽 그대로 + 쪽 전체
[[nodiscard]] ImagePageLayout image_page_layout(engine::PageSize neighbor, int pixel_width,
                                                int pixel_height);

// at 자리에 이미지마다 쪽 하나. 첫 실행 = 빈 쪽 + 이미지 객체(덧붙인 스트림), 그 뒤 소스를 놓는다.
// 취소 = 새 쪽을 스냅샷으로 떠 두고 지운다, 다시 실행 = 스냅샷 삽입(쪽 id 유지). 결과는 새 쪽을
// 고른다
class InsertImagePagesCommand final : public Command {
 public:
  InsertImagePagesCommand(int at, engine::PageSize neighbor,
                          std::vector<engine::ImageSource> images);
  [[nodiscard]] std::string_view id() const noexcept override { return "insert_image_pages"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  [[nodiscard]] int at() const noexcept { return at_; }
  [[nodiscard]] int count() const noexcept { return count_; }
  // 첫 실행 전에 소스를 들고 있나 (실행 뒤 false — 메모리를 놓았다)
  [[nodiscard]] bool holds_images() const noexcept { return !images_.empty(); }

 private:
  [[nodiscard]] std::vector<int> block() const;
  Result<engine::ChangeSet> first_execute(engine::EditableDocument& doc);
  int at_;
  engine::PageSize neighbor_;
  int count_;
  std::vector<engine::ImageSource> images_;
  engine::SnapshotId snapshot_ = 0;  // 취소된 상태에서만 보관
  bool executed_ = false;
};

}  // namespace onpdf::edit

#include "file_access_detail.h"
#include "onpdf/core/platform/file_access.h"

#include <system_error>
#include <utility>

namespace onpdf::platform {

ReplacementDir::ReplacementDir(std::filesystem::path dir, bool owned)
    : dir_(std::move(dir)), owned_(owned) {}

ReplacementDir::~ReplacementDir() {
  reset();
}

ReplacementDir::ReplacementDir(ReplacementDir&& other) noexcept
    : dir_(std::move(other.dir_)), owned_(std::exchange(other.owned_, false)) {
  other.dir_.clear();
}

ReplacementDir& ReplacementDir::operator=(ReplacementDir&& other) noexcept {
  if (this != &other) {
    reset();
    dir_ = std::move(other.dir_);
    owned_ = std::exchange(other.owned_, false);
    other.dir_.clear();
  }
  return *this;
}

void ReplacementDir::reset() noexcept {
  if (owned_ && !dir_.empty()) {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);  // 남은 임시 파일까지 (오류는 무시 — 시스템이 치운다)
  }
  owned_ = false;
  dir_.clear();
}

std::filesystem::path detail::same_folder_of(const std::filesystem::path& target) {
  return target.parent_path().empty() ? std::filesystem::path(".") : target.parent_path();
}

}  // namespace onpdf::platform

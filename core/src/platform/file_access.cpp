// macOS 가 아닌 플랫폼의 file_access (#360): 샌드박스가 없으므로 지금까지와 같다
#include "file_access_detail.h"
#include "onpdf/core/platform/file_access.h"

namespace onpdf::platform {

bool is_sandboxed() {
  return false;
}

const std::string& app_group_id() {
  static const std::string empty;
  return empty;
}

Distribution distribution() {
  return Distribution::kDirect;
}

ReplacementDir replacement_dir_for(const std::filesystem::path& target, ReplacementMode) {
  return ReplacementDir(detail::same_folder_of(target), false);
}

Result<std::vector<std::uint8_t>> create_bookmark(const std::filesystem::path&) {
  return make_error(ErrorCode::kUnsupported, "bookmarks are macOS only");
}

ScopedFileAccess::~ScopedFileAccess() = default;
ScopedFileAccess::ScopedFileAccess(ScopedFileAccess&&) noexcept = default;
ScopedFileAccess& ScopedFileAccess::operator=(ScopedFileAccess&&) noexcept = default;
void ScopedFileAccess::reset() noexcept {}

Result<ScopedFileAccess> open_bookmark(std::span<const std::uint8_t>) {
  return make_error(ErrorCode::kUnsupported, "bookmarks are macOS only");
}

}  // namespace onpdf::platform

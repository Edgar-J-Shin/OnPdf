#pragma once

// file_access 구현 파일끼리만 쓰는 내부 함수 (공개 API 아님)

#include <filesystem>
#include <vector>

namespace onpdf::platform::detail {

// 대상의 부모 폴더 (빈 부모면 ".")
[[nodiscard]] std::filesystem::path same_folder_of(const std::filesystem::path& target);

#ifdef __APPLE__
// CoreText 가 아는 글꼴 파일 가운데 /System/Library/Fonts·/Library/Fonts 아래가 아닌 것 (#360 —
// 샌드박스에서는 HOME 이 컨테이너라 ~/Library/Fonts 를 직접 볼 수 없다). file_access_apple.mm
[[nodiscard]] std::vector<std::filesystem::path> user_font_files();
#endif

}  // namespace onpdf::platform::detail

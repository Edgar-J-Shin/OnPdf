#pragma once

// 샌드박스(Mac App Store, #360) 관련 파일 접근. 플랫폼 분기는 core/src/platform/ 에만 있다:
//  - file_access_common.cpp: 모든 플랫폼 공용 (ReplacementDir)
//  - file_access.cpp: macOS 가 아닌 플랫폼 (같은 폴더·북마크 없음)
//  - file_access_apple.mm: macOS (Foundation). ObjC 는 이 .mm 에만 — 헤더는 순수 C++ 다
//
// 샌드박스가 아닌 빌드(DMG·Windows·Linux)에서는 지금까지와 똑같이 동작한다: 임시 폴더는 대상과
// 같은 폴더이고, 북마크는 만들지 않는다.

#include "onpdf/core/error.h"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace onpdf::platform {

// macOS 에서 App Sandbox 안에서 도는지 (환경 변수 APP_SANDBOX_CONTAINER_ID). 그 밖 플랫폼은 거짓
[[nodiscard]] bool is_sandboxed();

// Info.plist 의 OnPdfAppGroup — App Store 빌드만 CI 가 넣는다(공유 메모리 이름 접두). 없으면 빈
// 문자열. 처음 부를 때 한 번 읽는다
[[nodiscard]] const std::string& app_group_id();

enum class Distribution { kDirect, kAppStore };
// Info.plist 의 OnPdfDistribution == "appstore" 면 kAppStore
[[nodiscard]] Distribution distribution();

// 교체용 임시 폴더. owned 면 소멸할 때 통째로 지운다(같은 폴더를 빌린 것이면 지우지 않는다).
// 그 안의 임시 파일(TempFile)이 먼저 소멸해야 한다
class ReplacementDir {
 public:
  ReplacementDir(std::filesystem::path dir, bool owned);
  ~ReplacementDir();
  ReplacementDir(ReplacementDir&& other) noexcept;
  ReplacementDir& operator=(ReplacementDir&& other) noexcept;
  ReplacementDir(const ReplacementDir&) = delete;
  ReplacementDir& operator=(const ReplacementDir&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return dir_; }
  [[nodiscard]] bool owned() const noexcept { return owned_; }

 private:
  void reset() noexcept;
  std::filesystem::path dir_;
  bool owned_ = false;
};

enum class ReplacementMode {
  kAuto,        // 샌드박스면 kSystem, 아니면 kSameFolder (샌드박스 밖 동작 불변)
  kSameFolder,  // 대상의 부모 폴더 (빈 부모면 ".")
  kSystem,      // macOS: NSItemReplacementDirectory (대상과 같은 볼륨). 그 밖 플랫폼은 kSameFolder
};

// 안전 저장(save.cpp)이 임시 파일을 만들 폴더. 실패하면 같은 폴더로 돌아간다
[[nodiscard]] ReplacementDir replacement_dir_for(const std::filesystem::path& target,
                                                 ReplacementMode mode = ReplacementMode::kAuto);

// 보안 범위 북마크 (macOS). 샌드박스면 보안 범위(security scope)로, 아니면 보통 북마크로 만든다.
// macOS 밖은 kUnsupported
[[nodiscard]] Result<std::vector<std::uint8_t>> create_bookmark(const std::filesystem::path& file);

// 북마크를 resolve 한 파일에 대한 접근. 살아 있는 동안 샌드박스 접근 권한이 유지된다(소멸 때
// stopAccessing). 이동 전용
class ScopedFileAccess {
 public:
  ScopedFileAccess() = default;
  ~ScopedFileAccess();
  ScopedFileAccess(ScopedFileAccess&& other) noexcept;
  ScopedFileAccess& operator=(ScopedFileAccess&& other) noexcept;
  ScopedFileAccess(const ScopedFileAccess&) = delete;
  ScopedFileAccess& operator=(const ScopedFileAccess&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
  [[nodiscard]] bool stale() const noexcept { return stale_; }  // 북마크를 다시 만들어야 한다

 private:
  friend Result<ScopedFileAccess> open_bookmark(std::span<const std::uint8_t> bookmark);
  void reset() noexcept;
  std::filesystem::path path_;
  bool stale_ = false;
  bool accessing_ = false;  // startAccessingSecurityScopedResource 가 YES 였다
  void* url_ = nullptr;     // CFBridgingRetain 한 NSURL (macOS 만, 이 객체가 소유)
};

// 파일이 없거나 북마크가 깨졌으면 kFileNotFound, 접근을 시작하지 못하면 kPermissionDenied
[[nodiscard]] Result<ScopedFileAccess> open_bookmark(std::span<const std::uint8_t> bookmark);

}  // namespace onpdf::platform

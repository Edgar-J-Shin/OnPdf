// macOS 의 file_access (#360). ARC 로 컴파일한다(core/CMakeLists.txt). ObjC 는 이 파일에만 있다
#include "file_access_detail.h"
#include "onpdf/core/platform/file_access.h"

#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include <cstdlib>
#include <random>
#include <string>
#include <utility>

namespace onpdf::platform {
namespace {

NSURL* url_of(const std::filesystem::path& path, bool directory) {
  const std::string native = path.native();
  return [NSURL fileURLWithFileSystemRepresentation:native.c_str()
                                        isDirectory:directory ? YES : NO
                                      relativeToURL:nil];
}

std::filesystem::path path_of(NSURL* url) {
  if (url == nil) return {};
  const char* fs = url.fileSystemRepresentation;
  return fs != nullptr ? std::filesystem::path(fs) : std::filesystem::path();
}

std::string info_string(NSString* key) {
  id value = [[NSBundle mainBundle] objectForInfoDictionaryKey:key];
  if (![value isKindOfClass:[NSString class]]) return {};
  const char* utf8 = [(NSString*)value UTF8String];
  return utf8 != nullptr ? std::string(utf8) : std::string();
}

// NSItemReplacementDirectory 를 못 쓸 때: 시스템 임시 폴더 아래 새 폴더 (다른 볼륨일 수 있다 —
// save.cpp 가 새 파일이면 복사 설치로 처리한다)
std::filesystem::path make_temp_folder() {
  std::random_device random;
  char name[40];
  std::snprintf(name, sizeof name, "onpdf-save-%08x%08x", random(), random());
  std::error_code ec;
  const std::filesystem::path base = path_of([NSURL fileURLWithPath:NSTemporaryDirectory()]);
  if (base.empty()) return {};
  const std::filesystem::path dir = base / name;
  if (!std::filesystem::create_directory(dir, ec) || ec) return {};
  return dir;
}

}  // namespace

bool is_sandboxed() {
  static const bool sandboxed = [] {
    const char* id = std::getenv("APP_SANDBOX_CONTAINER_ID");
    return id != nullptr && *id != '\0';
  }();
  return sandboxed;
}

const std::string& app_group_id() {
  static const std::string group = [] {
    @autoreleasepool {
      return info_string(@"OnPdfAppGroup");
    }
  }();
  return group;
}

Distribution distribution() {
  static const Distribution dist = [] {
    @autoreleasepool {
      return info_string(@"OnPdfDistribution") == "appstore" ? Distribution::kAppStore
                                                             : Distribution::kDirect;
    }
  }();
  return dist;
}

ReplacementDir replacement_dir_for(const std::filesystem::path& target, ReplacementMode mode) {
  const std::filesystem::path same = detail::same_folder_of(target);
  if (mode == ReplacementMode::kSameFolder ||
      (mode == ReplacementMode::kAuto && !is_sandboxed())) {
    return ReplacementDir(same, false);
  }
  @autoreleasepool {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(target, ec);
    const bool exists = !ec && std::filesystem::exists(absolute, ec);
    // 아직 없는 대상(다른 이름으로 저장·새 PDF)은 부모 폴더로 볼륨을 고른다
    NSURL* appropriate = exists ? url_of(absolute, false)
                                : url_of(detail::same_folder_of(absolute), true);
    NSError* error = nil;
    NSURL* dir = [[NSFileManager defaultManager] URLForDirectory:NSItemReplacementDirectory
                                                        inDomain:NSUserDomainMask
                                               appropriateForURL:appropriate
                                                          create:YES
                                                           error:&error];
    if (dir != nil) {
      if (auto path = path_of(dir); !path.empty()) return ReplacementDir(std::move(path), true);
    }
    if (auto temp = make_temp_folder(); !temp.empty()) return ReplacementDir(std::move(temp), true);
  }
  return ReplacementDir(same, false);
}

Result<std::vector<std::uint8_t>> create_bookmark(const std::filesystem::path& file) {
  @autoreleasepool {
    NSURLBookmarkCreationOptions options =
        is_sandboxed() ? NSURLBookmarkCreationWithSecurityScope : 0;
    NSError* error = nil;
    NSData* data = [url_of(file, false) bookmarkDataWithOptions:options
                                 includingResourceValuesForKeys:nil
                                                  relativeToURL:nil
                                                          error:&error];
    if (data == nil) {
      return make_error(ErrorCode::kIoError,
                        std::string("cannot create bookmark: ") +
                            (error != nil ? error.localizedDescription.UTF8String : "unknown"));
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data.bytes);
    return std::vector<std::uint8_t>(bytes, bytes + data.length);
  }
}

ScopedFileAccess::~ScopedFileAccess() {
  reset();
}

ScopedFileAccess::ScopedFileAccess(ScopedFileAccess&& other) noexcept
    : path_(std::move(other.path_)),
      stale_(other.stale_),
      accessing_(std::exchange(other.accessing_, false)),
      url_(std::exchange(other.url_, nullptr)) {}

ScopedFileAccess& ScopedFileAccess::operator=(ScopedFileAccess&& other) noexcept {
  if (this != &other) {
    reset();
    path_ = std::move(other.path_);
    stale_ = other.stale_;
    accessing_ = std::exchange(other.accessing_, false);
    url_ = std::exchange(other.url_, nullptr);
  }
  return *this;
}

void ScopedFileAccess::reset() noexcept {
  if (url_ != nullptr) {
    @autoreleasepool {
      NSURL* url = (NSURL*)CFBridgingRelease(url_);
      if (accessing_) [url stopAccessingSecurityScopedResource];
    }
  }
  url_ = nullptr;
  accessing_ = false;
}

Result<ScopedFileAccess> open_bookmark(std::span<const std::uint8_t> bookmark) {
  if (bookmark.empty()) return make_error(ErrorCode::kFileNotFound, "empty bookmark");
  @autoreleasepool {
    NSData* data = [NSData dataWithBytes:bookmark.data() length:bookmark.size()];
    const bool sandboxed = is_sandboxed();
    NSURLBookmarkResolutionOptions options =
        NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutMounting |
        (sandboxed ? NSURLBookmarkResolutionWithSecurityScope : 0);
    BOOL stale = NO;
    NSError* error = nil;
    NSURL* url = [NSURL URLByResolvingBookmarkData:data
                                           options:options
                                     relativeToURL:nil
                               bookmarkDataIsStale:&stale
                                             error:&error];
    if (url == nil) return make_error(ErrorCode::kFileNotFound, "bookmark does not resolve");
    ScopedFileAccess access;
    access.path_ = path_of(url);
    access.stale_ = stale == YES;
    if (sandboxed) {
      if (![url startAccessingSecurityScopedResource])
        return make_error(ErrorCode::kPermissionDenied, "cannot access " + access.path_.string());
      access.accessing_ = true;
    }
    access.url_ = (void*)CFBridgingRetain(url);
    if (![url checkResourceIsReachableAndReturnError:nil])
      return make_error(ErrorCode::kFileNotFound, "file not found: " + access.path_.string());
    return access;  // 실패 경로에서는 access 소멸이 stopAccessing 한다
  }
}

std::vector<std::filesystem::path> detail::user_font_files() {
  std::vector<std::filesystem::path> files;
  @autoreleasepool {
    CFArrayRef urls = CTFontManagerCopyAvailableFontURLs();
    if (urls == nullptr) return files;
    NSArray* array = (NSArray*)CFBridgingRelease(urls);
    for (id item in array) {
      if (![item isKindOfClass:[NSURL class]]) continue;
      std::filesystem::path path = path_of((NSURL*)item);
      const std::string text = path.string();
      if (text.empty() || text.starts_with("/System/Library/Fonts/") ||
          text.starts_with("/Library/Fonts/"))
        continue;  // system_font_dirs 가 이미 폴더로 본다
      files.push_back(std::move(path));
    }
  }
  return files;
}

}  // namespace onpdf::platform

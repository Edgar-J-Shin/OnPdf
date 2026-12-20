// 샌드박스 파일 접근 (#360): 교체용 임시 폴더·새 파일 복사 설치·북마크·공유 메모리 이름·글꼴 파일
#include "onpdf/core/engine/save.h"
#include "onpdf/core/platform/file_access.h"
#include "onpdf/core/platform/fs_sync.h"
#include "onpdf/core/platform/ipc.h"
#include "onpdf/edit/font_catalog.h"

#include "../test_support.h"
#include <fstream>
#include <gtest/gtest.h>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace onpdf {
namespace {

using engine::SafeWriteHooks;
using engine::write_files_safely;
using test::read_bytes;
using test::ScopedTempDir;
using test::testdata;

void write_text(const std::filesystem::path& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
}

std::string read_text(const std::filesystem::path& path) {
  const auto bytes = read_bytes(path);
  return std::string(bytes.begin(), bytes.end());
}

std::size_t entries_in(const std::filesystem::path& dir) {
  std::size_t n = 0;
  for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++n;
  return n;
}

SafeWriteHooks writing(const std::string& text) {
  SafeWriteHooks hooks;
  hooks.write = [text](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    for (const auto& t : temps) write_text(t, text);
    return {};
  };
  return hooks;
}

// 대상 폴더 밖 임시 폴더를 쓰게 한다 (샌드박스의 NSItemReplacementDirectory 흉내 — 같은 볼륨)
struct OutsideTemp {
  ScopedTempDir root;
  int made = 0;
  std::filesystem::path last;
  std::function<platform::ReplacementDir(const std::filesystem::path&)> hook() {
    return [this](const std::filesystem::path&) {
      last = root.path() / ("rep-" + std::to_string(made++));
      std::filesystem::create_directories(last);
      return platform::ReplacementDir(last, true);
    };
  }
};

TEST(SafeWriteLocation, SavesThroughOutsideTempFolder) {
  ScopedTempDir dir;
  OutsideTemp outside;
  const auto target = dir / "doc.pdf";
  write_text(target, "old");
  SafeWriteHooks hooks = writing("new");
  hooks.temp_dir_for = outside.hook();
  std::filesystem::path seen_temp;
  hooks.verify = [&](std::size_t, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    seen_temp = temp;
    return {};
  };
  auto saved = write_files_safely({target}, hooks);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(read_text(target), "new");
  EXPECT_EQ(seen_temp.parent_path(), outside.last) << "임시 파일은 주입한 폴더에";
  EXPECT_EQ(entries_in(dir.path()), 1u) << "대상 폴더에 임시 파일 없음";
  EXPECT_FALSE(std::filesystem::exists(outside.last)) << "임시 폴더는 지워진다";
}

TEST(SafeWriteLocation, FailureKeepsOriginalAndRemovesTempFolder) {
  ScopedTempDir dir;
  OutsideTemp outside;
  const auto target = dir / "doc.pdf";
  write_text(target, "old");
  SafeWriteHooks hooks = writing("new");
  hooks.temp_dir_for = outside.hook();
  hooks.verify = [](std::size_t, const std::filesystem::path&,
                    const std::filesystem::path&) -> Result<void> {
    return make_error(ErrorCode::kSaveVerifyFailed, "bad");
  };
  EXPECT_FALSE(write_files_safely({target}, hooks));
  EXPECT_EQ(read_text(target), "old");
  EXPECT_FALSE(std::filesystem::exists(outside.last));
  EXPECT_EQ(entries_in(outside.root.path()), 0u);
}

TEST(SafeWriteLocation, NewTargetsAndTwoFolders) {
  ScopedTempDir dir;
  OutsideTemp outside;
  const auto a = dir / "a.pdf";
  const auto b = dir / "b.pdf";  // 둘 다 아직 없다 (다른 이름으로 저장·분할 결과)
  SafeWriteHooks hooks = writing("x");
  hooks.temp_dir_for = outside.hook();
  auto saved = write_files_safely({a, b}, hooks);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(read_text(a), "x");
  EXPECT_EQ(read_text(b), "x");
  EXPECT_EQ(outside.made, 2);
  EXPECT_EQ(entries_in(outside.root.path()), 0u);
}

#ifndef _WIN32
TEST(SafeWriteLocation, KeepsPermissions) {
  ScopedTempDir dir;
  OutsideTemp outside;
  const auto target = dir / "private.pdf";
  write_text(target, "old");
  std::filesystem::permissions(target, std::filesystem::perms::owner_read |
                                           std::filesystem::perms::owner_write);
  SafeWriteHooks hooks = writing("new");
  hooks.temp_dir_for = outside.hook();
  ASSERT_TRUE(write_files_safely({target}, hooks));
  const auto perms = std::filesystem::status(target).permissions();
  EXPECT_EQ(perms & std::filesystem::perms::all,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
}
#endif

TEST(FsSync, InstallNewFileCopiesAndRefusesExisting) {
  ScopedTempDir dir;
  const auto from = dir / "from.bin";
  const auto to = dir / "to.bin";
  write_text(from, "payload");
  ASSERT_TRUE(platform::install_new_file(from, to, std::nullopt));
  EXPECT_EQ(read_text(to), "payload");
  EXPECT_FALSE(std::filesystem::exists(from)) << "옮겼으니 원래 파일은 지운다";

  write_text(from, "other");
  auto refused = platform::install_new_file(from, to, std::nullopt);
  EXPECT_FALSE(refused) << "이미 있는 대상은 덮어쓰지 않는다";
  EXPECT_EQ(read_text(to), "payload");
}

TEST(ReplacementDir, SameFolderIsNotOwned) {
  ScopedTempDir dir;
  const auto target = dir / "a.pdf";
  {
    auto same = platform::replacement_dir_for(target, platform::ReplacementMode::kSameFolder);
    EXPECT_EQ(same.path(), dir.path());
    EXPECT_FALSE(same.owned());
    // 테스트 프로세스는 샌드박스가 아니므로 kAuto 도 같은 폴더 (샌드박스 밖 동작 불변)
    auto automatic = platform::replacement_dir_for(target);
    EXPECT_EQ(automatic.path(), dir.path());
    EXPECT_FALSE(automatic.owned());
  }
  EXPECT_TRUE(std::filesystem::exists(dir.path())) << "빌린 폴더는 지우지 않는다";
  EXPECT_FALSE(platform::is_sandboxed());
}

#ifdef __APPLE__
dev_t device_of(const std::filesystem::path& path) {
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0 ? st.st_dev : 0;
}

TEST(ReplacementDir, SystemFolderIsOnTheSameVolume) {
  ScopedTempDir dir;
  for (const bool exists : {true, false}) {
    const auto target = dir / (exists ? "a.pdf" : "new.pdf");
    if (exists) write_text(target, "x");
    std::filesystem::path made;
    {
      auto rep = platform::replacement_dir_for(target, platform::ReplacementMode::kSystem);
      made = rep.path();
      EXPECT_TRUE(rep.owned());
      EXPECT_TRUE(std::filesystem::is_directory(made));
      EXPECT_NE(made, dir.path());
      EXPECT_EQ(device_of(made), device_of(dir.path())) << "rename 이 원자적이려면 같은 볼륨";
    }
    EXPECT_FALSE(std::filesystem::exists(made)) << "소멸하면 지운다";
  }
}

TEST(Bookmark, ResolvesFollowsMovesAndReportsMissing) {
  ScopedTempDir dir;
  const auto file = dir / "책갈피.pdf";
  write_text(file, "x");
  auto bookmark = platform::create_bookmark(file);
  ASSERT_TRUE(bookmark) << bookmark.error().message;
  {
    auto access = platform::open_bookmark(*bookmark);
    ASSERT_TRUE(access) << access.error().message;
    EXPECT_EQ(std::filesystem::canonical(access->path()), std::filesystem::canonical(file));
  }
  const auto moved = dir / "moved.pdf";
  std::filesystem::rename(file, moved);
  {
    auto access = platform::open_bookmark(*bookmark);
    ASSERT_TRUE(access) << access.error().message;
    EXPECT_EQ(std::filesystem::canonical(access->path()), std::filesystem::canonical(moved));
  }
  std::filesystem::remove(moved);
  auto missing = platform::open_bookmark(*bookmark);
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, ErrorCode::kFileNotFound);
  EXPECT_FALSE(platform::open_bookmark({}));
}
#else
TEST(Bookmark, UnsupportedOutsideMac) {
  ScopedTempDir dir;
  auto bookmark = platform::create_bookmark(dir / "a.pdf");
  ASSERT_FALSE(bookmark);
  EXPECT_EQ(bookmark.error().code, ErrorCode::kUnsupported);
}
#endif

TEST(SharedMemoryName, GroupPrefixFitsTheLimit) {
  EXPECT_EQ(platform::detail::shm_name("", 123, 4), "onpdf-r-123-4");
  const std::string grouped = platform::detail::shm_name("ABCDE12345.op", 99999, 1'000'000'000);
  EXPECT_TRUE(grouped.starts_with("ABCDE12345.op/r"));
  EXPECT_LE(grouped.size(), platform::SharedMemory::kMaxShmName);
  EXPECT_EQ(platform::app_group_id(), "") << "테스트 실행 파일에는 Info.plist 그룹이 없다";
#ifdef __APPLE__
  auto too_long = platform::SharedMemory::create(std::string(40, 'x'), 4096);
  ASSERT_FALSE(too_long);
  EXPECT_EQ(too_long.error().code, ErrorCode::kInvalidArgument);
#endif
}

TEST(FontCatalogFiles, SingleFileEntriesAreNotScannedTwice) {
  const auto fonts = testdata("fonts");
  std::vector<platform::FontDir> dirs{{fonts, false}};
  for (const auto& e : std::filesystem::directory_iterator(fonts))
    dirs.push_back({e.path(), false, true});
  dirs.push_back({fonts / "missing.ttf", false, true});
  const auto catalog = edit::FontCatalog::scan(dirs, 0);
  EXPECT_EQ(catalog.entries().size(), 5u) << "폴더와 낱 파일로 같은 글꼴이 겹치지 않는다";
  const auto only_file = edit::FontCatalog::scan({{fonts / "NotoSansKR-subset.ttc", false, true}}, 0);
  EXPECT_EQ(only_file.entries().size(), 2u) << "ttc 2면";
}

}  // namespace
}  // namespace onpdf

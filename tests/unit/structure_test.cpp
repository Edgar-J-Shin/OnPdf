// 병합·분할 결과 보안 (#195): 평문 / 원본 암호화 복사 / 새 보안, 결과 암호로 검증, 제한 우회 거절
#include "onpdf/core/engine/structure.h"

#include "../test_support.h"
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::engine {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

DocumentSecurity protect(std::string user, std::string owner, bool copy = true) {
  DocumentSecurity s;
  s.user_password = std::move(user);
  s.owner_password = std::move(owner);
  s.permissions.copy = copy;
  return s;
}

std::vector<std::filesystem::path> pieces(const ScopedTempDir& dir, int n) {
  std::vector<std::filesystem::path> out;
  for (int i = 1; i <= n; ++i) out.push_back(dir / ("piece-" + std::to_string(i) + ".pdf").c_str());
  return out;
}

const std::vector<PageRange> kTwoPieces{{1, 1}, {2, 2}};

TEST(StructureSecurity, SplitPlainDocumentStaysPlain) {
  ScopedTempDir dir;
  const auto outs = pieces(dir, 2);
  auto saved = split_file_safely({testdata("simple.pdf"), ""}, kTwoPieces, outs);
  ASSERT_TRUE(saved) << saved.error().message;
  auto access = QpdfTools::password_access(outs[0]);
  ASSERT_TRUE(access);
  EXPECT_FALSE(access->encrypted);
}

// 원본 보안 복사: 조각은 원본의 열기·권한 암호 그대로 (열기 암호로 연 원본에서도 된다)
TEST(StructureSecurity, SplitCopyKeepsOriginalSecurity) {
  ScopedTempDir dir;
  const auto outs = pieces(dir, 2);
  const StructureInput in{testdata("encrypted-aes256.pdf"), "user"};
  auto saved = split_file_safely(in, kTwoPieces, outs, OutputSecurity::copy(in.path, in.password));
  ASSERT_TRUE(saved) << saved.error().message;
  for (const auto& out : outs) {
    EXPECT_FALSE(QpdfTools::page_count(out)) << "암호 없이 열리면 안 된다";
    EXPECT_TRUE(QpdfTools::page_count(out, "user"));
    auto owner = QpdfTools::password_access(out, "owner");
    ASSERT_TRUE(owner);
    EXPECT_TRUE(owner->encrypted);
    EXPECT_TRUE(owner->owner) << "원래 권한 암호도 그대로";
  }
}

// 열기 암호로 연 암호 원본을 평문·새 보안으로 나누면 제한 우회 — 거절, 파일 없음
TEST(StructureSecurity, SplitWithoutOwnerCannotRemoveSecurity) {
  ScopedTempDir dir;
  const auto outs = pieces(dir, 2);
  const StructureInput in{testdata("encrypted-aes256.pdf"), "user"};
  for (const OutputSecurity& security :
       {OutputSecurity::plain(), OutputSecurity::set(protect("a", "b"))}) {
    auto saved = split_file_safely(in, kTwoPieces, outs, security);
    ASSERT_FALSE(saved);
    EXPECT_EQ(saved.error().code, ErrorCode::kSecurityError);
    EXPECT_FALSE(std::filesystem::exists(outs[0]));
  }
  // 권한 암호로 열면 풀 수 있다
  auto plain = split_file_safely({in.path, "owner"}, kTwoPieces, outs);
  ASSERT_TRUE(plain) << plain.error().message;
  EXPECT_FALSE(QpdfTools::password_access(outs[0])->encrypted);
}

// 새 보안: 한글 열기 암호 + 권한 암호 + 복사 금지 — 결과마다 같은 보안
TEST(StructureSecurity, SplitSetNewSecurity) {
  ScopedTempDir dir;
  const auto outs = pieces(dir, 2);
  auto saved = split_file_safely({testdata("simple.pdf"), ""}, kTwoPieces, outs,
                                 OutputSecurity::set(protect("한글암호", "own", false)));
  ASSERT_TRUE(saved) << saved.error().message;
  for (const auto& out : outs) {
    EXPECT_FALSE(QpdfTools::page_count(out));
    auto pages = QpdfTools::page_count(out, "한글암호");
    ASSERT_TRUE(pages);
    EXPECT_EQ(*pages, 1);
    auto copy = QpdfTools::allows_extraction(out, "한글암호");
    ASSERT_TRUE(copy);
    EXPECT_FALSE(*copy) << "복사 금지";
    EXPECT_FALSE(QpdfTools::password_access(out, "한글암호")->owner);
    EXPECT_TRUE(QpdfTools::password_access(out, "own")->owner);
  }
}

TEST(StructureSecurity, MergeCopiesFirstFileSecurity) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  const std::vector<StructureInput> inputs{{testdata("encrypted-aes256.pdf"), "user"},
                                           {testdata("simple.pdf"), ""}};
  auto saved =
      merge_files_safely(inputs, out, OutputSecurity::copy(inputs[0].path, inputs[0].password));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_FALSE(QpdfTools::page_count(out));
  auto pages = QpdfTools::page_count(out, "user");
  ASSERT_TRUE(pages);
  EXPECT_EQ(*pages, 4);
  // 첫 파일이 평문이면 "첫 파일과 같게" 도 평문
  const auto plain = dir / "plain.pdf";
  ASSERT_TRUE(merge_files_safely({{testdata("simple.pdf"), ""}, {testdata("bookmarks.pdf"), ""}},
                                 plain, OutputSecurity::copy(testdata("simple.pdf"), "")));
  EXPECT_FALSE(QpdfTools::password_access(plain)->encrypted);
}

TEST(StructureSecurity, MergeSetNewSecurity) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto saved = merge_files_safely({{testdata("simple.pdf"), ""}, {testdata("bookmarks.pdf"), ""}},
                                  out, OutputSecurity::set(protect("u-pw", "o-pw")));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_FALSE(QpdfTools::page_count(out));
  auto pages = QpdfTools::page_count(out, "u-pw");
  ASSERT_TRUE(pages);
  EXPECT_EQ(*pages, 12);
  EXPECT_TRUE(QpdfTools::password_access(out, "o-pw")->owner);
}

// 병합도 같은 규칙: 열기 암호로 연 암호 입력의 보안을 풀거나 바꾸는 결과는 거절. 첫 파일 + 첫
// 파일과 같게면 된다
TEST(StructureSecurity, MergeWithoutOwnerCannotRemoveSecurity) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  const StructureInput locked{testdata("encrypted-aes256.pdf"), "user"};
  const StructureInput plain{testdata("simple.pdf"), ""};
  for (const OutputSecurity& security :
       {OutputSecurity::plain(), OutputSecurity::set(protect("a", "b")),
        OutputSecurity::copy(plain.path, "")}) {  // 둘째 입력의 보안은 결과에 남지 않는다
    auto saved = merge_files_safely({plain, locked}, out, security);
    ASSERT_FALSE(saved);
    EXPECT_EQ(saved.error().code, ErrorCode::kSecurityError);
    EXPECT_FALSE(std::filesystem::exists(out));
  }
  ASSERT_TRUE(merge_files_safely({locked, plain}, out, OutputSecurity::copy(locked.path, "user")))
      << "첫 파일과 같게는 된다";
  ASSERT_TRUE(merge_files_safely({plain, {locked.path, "owner"}}, out))
      << "권한 암호로 열면 평문으로 합칠 수 있다";
}

TEST(StructureSecurity, InvalidNewSecurityIsRejectedBeforeWriting) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto saved = merge_files_safely({{testdata("simple.pdf"), ""}}, out,
                                  OutputSecurity::set(protect("same", "same")));
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(out));
}

// ---------------------------------------------------------------- 복구 저장 (#281)

// 손상 입력 → 경고와 함께 성공, 사본은 경고까지 깨끗, 원본 불변
TEST(StructureRepair, RepairProducesCleanCopyWithWarnings) {
  ScopedTempDir dir;
  for (const char* name : {"bad-xref.pdf", "garbage-header.pdf"}) {
    const auto out = dir.path() / ("fixed-" + std::string(name));
    std::vector<std::string> warnings;
    auto saved = repair_file_safely({testdata(name), ""}, out, {}, {}, &warnings);
    ASSERT_TRUE(saved) << name << ": " << saved.error().message;
    EXPECT_FALSE(warnings.empty()) << name << ": 복구 경고를 모은다";
    auto check = QpdfTools::check(out);
    ASSERT_TRUE(check) << check.error().message;
    EXPECT_TRUE(check->warnings.empty()) << name << ": 사본은 경고까지 깨끗";
    EXPECT_EQ(*QpdfTools::page_count(out), 2);
    auto original = QpdfTools::check(testdata(name));
    ASSERT_TRUE(original);
    EXPECT_FALSE(original->warnings.empty()) << name << ": 원본은 그대로";
  }
}

TEST(StructureRepair, RepairRejectsUnreadable) {
  ScopedTempDir dir;
  const auto out = dir / "fixed.pdf";
  auto saved = repair_file_safely({testdata("truncated.pdf"), ""}, out);
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kInvalidFormat);
  EXPECT_FALSE(std::filesystem::exists(out));
}

// 원본 보안 복사(kCopy = 입력 자신): 열기 암호로 연 입력에서도 되고, 사본은 같은 암호·권한 암호
TEST(StructureRepair, RepairCopyKeepsEncryption) {
  ScopedTempDir dir;
  const auto out = dir / "fixed.pdf";
  const StructureInput in{testdata("encrypted-aes256.pdf"), "user"};
  auto saved = repair_file_safely(in, out, OutputSecurity::copy(in.path, in.password));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_FALSE(QpdfTools::page_count(out)) << "암호 없이 열리면 안 된다";
  EXPECT_EQ(*QpdfTools::page_count(out, "user"), 2);
  auto owner = QpdfTools::password_access(out, "owner");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->encrypted);
  EXPECT_TRUE(owner->owner) << "원래 권한 암호도 그대로";
}

TEST(StructureRepair, RepairSetsNewSecurityAndPlain) {
  ScopedTempDir dir;
  // 새 보안
  const auto locked = dir / "locked.pdf";
  auto set = repair_file_safely({testdata("simple.pdf"), ""}, locked,
                                OutputSecurity::set(protect("u-pw", "o-pw")));
  ASSERT_TRUE(set) << set.error().message;
  EXPECT_FALSE(QpdfTools::page_count(locked));
  EXPECT_EQ(*QpdfTools::page_count(locked, "u-pw"), 2);
  EXPECT_TRUE(QpdfTools::password_access(locked, "o-pw")->owner);
  // 권한 암호로 연 암호 입력 → 평문
  const auto plain = dir / "plain.pdf";
  auto unlocked = repair_file_safely({testdata("encrypted-aes256.pdf"), "owner"}, plain);
  ASSERT_TRUE(unlocked) << unlocked.error().message;
  EXPECT_FALSE(QpdfTools::password_access(plain)->encrypted);
}

// 열기 암호로 연 암호 입력을 평문·새 보안으로 바꾸면 제한 우회 — 거절 (#185 규칙)
TEST(StructureRepair, RepairRejectsSecurityChangeWithoutOwner) {
  ScopedTempDir dir;
  const auto out = dir / "fixed.pdf";
  const StructureInput in{testdata("encrypted-aes256.pdf"), "user"};
  for (const OutputSecurity& security :
       {OutputSecurity::plain(), OutputSecurity::set(protect("a", "b"))}) {
    auto saved = repair_file_safely(in, out, security);
    ASSERT_FALSE(saved);
    EXPECT_EQ(saved.error().code, ErrorCode::kSecurityError);
    EXPECT_FALSE(std::filesystem::exists(out));
  }
}

// kCopy 는 입력 자신의 보안 복사만 — 다른 파일을 주면 거절. 출력 = 입력(제자리 복구)도 거절
TEST(StructureRepair, RepairRejectsCopyFromOtherFileAndSameOutput) {
  ScopedTempDir dir;
  const auto out = dir / "fixed.pdf";
  auto other = repair_file_safely({testdata("bad-xref.pdf"), ""}, out,
                                  OutputSecurity::copy(testdata("simple.pdf"), ""));
  ASSERT_FALSE(other);
  EXPECT_EQ(other.error().code, ErrorCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(out));
  auto same = repair_file_safely({testdata("bad-xref.pdf"), ""}, testdata("bad-xref.pdf"));
  ASSERT_FALSE(same);
  EXPECT_EQ(same.error().code, ErrorCode::kInvalidArgument);
}

// 쪽 추출 (#313): 떨어진 범위도 한 파일로, 고른 쪽 수만큼
TEST(StructureSecurity, ExtractPagesWritesOneFileWithSelectedPages) {
  ScopedTempDir dir;
  const auto out = dir / "pages.pdf";
  auto saved = extract_pages_safely({testdata("bookmarks.pdf"), ""}, {{1, 2}, {5, 5}}, out);
  ASSERT_TRUE(saved) << saved.error().message;
  auto pages = QpdfTools::page_count(out);
  ASSERT_TRUE(pages);
  EXPECT_EQ(*pages, 3);
  EXPECT_FALSE(extract_pages_safely({testdata("bookmarks.pdf"), ""}, {}, dir / "none.pdf"));
  EXPECT_FALSE(std::filesystem::exists(dir / "none.pdf"));
}

}  // namespace
}  // namespace onpdf::engine

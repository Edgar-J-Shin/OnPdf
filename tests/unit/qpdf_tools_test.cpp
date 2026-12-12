// QpdfTools: 병합(주 입력 목차 보존)·추출·검사·쪽 수·권한 — write_files_safely 와 함께 (#37)
#include "onpdf/core/engine/qpdf_tools.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/add_text_command.h"

#include "../test_support.h"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

namespace onpdf::engine {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

std::size_t files_in(const std::filesystem::path& dir) {
  std::size_t n = 0;
  for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++n;
  return n;
}

// 병합 결과를 임시→검증→교체로 쓰는 호출자 쪽 조립 (앱·CLI 가 쓰는 것과 같은 모양)
Result<std::vector<SaveResult>> merge_safely(const std::vector<StructureInput>& inputs,
                                             const std::filesystem::path& out, int expected_pages) {
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    auto r = QpdfTools::merge(inputs, temps.front());
    if (!r) return std::unexpected(r.error());
    return {};
  };
  hooks.verify = [&](std::size_t, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    if (auto c = QpdfTools::check(temp); !c) return std::unexpected(c.error());
    auto n = QpdfTools::page_count(temp);
    if (!n) return std::unexpected(n.error());
    if (*n != expected_pages)
      return make_error(ErrorCode::kSaveVerifyFailed, "page count mismatch");
    return {};
  };
  return write_files_safely({out}, hooks);
}

TEST(QpdfTools, PageCountAndPermissions) {
  EXPECT_EQ(*QpdfTools::page_count(testdata("bookmarks.pdf")), 10);
  EXPECT_EQ(*QpdfTools::page_count(testdata("encrypted-aes256.pdf"), "user"), 2);
  auto locked = QpdfTools::page_count(testdata("encrypted-aes256.pdf"));
  ASSERT_FALSE(locked);
  EXPECT_EQ(locked.error().code, ErrorCode::kPasswordRequired);
  auto missing = QpdfTools::page_count(testdata("nope.pdf"));
  ASSERT_FALSE(missing);
  EXPECT_EQ(missing.error().code, ErrorCode::kFileNotFound);
  EXPECT_TRUE(*QpdfTools::allows_extraction(testdata("simple.pdf")));
  EXPECT_FALSE(*QpdfTools::allows_extraction(testdata("perm-no-extract.pdf")));
  EXPECT_TRUE(*QpdfTools::allows_extraction(testdata("perm-no-assemble.pdf")));
}

TEST(QpdfTools, CheckReportsWarningsAndErrors) {
  auto ok = QpdfTools::check(testdata("simple.pdf"));
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_TRUE(ok->warnings.empty());
  auto damaged = QpdfTools::check(testdata("bad-xref.pdf"));  // 복구 가능: 경고와 함께 성공
  ASSERT_TRUE(damaged) << damaged.error().message;
  EXPECT_FALSE(damaged->warnings.empty());
  auto broken = QpdfTools::check(testdata("truncated.pdf"));
  EXPECT_FALSE(broken);
  auto encrypted = QpdfTools::check(testdata("encrypted-aes256.pdf"), "user");
  EXPECT_TRUE(encrypted) << encrypted.error().message;
}

// 주 입력(첫 파일)의 목차가 보존되고 한글·암호 입력이 섞여도 쪽이 순서대로 이어진다
TEST(QpdfTools, MergeKeepsPrimaryOutlineAndPages) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  const std::vector<StructureInput> inputs{{testdata("bookmarks.pdf"), ""},
                                           {testdata("encrypted-aes256.pdf"), "user"},
                                           {testdata("korean-embedded.pdf"), ""}};
  auto saved = merge_safely(inputs, out, 13);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(files_in(dir.path()), 1u) << "임시 파일이 남지 않는다";
  auto doc = PdfiumDocument::open(out);
  ASSERT_TRUE(doc);
  EXPECT_EQ(doc->page_count(), 13);
  auto outline = doc->load_outline();
  ASSERT_TRUE(outline);
  EXPECT_EQ(outline->size(), 15) << "첫 문서의 목차가 유지된다";
  auto korean = doc->load_text(12);
  ASSERT_TRUE(korean);
  bool non_ascii = false;
  for (char ch : korean->all_text())
    non_ascii = non_ascii || static_cast<unsigned char>(ch) >= 0x80;
  EXPECT_TRUE(non_ascii);
  EXPECT_EQ(doc->signature_count(), 0);
}

// 서명 판정 (#165): 빈 서명 칸은 서명이 아니고, /Kids 아래 서명·/Perms /UR3 는 서명이다
// 소유자(권한) 암호 판정 (#185): PDFium 이 구별하지 못하는 "소유자로 열었나" 를 qpdf 로
TEST(QpdfTools, OwnerPasswordMatches) {
  const auto aes = onpdf::test::read_bytes(testdata("encrypted-aes256.pdf"));
  auto owner = QpdfTools::owner_password_matches(aes, "owner");
  ASSERT_TRUE(owner) << owner.error().message;
  EXPECT_TRUE(*owner);
  auto user = QpdfTools::owner_password_matches(aes, "user");
  ASSERT_TRUE(user);
  EXPECT_FALSE(*user);
  auto wrong = QpdfTools::owner_password_matches(aes, "nope");
  ASSERT_FALSE(wrong);
  EXPECT_EQ(wrong.error().code, ErrorCode::kPasswordRequired);
  auto restricted = QpdfTools::owner_password_matches(
      onpdf::test::read_bytes(testdata("encrypted-owner-only.pdf")), "");
  ASSERT_TRUE(restricted);
  EXPECT_FALSE(*restricted) << "권한 암호만 있는 문서를 암호 없이";
  // 열 때의 한 파싱(scan_document)도 같은 값을 준다
  auto scan = QpdfTools::scan_document(aes, "owner");
  ASSERT_TRUE(scan);
  ASSERT_TRUE(scan->owner_password_matched.has_value());
  EXPECT_TRUE(*scan->owner_password_matched);
}

TEST(QpdfTools, ScanSignaturesCountsOnlySignedFields) {
  struct Case {
    const char* file;
    int signed_fields;
    int empty_fields;
    bool usage_rights;
    int preserved;
  };
  for (const Case c :
       {Case{"signed-dummy.pdf", 1, 0, false, 1}, Case{"form-fields.pdf", 0, 1, false, 0},
        Case{"signature-nested.pdf", 1, 1, false, 1}, Case{"signature-ur3.pdf", 0, 0, true, 1},
        Case{"simple.pdf", 0, 0, false, 0}}) {
    auto scan = QpdfTools::scan_signatures(onpdf::test::read_bytes(testdata(c.file)));
    ASSERT_TRUE(scan) << c.file << ": " << scan.error().message;
    EXPECT_EQ(scan->signed_fields, c.signed_fields) << c.file;
    EXPECT_EQ(scan->empty_fields, c.empty_fields) << c.file;
    EXPECT_EQ(scan->usage_rights, c.usage_rights) << c.file;
    EXPECT_FALSE(scan->doc_mdp) << c.file;
    EXPECT_EQ(scan->preserved(), c.preserved) << c.file;
  }
  EXPECT_FALSE(QpdfTools::scan_signatures({'n', 'o', 't', ' ', 'p', 'd', 'f'}));
  auto encrypted = onpdf::test::read_bytes(testdata("encrypted-aes256.pdf"));
  auto locked = QpdfTools::scan_signatures(encrypted);
  ASSERT_FALSE(locked);
  EXPECT_EQ(locked.error().code, ErrorCode::kPasswordRequired);
  EXPECT_TRUE(QpdfTools::scan_signatures(encrypted, "user"));
}

// PdfiumDocument::signature_count 는 qpdf 판정과 PDFium 의 값 있는 서명 수 중 큰 값 (#165)
TEST(QpdfTools, DocumentSignatureCountIgnoresEmptyFields) {
  for (const auto& [file, expected] :
       {std::pair{"signed-dummy.pdf", 1}, std::pair{"form-fields.pdf", 0},
        std::pair{"signature-nested.pdf", 1}, std::pair{"signature-ur3.pdf", 1}}) {
    auto doc = PdfiumDocument::open(testdata(file));
    ASSERT_TRUE(doc) << file;
    EXPECT_EQ(doc->signature_count(), expected) << file;
  }
  // 열기 순서(서명 → 렌더 위험)면 한 파싱으로 렌더 위험 캐시도 채운다
  auto bomb = PdfiumDocument::open(testdata("pattern-bomb.pdf"));
  ASSERT_TRUE(bomb);
  EXPECT_EQ(bomb->signature_count(), 0);
  EXPECT_FALSE(bomb->render_hazards().empty());
  auto both = QpdfTools::scan_document(onpdf::test::read_bytes(testdata("signature-nested.pdf")));
  ASSERT_TRUE(both);
  ASSERT_TRUE(both->hazards && both->signatures);
  EXPECT_TRUE(both->hazards->empty());
  EXPECT_EQ(both->signatures->preserved(), 1);
}

TEST(QpdfTools, MergeRejectsBadInputsWithoutOutput) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto wrong_pw = merge_safely(
      {{testdata("simple.pdf"), ""}, {testdata("encrypted-aes256.pdf"), "wrong"}}, out, 4);
  ASSERT_FALSE(wrong_pw);
  EXPECT_EQ(wrong_pw.error().code, ErrorCode::kPasswordRequired);
  EXPECT_NE(wrong_pw.error().message.find("encrypted-aes256.pdf"), std::string::npos);
  auto forbidden =
      merge_safely({{testdata("simple.pdf"), ""}, {testdata("perm-no-extract.pdf"), ""}}, out, 4);
  ASSERT_FALSE(forbidden);
  EXPECT_EQ(forbidden.error().code, ErrorCode::kPermissionDenied);
  auto broken =
      merge_safely({{testdata("simple.pdf"), ""}, {testdata("truncated.pdf"), ""}}, out, 2);
  EXPECT_FALSE(broken);
  EXPECT_FALSE(QpdfTools::merge({}, out));
  EXPECT_EQ(files_in(dir.path()), 0u) << "실패하면 결과 파일도 임시 파일도 없다";
  // 입력 = 출력
  const auto copy = dir / "a.pdf";
  std::filesystem::copy_file(testdata("simple.pdf"), copy);
  auto same = QpdfTools::merge({{copy, ""}}, copy);
  ASSERT_FALSE(same);
  EXPECT_EQ(same.error().code, ErrorCode::kInvalidArgument);
}

// 암호 문서가 주 입력(첫 파일)이어도 결과는 평문이라 암호 없이 검증·열기가 된다 (리뷰 C1)
TEST(QpdfTools, EncryptedPrimaryInputYieldsPlainOutput) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto saved = merge_safely(
      {{testdata("encrypted-aes256.pdf"), "user"}, {testdata("simple.pdf"), ""}}, out, 4);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(*QpdfTools::page_count(out), 4);  // 암호 없이
  auto doc = PdfiumDocument::open(out);
  ASSERT_TRUE(doc) << "결과는 평문이어야 한다";
  EXPECT_EQ(doc->page_count(), 4);
  // 암호 문서에서 쪽 추출도 평문으로
  const auto piece = dir / "piece.pdf";
  ASSERT_TRUE(QpdfTools::extract({testdata("encrypted-aes256.pdf"), "user"}, {2, 2}, piece));
  EXPECT_EQ(*QpdfTools::page_count(piece), 1);
  EXPECT_TRUE(QpdfTools::check(piece));
}

// 파일 경로에 "password" 가 들어간 손상 파일은 암호 오류가 아니다 (리뷰 W1)
TEST(QpdfTools, DamagedFileNamedPasswordIsNotAPasswordError) {
  ScopedTempDir dir;
  const auto odd = dir / "my-passwords.pdf";
  std::filesystem::copy_file(testdata("truncated.pdf"), odd);
  auto count = QpdfTools::page_count(odd);
  ASSERT_FALSE(count);
  EXPECT_EQ(count.error().code, ErrorCode::kInvalidFormat);
  auto checked = QpdfTools::check(odd);
  ASSERT_FALSE(checked);
  EXPECT_EQ(checked.error().code, ErrorCode::kJobFailed);
  EXPECT_EQ(checked.error().message.rfind("qpdfjob json: ", 0), std::string::npos)
      << "접두가 정리된다: " << checked.error().message;
  // 진짜 암호 오류는 여전히 구분된다
  auto locked = QpdfTools::check(testdata("encrypted-aes256.pdf"));
  ASSERT_FALSE(locked);
  EXPECT_EQ(locked.error().code, ErrorCode::kPasswordRequired);
}

// 손상됐지만 복구되는 입력은 경고와 함께 병합된다
TEST(QpdfTools, MergeRecoversDamagedInputWithWarnings) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto report =
      QpdfTools::merge({{testdata("bad-xref.pdf"), ""}, {testdata("simple.pdf"), ""}}, out);
  ASSERT_TRUE(report) << report.error().message;
  EXPECT_FALSE(report->warnings.empty());
  EXPECT_EQ(*QpdfTools::page_count(out), 4);
}

// 분할: 범위마다 추출해 전부-또는-없음으로 쓴다
// 이모지·공백·한글 경로의 병합·분할 (#173, QA G-5): 입력·출력·분할 이름 패턴 모두
TEST(QpdfTools, EmojiPathsMergeAndSplit) {
  ScopedTempDir dir;
  const auto folder = dir.path() / path_from_utf8("병합 🧩 폴더");
  std::filesystem::create_directories(folder);
  const auto a = folder / path_from_utf8("첫째 😀.pdf");
  const auto b = folder / path_from_utf8("둘째 🎉.pdf");
  std::filesystem::copy_file(testdata("bookmarks.pdf"), a);
  std::filesystem::copy_file(testdata("simple.pdf"), b);
  const auto merged = folder / path_from_utf8("합본 📚.pdf");
  auto saved = merge_safely({{a, ""}, {b, ""}}, merged, 12);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(*QpdfTools::page_count(merged), 12);
  const StructureInput in{merged, ""};
  const auto ranges = ranges_every(5, 12);
  std::vector<std::filesystem::path> outs;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    outs.push_back(folder /
                   path_from_utf8(output_name("조각 %d 🧩.pdf", static_cast<int>(i) + 1,
                                              static_cast<int>(ranges.size()), ranges[i], 12)));
  }
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    for (std::size_t i = 0; i < temps.size(); ++i) {
      if (auto r = QpdfTools::extract(in, ranges[i], temps[i]); !r)
        return std::unexpected(r.error());
    }
    return {};
  };
  hooks.verify = [&](std::size_t i, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    auto n = QpdfTools::page_count(temp);
    if (!n) return std::unexpected(n.error());
    if (*n != ranges[i].last - ranges[i].first + 1)
      return make_error(ErrorCode::kSaveVerifyFailed, "pages");
    return {};
  };
  ASSERT_TRUE(write_files_safely(outs, hooks));
  for (std::size_t i = 0; i < outs.size(); ++i) {
    ASSERT_TRUE(std::filesystem::exists(outs[i])) << path_to_utf8(outs[i]);
    EXPECT_EQ(*QpdfTools::page_count(outs[i]), ranges[i].last - ranges[i].first + 1);
  }
  EXPECT_EQ(files_in(folder), 3u + outs.size()) << "입력 2 + 합본 + 조각, 임시 파일 없음";
}

TEST(QpdfTools, ExtractRangesAllOrNothing) {
  ScopedTempDir dir;
  const StructureInput in{testdata("bookmarks.pdf"), ""};
  const auto ranges = ranges_every(3, 10);
  std::vector<std::filesystem::path> outs;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    outs.push_back(dir.path() /
                   path_from_utf8(output_name("bookmarks-%d.pdf", static_cast<int>(i) + 1,
                                              static_cast<int>(ranges.size()), ranges[i], 10)));
  }
  SafeWriteHooks hooks;
  hooks.write = [&](const std::vector<std::filesystem::path>& temps) -> Result<void> {
    for (std::size_t i = 0; i < temps.size(); ++i) {
      if (auto r = QpdfTools::extract(in, ranges[i], temps[i]); !r)
        return std::unexpected(r.error());
    }
    return {};
  };
  int verified = 0;
  hooks.verify = [&](std::size_t i, const std::filesystem::path&,
                     const std::filesystem::path& temp) -> Result<void> {
    auto n = QpdfTools::page_count(temp);
    if (!n) return std::unexpected(n.error());
    if (*n != ranges[i].last - ranges[i].first + 1)
      return make_error(ErrorCode::kSaveVerifyFailed, "pages");
    ++verified;
    return {};
  };
  auto saved = write_files_safely(outs, hooks);
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(verified, 4);
  EXPECT_EQ(files_in(dir.path()), 4u);
  EXPECT_TRUE(std::filesystem::exists(dir / "bookmarks-1.pdf"));
  auto last = PdfiumDocument::open(dir / "bookmarks-4.pdf");
  ASSERT_TRUE(last);
  EXPECT_EQ(last->page_count(), 1);
  EXPECT_NE(last->load_text(0)->all_text().find("page 10 of 10"), std::string::npos);

  // 두 번째 조각 검증을 실패시키면 아무 파일도 바뀌지 않는다 (기존 4개는 그대로)
  ScopedTempDir dir2;
  std::vector<std::filesystem::path> outs2{dir2 / "a.pdf", dir2 / "b.pdf"};
  SafeWriteHooks failing;
  failing.write = hooks.write;
  failing.verify = [&](std::size_t, const std::filesystem::path& target,
                       const std::filesystem::path&) -> Result<void> {
    if (target.filename() == "b.pdf") return make_error(ErrorCode::kSaveVerifyFailed, "injected");
    return {};
  };
  auto r2 = write_files_safely(outs2, failing);
  ASSERT_FALSE(r2);
  EXPECT_EQ(r2.error().code, ErrorCode::kSaveVerifyFailed);
  EXPECT_EQ(files_in(dir2.path()), 0u) << "실패하면 결과 0개, 임시 0개";
}

// 재작성 (#61): 미참조 객체 폐기, 암호 유지, 손상 복구 경고는 성공, 오류는 실패
TEST(QpdfTools, RewriteDropsUnreferencedAndKeepsEncryption) {
  ScopedTempDir dir;
  {
    // 평문: 텍스트 추가 → 제거 → PDFium 저장본에는 폰트가 남고, 재작성본에는 없다
    auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    ASSERT_TRUE(face);
    auto doc = PdfiumDocument::open(testdata("simple.pdf"));
    ASSERT_TRUE(doc);
    edit::TextBoxSpec spec;
    spec.page = 0;
    spec.origin = {72, 100};
    spec.utf8 = "한글 텍스트";
    spec.face = *face;
    edit::AddTextCommand add(spec);
    ASSERT_TRUE(add.execute(*doc));
    ASSERT_TRUE(add.undo(*doc));
    const auto bloated = dir / "bloated.pdf";
    ASSERT_TRUE(doc->save_to(bloated, false));
    const auto original_size = std::filesystem::file_size(testdata("simple.pdf"));
    EXPECT_GT(std::filesystem::file_size(bloated), original_size + 2000)
        << "PDFium 저장은 미참조 폰트를 남긴다";
    const auto slim = dir / "slim.pdf";
    auto r = QpdfTools::rewrite(bloated, slim);
    ASSERT_TRUE(r) << r.error().message;
    EXPECT_TRUE(r->warnings.empty());
    EXPECT_LT(std::filesystem::file_size(slim), original_size + 2000);
    auto check = QpdfTools::check(slim);
    ASSERT_TRUE(check);
    EXPECT_TRUE(check->warnings.empty());
    ASSERT_TRUE(PdfiumDocument::open(slim));
    EXPECT_FALSE(QpdfTools::rewrite(bloated, bloated)) << "같은 파일은 거절";
  }
  {
    // 암호: 결과도 같은 암호 문서, 권한 동일
    const auto out = dir / "enc.pdf";
    auto r = QpdfTools::rewrite(testdata("encrypted-aes256.pdf"), out, "user");
    ASSERT_TRUE(r) << r.error().message;
    auto no_password = PdfiumDocument::open(out);
    ASSERT_FALSE(no_password);
    EXPECT_EQ(no_password.error().code, ErrorCode::kPasswordRequired);
    auto with = PdfiumDocument::open(out, "user");
    ASSERT_TRUE(with) << with.error().message;
    auto before = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "user");
    ASSERT_TRUE(before);
    EXPECT_EQ(with->edit_permissions().assemble, before->edit_permissions().assemble);
    EXPECT_EQ(with->edit_permissions().annotate, before->edit_permissions().annotate);
    auto wrong = QpdfTools::rewrite(testdata("encrypted-aes256.pdf"), dir / "wrong.pdf", "nope");
    ASSERT_FALSE(wrong);
    EXPECT_EQ(wrong.error().code, ErrorCode::kPasswordRequired);
  }
  {
    auto recovered = QpdfTools::rewrite(testdata("bad-xref.pdf"), dir / "recovered.pdf");
    ASSERT_TRUE(recovered) << recovered.error().message;
    EXPECT_FALSE(recovered->warnings.empty()) << "복구 경고와 함께 성공";
    auto broken = QpdfTools::rewrite(testdata("truncated.pdf"), dir / "broken.pdf");
    ASSERT_FALSE(broken);
    EXPECT_EQ(broken.error().code, ErrorCode::kJobFailed);
  }
}

// 복구 저장 (#281): 열 때 scan_document 한 파싱이 qpdf 건강 상태를 함께 돌려준다
TEST(QpdfTools, ScanDocumentReportsHealth) {
  auto clean = QpdfTools::scan_document(onpdf::test::read_bytes(testdata("simple.pdf")), "");
  ASSERT_TRUE(clean) << clean.error().message;
  EXPECT_EQ(clean->qpdf_health, QpdfHealth::kOk);
  EXPECT_TRUE(clean->qpdf_warnings.empty());
  auto damaged = QpdfTools::scan_document(onpdf::test::read_bytes(testdata("bad-xref.pdf")), "");
  ASSERT_TRUE(damaged) << damaged.error().message;
  EXPECT_EQ(damaged->qpdf_health, QpdfHealth::kWarned);
  EXPECT_FALSE(damaged->qpdf_warnings.empty());
  auto garbage =
      QpdfTools::scan_document(onpdf::test::read_bytes(testdata("garbage-header.pdf")), "");
  ASSERT_TRUE(garbage) << garbage.error().message;
  EXPECT_EQ(garbage->qpdf_health, QpdfHealth::kWarned);
  // 복구로도 못 여는 입력은 스캔 자체가 실패한다 — 호출자(PdfiumDocument)가 kUnreadable 로 캐시
  EXPECT_FALSE(QpdfTools::scan_document(onpdf::test::read_bytes(testdata("truncated.pdf")), ""));
}

// 복구 저장 (#281): repair 모드는 다른 옵션이 없어도 객체 모델 경로로 가 경고를 모으고, 복구
// 사본은 경고까지 깨끗하다. 열기 실패(kInvalidFormat)와 처리 실패(kJobFailed)를 구별한다
TEST(QpdfTools, RewriteRepairModeProducesCleanCopy) {
  ScopedTempDir dir;
  {
    RewriteOptions options;
    options.repair = true;
    const auto out = dir / "repaired.pdf";
    auto r = QpdfTools::rewrite(testdata("bad-xref.pdf"), out, "", options);
    ASSERT_TRUE(r) << r.error().message;
    EXPECT_FALSE(r->warnings.empty()) << "복구 경고를 모은다";
    auto check = QpdfTools::check(out);
    ASSERT_TRUE(check) << check.error().message;
    EXPECT_TRUE(check->warnings.empty()) << "복구 사본은 경고까지 깨끗";
    EXPECT_EQ(*QpdfTools::page_count(out), 2);
  }
  {
    RewriteOptions options;
    options.repair = true;
    auto broken = QpdfTools::rewrite(testdata("truncated.pdf"), dir / "broken.pdf", "", options);
    ASSERT_FALSE(broken);
    EXPECT_EQ(broken.error().code, ErrorCode::kInvalidFormat) << "열기 실패는 kInvalidFormat";
  }
  {
    // security 미지정 = 입력의 암호화 유지. 비ASCII 암호도 객체 모델 경로의 #264 재시도로 열린다
    RewriteOptions options;
    options.repair = true;
    const auto out = dir / "latin.pdf";
    auto r = QpdfTools::rewrite(testdata("encrypted-rc4-latin.pdf"), out, "hôtel", options);
    ASSERT_TRUE(r) << r.error().message;
    auto locked = QpdfTools::page_count(out);
    ASSERT_FALSE(locked);
    EXPECT_EQ(locked.error().code, ErrorCode::kPasswordRequired);
    EXPECT_TRUE(QpdfTools::page_count(out, "hôtel")) << "결과도 같은 암호로 열린다";
  }
}

// 리댁션 수술 (#207): dry-run 은 바이트를 바꾸지 않고 수·거절 사유만, 글리프 수가 코드 수와 다르면
// 거절
TEST(QpdfTools, RedactContentDryRunAndRefusals) {
  auto doc = PdfiumDocument::open(testdata("redact-quote.pdf"));
  ASSERT_TRUE(doc);
  auto bytes = doc->save_to_memory();
  ASSERT_TRUE(bytes);
  // 쪽 직속 표시 연산자 10개. 순번 1 = "[(Kern) -500 (ing A) 250 (rray)] TJ" (13 코드) 의 글리프
  // 4~8("ing A")을 지운다
  RedactionSurgery surgery;
  surgery.page_index = 0;
  surgery.text_counts[-1] = 10;
  surgery.image_counts[-1] = 0;
  ShowOpRedaction red;
  red.ordinal = 1;
  red.glyph_count = 13;
  red.runs.push_back({4, 5, -2000.0});
  surgery.show_ops[-1].push_back(red);
  auto dry = QpdfTools::redact_content(*bytes, "", {surgery}, true);
  ASSERT_TRUE(dry) << dry.error().message;
  EXPECT_TRUE(dry->refusal.empty()) << dry->refusal;
  EXPECT_EQ(dry->glyphs_removed, 5);
  EXPECT_EQ(dry->images_removed, 0);
  EXPECT_TRUE(dry->bytes.empty()) << "dry-run 은 바이트를 만들지 않는다";
  auto wet = QpdfTools::redact_content(*bytes, "", {surgery}, false);
  ASSERT_TRUE(wet) << wet.error().message;
  EXPECT_TRUE(wet->refusal.empty());
  EXPECT_EQ(wet->glyphs_removed, 5);
  EXPECT_FALSE(wet->bytes.empty());
  {
    ScopedTempDir dir;
    const auto out = dir / "wet.pdf";
    std::ofstream(out, std::ios::binary)
        .write(reinterpret_cast<const char*>(wet->bytes.data()),
               static_cast<std::streamsize>(wet->bytes.size()));
    auto reopened = PdfiumDocument::open(out);
    ASSERT_TRUE(reopened);
    auto text = reopened->load_text(0);
    ASSERT_TRUE(text);
    EXPECT_EQ(text->all_text().find("ing A"), std::string::npos) << text->all_text();
    EXPECT_NE(text->all_text().find("Kern"), std::string::npos);
    EXPECT_NE(text->all_text().find("rray"), std::string::npos);
  }
  // 글리프 수 불일치 → glyph-mismatch
  ShowOpRedaction bad = red;
  bad.glyph_count = 12;
  RedactionSurgery bad_surgery = surgery;
  bad_surgery.show_ops[-1] = {bad};
  auto mismatch = QpdfTools::redact_content(*bytes, "", {bad_surgery}, true);
  ASSERT_TRUE(mismatch);
  EXPECT_EQ(mismatch->refusal, "glyph-mismatch");
  EXPECT_EQ(mismatch->refused_page, 0);
  EXPECT_EQ(mismatch->refused_ordinal, 1);
  // 텍스트 객체 수 불일치 → content-mismatch
  RedactionSurgery wrong_count = surgery;
  wrong_count.text_counts[-1] = 9;
  auto content = QpdfTools::redact_content(*bytes, "", {wrong_count}, true);
  ASSERT_TRUE(content);
  EXPECT_EQ(content->refusal, "content-mismatch");
  // 같은 BT 에서 Td 없이 이어지는 Tj 의 끝 구간을 tail_adjust 없이 지우면 displacement
  ShowOpRedaction tail;
  tail.ordinal = 5;  // "(abc) Tj" — 3 코드, 같은 BT 의 "(def) Tj" 가 뒤따른다
  tail.glyph_count = 3;
  tail.runs.push_back({2, 1, 0.0});
  RedactionSurgery tail_surgery;
  tail_surgery.page_index = 0;
  tail_surgery.text_counts[-1] = 10;
  tail_surgery.image_counts[-1] = 0;
  tail_surgery.show_ops[-1].push_back(tail);
  auto displaced = QpdfTools::redact_content(*bytes, "", {tail_surgery}, true);
  ASSERT_TRUE(displaced);
  EXPECT_EQ(displaced->refusal, "displacement");
  tail.tail_adjust = -1000.0;
  tail_surgery.show_ops[-1] = {tail};
  auto adjusted = QpdfTools::redact_content(*bytes, "", {tail_surgery}, true);
  ASSERT_TRUE(adjusted);
  EXPECT_TRUE(adjusted->refusal.empty()) << adjusted->refusal;
}

// 이미지 제거 (#207): Do·인라인 이미지 순번으로 지우고, 이 쪽만 쓰는 /XObject 항목은 떨어뜨리며,
// 다른 쪽도 쓰는 이미지는 남기고 shared_images 로 센다
TEST(QpdfTools, RedactContentRemovesImages) {
  auto doc = PdfiumDocument::open(testdata("redact-image.pdf"));
  ASSERT_TRUE(doc);
  auto bytes = doc->save_to_memory();
  ASSERT_TRUE(bytes);
  RedactionSurgery surgery;
  surgery.page_index = 0;
  surgery.text_counts[-1] = 1;
  surgery.image_counts[-1] = 3;  // Im1, Im2, 인라인
  surgery.text_counts[0] = 1;    // Form 안
  surgery.image_counts[0] = 1;
  surgery.image_ordinals[-1] = {0, 1, 2};
  surgery.image_ordinals[0] = {0};
  auto result = QpdfTools::redact_content(*bytes, "", {surgery}, false);
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->refusal.empty()) << result->refusal;
  EXPECT_EQ(result->images_removed, 4);
  EXPECT_EQ(result->shared_images, 1) << "Im1 은 2쪽도 쓴다";
  const std::string out(result->bytes.begin(), result->bytes.end());
  EXPECT_EQ(out.find("/Im2"), std::string::npos);
  EXPECT_EQ(out.find("/Im3"), std::string::npos);
  EXPECT_EQ(out.find("/DeviceRGB"), std::string::npos) << "Im2 스트림이 떨어진다";
  EXPECT_NE(out.find("/Im1"), std::string::npos);
  // 이미지 수 불일치 → image-mismatch
  surgery.image_counts[-1] = 2;
  auto mismatch = QpdfTools::redact_content(*bytes, "", {surgery}, true);
  ASSERT_TRUE(mismatch);
  EXPECT_EQ(mismatch->refusal, "image-mismatch");
}

}  // namespace
}  // namespace onpdf::engine

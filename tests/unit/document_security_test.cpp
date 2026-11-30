// 문서 암호·권한 (#181): 저장 출력에 AES-256(R6) 보안을 걸기·바꾸기·풀기, 검증, 거절 규칙
#include "onpdf/core/engine/document_security.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/add_text_command.h"

#include "../test_support.h"
#include <filesystem>
#include <gtest/gtest.h>

namespace onpdf::engine {
namespace {

using onpdf::test::read_bytes;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

Bitmap render_first(const PdfiumDocument& doc) {
  RenderOptions o;
  o.scale = 1.0f;
  auto bmp = doc.render_page(0, o);
  EXPECT_TRUE(bmp);
  return bmp ? std::move(*bmp) : Bitmap{};
}

DocumentSecurity protect(std::string user, std::string owner, SecurityPermissions perms = {}) {
  DocumentSecurity s;
  s.user_password = std::move(user);
  s.owner_password = std::move(owner);
  s.permissions = perms;
  return s;
}

Result<SaveResult> save_with(const PdfiumDocument& doc, const std::filesystem::path& target,
                             std::optional<DocumentSecurity> security) {
  SaveOptions options;
  options.security = std::move(security);
  return save_document_safely(doc, target, options);
}

TEST(DocumentSecurity, PermissionBitsRoundTrip) {
  SecurityPermissions all;
  EXPECT_TRUE(all.all());
  EXPECT_EQ(all.bits(), 0xFFFFFFFCU) << "모두 허용 = /P -4";
  EXPECT_EQ(SecurityPermissions::from_bits(all.bits()), all);
  SecurityPermissions some;
  some.print = PrintPermission::kLowResolution;
  some.copy = false;
  some.assemble = false;
  EXPECT_FALSE(some.all());
  const std::uint32_t p = some.bits();
  EXPECT_NE(p & (1U << 2), 0U) << "인쇄(비트 3)";
  EXPECT_EQ(p & (1U << 11), 0U) << "고품질(비트 12) 없음";
  EXPECT_EQ(p & (1U << 4), 0U) << "복사(비트 5) 없음";
  EXPECT_NE(p & (1U << 9), 0U) << "접근성(비트 10) 항상";
  EXPECT_EQ(SecurityPermissions::from_bits(p), some);
  SecurityPermissions none;
  none.print = PrintPermission::kNone;
  EXPECT_EQ(SecurityPermissions::from_bits(none.bits()).print, PrintPermission::kNone);
}

TEST(DocumentSecurity, ProblemRules) {
  EXPECT_FALSE(security_problem(DocumentSecurity{})) << "평문";
  EXPECT_FALSE(security_problem(protect("u", "")));
  EXPECT_FALSE(security_problem(protect("u", "o")));
  SecurityPermissions restricted;
  restricted.copy = false;
  EXPECT_TRUE(security_problem(protect("u", "", restricted))) << "제한 + 권한 암호 없음";
  EXPECT_FALSE(security_problem(protect("", "o", restricted)));
  EXPECT_TRUE(security_problem(protect("same", "same"))) << "두 암호가 같음";
  EXPECT_TRUE(security_problem(protect(std::string(128, 'a'), "o"))) << "127 바이트 초과";
  EXPECT_EQ(protect("u", "").effective_owner(), "u") << "빈 권한 암호는 열기 암호로";
}

TEST(DocumentSecurity, InfoOfPlainAndEncrypted) {
  auto plain = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(plain);
  const SecurityInfo p = plain->security_info();
  EXPECT_FALSE(p.encrypted);
  EXPECT_TRUE(p.owner_access);
  EXPECT_FALSE(p.requires_open_password);
  auto user = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "user");
  ASSERT_TRUE(user);
  const SecurityInfo u = user->security_info();
  EXPECT_TRUE(u.encrypted);
  EXPECT_EQ(u.revision, 6);
  EXPECT_TRUE(u.requires_open_password);
  auto owner = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "owner");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->security_info().owner_access);
  EXPECT_EQ(owner->security_info().user_permissions, u.user_permissions)
      << "소유자로 열어도 문서의 사용자 권한";
  auto restricted = PdfiumDocument::open(testdata("encrypted-owner-only.pdf"));
  ASSERT_TRUE(restricted);
  const SecurityInfo r = restricted->security_info();
  EXPECT_TRUE(r.encrypted);
  EXPECT_FALSE(r.requires_open_password);
  EXPECT_FALSE(r.owner_access) << "P=-3904 를 암호 없이(사용자로) 열었다";
}

// 1. 평문 → 열기 암호 + 권한 암호 + 인쇄 저품질·복사 금지
TEST(DocumentSecurity, ProtectsPlainDocument) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const Bitmap before = render_first(*doc);
  SecurityPermissions perms;
  perms.print = PrintPermission::kLowResolution;
  perms.copy = false;
  const auto target = dir / "protected.pdf";
  auto saved = save_with(*doc, target, protect("open-pw", "owner-pw", perms));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->security_changed);
  auto none = PdfiumDocument::open(target);
  ASSERT_FALSE(none);
  EXPECT_EQ(none.error().code, ErrorCode::kPasswordRequired);
  auto user = PdfiumDocument::open(target, "open-pw");
  ASSERT_TRUE(user);
  const SecurityInfo info = user->security_info();
  EXPECT_EQ(info.revision, 6);
  EXPECT_FALSE(info.owner_access);
  EXPECT_EQ(info.user_permissions, perms);
  EXPECT_FALSE(user->edit_permissions().extract);
  EXPECT_TRUE(user->edit_permissions().modify_contents);
  EXPECT_EQ(render_first(*user).pixels, before.pixels) << "내용 그대로";
  auto owner = PdfiumDocument::open(target, "owner-pw");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->security_info().owner_access);
  EXPECT_TRUE(QpdfTools::check(target, "owner-pw"));
}

// 2. 권한 암호만 + 편집 금지: 누구나 열지만 편집 불가
TEST(DocumentSecurity, PermissionsOnly) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  SecurityPermissions perms;
  perms.modify = false;
  perms.annotate = false;
  const auto target = dir / "restricted.pdf";
  ASSERT_TRUE(save_with(*doc, target, protect("", "owner-pw", perms)));
  auto anyone = PdfiumDocument::open(target);
  ASSERT_TRUE(anyone) << "열기 암호 없음";
  EXPECT_FALSE(anyone->security_info().requires_open_password);
  EXPECT_FALSE(anyone->edit_permissions().modify_contents);
  EXPECT_FALSE(anyone->edit_permissions().annotate);
  auto owner = PdfiumDocument::open(target, "owner-pw");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->edit_permissions().modify_contents);
}

// 3·4. 암호 문서의 암호 풀기·바꾸기 (소유자로 열어야 한다)
TEST(DocumentSecurity, RemovesAndChangesPasswords) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "owner");
  ASSERT_TRUE(doc);
  const Bitmap before = render_first(*doc);
  const auto plain = dir / "plain.pdf";
  auto removed = save_with(*doc, plain, DocumentSecurity{});
  ASSERT_TRUE(removed) << removed.error().message;
  auto reopened = PdfiumDocument::open(plain);
  ASSERT_TRUE(reopened) << "암호 없이 열린다";
  EXPECT_FALSE(reopened->security_info().encrypted);
  EXPECT_EQ(render_first(*reopened).pixels, before.pixels);

  const auto changed = dir / "changed.pdf";
  ASSERT_TRUE(save_with(*doc, changed, protect("new-user", "new-owner")));
  EXPECT_FALSE(PdfiumDocument::open(changed, "user")) << "옛 암호";
  EXPECT_FALSE(PdfiumDocument::open(changed, "owner")) << "옛 권한 암호";
  EXPECT_TRUE(PdfiumDocument::open(changed, "new-user"));
  EXPECT_TRUE(PdfiumDocument::open(changed, "new-owner"));
  // 보안을 지정하지 않으면 원래 암호화를 그대로 둔다 (기존 동작)
  const auto kept = dir / "kept.pdf";
  ASSERT_TRUE(save_with(*doc, kept, std::nullopt));
  EXPECT_TRUE(PdfiumDocument::open(kept, "user"));
}

// 5. 한글·이모지 암호 (R6 = UTF-8)
TEST(DocumentSecurity, UnicodePasswords) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const auto target = dir / "unicode.pdf";
  SecurityPermissions perms;
  perms.copy = false;
  ASSERT_TRUE(save_with(*doc, target, protect("한글암호😀", "권한암호", perms)));
  EXPECT_FALSE(PdfiumDocument::open(target, ""));
  EXPECT_FALSE(PdfiumDocument::open(target, "한글암호"));
  auto user = PdfiumDocument::open(target, "한글암호😀");
  ASSERT_TRUE(user);
  EXPECT_FALSE(user->security_info().owner_access);
  auto owner = PdfiumDocument::open(target, "권한암호");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->security_info().owner_access);
}

// 6. 열기 암호만(권한 암호 비움): 빈 암호가 소유자 암호가 되면 안 된다
// #185: 권한 암호가 따로 있으면 권한을 전부 허용했어도 열기 암호로는 보안을 바꿀 수 없다 (PDFium 은
// 이때 소유자와 같은 권한 비트를 준다)
TEST(DocumentSecurity, AllPermissionsWithSeparateOwnerNeedsOwnerPassword) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const auto target = dir / "all-allowed.pdf";
  ASSERT_TRUE(save_with(*doc, target, protect("u-pw", "o-pw")));  // 권한 전부 허용
  auto user = PdfiumDocument::open(target, "u-pw");
  ASSERT_TRUE(user);
  EXPECT_TRUE(user->edit_permissions().modify_contents) << "편집은 허용(권한 전부)";
  EXPECT_FALSE(user->security_info().owner_access) << "그래도 소유자는 아니다";
  auto refused = save_with(*user, dir / "x.pdf", DocumentSecurity{});
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kPermissionDenied);
  auto owner = PdfiumDocument::open(target, "o-pw");
  ASSERT_TRUE(owner);
  EXPECT_TRUE(owner->security_info().owner_access);
  ASSERT_TRUE(save_with(*owner, dir / "plain.pdf", DocumentSecurity{}));
  EXPECT_FALSE(PdfiumDocument::open(dir / "plain.pdf")->security_info().encrypted);
  // 한글 암호도 qpdf·PDFium 이 같게 판정한다
  const auto korean = dir / "korean.pdf";
  ASSERT_TRUE(save_with(*owner, korean, protect("열기", "권한")));
  EXPECT_FALSE(PdfiumDocument::open(korean, "열기")->security_info().owner_access);
  EXPECT_TRUE(PdfiumDocument::open(korean, "권한")->security_info().owner_access);
}

TEST(DocumentSecurity, EmptyOwnerPasswordDoesNotOpenTheDocument) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  const auto target = dir / "user-only.pdf";
  ASSERT_TRUE(save_with(*doc, target, protect("only-user", "")));
  auto none = PdfiumDocument::open(target, "");
  ASSERT_FALSE(none) << "빈 암호로 (소유자로) 열리면 안 된다";
  EXPECT_EQ(none.error().code, ErrorCode::kPasswordRequired);
  auto user = PdfiumDocument::open(target, "only-user");
  ASSERT_TRUE(user);
  EXPECT_TRUE(user->security_info().owner_access) << "제한 없음 = 열기 암호가 곧 권한 암호";
}

// 7. 서명 문서(증분 저장)는 보안을 바꿀 수 없다
TEST(DocumentSecurity, IncrementalSaveRefusesSecurity) {
  ScopedTempDir dir;
  const auto target = dir / "signed.pdf";
  std::filesystem::copy_file(testdata("signed-dummy.pdf"), target);
  const auto original = read_bytes(target);
  auto doc = PdfiumDocument::open(target);
  ASSERT_TRUE(doc);
  SaveOptions options;
  options.incremental = true;
  options.security = protect("u", "o");
  auto saved = save_document_safely(*doc, target, options);
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(read_bytes(target), original);
}

// 8. 소유자 권한 없이 연 제한 문서는 보안을 바꿀 수 없다 (제한 우회 금지)
TEST(DocumentSecurity, RestrictedDocumentNeedsOwnerPassword) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("encrypted-owner-only.pdf"));
  ASSERT_TRUE(doc);
  const auto target = dir / "out.pdf";
  auto saved = save_with(*doc, target, DocumentSecurity{});
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kPermissionDenied);
  EXPECT_FALSE(std::filesystem::exists(target));
  auto owner = PdfiumDocument::open(testdata("encrypted-owner-only.pdf"), "owner");
  ASSERT_TRUE(owner);
  ASSERT_TRUE(save_with(*owner, target, DocumentSecurity{})) << "권한 암호로 열면 풀 수 있다";
  EXPECT_FALSE(PdfiumDocument::open(target)->security_info().encrypted);
}

// 9. 편집(텍스트 상자)과 보안을 한 번의 저장에
TEST(DocumentSecurity, EditsAndSecurityInOneSave) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto command = [&](const char* utf8, double y) {
    edit::TextBoxSpec spec;  // 테스트 글꼴 서브셋에 있는 글자만 (fetch_font.py TEXT)
    spec.page = 0;
    spec.origin = {72, y};
    spec.utf8 = utf8;
    spec.face = *face;
    return edit::AddTextCommand(spec);
  };
  auto undone = command("첫 줄", 100);  // 취소한 서브셋 글꼴 → 미참조 정리도 같은 재작성에
  ASSERT_TRUE(undone.execute(*doc));
  ASSERT_TRUE(undone.undo(*doc));
  auto add = command("둘째 줄 텍스트", 140);
  ASSERT_TRUE(add.execute(*doc));
  const auto target = dir / "edited.pdf";
  auto saved = save_with(*doc, target, protect("u-pw", "o-pw"));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->security_changed);
  auto reopened = PdfiumDocument::open(target, "u-pw");
  ASSERT_TRUE(reopened);
  auto objects = reopened->text_objects(0);
  ASSERT_TRUE(objects);
  ASSERT_EQ(objects->size(), 1u);
  EXPECT_EQ((*objects)[0].id, add.object_ids()[0]);
  EXPECT_NE(reopened->load_text(0)->all_text().find("둘째 줄 텍스트"), std::string::npos);
  EXPECT_TRUE(saved->fonts_cleaned) << "미참조 정리와 보안이 한 번의 재작성에";
}

// 10. 재작성 실패: 보안이 있으면 저장 실패(원본 불변), 없으면 지금처럼 PDFium 산출물로 성공
TEST(DocumentSecurity, RewriteFailureFailsTheSave) {
  ScopedTempDir dir;
  const auto target = dir / "simple.pdf";
  std::filesystem::copy_file(testdata("simple.pdf"), target);
  const auto original = read_bytes(target);
  auto doc = PdfiumDocument::open(target);
  ASSERT_TRUE(doc);
  SaveOptions options;
  options.security = protect("u", "o");
  options.rewrite_for_testing = [](const std::filesystem::path&, const std::filesystem::path&,
                                   std::string_view, const RewriteOptions&) -> Result<void> {
    return make_error(ErrorCode::kJobFailed, "injected");
  };
  auto saved = save_document_safely(*doc, target, options);
  ASSERT_FALSE(saved);
  EXPECT_EQ(read_bytes(target), original) << "원본 불변";
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir.path()),
                          std::filesystem::directory_iterator{}),
            1)
      << "임시 파일이 남지 않는다";
  options.security.reset();
  EXPECT_TRUE(save_document_safely(*doc, target, options)) << "보안 없는 재작성 실패는 최선 노력";
}

// 규칙 위반은 쓰기 전에 거절
TEST(DocumentSecurity, InvalidSecurityIsRejected) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto saved = save_with(*doc, dir / "x.pdf", protect("same", "same"));
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kInvalidArgument);
  EXPECT_FALSE(std::filesystem::exists(dir / "x.pdf"));
}

}  // namespace
}  // namespace onpdf::engine

// 답글 아이콘 숨기기 (#417): Acrobat 은 /IRT 주석을 쪽에 그리지 않지만 PDFium 은 플래그만 보므로
// Reader 가 붙인 24×24 아이콘 AP 가 그려진다. RenderOptions::hide_replies 가 답글(Text ∧ /IRT ∧
// /RT ≠ Group)을 Hidden 으로 — 워커 문서는 렌더 동안만(저장본 /F 불변), 렌더 전용 문서(렌더 자식)는
// 영구로. 픽스처 annotation-reply-icons.pdf: 답글·검토 상태 아이콘은 보라(0.6 0.28 0.89), 그대로
// 보여야 하는 최상위 메모·/RT /Group 멤버는 주황(1 0.5 0), 각 20×20 px
#include "onpdf/core/engine/pdfium_document.h"

#include "../test_support.h"
#include <gtest/gtest.h>
#include <string>

namespace onpdf::engine {
namespace {

using onpdf::test::count_pixels_near;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

constexpr int kPurpleIconPixels = 20 * 20;      // Reader 답글 + 검토 상태 — 같은 자리에 겹친다
constexpr int kOrangeIconPixels = 2 * 20 * 20;  // 최상위 메모 + 묶음 멤버 (따로 놓임)

int purple(const Bitmap& b) {
  return count_pixels_near(b, 153, 71, 227);
}
int orange(const Bitmap& b) {
  return count_pixels_near(b, 255, 128, 0);
}

Result<Bitmap> render(const PdfiumDocument& doc, bool hide_replies, bool printing = false) {
  RenderOptions options;
  options.hide_replies = hide_replies;
  options.printing = printing;
  return doc.render_page(0, options);
}

// 주석의 /F. 없으면 -1
int flags_of(const PdfiumDocument& doc, const std::string& id) {
  auto list = doc.annotations(0);
  if (!list) return -1;
  for (const auto& a : *list)
    if (a.id == id) return a.flags;
  return -1;
}

AnnotationSpec reply_to(std::string parent) {
  AnnotationSpec spec;
  spec.kind = AnnotationKind::kText;
  spec.in_reply_to = std::move(parent);
  spec.contents = "OnPdf 답글";
  spec.author = "나";
  spec.flags = kReplyFlags;
  return spec;
}

TEST(ReplyHiding, FixtureDrawsReaderIconsByDefault) {
  auto doc = PdfiumDocument::open(testdata("annotation-reply-icons.pdf"));
  ASSERT_TRUE(doc);
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo *reply = nullptr, *state = nullptr, *member = nullptr, *note = nullptr;
  for (const auto& a : *list) {
    if (a.id == "reader-reply") reply = &a;
    if (a.id == "reader-state") state = &a;
    if (a.id == "group-member") member = &a;
    if (a.id == "note") note = &a;
  }
  ASSERT_TRUE(reply && state && member && note);
  EXPECT_EQ(reply->in_reply_to, "hl");
  EXPECT_EQ(reply->reply_type, ReplyType::kReply);  // /RT 없음 = 답글
  EXPECT_EQ(state->state, "Completed");
  EXPECT_EQ(state->state_model, "Review");
  EXPECT_EQ(member->reply_type, ReplyType::kGroup);
  EXPECT_TRUE(note->in_reply_to.empty());

  // 기본(CLI·기준 이미지)은 PDFium 그대로 — 아이콘 네 개가 다 보인다
  auto shown = render(*doc, false);
  ASSERT_TRUE(shown) << shown.error().message;
  EXPECT_EQ(purple(*shown), kPurpleIconPixels);
  EXPECT_EQ(orange(*shown), kOrangeIconPixels);
}

TEST(ReplyHiding, WorkerDocumentHidesRepliesOnlyWhileRendering) {
  auto doc = PdfiumDocument::open(testdata("annotation-reply-icons.pdf"));
  ASSERT_TRUE(doc);
  const int reply_flags = flags_of(*doc, "reader-reply");
  const int state_flags = flags_of(*doc, "reader-state");
  ASSERT_EQ(reply_flags, kAnnotFlagPrint | kAnnotFlagNoZoom | kAnnotFlagNoRotate);
  ASSERT_EQ(reply_flags & kAnnotFlagHidden, 0);

  // 화면: 답글만 사라지고 메모·묶음 멤버는 그대로
  auto hidden = render(*doc, true);
  ASSERT_TRUE(hidden) << hidden.error().message;
  EXPECT_EQ(purple(*hidden), 0);
  EXPECT_EQ(orange(*hidden), kOrangeIconPixels);
  // 인쇄도 (NoView 와 달리 Hidden 은 인쇄에서도 빠진다)
  auto printed = render(*doc, true, true);
  ASSERT_TRUE(printed) << printed.error().message;
  EXPECT_EQ(purple(*printed), 0);
  EXPECT_EQ(orange(*printed), kOrangeIconPixels);
  // 타일
  RenderOptions tile_options;
  tile_options.hide_replies = true;
  auto tile = doc->render_region(0, tile_options, Rect{0, 0, 200, 200});
  ASSERT_TRUE(tile) << tile.error().message;
  EXPECT_EQ(purple(*tile), 0);

  // 렌더가 끝나면 /F 는 원래대로 — 다른 프로그램 주석을 건드리지 않는다
  EXPECT_EQ(flags_of(*doc, "reader-reply"), reply_flags);
  EXPECT_EQ(flags_of(*doc, "reader-state"), state_flags);
  // 다시 보이게 그리면 그대로 보인다 (영구가 아니다)
  auto shown = render(*doc, false);
  ASSERT_TRUE(shown);
  EXPECT_EQ(purple(*shown), kPurpleIconPixels);

  // 저장본에도 남지 않는다
  ScopedTempDir dir;
  const auto saved = dir.path() / "icons.pdf";
  ASSERT_TRUE(doc->save_to(saved, false));
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(flags_of(*reopened, "reader-reply"), reply_flags);
  EXPECT_EQ(flags_of(*reopened, "reader-state"), state_flags);
  auto reopened_shown = render(*reopened, false);
  ASSERT_TRUE(reopened_shown);
  EXPECT_EQ(purple(*reopened_shown), kPurpleIconPixels);
}

TEST(ReplyHiding, RenderOnlyDocumentHidesRepliesPermanently) {
  auto doc = PdfiumDocument::open(testdata("annotation-reply-icons.pdf"));
  ASSERT_TRUE(doc);
  doc->set_render_page_cache(2);  // 렌더 자식과 같은 설정
  doc->set_render_only();

  // 숨기지 않는 렌더가 먼저 쪽 핸들을 보관해도, 숨기는 렌더가 그 핸들에 Hidden 을 건다
  auto shown = render(*doc, false);
  ASSERT_TRUE(shown);
  EXPECT_EQ(purple(*shown), kPurpleIconPixels);
  auto hidden = render(*doc, true);
  ASSERT_TRUE(hidden) << hidden.error().message;
  EXPECT_EQ(purple(*hidden), 0);
  EXPECT_EQ(orange(*hidden), kOrangeIconPixels);

  // 영구: /F 에 Hidden 이 남고 이후 어떤 렌더도 답글을 그리지 않는다. 메모·묶음 멤버는 그대로
  EXPECT_NE(flags_of(*doc, "reader-reply") & kAnnotFlagHidden, 0);
  EXPECT_NE(flags_of(*doc, "reader-state") & kAnnotFlagHidden, 0);
  EXPECT_EQ(flags_of(*doc, "note") & kAnnotFlagHidden, 0);
  EXPECT_EQ(flags_of(*doc, "group-member") & kAnnotFlagHidden, 0);
  auto again = render(*doc, false);
  ASSERT_TRUE(again);
  EXPECT_EQ(purple(*again), 0);
  EXPECT_EQ(orange(*again), kOrangeIconPixels);
}

// 이번 세션에 단 답글은 메모리 문서에 /IRT 가 없고 연결표에만 있다 — 같은 규칙으로 숨긴다
TEST(ReplyHiding, SessionRepliesFollowTheLinkTable) {
  auto doc = PdfiumDocument::open(testdata("annotation-reply-icons.pdf"));
  ASSERT_TRUE(doc);
  auto id = doc->add_annotation(0, reply_to("hl"));
  ASSERT_TRUE(id) << id.error().message;
  ASSERT_EQ(flags_of(*doc, *id), kReplyFlags);

  // 워커 문서: 렌더 뒤 복원
  auto hidden = render(*doc, true);
  ASSERT_TRUE(hidden) << hidden.error().message;
  EXPECT_EQ(flags_of(*doc, *id), kReplyFlags);

  // 렌더 전용 문서: Hidden 이 남는다
  doc->set_render_only();
  ASSERT_TRUE(render(*doc, true));
  EXPECT_NE(flags_of(*doc, *id) & kAnnotFlagHidden, 0);
}

}  // namespace
}  // namespace onpdf::engine

// 주석 답글·검토 상태 (#389): 픽스처 읽기, 답글 추가(빈 AP·부모 자리·연결표), 부모 삭제 연쇄와
// 복원, 저장 재작성의 /IRT·/RT 와 검증, 서명·암호 문서, qpdf 단독 거절
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"

#include "../test_support.h"
#include <algorithm>
#include <gtest/gtest.h>
#include <regex>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::read_bytes;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

const AnnotationInfo* by_id(const std::vector<AnnotationInfo>& list, const std::string& id) {
  for (const auto& a : list)
    if (a.id == id) return &a;
  return nullptr;
}

// 조건에 맞는 첫 주석
template <class Pred>
const AnnotationInfo* first_where(const std::vector<AnnotationInfo>& list, Pred pred) {
  for (const auto& a : list)
    if (pred(a)) return &a;
  return nullptr;
}

std::string file_text(const std::filesystem::path& path) {
  const auto bytes = read_bytes(path);
  return std::string(bytes.begin(), bytes.end());
}

int count_matches(const std::string& text, const char* pattern) {
  const std::regex re(pattern);
  return static_cast<int>(
      std::distance(std::sregex_iterator(text.begin(), text.end(), re), std::sregex_iterator()));
}

AnnotationSpec reply_to(std::string parent, std::string contents) {
  AnnotationSpec spec;
  spec.kind = AnnotationKind::kText;
  spec.in_reply_to = std::move(parent);
  spec.contents = std::move(contents);
  spec.author = "나";
  spec.flags = kReplyFlags;
  return spec;
}

TEST(AnnotationReplies, ReadsReplyFieldsFromFixture) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  EXPECT_TRUE(doc->reply_block().empty());
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 8u);
  const AnnotationInfo* hl = by_id(*list, "hl");
  ASSERT_NE(hl, nullptr);
  EXPECT_TRUE(hl->in_reply_to.empty());
  EXPECT_EQ(hl->reply_type, ReplyType::kNone);
  EXPECT_TRUE(hl->editable);
  EXPECT_EQ(hl->creation_date, "D:20260101090000Z");
  EXPECT_FALSE(is_reply(*hl));
  const AnnotationInfo* r1 = by_id(*list, "r1");
  ASSERT_NE(r1, nullptr);
  EXPECT_EQ(r1->in_reply_to, "hl");
  EXPECT_EQ(r1->reply_type, ReplyType::kReply);
  EXPECT_FALSE(r1->editable) << "답글은 뷰의 선택·이동 대상이 아니다";
  EXPECT_EQ(r1->author, "작성자");
  EXPECT_EQ(r1->contents, "확인했습니다. 다음 판에 고칩니다.");
  EXPECT_TRUE(r1->has_appearance) << "빈 AP 가 있다 — AP 없는 Text 주석은 뷰어가 아이콘을 그린다";
  EXPECT_TRUE(is_reply(*r1));
  const AnnotationInfo* r2 = by_id(*list, "r2");
  ASSERT_NE(r2, nullptr);
  EXPECT_EQ(r2->in_reply_to, "r1") << "답글의 답글";
  // NM 없는 메모는 "#index" 로, 그 답글의 부모도 같은 표기
  const AnnotationInfo* note = by_id(*list, "#3");
  ASSERT_NE(note, nullptr);
  EXPECT_EQ(note->kind, AnnotationKind::kText);
  EXPECT_TRUE(note->in_reply_to.empty());
  const AnnotationInfo* r3 = by_id(*list, "r3");
  ASSERT_NE(r3, nullptr);
  EXPECT_EQ(r3->in_reply_to, "#3");
  const AnnotationInfo* popup = by_id(*list, "#5");
  ASSERT_NE(popup, nullptr);
  EXPECT_EQ(popup->kind, AnnotationKind::kOther);
  EXPECT_TRUE(popup->in_reply_to.empty()) << "/Popup 의 /Parent 는 답글이 아니다";
  const AnnotationInfo* state = by_id(*list, "st");
  ASSERT_NE(state, nullptr);
  EXPECT_EQ(state->in_reply_to, "#3");
  EXPECT_EQ(state->state, "Accepted");
  EXPECT_EQ(state->state_model, kStateModelReview);
  EXPECT_EQ(parse_review_state(state->state), ReviewState::kAccepted);
  const AnnotationInfo* marked = by_id(*list, "mk");
  ASSERT_NE(marked, nullptr);
  EXPECT_EQ(marked->state, "Marked");
  EXPECT_EQ(marked->state_model, "Marked");
  EXPECT_FALSE(parse_review_state(marked->state).has_value());
}

TEST(AnnotationReplies, AddReplyLinksAndCopiesParentRect) {
  auto doc = PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(doc);
  RenderOptions options;
  options.scale = 1.0f;
  auto before = doc->render_page(0, options);  // 부모 메모의 AP 가 여기서 생긴다
  ASSERT_TRUE(before);
  auto id = doc->add_annotation(0, reply_to("#2", "답글입니다"));  // NM 없는 메모에
  ASSERT_TRUE(id) << id.error().message;
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* reply = by_id(*list, *id);
  ASSERT_NE(reply, nullptr);
  const AnnotationInfo* parent = by_id(*list, reply->in_reply_to);
  ASSERT_NE(parent, nullptr) << "부모가 NM 을 받아야 한다: " << reply->in_reply_to;
  EXPECT_EQ(parent->id.rfind("onpdf-", 0), 0u);
  EXPECT_EQ(parent->kind, AnnotationKind::kText);
  EXPECT_EQ(parent->contents, "메모 주석입니다");
  EXPECT_TRUE(parent->editable);
  EXPECT_EQ(reply->kind, AnnotationKind::kText);
  EXPECT_EQ(reply->reply_type, ReplyType::kReply);
  EXPECT_FALSE(reply->editable);
  EXPECT_EQ(reply->flags, kReplyFlags);
  EXPECT_EQ(reply->author, "나");
  EXPECT_FALSE(reply->creation_date.empty());
  EXPECT_TRUE(reply->has_appearance) << "빈 AP — 아이콘을 그리지 않는다";
  EXPECT_NEAR(reply->rect.x, parent->rect.x, 0.01);
  EXPECT_NEAR(reply->rect.y, parent->rect.y, 0.01);
  EXPECT_NEAR(reply->rect.w, parent->rect.w, 0.01);
  EXPECT_NEAR(reply->rect.h, parent->rect.h, 0.01);
  // 겉모양: 답글을 더해도 쪽 그림이 같다 (아이콘 없음), 저장 전 AP 생성 대상도 아니다
  auto after = doc->render_page(0, options);
  ASSERT_TRUE(after);
  EXPECT_EQ(before->pixels, after->pixels);
  EXPECT_EQ(*doc->ensure_annotation_appearances(), 0);
  // 부모 종류 검사: 링크·존재하지 않는 id·Text 가 아닌 답글
  EXPECT_FALSE(doc->add_annotation(0, reply_to("#3", "x"))) << "링크에는 답글을 달 수 없다";
  EXPECT_FALSE(doc->add_annotation(0, reply_to("nope", "x")));
  AnnotationSpec square = reply_to(parent->id, "x");
  square.kind = AnnotationKind::kSquare;
  square.rect = {10, 10, 10, 10};
  EXPECT_FALSE(doc->add_annotation(0, square));
  EXPECT_EQ(doc->annotations(0)->size(), list->size()) << "실패가 주석을 남기지 않는다";
}

TEST(AnnotationReplies, RemoveParentCascadesAndRestores) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_EQ(doc->annotations(0)->size(), 8u);
  auto snap = doc->snapshot_annotation(0, "#3");  // NM 없는 메모 ← r3(Popup)·st·mk
  ASSERT_TRUE(snap) << snap.error().message;
  EXPECT_EQ(snap->id.rfind("onpdf-", 0), 0u);
  ASSERT_EQ(snap->replies.size(), 3u);
  EXPECT_EQ(snap->replies[0].id, "r3");
  EXPECT_EQ(snap->replies[0].in_reply_to, snap->id);
  EXPECT_EQ(snap->replies[1].id, "st");
  EXPECT_EQ(snap->replies[1].state, "Accepted");
  EXPECT_EQ(snap->replies[2].id, "mk");
  ASSERT_TRUE(doc->remove_annotation(0, snap->id));
  auto left = doc->annotations(0);
  ASSERT_TRUE(left);
  ASSERT_EQ(left->size(), 3u) << "메모 + 답글 3 + 답글의 Popup 이 함께 지워진다";
  EXPECT_NE(by_id(*left, "hl"), nullptr);
  EXPECT_NE(by_id(*left, "r1"), nullptr);
  EXPECT_NE(by_id(*left, "r2"), nullptr);
  ASSERT_TRUE(doc->restore_annotation(0, *snap));
  auto restored = doc->annotations(0);
  ASSERT_TRUE(restored);
  ASSERT_EQ(restored->size(), 7u) << "Popup 은 다시 만들지 않는다";
  const AnnotationInfo* note = by_id(*restored, snap->id);
  ASSERT_NE(note, nullptr);
  EXPECT_EQ(note->contents, "메모 주석입니다");
  EXPECT_TRUE(note->in_reply_to.empty());
  const AnnotationInfo* r3 = by_id(*restored, "r3");
  ASSERT_NE(r3, nullptr);
  EXPECT_EQ(r3->in_reply_to, snap->id);
  EXPECT_FALSE(r3->editable);
  EXPECT_TRUE(r3->has_appearance) << "되살린 답글도 빈 AP";
  EXPECT_EQ(r3->creation_date, "D:20260103090000Z");
  const AnnotationInfo* st = by_id(*restored, "st");
  ASSERT_NE(st, nullptr);
  EXPECT_EQ(st->in_reply_to, snap->id);
  EXPECT_EQ(st->state, "Accepted");
  EXPECT_EQ(st->state_model, kStateModelReview);
  // 답글의 답글: 중간 답글을 지우면 그 아래만 함께
  auto r1 = doc->snapshot_annotation(0, "r1");
  ASSERT_TRUE(r1);
  ASSERT_EQ(r1->replies.size(), 1u);
  EXPECT_EQ(r1->replies[0].id, "r2");
  EXPECT_EQ(r1->replies[0].in_reply_to, "r1");
  ASSERT_TRUE(doc->remove_annotation(0, "r1"));
  EXPECT_EQ(doc->annotations(0)->size(), 5u);
  EXPECT_NE(by_id(*doc->annotations(0), "hl"), nullptr);
  ASSERT_TRUE(doc->restore_annotation(0, *r1));
  EXPECT_EQ(by_id(*doc->annotations(0), "r2")->in_reply_to, "r1");
}

TEST(AnnotationReplies, SaveWritesIrtAndVerifies) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  EXPECT_FALSE(doc->reply_plan().has_value()) << "편집 전에는 계획이 없다";
  auto reply = doc->add_annotation(0, reply_to("hl", "새 답글"));
  ASSERT_TRUE(reply) << reply.error().message;
  AnnotationSpec state = reply_to("#3", "Completed set by 나");
  state.state = std::string(review_state_name(ReviewState::kCompleted));
  state.state_model = std::string(kStateModelReview);
  auto state_id = doc->add_annotation(0, state);
  ASSERT_TRUE(state_id) << state_id.error().message;
  auto plan = doc->reply_plan();
  ASSERT_TRUE(plan);
  ASSERT_EQ(plan->size(), 2u);
  for (const ReplyLink& link : *plan) EXPECT_EQ(link.page, 0);
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "replies.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->replies_written);
  EXPECT_FALSE(saved->incremental);
  auto check = QpdfTools::check(dir / "replies.pdf", {});
  ASSERT_TRUE(check) << check.error().message;
  EXPECT_TRUE(check->warnings.empty());
  const std::string text = file_text(dir / "replies.pdf");
  EXPECT_GE(count_matches(text, R"(/IRT \d+ 0 R)"), 7) << "픽스처 5 + 새 2";
  EXPECT_GE(count_matches(text, R"(/RT ?/R\b)"), 7);
  // 다시 연 문서에는 연결표가 없다 — /IRT 만으로 같은 스레드여야 한다
  auto reopened = PdfiumDocument::open(dir / "replies.pdf");
  ASSERT_TRUE(reopened);
  auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 10u);
  const AnnotationInfo* new_reply = by_id(*list, *reply);
  ASSERT_NE(new_reply, nullptr);
  EXPECT_EQ(new_reply->in_reply_to, "hl");
  EXPECT_EQ(new_reply->reply_type, ReplyType::kReply);
  EXPECT_EQ(new_reply->contents, "새 답글");
  EXPECT_TRUE(new_reply->has_appearance) << "빈 AP";
  const AnnotationInfo* new_state = by_id(*list, *state_id);
  ASSERT_NE(new_state, nullptr);
  EXPECT_EQ(new_state->state, "Completed");
  EXPECT_EQ(new_state->state_model, kStateModelReview);
  const AnnotationInfo* parent = by_id(*list, new_state->in_reply_to);
  ASSERT_NE(parent, nullptr);
  EXPECT_EQ(parent->contents, "메모 주석입니다") << "NM 없던 메모가 NM 으로 저장됐다";
  EXPECT_EQ(by_id(*list, "r3")->in_reply_to, parent->id) << "기존 답글도 같은 부모";
  EXPECT_EQ(by_id(*list, "r2")->in_reply_to, "r1");
  // 편집 없는 저장은 재작성하지 않는다
  auto plain = save_document_safely(*reopened, dir / "again.pdf", {});
  ASSERT_TRUE(plain) << plain.error().message;
  EXPECT_FALSE(plain->replies_written);
  // 한 번 더 저장해도 연결은 유지된다 (연결표가 남아 있다)
  auto twice = save_document_safely(*doc, dir / "twice.pdf", {});
  ASSERT_TRUE(twice) << twice.error().message;
  EXPECT_TRUE(twice->replies_written);
}

TEST(AnnotationReplies, StaleLinksArePrunedAtSave) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  auto reply = doc->add_annotation(0, reply_to("hl", "곧 지울 답글"));
  ASSERT_TRUE(reply);
  ASSERT_TRUE(doc->reply_plan().has_value());
  ASSERT_TRUE(doc->remove_annotation(0, *reply));
  EXPECT_FALSE(doc->reply_plan().has_value()) << "지운 답글은 연결표에서 빠진다";
  // 부모를 지우면(연쇄) 답글도 사라진다 → 계획 없음
  auto another = doc->add_annotation(0, reply_to("hl", "부모와 함께 사라질 답글"));
  ASSERT_TRUE(another);
  ASSERT_TRUE(doc->remove_annotation(0, "hl"));
  EXPECT_FALSE(doc->reply_plan().has_value());
  EXPECT_EQ(by_id(*doc->annotations(0), *another), nullptr);
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "pruned.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_FALSE(saved->replies_written);
}

TEST(AnnotationReplies, SignedDocumentRefusesReplies) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_GT(doc->signature_count(), 0);
  EXPECT_EQ(doc->reply_block(), "signed");
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {100, 100, 20, 20};
  note.contents = "메모";
  auto note_id = doc->add_annotation(0, note);
  ASSERT_TRUE(note_id);
  ASSERT_TRUE(
      doc->add_annotation(0, reply_to(*note_id, "답글")));  // 엔진은 막지 않는다 (앱 게이트)
  ScopedTempDir dir;
  SaveOptions incremental;
  incremental.incremental = true;  // 서명 문서는 증분 저장
  auto saved = save_document_safely(*doc, dir / "signed.pdf", incremental);
  ASSERT_FALSE(saved);
  EXPECT_EQ(saved.error().code, ErrorCode::kUnsupported);
}

TEST(AnnotationReplies, EncryptedDocumentKeepsReplies) {
  auto doc = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "owner");
  ASSERT_TRUE(doc);
  EXPECT_TRUE(doc->reply_block().empty());
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {100, 100, 20, 20};
  note.contents = "암호 문서의 메모";
  auto note_id = doc->add_annotation(0, note);
  ASSERT_TRUE(note_id);
  auto reply = doc->add_annotation(0, reply_to(*note_id, "암호 문서의 답글"));
  ASSERT_TRUE(reply) << reply.error().message;
  ScopedTempDir dir;
  auto saved = save_document_safely(*doc, dir / "enc.pdf", {});
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_TRUE(saved->replies_written);
  EXPECT_FALSE(PdfiumDocument::open(dir / "enc.pdf")) << "암호화가 유지된다";
  auto reopened = PdfiumDocument::open(dir / "enc.pdf", "owner");
  ASSERT_TRUE(reopened);
  auto reopened_list = reopened->annotations(0);
  ASSERT_TRUE(reopened_list);
  const AnnotationInfo* r = by_id(*reopened_list, *reply);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(r->in_reply_to, *note_id);
  EXPECT_EQ(r->contents, "암호 문서의 답글");
}

TEST(AnnotationReplies, SetContentsOnReplyKeepsEmptyAppearance) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  RenderOptions options;
  auto before = doc->render_page(0, options);
  ASSERT_TRUE(before);
  ASSERT_TRUE(doc->set_annotation_contents(0, "r1", "고친 답글"));
  auto snap = doc->snapshot_annotation(0, "r1");  // 답글의 스냅샷은 AP 를 지우지 않는다
  ASSERT_TRUE(snap);
  EXPECT_EQ(snap->in_reply_to, "hl");
  EXPECT_EQ(snap->contents, "고친 답글");
  auto list = doc->annotations(0);
  ASSERT_TRUE(list);
  const AnnotationInfo* r1 = by_id(*list, "r1");
  ASSERT_NE(r1, nullptr);
  EXPECT_EQ(r1->contents, "고친 답글");
  EXPECT_TRUE(r1->has_appearance) << "빈 AP 유지";
  auto after = doc->render_page(0, options);
  ASSERT_TRUE(after);
  EXPECT_EQ(before->pixels, after->pixels) << "답글 아이콘이 생기지 않는다";
  EXPECT_EQ(*doc->ensure_annotation_appearances(), 0);
}

TEST(AnnotationReplies, RewriteRejectsUnknownNames) {
  ScopedTempDir dir;
  RewriteOptions options;
  options.replies = std::vector<ReplyLink>{{0, "nope", "hl"}};
  auto missing_reply =
      QpdfTools::rewrite(testdata("annotation-replies.pdf"), dir / "a.pdf", "", options);
  ASSERT_FALSE(missing_reply);
  EXPECT_EQ(missing_reply.error().code, ErrorCode::kJobFailed);
  options.replies = std::vector<ReplyLink>{{0, "r1", "nope"}};
  auto missing_parent =
      QpdfTools::rewrite(testdata("annotation-replies.pdf"), dir / "b.pdf", "", options);
  ASSERT_FALSE(missing_parent);
  EXPECT_EQ(missing_parent.error().code, ErrorCode::kJobFailed);
  options.replies = std::vector<ReplyLink>{{3, "r1", "hl"}};
  EXPECT_FALSE(QpdfTools::rewrite(testdata("annotation-replies.pdf"), dir / "c.pdf", "", options))
      << "쪽 범위 밖";
  // 있는 이름이면 쓴다 (r2 의 부모를 hl 로 바꾼다)
  options.replies = std::vector<ReplyLink>{{0, "r2", "hl"}};
  auto ok = QpdfTools::rewrite(testdata("annotation-replies.pdf"), dir / "d.pdf", "", options);
  ASSERT_TRUE(ok) << ok.error().message;
  EXPECT_EQ(ok->reply_links, 1);
  auto reopened = PdfiumDocument::open(dir / "d.pdf");
  ASSERT_TRUE(reopened);
  EXPECT_EQ(by_id(*reopened->annotations(0), "r2")->in_reply_to, "hl");
}

}  // namespace
}  // namespace onpdf::engine

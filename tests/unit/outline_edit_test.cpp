// 목차(책갈피) 편집 (#256): 오버레이·엔진 API·Command 실행→취소→재실행·쪽 추적·게이트·저장 재작성
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/insert_pages.h"
#include "onpdf/edit/move_pages.h"
#include "onpdf/edit/outline_commands.h"

#include "../fake_document.h"
#include "../test_support.h"
#include "outline_overlay.h"
#include <filesystem>
#include <gtest/gtest.h>
#include <regex>
#include <string>
#include <vector>

namespace onpdf {
namespace {

using engine::OutlineInsert;
using engine::OutlineTarget;
using engine::PdfiumDocument;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

// "깊이|제목|쪽(1부터, 대상 없음 -, URI u)" 전위 순서
std::vector<std::string> dump(const view::Outline& outline) {
  std::vector<std::string> out;
  for (const auto& item : outline.items) {
    std::string page = "-";
    if (item.target && item.target->kind == view::LinkKind::kUri) page = "u";
    if (item.target && item.target->kind == view::LinkKind::kPage)
      page = std::to_string(item.target->page + 1);
    out.push_back(std::to_string(item.depth) + "|" + item.title + "|" + page);
  }
  return out;
}

std::vector<std::string> dump(const PdfiumDocument& doc) {
  auto outline = doc.load_outline();
  EXPECT_TRUE(outline.has_value());
  return outline ? dump(*outline) : std::vector<std::string>{};
}

const std::vector<std::string> kOriginal = {"0|제 1 장 시작|1",    "1|1.1 Named destination|2",
                                            "1|1.2 GoTo action|3", "0|Chapter 2|3",
                                            "1|2.1 Last page|4",   "0|Link|u"};

// 실행 → 취소 → 다시 실행: 다시 실행 뒤가 처음 실행 뒤와 같고 취소 뒤가 원래와 같다
void expect_round_trip(PdfiumDocument& doc, edit::Command& command,
                       const std::vector<std::string>& expected) {
  const auto before = dump(doc);
  auto done = command.execute(doc);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_TRUE(done->outline_changed);
  EXPECT_EQ(dump(doc), expected);
  ASSERT_TRUE(command.undo(doc).has_value());
  EXPECT_EQ(dump(doc), before);
  ASSERT_TRUE(command.execute(doc).has_value());
  EXPECT_EQ(dump(doc), expected);
}

// ---------------------------------------------------------------- 오버레이

TEST(OutlineOverlay, RejectsMovingIntoItselfAndKeepsDetachOrder) {
  view::Outline base;
  for (int i = 0; i < 3; ++i) {
    view::OutlineItem item;
    item.title = "T" + std::to_string(i);
    base.items.push_back(item);
    base.roots.push_back(i);
  }
  base.items[0].children = {};
  engine::detail::OutlineOverlay overlay(base);
  ASSERT_TRUE(overlay.move("s1", "s0", -1).has_value());  // T1 → T0 아래
  EXPECT_FALSE(overlay.move("s0", "s1", 0).has_value());  // 자기 하위로
  EXPECT_FALSE(overlay.move("s0", "s0", 0).has_value());
  auto detached = overlay.detach({"s1", "s0", "s2"});  // s1 은 s0 의 하위 — 빠진다
  ASSERT_TRUE(detached.has_value());
  EXPECT_EQ(detached->size(), 2u);
  EXPECT_EQ(overlay.attached_count(), 0);
  ASSERT_TRUE(overlay.reattach(*detached).has_value());
  std::vector<std::string> order;
  overlay.for_each(
      [&](int n, int depth) { order.push_back(std::to_string(depth) + overlay.node(n).id); });
  EXPECT_EQ(order, (std::vector<std::string>{"0s0", "1s1", "0s2"}));
}

TEST(OutlineOverlay, LimitsDepth) {
  engine::detail::OutlineOverlay overlay{view::Outline{}};
  std::string parent;
  for (int depth = 0; depth < view::Outline::kMaxDepth; ++depth) {
    const std::string id = "n" + std::to_string(depth);
    ASSERT_TRUE(overlay.add(parent, -1, id, id, {}).has_value()) << depth;
    parent = id;
  }
  EXPECT_FALSE(overlay.add(parent, -1, "too-deep", "x", {}).has_value());
}

TEST(OutlineTitle, SanitizesControlCharactersAndLength) {
  EXPECT_EQ(engine::sanitize_outline_title("a\tb\nc"), "a b c");
  std::string longer(engine::kOutlineTitleMaxBytes - 1, 'x');
  longer += "가";  // 3바이트가 상한에 걸친다
  EXPECT_EQ(engine::sanitize_outline_title(longer).size(), engine::kOutlineTitleMaxBytes - 1);
}

// ---------------------------------------------------------------- 엔진 + Command (PDFium)

TEST(OutlineEdit, OriginalOutlineIsEditable) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  auto outline = doc->load_outline();
  ASSERT_TRUE(outline.has_value());
  EXPECT_TRUE(outline->editable) << outline->edit_block;
  EXPECT_EQ(dump(*outline), kOriginal);
  EXPECT_EQ(outline->items[0].id, "s0");
  EXPECT_FALSE(doc->outline_plan().has_value());  // 편집 전에는 재작성하지 않는다
}

TEST(OutlineEdit, AddRenameRemoveMoveRoundTrip) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  {
    OutlineInsert spec;
    spec.parent_id = "s0";
    spec.index = 1;
    spec.title = "새 책갈피";
    spec.target = OutlineTarget{3, {0, 100}};
    edit::AddOutlineItemCommand add(spec);
    expect_round_trip(*doc, add,
                      {"0|제 1 장 시작|1", "1|1.1 Named destination|2", "1|새 책갈피|4",
                       "1|1.2 GoTo action|3", "0|Chapter 2|3", "1|2.1 Last page|4", "0|Link|u"});
    ASSERT_TRUE(add.undo(*doc).has_value());
  }
  EXPECT_EQ(dump(*doc), kOriginal);
  {
    edit::RenameOutlineItemCommand rename("s3", "둘째 장 😀");
    auto expected = kOriginal;
    expected[3] = "0|둘째 장 😀|3";
    expect_round_trip(*doc, rename, expected);
    ASSERT_TRUE(rename.undo(*doc).has_value());
    auto state = doc->outline_item("s3");
    ASSERT_TRUE(state.has_value());
    EXPECT_FALSE(state->title_overridden);  // 원래 제목으로 (덮어쓰기 해제)
  }
  {
    edit::RemoveOutlineItemsCommand remove({"s4", "s3", "s1"});  // s4 는 s3 의 하위
    expect_round_trip(*doc, remove, {"0|제 1 장 시작|1", "1|1.2 GoTo action|3", "0|Link|u"});
    ASSERT_TRUE(remove.undo(*doc).has_value());
  }
  EXPECT_EQ(dump(*doc), kOriginal);
  {
    // 장 2 와 링크를 맨 앞으로 (문서 순서 유지)
    edit::MoveOutlineItemsCommand move({"s3", "s5"}, "", 0);
    expect_round_trip(*doc, move,
                      {"0|Chapter 2|3", "1|2.1 Last page|4", "0|Link|u", "0|제 1 장 시작|1",
                       "1|1.1 Named destination|2", "1|1.2 GoTo action|3"});
    ASSERT_TRUE(move.undo(*doc).has_value());
  }
  {
    // 1.1 을 장 2 아래 첫 자리로, 그다음 같은 부모 안에서 1.2 뒤로 (앞쪽 선택 보정)
    edit::MoveOutlineItemsCommand into(std::vector<std::string>{"s1"}, "s3", 0);
    expect_round_trip(*doc, into,
                      {"0|제 1 장 시작|1", "1|1.2 GoTo action|3", "0|Chapter 2|3",
                       "1|1.1 Named destination|2", "1|2.1 Last page|4", "0|Link|u"});
    ASSERT_TRUE(into.undo(*doc).has_value());
    edit::MoveOutlineItemsCommand after(std::vector<std::string>{"s1"}, "s0", 2);  // 1.2 뒤로
    expect_round_trip(*doc, after,
                      {"0|제 1 장 시작|1", "1|1.2 GoTo action|3", "1|1.1 Named destination|2",
                       "0|Chapter 2|3", "1|2.1 Last page|4", "0|Link|u"});
    ASSERT_TRUE(after.undo(*doc).has_value());
  }
  EXPECT_EQ(dump(*doc), kOriginal);
  EXPECT_FALSE(doc->move_outline_item("s0", "s1", 0).has_value());  // 자기 하위로
}

TEST(OutlineEdit, RetargetOriginalAndUndoRestoresOriginalTarget) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  edit::SetOutlineTargetCommand retarget("s2", OutlineTarget{1, {0, 200}});
  auto expected = kOriginal;
  expected[2] = "1|1.2 GoTo action|2";
  expect_round_trip(*doc, retarget, expected);
  auto outline = doc->load_outline();
  ASSERT_TRUE(outline->items[2].target->user_location.has_value());
  EXPECT_NEAR(outline->items[2].target->user_location->y, 792 - 200, 0.01);  // 쪽 포인트 → 사용자
  ASSERT_TRUE(retarget.undo(*doc).has_value());
  EXPECT_EQ(dump(*doc), kOriginal);
}

TEST(OutlineEdit, NewTargetsFollowPageEditsAndUndo) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  OutlineInsert spec;
  spec.title = "on page 2";
  spec.target = OutlineTarget{1, {0, 50}};
  edit::AddOutlineItemCommand add(spec);
  ASSERT_TRUE(add.execute(*doc).has_value());
  auto last = [&] { return dump(*doc).back(); };
  EXPECT_EQ(last(), "0|on page 2|2");

  edit::DeletePagesCommand delete_first({0});
  ASSERT_TRUE(delete_first.execute(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|1");
  ASSERT_TRUE(delete_first.undo(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|2");

  edit::DeletePagesCommand delete_target({1});
  ASSERT_TRUE(delete_target.execute(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|-");  // 가리키던 쪽이 없다
  ASSERT_TRUE(delete_target.undo(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|2");  // 쪽 id 로 되찾는다

  edit::MovePagesCommand move({1}, 3);
  ASSERT_TRUE(move.execute(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|4");
  ASSERT_TRUE(move.undo(*doc).has_value());
  EXPECT_EQ(last(), "0|on page 2|2");

  // 삽입한 쪽에 책갈피 → 삽입 취소 → 다시 실행: 같은 쪽 정체성
  edit::InsertPagesCommand insert(testdata("simple.pdf"), "", {}, 0);
  ASSERT_TRUE(insert.execute(*doc).has_value());
  OutlineInsert on_inserted;
  on_inserted.title = "inserted";
  on_inserted.target = OutlineTarget{1, {0, 10}};
  edit::AddOutlineItemCommand add_inserted(on_inserted);
  ASSERT_TRUE(add_inserted.execute(*doc).has_value());
  EXPECT_EQ(last(), "0|inserted|2");
  ASSERT_TRUE(insert.undo(*doc).has_value());
  EXPECT_EQ(last(), "0|inserted|-");
  ASSERT_TRUE(insert.execute(*doc).has_value());
  EXPECT_EQ(last(), "0|inserted|2");
  insert.discard(*doc);
}

// 전후 비교의 쪽 대응 (#344): 연 직후 id 는 1..N, 구조 편집은 id 를 함께 옮긴다
TEST(PageIds, StartAtOneAndFollowPageEdits) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  const auto opened = doc->page_ids();
  ASSERT_GE(opened.size(), 3u);
  for (std::size_t i = 0; i < opened.size(); ++i) EXPECT_EQ(opened[i], i + 1);
  edit::DeletePagesCommand remove({0});
  ASSERT_TRUE(remove.execute(*doc).has_value());
  auto ids = doc->page_ids();
  EXPECT_EQ(ids.front(), 2u);
  EXPECT_EQ(ids.size(), opened.size() - 1);
  edit::MovePagesCommand move({0}, static_cast<int>(ids.size()) - 1);  // 맨 뒤로 (옮긴 뒤 자리)
  ASSERT_TRUE(move.execute(*doc).has_value());
  EXPECT_EQ(doc->page_ids().back(), 2u);
  ASSERT_TRUE(move.undo(*doc).has_value());
  ASSERT_TRUE(remove.undo(*doc).has_value());
  EXPECT_EQ(doc->page_ids(), opened) << "삭제 취소는 원래 id 를 되찾는다";
}

TEST(OutlineEdit, BlockedDocumentsRefuseEdits) {
  struct Case {
    const char* file;
    const char* block;
    ErrorCode code;
  };
  for (const Case& c : {Case{"outline-cycle.pdf", "damaged", ErrorCode::kUnsupported},
                        Case{"signed-dummy.pdf", "signed", ErrorCode::kUnsupported},
                        Case{"perm-no-assemble.pdf", "permission", ErrorCode::kPermissionDenied}}) {
    SCOPED_TRACE(c.file);
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc.has_value());
    auto outline = doc->load_outline();
    ASSERT_TRUE(outline.has_value());
    EXPECT_FALSE(outline->editable);
    EXPECT_EQ(outline->edit_block, c.block);
    OutlineInsert spec;
    spec.title = "x";
    auto added = doc->add_outline_item(spec);
    ASSERT_FALSE(added.has_value());
    EXPECT_EQ(added.error().code, c.code);
  }
}

// ---------------------------------------------------------------- 저장 재작성

Result<engine::SaveResult> save_copy(const PdfiumDocument& doc, const std::filesystem::path& out) {
  return engine::save_document_safely(doc, out, {});
}

std::string file_text(const std::filesystem::path& path) {
  auto bytes = test::read_bytes(path);
  return {bytes.begin(), bytes.end()};
}

TEST(OutlineSave, EditsSurviveSaveAndOriginalKeysStay) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  ASSERT_TRUE(doc->set_outline_title("s0", "바뀐 첫 장 — 한글").has_value());
  OutlineInsert spec;
  spec.parent_id = "s3";
  spec.index = 0;
  spec.title = "New ASCII child";
  spec.target = OutlineTarget{1, {0, 300}};
  ASSERT_TRUE(doc->add_outline_item(spec).has_value());
  ASSERT_TRUE(doc->move_outline_item("s5", "", 0).has_value());
  const auto expected = dump(*doc);

  const auto out = dir / "saved.pdf";
  auto saved = save_copy(*doc, out);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  EXPECT_TRUE(saved->outline_written);
  auto reopened = PdfiumDocument::open(out);
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(dump(*reopened), expected);
  auto check = engine::QpdfTools::check(out);
  ASSERT_TRUE(check.has_value());
  EXPECT_TRUE(check->warnings.empty());
  // 원본 항목 사전의 키(색·굵게·사용자 키·이름 있는 목적지·액션)는 그대로
  const std::string text = file_text(out);
  for (const char* key : {"/OnPdfTest (keep)", "/F 2", "/Dest (sec11)", "/S /GoTo", "/S /URI"})
    EXPECT_NE(text.find(key), std::string::npos) << key;
  EXPECT_TRUE(std::regex_search(text, std::regex(R"(/C\s*\[\s*1\s+0\s+0\s*\])")));
  // 닫힌 장 2 는 /Count 음수 (자식 2개: 새 항목 + 2.1)
  auto outline = reopened->load_outline();
  for (const auto& item : outline->items)
    if (item.title == "Chapter 2") EXPECT_FALSE(item.open);
}

// 리뷰 W2: 펼친 장의 하위를 모두 지우면 /Count 가 없어 다시 연 항목은 닫힌 것 — 열림은 하위가 있을
// 때만 뜻이 있다 (검증이 "outline differs" 로 저장을 막으면 안 된다)
TEST(OutlineSave, OpenItemWithoutChildrenSaves) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  ASSERT_TRUE(doc->detach_outline_items({"s1", "s2"}).has_value());  // 펼친 "제 1 장" 의 하위 전부
  auto saved = save_copy(*doc, dir / "leaf.pdf");
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  auto reopened = PdfiumDocument::open(dir / "leaf.pdf");
  EXPECT_EQ(dump(*reopened), dump(*doc));
}

TEST(OutlineSave, UneditedSaveDoesNotRewriteOutline) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc.has_value());
  auto saved = save_copy(*doc, dir / "plain.pdf");
  ASSERT_TRUE(saved.has_value());
  EXPECT_FALSE(saved->outline_written);
}

TEST(OutlineSave, RemovingEverythingDropsOutlinesAndAddingCreatesThem) {
  ScopedTempDir dir;
  {
    auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
    ASSERT_TRUE(doc.has_value());
    ASSERT_TRUE(doc->detach_outline_items({"s0", "s3", "s5"}).has_value());
    const auto out = dir / "empty.pdf";
    ASSERT_TRUE(save_copy(*doc, out).has_value());
    EXPECT_EQ(file_text(out).find("/Outlines"), std::string::npos);
    auto reopened = PdfiumDocument::open(out);
    EXPECT_TRUE(reopened->load_outline()->empty());
  }
  {
    auto doc = PdfiumDocument::open(testdata("simple.pdf"));
    ASSERT_TRUE(doc.has_value());
    OutlineInsert spec;
    spec.title = "첫 책갈피";
    spec.target = OutlineTarget{1, {0, 0}};
    ASSERT_TRUE(doc->add_outline_item(spec).has_value());
    const auto out = dir / "added.pdf";
    ASSERT_TRUE(save_copy(*doc, out).has_value());
    auto reopened = PdfiumDocument::open(out);
    EXPECT_EQ(dump(*reopened), (std::vector<std::string>{"0|첫 책갈피|2"}));
  }
}

TEST(OutlineSave, EncryptedDocumentStaysEncrypted) {
  ScopedTempDir dir;
  auto doc = PdfiumDocument::open(testdata("encrypted-aes256.pdf"), "owner");
  ASSERT_TRUE(doc.has_value());
  OutlineInsert spec;
  spec.title = "secret bookmark";
  spec.target = OutlineTarget{0, {0, 0}};
  ASSERT_TRUE(doc->add_outline_item(spec).has_value());
  const auto out = dir / "enc.pdf";
  auto saved = save_copy(*doc, out);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  EXPECT_FALSE(PdfiumDocument::open(out).has_value());  // 암호 없이 열리지 않는다
  auto reopened = PdfiumDocument::open(out, "user");
  ASSERT_TRUE(reopened.has_value());
  EXPECT_TRUE(reopened->security_info().encrypted);
  EXPECT_EQ(dump(*reopened).back(), "0|secret bookmark|1");
}

// #264: 비ASCII 열기 암호의 RC4(R3) — 암호 바이트가 PDFDocEncoding 이라 UTF-8 그대로는 qpdf 가 못
// 열었다 ("unwritable" 로 목차 편집이 막히고 저장 후처리도 실패). PDFDoc 으로 다시 시도한다
TEST(OutlineSave, NonAsciiRc4PasswordIsWritable) {
  const auto file = testdata("encrypted-rc4-latin.pdf");
  auto pages = engine::QpdfTools::page_count(file, "hôtel");
  ASSERT_TRUE(pages.has_value()) << pages.error().message;
  EXPECT_EQ(*pages, 2);
  auto titles = engine::QpdfTools::outline_titles(test::read_bytes(file), "hôtel");
  ASSERT_TRUE(titles.has_value()) << titles.error().message;
  EXPECT_FALSE(engine::QpdfTools::page_count(file, "wrong").has_value());

  auto doc = PdfiumDocument::open(file, "hôtel");
  ASSERT_TRUE(doc.has_value());
  auto outline = doc->load_outline();
  ASSERT_TRUE(outline.has_value());
  EXPECT_TRUE(outline->editable) << outline->edit_block;
  OutlineInsert spec;
  spec.title = "Latin password";
  ASSERT_TRUE(doc->add_outline_item(spec).has_value());
  ScopedTempDir dir;
  const auto out = dir / "latin.pdf";
  auto saved = save_copy(*doc, out);
  ASSERT_TRUE(saved.has_value()) << saved.error().message;
  EXPECT_TRUE(saved->outline_written);
  auto reopened = PdfiumDocument::open(out, "hôtel");
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(dump(*reopened), (std::vector<std::string>{"0|Latin password|1"}));
}

TEST(OutlineSave, RewriteRefusesWhenOriginalItemsDoNotMatch) {
  ScopedTempDir dir;
  engine::RewriteOptions options;
  engine::OutlinePlan plan;
  plan.source_titles = {"not the real title"};
  options.outline = plan;
  auto rewritten =
      engine::QpdfTools::rewrite(testdata("outline-edit.pdf"), dir / "x.pdf", {}, options);
  ASSERT_FALSE(rewritten.has_value());
  EXPECT_NE(rewritten.error().message.find("outline mismatch"), std::string::npos);
}

// ---------------------------------------------------------------- 가짜 문서

TEST(OutlineCommandsFake, CommandsRoundTripOnFake) {
  test::FakeDocument doc({{612, 792}, {612, 792}, {612, 792}});
  OutlineInsert a;
  a.title = "A";
  a.target = OutlineTarget{0, {0, 0}};
  edit::AddOutlineItemCommand add_a(a);
  ASSERT_TRUE(add_a.execute(doc).has_value());
  OutlineInsert b;
  b.title = "B";
  b.target = OutlineTarget{2, {0, 0}};
  edit::AddOutlineItemCommand add_b(b);
  ASSERT_TRUE(add_b.execute(doc).has_value());
  EXPECT_EQ(doc.outline_dump(), (std::vector<std::string>{"0|A|1", "0|B|3"}));

  edit::MoveOutlineItemsCommand move({add_b.item_id()}, add_a.item_id(), 0);
  ASSERT_TRUE(move.execute(doc).has_value());
  EXPECT_EQ(doc.outline_dump(), (std::vector<std::string>{"0|A|1", "1|B|3"}));
  edit::RenameOutlineItemCommand rename(add_b.item_id(), "B2");
  ASSERT_TRUE(rename.execute(doc).has_value());
  edit::SetOutlineTargetCommand retarget(add_b.item_id(), OutlineTarget{1, {0, 0}});
  ASSERT_TRUE(retarget.execute(doc).has_value());
  EXPECT_EQ(doc.outline_dump(), (std::vector<std::string>{"0|A|1", "1|B2|2"}));
  edit::RemoveOutlineItemsCommand remove({add_a.item_id()});
  ASSERT_TRUE(remove.execute(doc).has_value());
  EXPECT_TRUE(doc.outline_dump().empty());
  for (edit::Command* c : std::initializer_list<edit::Command*>{&remove, &retarget, &rename, &move})
    ASSERT_TRUE(c->undo(doc).has_value());
  EXPECT_EQ(doc.outline_dump(), (std::vector<std::string>{"0|A|1", "0|B|3"}));
  ASSERT_TRUE(add_b.undo(doc).has_value());
  ASSERT_TRUE(add_b.execute(doc).has_value());  // 다시 실행 = 같은 id 로 다시 붙이기
  EXPECT_EQ(doc.outline_dump(), (std::vector<std::string>{"0|A|1", "0|B|3"}));
}

}  // namespace
}  // namespace onpdf

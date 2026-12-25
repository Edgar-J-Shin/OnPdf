// 왕복 테스트: manifest 의 열 수 있는 모든 PDF 를 열기 → (변경 없이) 안전 저장 → 다시 열기 후 일치
// 확인. 계획서 성공 기준 "테스트 PDF 열기·저장 왕복 후 깨지는 파일 0건". 구조 검사는 qpdf
// 라이브러리(QpdfTools::check)로 항상 돈다.

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/engine/structure.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/form_commands.h"
#include "onpdf/edit/insert_pages.h"
#include "onpdf/edit/move_pages.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/redaction_commands.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_line_commands.h"

#include "../manifest.h"
#include "../test_support.h"
#include "roundtrip_checks.h"
#include <gtest/gtest.h>
#include <string>

namespace onpdf::engine {
namespace {

using onpdf::test::every_page;
using onpdf::test::load_manifest;
using onpdf::test::ManifestEntry;
using onpdf::test::ScopedTempDir;
using onpdf::test::test_name;
using onpdf::test::testdata;

class RoundtripTest : public ::testing::TestWithParam<ManifestEntry> {};

TEST_P(RoundtripTest, SaveAndReopenMatches) {
  const ManifestEntry& e = GetParam();
  if (e.expect == "invalid") GTEST_SKIP() << "not openable by design";
  onpdf::test::expect_roundtrip(testdata(e.file.c_str()), e.password, e.file);
}

INSTANTIATE_TEST_SUITE_P(Testdata, RoundtripTest, ::testing::ValuesIn(load_manifest()), test_name);

// 편집(쪽 회전) 후 저장한 문서도 왕복이 맞고, 원본 문서와는 다르다
TEST(Roundtrip, RotatedDocument) {
  auto doc = PdfiumDocument::open(testdata("bookmarks.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_page_rotation(2, 1));
  ScopedTempDir dir;
  const auto target = dir / "rotated.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(*reopened->page_rotation(2), 1);
  EXPECT_EQ(*reopened->page_rotation(1), 0);
  auto outline = reopened->load_outline();
  ASSERT_TRUE(outline);
  EXPECT_EQ(outline->size(), 15);  // 목차 보존
}

// 저장 파일에 qpdf 라이브러리 검사를 돌린다 (경고는 통과, 오류는 실패)
void expect_qpdf_ok(const ScopedTempDir&, const std::filesystem::path& target) {
  auto checked = engine::QpdfTools::check(target);
  EXPECT_TRUE(checked) << "qpdf check: " << (checked ? "" : checked.error().message);
}

std::string page_text(const PdfiumDocument& doc, int page) {
  auto text = doc.load_text(page);
  return text ? text->all_text() : std::string();
}

// 쪽 삭제·이동 뒤 저장: 순서가 파일에 남고, 목차가 깨지지 않는다
TEST(Roundtrip, DeletedAndMovedDocument) {
  auto doc = PdfiumDocument::open(testdata("bookmarks.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_EQ(doc->page_count(), 10);
  edit::DeletePagesCommand del({0});
  ASSERT_TRUE(del.execute(*doc));
  edit::MovePagesCommand mv({8}, 0);  // 이제 마지막 쪽(원래 10쪽)을 맨 앞으로
  ASSERT_TRUE(mv.execute(*doc));
  ScopedTempDir dir;
  const auto target = dir / "pages.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  ASSERT_EQ(reopened->page_count(), 9);
  EXPECT_NE(page_text(*reopened, 0).find("page 10 of 10"), std::string::npos)
      << page_text(*reopened, 0);
  EXPECT_NE(page_text(*reopened, 1).find("page 2 of 10"), std::string::npos)
      << page_text(*reopened, 1);
  EXPECT_NE(page_text(*reopened, 8).find("page 9 of 10"), std::string::npos)
      << page_text(*reopened, 8);
  auto outline = reopened->load_outline();
  ASSERT_TRUE(outline) << outline.error().message;
  EXPECT_GT(outline->size(), 0);
  for (const auto& item : outline->items) {
    if (item.target && item.target->kind == view::LinkKind::kPage)
      EXPECT_LT(item.target->page, 9) << item.title;
  }
  expect_qpdf_ok(dir, target);
}

// 다른 파일(한글·폼)의 쪽을 삽입하고 저장: 쪽 수·텍스트가 남고 qpdf 검사를 통과한다
TEST(Roundtrip, InsertedFromAnotherFile) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  edit::InsertPagesCommand korean(testdata("korean-embedded.pdf"), "", {}, 2);
  ASSERT_TRUE(korean.execute(*doc));
  edit::InsertPagesCommand form(testdata("form-acro.pdf"), "", {}, 0);
  ASSERT_TRUE(form.execute(*doc));
  ASSERT_EQ(doc->page_count(), 4);
  const std::string korean_text = page_text(*doc, 3);
  ScopedTempDir dir;
  const auto target = dir / "inserted.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  ASSERT_EQ(reopened->page_count(), 4);
  EXPECT_EQ(page_text(*reopened, 3), korean_text);
  EXPECT_FALSE(korean_text.empty());
  for (int i = 0; i < 4; ++i) {
    RenderOptions render;
    render.scale = 0.25f;
    EXPECT_TRUE(reopened->render_page(i, render)) << "page " << i;
  }
  expect_qpdf_ok(dir, target);
}

// 서명 문서에 쪽을 삽입하고 증분 저장: 원본 바이트가 앞부분에 그대로 남는다 (서명 보존 규칙)
TEST(Roundtrip, SignedDocumentInsertSavesIncrementally) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_GT(doc->signature_count(), 0);
  edit::InsertPagesCommand cmd(testdata("simple.pdf"), "", {0}, 1);
  ASSERT_TRUE(cmd.execute(*doc));
  ScopedTempDir dir;
  const auto target = dir / "signed-inserted.pdf";
  SaveOptions options = every_page();
  options.incremental = true;
  auto saved = save_document_safely(*doc, target, options);
  ASSERT_TRUE(saved) << saved.error().message;
  const auto original = onpdf::test::read_bytes(testdata("signed-dummy.pdf"));
  const auto after = onpdf::test::read_bytes(target);
  ASSERT_GT(after.size(), original.size());
  EXPECT_TRUE(std::equal(original.begin(), original.end(), after.begin()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  EXPECT_EQ(reopened->page_count(), 2);
  expect_qpdf_ok(dir, target);
}

const engine::AnnotationInfo* annot_by_id(const std::vector<engine::AnnotationInfo>& list,
                                          const std::string& id) {
  for (const auto& a : list)
    if (a.id == id) return &a;
  return nullptr;
}

// 주석 5종을 만들어 저장 → 다시 열기: 수·종류·위치·내용(한글)이 남고 qpdf 검사를 통과한다
TEST(Roundtrip, AnnotationsSurviveSave) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  const std::vector<Rect> line = text->selection_rects({0, std::min(12, text->char_count())});
  ASSERT_FALSE(line.empty());
  std::vector<std::pair<int, engine::AnnotationSpec>> items;
  for (auto kind : {engine::AnnotationKind::kHighlight, engine::AnnotationKind::kUnderline,
                    engine::AnnotationKind::kStrikeOut}) {
    engine::AnnotationSpec s;
    s.kind = kind;
    s.quads = line;
    items.emplace_back(0, s);
  }
  engine::AnnotationSpec note;
  note.kind = engine::AnnotationKind::kText;
  note.rect = {400, 100, 20, 20};
  note.flags = engine::kAnnotFlagPrint | engine::kAnnotFlagNoZoom | engine::kAnnotFlagNoRotate;
  note.contents = "검토 필요: 한글 메모";
  note.author = "테스터";
  items.emplace_back(1, note);
  engine::AnnotationSpec ink;
  ink.kind = engine::AnnotationKind::kInk;
  ink.ink = {{{100, 300}, {140, 280}, {180, 300}, {220, 280}}};
  ink.rect = {98, 278, 124, 24};
  ink.border_width = 2.0;
  ink.color = {255, 0, 0, 255};
  items.emplace_back(1, ink);
  edit::AddAnnotationsCommand add(items);
  ASSERT_TRUE(add.execute(*doc));
  // 렌더해 AP 가 생긴 상태로 저장한다 (실제 앱 흐름)
  RenderOptions render;
  render.scale = 0.5f;
  ASSERT_TRUE(doc->render_page(0, render));
  ASSERT_TRUE(doc->render_page(1, render));
  ScopedTempDir dir;
  const auto target = dir / "annotated.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  auto p0 = reopened->annotations(0);
  auto p1 = reopened->annotations(1);
  ASSERT_TRUE(p0 && p1);
  ASSERT_EQ(p0->size(), 3u);
  ASSERT_EQ(p1->size(), 2u);
  for (std::size_t i = 0; i < 3; ++i) {
    const auto* a = annot_by_id(*p0, add.items()[i].second.id);
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->kind, add.items()[i].second.kind);
    EXPECT_NEAR(a->rect.x, line.front().x, 0.05);
    EXPECT_EQ(a->flags & engine::kAnnotFlagPrint, engine::kAnnotFlagPrint);
  }
  const auto* n = annot_by_id(*p1, add.items()[3].second.id);
  ASSERT_NE(n, nullptr);
  EXPECT_EQ(n->contents, "검토 필요: 한글 메모");
  EXPECT_EQ(n->author, "테스터");
  EXPECT_NEAR(n->rect.x, 400, 0.05);
  const auto* k = annot_by_id(*p1, add.items()[4].second.id);
  ASSERT_NE(k, nullptr);
  EXPECT_EQ(k->kind, engine::AnnotationKind::kInk);
  expect_qpdf_ok(dir, target);
}

// 기존 문서의 주석을 고치고(색·삭제) 저장해도 나머지 주석·링크가 그대로다
// 도형(#39): 추가 + 두께·불투명도 변경 뒤 저장 → 다시 열기 → 종류·Rect·/Border·/CA·채움 일치
TEST(Roundtrip, ShapesSurviveSave) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  engine::AnnotationSpec square;
  square.kind = engine::AnnotationKind::kSquare;
  square.rect = {100, 100, 200, 80};
  square.border_width = 2.0;
  square.color = {255, 0, 0, 255};
  square.interior = engine::Color{255, 230, 230, 255};
  engine::AnnotationSpec circle;
  circle.kind = engine::AnnotationKind::kCircle;
  circle.rect = {320, 100, 120, 120};
  circle.border_width = 2.0;
  circle.color = {0, 0, 255, 255};
  edit::AddAnnotationsCommand add({{0, square}, {1, circle}});
  ASSERT_TRUE(add.execute(*doc));
  RenderOptions render;
  render.scale = 0.5f;
  ASSERT_TRUE(doc->render_page(0, render));  // AP 가 생긴 상태에서 속성 변경 (앱 흐름)
  const std::string sid = (*doc->annotations(0))[0].id;
  edit::SetAnnotationBorderWidthCommand width(0, sid, 6.0);
  ASSERT_TRUE(width.execute(*doc));
  edit::SetAnnotationOpacityCommand opacity(0, sid, 128);
  ASSERT_TRUE(opacity.execute(*doc));
  ASSERT_TRUE(doc->render_page(0, render));
  ASSERT_TRUE(doc->render_page(1, render));
  ScopedTempDir dir;
  const auto target = dir / "shapes.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  auto p0 = reopened->annotations(0);
  auto p1 = reopened->annotations(1);
  ASSERT_TRUE(p0 && p1);
  ASSERT_EQ(p0->size(), 1u);
  ASSERT_EQ(p1->size(), 1u);
  const auto& s = (*p0)[0];
  EXPECT_EQ(s.kind, engine::AnnotationKind::kSquare);
  EXPECT_EQ(s.id, sid);
  EXPECT_NEAR(s.rect.x, 100, 0.5);
  EXPECT_NEAR(s.rect.w, 200, 0.5);
  EXPECT_NEAR(s.rect.h, 80, 0.5);
  EXPECT_FLOAT_EQ(s.border_width, 6.0f);
  EXPECT_NEAR(s.opacity, 128.0 / 255.0, 0.01);
  EXPECT_TRUE(s.flags & engine::kAnnotFlagPrint);
  auto snap = reopened->snapshot_annotation(0, sid);
  ASSERT_TRUE(snap);
  EXPECT_EQ(snap->color, (engine::Color{255, 0, 0, 128}));
  EXPECT_TRUE(snap->has_interior);
  EXPECT_EQ(snap->interior, (engine::Color{255, 230, 230, 128})) << "내부색 알파 = /CA";
  const auto& c = (*p1)[0];
  EXPECT_EQ(c.kind, engine::AnnotationKind::kCircle);
  EXPECT_NEAR(c.rect.x, 320, 0.5);
  EXPECT_FLOAT_EQ(c.border_width, 2.0f);
  EXPECT_FLOAT_EQ(c.opacity, 1.0f);
  auto check = engine::QpdfTools::check(target, "");
  EXPECT_TRUE(check) << (check ? "" : check.error().message);
}

// 텍스트 추가(#45): 저장 → 다시 열기(내장 폰트만) → 추출 == 입력, 렌더 == 저장 전, 마크 id 보존,
// qpdf. 평문·회전·서명(증분)·암호
TEST(Roundtrip, AddedTextSurvivesSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  struct Case {
    const char* file;
    const char* password;
    bool rotate;
    bool incremental;
  };
  const Case cases[] = {{"simple.pdf", "", false, false},
                        {"simple.pdf", "", true, false},
                        {"signed-dummy.pdf", "", false, true},
                        {"encrypted-aes256.pdf", "owner", false, false}};
  for (const Case& c : cases) {
    auto doc = PdfiumDocument::open(testdata(c.file), c.password);
    ASSERT_TRUE(doc) << c.file;
    if (c.rotate) ASSERT_TRUE(doc->set_page_rotation(0, 1));
    const std::string text = "한글 텍스트 추가 검증 임베딩 왕복\nOnPdf 2026 (M3)";
    edit::TextBoxSpec spec;
    spec.page = 0;
    spec.origin = {60, 120};
    spec.size = 18;
    spec.utf8 = text;
    spec.face = *face;
    edit::AddTextCommand add(spec);
    ASSERT_TRUE(add.execute(*doc)) << c.file;
    RenderOptions render;
    render.scale = 1.0f;
    auto before = doc->render_page(0, render);
    ASSERT_TRUE(before);
    const auto before_objects = *doc->text_objects(0);
    ScopedTempDir dir;
    const auto target = dir / "text.pdf";
    engine::SaveOptions options = every_page();
    options.incremental = c.incremental;
    auto saved = save_document_safely(*doc, target, options);
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target, c.password);
    ASSERT_TRUE(reopened) << c.file;
    auto index = reopened->load_text(0);
    ASSERT_TRUE(index);
    EXPECT_NE(index->all_text().find("한글 텍스트 추가 검증 임베딩 왕복"), std::string::npos)
        << c.file << ": " << index->all_text();
    EXPECT_NE(index->all_text().find("OnPdf 2026 (M3)"), std::string::npos) << c.file;
    auto after = reopened->render_page(0, render);
    ASSERT_TRUE(after);
    ASSERT_EQ(after->pixels.size(), before->pixels.size());
    int diff = 0;
    for (std::size_t i = 0; i < before->pixels.size(); ++i)
      diff += before->pixels[i] != after->pixels[i];
    EXPECT_EQ(diff, 0) << c.file << ": 저장 전후 렌더가 같아야 한다";
    const auto after_objects = *reopened->text_objects(0);
    ASSERT_EQ(after_objects.size(), before_objects.size()) << c.file;
    for (std::size_t i = 0; i < before_objects.size(); ++i)
      EXPECT_EQ(after_objects[i].id, before_objects[i].id);
    auto check = engine::QpdfTools::check(target, c.password);
    EXPECT_TRUE(check) << c.file << ": " << (check ? "" : check.error().message);
    if (c.incremental) EXPECT_GT(reopened->signature_count(), 0) << "서명이 보존된다";
  }
}

// 텍스트 편집(#47): 이동·수정 뒤 저장 → 다시 열기 → 원점·원문·상자 id·줄 id 일치, 추출, qpdf. 옛
// 객체(box 마크 없음)도 이동 뒤 저장
TEST(Roundtrip, EditedTextSurvivesSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  edit::TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {60, 120};
  spec.size = 18;
  spec.utf8 = "한글 텍스트\n둘째 줄";
  spec.face = *face;
  edit::AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  edit::MoveObjectsCommand move(0, add.object_ids(), {40, 25});
  ASSERT_TRUE(move.execute(*doc));
  edit::ReplaceTextBoxCommand replace(0, add.box_id(), *face,
                                      std::string("저장 열기\n둘째 줄\n셋째"), 24.0, std::nullopt);
  ASSERT_TRUE(replace.execute(*doc));
  // 옛 객체 흉내 (box·text 마크 없음)
  engine::TextObjectsSpec legacy;
  {
    edit::TextBoxSpec l = spec;
    l.origin = {60, 400};
    l.utf8 = "회전 쪽";  // 테스트 폰트에 있는 글자만
    auto built = edit::build_text_objects_spec(l, "", {});
    ASSERT_TRUE(built);
    legacy = *built;
    legacy.write_box = false;
  }
  auto legacy_added = doc->add_text_objects(0, legacy);
  ASSERT_TRUE(legacy_added);
  ASSERT_TRUE(doc->move_page_objects(0, legacy_added->ids, {10, 10}));
  RenderOptions render;
  render.scale = 1.0f;
  auto before = doc->render_page(0, render);
  ASSERT_TRUE(before);
  const auto before_objects = *doc->text_objects(0);
  ScopedTempDir dir;
  const auto target = dir / "edited.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  const auto after_objects = *reopened->text_objects(0);
  ASSERT_EQ(after_objects.size(), before_objects.size());
  ASSERT_EQ(after_objects.size(), 4u);
  for (std::size_t i = 0; i < before_objects.size(); ++i) {
    EXPECT_EQ(after_objects[i].id, before_objects[i].id);
    EXPECT_EQ(after_objects[i].box, before_objects[i].box);
    EXPECT_EQ(after_objects[i].text, before_objects[i].text);
    EXPECT_NEAR(after_objects[i].baseline_origin.x, before_objects[i].baseline_origin.x, 0.5);
    EXPECT_NEAR(after_objects[i].baseline_origin.y, before_objects[i].baseline_origin.y, 0.5);
    EXPECT_NEAR(after_objects[i].font_size, before_objects[i].font_size, 0.01);
  }
  EXPECT_EQ(after_objects[0].box, add.box_id());
  EXPECT_EQ(after_objects[0].id, add.object_ids()[0]) << "첫 줄 id 재사용";
  EXPECT_EQ(after_objects[0].text, "저장 열기");
  EXPECT_NEAR(after_objects[0].baseline_origin.x, 100.0, 0.5) << "60 + 40 이동";
  EXPECT_EQ(after_objects[3].box, after_objects[3].id) << "옛 객체는 줄 하나가 상자";
  EXPECT_NEAR(after_objects[3].baseline_origin.x, 70.0, 0.5);
  auto index = reopened->load_text(0);
  ASSERT_TRUE(index);
  EXPECT_NE(index->all_text().find("저장 열기"), std::string::npos);
  EXPECT_NE(index->all_text().find("셋째"), std::string::npos);
  EXPECT_EQ(index->all_text().find("한글 텍스트"), std::string::npos);
  auto after = reopened->render_page(0, render);
  ASSERT_TRUE(after);
  int diff = 0;
  for (std::size_t i = 0; i < before->pixels.size(); ++i)
    diff += before->pixels[i] != after->pixels[i];
  EXPECT_EQ(diff, 0);
  auto check = engine::QpdfTools::check(target);
  EXPECT_TRUE(check) << (check ? "" : check.error().message);
  // 다시 연 문서에서도 편집할 수 있다 (폰트 캐시는 비어 새 서브셋)
  edit::RemoveTextBoxCommand remove(0, add.box_id(), *face);
  ASSERT_TRUE(remove.execute(*reopened));
  EXPECT_EQ(reopened->text_objects(0)->size(), 1u);
  ASSERT_TRUE(remove.undo(*reopened));
  EXPECT_EQ(reopened->text_objects(0)->size(), 4u);
}

// 이미지(#49): 픽셀·JPEG 추가, 기존 이미지(scanned.pdf) 크기·이동, 삭제 → 저장 → 다시 열기 →
// 객체·필터·마크·렌더·qpdf. 서명 증분 기존 줄 수정(#65): 원본 글꼴 재사용(CID 한글)·대체
// 글꼴(Helvetica)·삭제 → 저장 → 다시 열기 → 추출·마크·렌더 동일, 암호본 포함
TEST(Roundtrip, EditedLinesSurviveSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  struct Case {
    const char* file;
    const char* password;
    const char* target;
    const char* replacement;
    const char* removed;
  };
  const Case cases[] = {
      {"text-lines-basic.pdf", "", "Hello world line", "Hello saved line", "Delete me entirely"},
      {"text-lines-kern.pdf", "", "Char spaced line here", "Char spaced saved",
       "Plain line without spacing"},  // 자간 보존 (#77)
      {"text-lines-basic-enc.pdf", "user", "Hello world line", "Hello saved line",
       "Delete me entirely"},
      {"text-lines-type3.pdf", "", "한글 텍스트 줄", "줄 텍스트 한글", "ABAB"}};
  for (const Case& c : cases) {
    auto doc = PdfiumDocument::open(testdata(c.file), c.password);
    ASSERT_TRUE(doc) << c.file;
    auto find = [&](const char* needle) -> std::string {
      auto lines = doc->text_lines(0);
      EXPECT_TRUE(lines);
      for (const auto& l : *lines)
        if (l.text.find(needle) != std::string::npos) return l.id;
      return {};
    };
    const std::string target = find(c.target);
    ASSERT_FALSE(target.empty()) << c.file;
    edit::ReplaceTextLineCommand replace(0, target, std::string(c.replacement), std::nullopt,
                                         std::nullopt, *face);
    ASSERT_TRUE(replace.execute(*doc)) << c.file;
    const std::string removed = find(c.removed);
    ASSERT_FALSE(removed.empty()) << c.file;
    edit::RemoveTextLineCommand remove(0, removed);
    ASSERT_TRUE(remove.execute(*doc)) << c.file;
    // #69: 고친 상자의 크기·색 변경도 저장을 견딘다
    edit::ReplaceTextLineCommand format(0, replace.box(), std::nullopt, 20.0,
                                        engine::Color{0, 0, 200, 255}, *face);
    ASSERT_TRUE(format.execute(*doc)) << c.file;
    RenderOptions render;
    render.scale = 1.0f;
    auto before = doc->render_page(0, render);
    ASSERT_TRUE(before);
    const auto before_objects = *doc->text_objects(0);
    ScopedTempDir dir;
    const auto target_path = dir / "lines.pdf";
    auto saved = save_document_safely(*doc, target_path, every_page());
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target_path, c.password);
    ASSERT_TRUE(reopened) << c.file;
    const std::string text = reopened->load_text(0)->all_text();
    EXPECT_NE(text.find(c.replacement), std::string::npos) << c.file << ": " << text;
    EXPECT_EQ(text.find(c.target), std::string::npos) << c.file;
    EXPECT_EQ(text.find(c.removed), std::string::npos) << c.file;
    auto after = reopened->render_page(0, render);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->pixels, before->pixels) << c.file << ": 저장 전후 렌더가 같아야 한다";
    const auto after_objects = *reopened->text_objects(0);
    ASSERT_EQ(after_objects.size(), before_objects.size()) << c.file;
    for (std::size_t i = 0; i < before_objects.size(); ++i) {
      EXPECT_EQ(after_objects[i].id, before_objects[i].id);
      EXPECT_EQ(after_objects[i].original_font, before_objects[i].original_font);
      EXPECT_NEAR(after_objects[i].font_size, before_objects[i].font_size, 0.05);
      EXPECT_EQ(after_objects[i].color.b, before_objects[i].color.b);
    }
    EXPECT_NEAR(after_objects[0].font_size, 20.0, 0.05) << c.file;
    EXPECT_EQ(after_objects[0].color.b, 200) << c.file;
    auto check = engine::QpdfTools::check(target_path, c.password);
    ASSERT_TRUE(check) << c.file << ": " << check.error().message;
    EXPECT_TRUE(check->warnings.empty()) << c.file;
  }
}

// 서식 구간 보존 (#239): 구간을 지켜 고친 줄(임베딩 굵게·보통, 비임베딩 Helvetica-Bold·Helvetica
// 의 구간별 대체 글꼴) → 저장 → 다시 열기 → 구간·추출·렌더·qpdf, 다시 연 문서에서 상자 재수정
TEST(Roundtrip, PreservedRunsSurviveSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  struct Case {
    const char* file;
    const char* target;
    const char* replacement;
  };
  for (const Case c : {Case{"text-lines-runs.pdf", "한글 제목", "한글 제목 둘째 메모 작성자"},
                       Case{"text-lines-basic.pdf", "Bold start",
                            "Bold begin then regular end of the mixed line"}}) {
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc) << c.file;
    std::string target;
    std::size_t runs = 0;
    for (const auto& l : *doc->text_lines(0)) {
      if (l.text.find(c.target) == std::string::npos) continue;
      target = l.id;
      runs = l.runs.size();
    }
    ASSERT_EQ(runs, 2u) << c.file;
    edit::ReplaceTextLineCommand replace(
        0, target, std::string(c.replacement), std::nullopt, std::nullopt, *face,
        std::vector<std::shared_ptr<const edit::FontFace>>(runs, *face));
    ASSERT_TRUE(replace.execute(*doc)) << c.file;
    RenderOptions render;
    render.scale = 1.0f;
    auto before = doc->render_page(0, render);
    ASSERT_TRUE(before);
    ScopedTempDir dir;
    const auto target_path = dir / "runs.pdf";
    auto saved = save_document_safely(*doc, target_path, every_page());
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target_path);
    ASSERT_TRUE(reopened) << c.file;
    EXPECT_NE(reopened->load_text(0)->all_text().find(c.replacement), std::string::npos) << c.file;
    auto after = reopened->render_page(0, render);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->pixels, before->pixels) << c.file;
    auto box_runs = reopened->line_runs(0, replace.box());
    ASSERT_TRUE(box_runs) << c.file;
    EXPECT_EQ(box_runs->size(), 2u) << c.file;
    auto check = engine::QpdfTools::check(target_path);
    ASSERT_TRUE(check) << c.file << ": " << check.error().message;
    EXPECT_TRUE(check->warnings.empty()) << c.file;
    // 다시 연 문서에서 상자를 또 고친다 (구간이 마크로 남았다)
    edit::ReplaceTextLineCommand again(
        0, replace.box(), std::string(c.replacement) + " 셋째", std::nullopt, std::nullopt, *face,
        std::vector<std::shared_ptr<const edit::FontFace>>(2, *face));
    ASSERT_TRUE(again.execute(*reopened)) << c.file;
    EXPECT_EQ(again.run_count(), 2) << c.file;
    again.discard(*reopened);
  }
}

// 문단 리플로우 (#248): 임베딩 문단(굵은 낱말)·한글 양쪽 맞춤·비임베딩 Helvetica 문단을 고쳐 저장 →
// 다시 열기 → 추출·렌더·qpdf, 다시 연 문서에서 문단 상자를 또 고친다
TEST(Roundtrip, ReflowedParagraphsSurviveSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  for (const char* needle : {"quick brown", "한글 텍스트", "Plain Helvetica"}) {
    auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
    ASSERT_TRUE(doc);
    std::shared_ptr<const engine::TextParagraphInfo> para;
    for (const auto& l : *doc->text_lines(0))
      if (l.text.find(needle) != std::string::npos) para = l.paragraph;
    ASSERT_NE(para, nullptr) << needle;
    const std::string text = para->text + " 저장 열기";
    const std::vector<std::shared_ptr<const edit::FontFace>> faces(para->runs.size(), *face);
    edit::ReplaceParagraphCommand edit_cmd(0, para->id, text, std::nullopt, std::nullopt, *face,
                                           faces, true);
    ASSERT_TRUE(edit_cmd.execute(*doc)) << needle;
    RenderOptions render;
    render.scale = 1.0f;
    auto before = doc->render_page(0, render);
    ASSERT_TRUE(before);
    ScopedTempDir dir;
    const auto target_path = dir / "paragraph.pdf";
    auto saved = save_document_safely(*doc, target_path, every_page());
    ASSERT_TRUE(saved) << needle << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target_path);
    ASSERT_TRUE(reopened);
    auto after = reopened->render_page(0, render);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->pixels, before->pixels) << needle;
    auto again_info = reopened->text_paragraph(0, edit_cmd.box());
    ASSERT_TRUE(again_info) << needle;
    EXPECT_EQ(again_info->text, text) << needle;
    auto check = engine::QpdfTools::check(target_path);
    ASSERT_TRUE(check) << needle;
    EXPECT_TRUE(check->warnings.empty()) << needle;
    edit::ReplaceParagraphCommand again(0, edit_cmd.box(), text + " 회전", std::nullopt,
                                        std::nullopt, *face, faces, true);
    ASSERT_TRUE(again.execute(*reopened)) << needle;
    again.discard(*reopened);
  }
}

// #252: 늘어난 문단이 아래 내용(배율 CTM 안 글·이미지·사각형·Form)을 내린 뒤 저장 → 렌더 동일, qpdf
// 경고 없음, 내린 글의 줄을 다시 고칠 수 있다
TEST(Roundtrip, PushedParagraphSurvivesSave) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto doc = PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc);
  std::shared_ptr<const engine::TextParagraphInfo> para;
  for (const auto& l : *doc->text_lines(0))
    if (l.text.find("quick brown fox jumps over") != std::string::npos) para = l.paragraph;
  ASSERT_NE(para, nullptr);
  const std::vector<std::shared_ptr<const edit::FontFace>> faces(para->runs.size(), *face);
  edit::ReplaceParagraphCommand cmd(0, para->id,
                                    para->text + " while the paragraph wraps to the same width",
                                    std::nullopt, std::nullopt, *face, faces, false, true);
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  RenderOptions render;
  render.scale = 1.0f;
  auto before = doc->render_page(0, render);
  ASSERT_TRUE(before);
  ScopedTempDir dir;
  const auto target_path = dir / "pushed.pdf";
  auto saved = save_document_safely(*doc, target_path, every_page());
  ASSERT_TRUE(saved) << saved.error().message;
  auto check = engine::QpdfTools::check(target_path);
  ASSERT_TRUE(check);
  EXPECT_TRUE(check->warnings.empty());
  auto reopened = PdfiumDocument::open(target_path);
  ASSERT_TRUE(reopened);
  auto after = reopened->render_page(0, render);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->pixels, before->pixels);
  const engine::TextLineInfo* moved = nullptr;
  auto lines = reopened->text_lines(0);
  ASSERT_TRUE(lines);
  for (const auto& l : *lines)
    if (l.text.starts_with("Helvetica line below")) moved = &l;
  ASSERT_NE(moved, nullptr);
  ASSERT_TRUE(moved->editable) << moved->reason;
  edit::ReplaceTextLineCommand line(0, moved->id, std::string("Helvetica line moved down"),
                                    std::nullopt, std::nullopt, *face);
  auto edited = line.execute(*reopened);
  ASSERT_TRUE(edited) << edited.error().message;
  line.discard(*reopened);
  cmd.discard(*doc);
}

// #73: 비임베딩 줄을 CFF 대체 글꼴로 고쳐 저장 → 규격(FontFile3) 변환 뒤에도 렌더·추출 동일, 다시
// 열어 원본 글꼴로 재수정
TEST(Roundtrip, CffLinesSurviveSave) {
  auto cff = edit::FontFace::load(testdata("fonts") / "NotoSansCJKkr-subset.otf");
  ASSERT_TRUE(cff);
  EXPECT_TRUE((*cff)->is_cff());
  for (const char* file : {"text-lines-basic.pdf", "text-lines-basic-enc.pdf"}) {
    const std::string password = std::string(file).find("-enc") != std::string::npos ? "user" : "";
    auto doc = PdfiumDocument::open(testdata(file), password);
    ASSERT_TRUE(doc) << file;
    std::string target;
    for (const auto& l : *doc->text_lines(0))
      if (l.text.find("Hello world line") != std::string::npos) target = l.id;
    ASSERT_FALSE(target.empty()) << file;
    edit::ReplaceTextLineCommand replace(0, target, std::string("Hello 한글 CID"), std::nullopt,
                                         std::nullopt, *cff);
    ASSERT_TRUE(replace.execute(*doc)) << file;
    EXPECT_TRUE(replace.used_fallback());
    EXPECT_EQ(replace.fallback_family(), "NotoSansCJKkr-subset");
    ASSERT_EQ(doc->cff_font_keys().size(), 1u);
    RenderOptions render;
    render.scale = 1.0f;
    auto before = doc->render_page(0, render);
    ASSERT_TRUE(before);
    ScopedTempDir dir;
    const auto path = dir / "cff-lines.pdf";
    auto saved = save_document_safely(*doc, path, every_page());
    ASSERT_TRUE(saved) << file << ": " << saved.error().message;
    EXPECT_TRUE(saved->fonts_converted);
    auto census = engine::QpdfTools::font_census(path, password);
    ASSERT_TRUE(census) << census.error().message;
    EXPECT_EQ(census->fontfile2_otto, 0);
    EXPECT_EQ(census->fontfile3_opentype, 1);
    EXPECT_TRUE(census->charsets_identity);
    auto reopened = PdfiumDocument::open(path, password);
    ASSERT_TRUE(reopened) << file;
    auto after = reopened->render_page(0, render);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->pixels, before->pixels) << file;
    EXPECT_NE(reopened->load_text(0)->all_text().find("Hello 한글 CID"), std::string::npos);
    auto objects = reopened->text_objects(0);
    ASSERT_TRUE(objects);
    ASSERT_EQ(objects->size(), 1u);
    EXPECT_EQ((*objects)[0].font_name, "NotoSansCJKkr-subset");
    // 변환된 글꼴을 원본 글꼴로 재사용 (수술 없음)
    edit::ReplaceTextLineCommand again(0, (*objects)[0].box, std::string("CID 한글 Hello"),
                                       std::nullopt, std::nullopt, nullptr);
    ASSERT_TRUE(again.execute(*reopened)) << file;
    EXPECT_FALSE(again.used_fallback());
    auto check = engine::QpdfTools::check(path, password);
    ASSERT_TRUE(check) << check.error().message;
    EXPECT_TRUE(check->warnings.empty());
  }
}

TEST(Roundtrip, ImagesSurviveSave) {
  struct Case {
    const char* file;
    bool incremental;
  };
  for (const Case c :
       {Case{"simple.pdf", false}, Case{"scanned.pdf", false}, Case{"signed-dummy.pdf", true}}) {
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc) << c.file;
    engine::ImagePixels pixels;
    pixels.width = 20;
    pixels.height = 10;
    pixels.bgra.assign(20 * 10 * 4, 0);
    for (std::size_t k = 0; k < pixels.bgra.size(); k += 4) {
      pixels.bgra[k + 2] = 255;
      pixels.bgra[k + 3] = (k / 4) % 20 < 10 ? 255 : 0;
    }
    engine::ImageSpec png;
    png.source = pixels;
    png.rect = {40, 40, 100, 50};
    edit::AddImageCommand add_png(0, png);
    ASSERT_TRUE(add_png.execute(*doc)) << c.file;
    Bitmap gray;
    gray.width = gray.height = 16;
    gray.stride = 64;
    gray.pixels.assign(16 * 16 * 4, 128);
    auto jpeg = image::encode_jpeg(gray);
    ASSERT_TRUE(jpeg);
    engine::ImageSpec jpg;
    jpg.source = engine::JpegBytes{*jpeg, 16, 16};
    jpg.rect = {200, 200, 64, 64};
    edit::AddImageCommand add_jpg(0, jpg);
    ASSERT_TRUE(add_jpg.execute(*doc));
    edit::ResizeObjectCommand resize(0, add_jpg.object_id(), {200, 200, 64, 64},
                                     {210, 220, 128, 128});
    ASSERT_TRUE(resize.execute(*doc));
    std::string foreign_id;
    for (const auto& o : *doc->page_objects(0))
      if (o.kind == engine::ObjectKind::kImage && !o.marked) foreign_id = o.id;
    if (!foreign_id.empty()) {  // scanned.pdf: 기존 이미지를 줄이고 옮긴다
      edit::MoveObjectsCommand move(0, {foreign_id}, {0, 0});
      Rect before{};
      for (const auto& o : *doc->page_objects(0))
        if (o.id == foreign_id) before = o.bbox;
      edit::ResizeObjectCommand shrink(0, foreign_id, before,
                                       {before.x + 20, before.y + 20, before.w / 2, before.h / 2});
      ASSERT_TRUE(shrink.execute(*doc));
    }
    // 하나 더 넣고 지운다 (보관된 채 저장 — 저장 파일에는 없어야 한다)
    edit::AddImageCommand extra(0, png);
    ASSERT_TRUE(extra.execute(*doc));
    edit::RemoveObjectsCommand remove(0, {extra.object_id()});
    ASSERT_TRUE(remove.execute(*doc));
    RenderOptions render;
    render.scale = 1.0f;
    auto before_render = doc->render_page(0, render);
    ASSERT_TRUE(before_render);
    const auto before_objects = *doc->page_objects(0);
    ScopedTempDir dir;
    const auto target = dir / "images.pdf";
    engine::SaveOptions options = every_page();
    options.incremental = c.incremental;
    auto saved = save_document_safely(*doc, target, options);
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target);
    ASSERT_TRUE(reopened) << c.file;
    const auto after_objects = *reopened->page_objects(0);
    ASSERT_EQ(after_objects.size(), before_objects.size()) << c.file;
    for (std::size_t k = 0; k < after_objects.size(); ++k) {
      EXPECT_EQ(after_objects[k].id, before_objects[k].id) << c.file;
      EXPECT_NEAR(after_objects[k].bbox.x, before_objects[k].bbox.x, 0.5) << c.file;
      EXPECT_NEAR(after_objects[k].bbox.w, before_objects[k].bbox.w, 0.5) << c.file;
    }
    for (const auto& o : after_objects) {
      if (o.id == add_jpg.object_id()) EXPECT_EQ(o.filter, "DCTDecode") << c.file;
      if (o.id == add_png.object_id()) EXPECT_EQ(o.filter, "FlateDecode") << c.file;
      EXPECT_NE(o.id, extra.object_id()) << "지운 이미지는 저장되지 않는다";
    }
    auto after_render = reopened->render_page(0, render);
    ASSERT_TRUE(after_render);
    int diff = 0;
    for (std::size_t k = 0; k < before_render->pixels.size(); ++k)
      diff += before_render->pixels[k] != after_render->pixels[k];
    EXPECT_EQ(diff, 0) << c.file;
    auto check = engine::QpdfTools::check(target);
    EXPECT_TRUE(check) << c.file << ": " << (check ? "" : check.error().message);
    if (c.incremental) EXPECT_GT(reopened->signature_count(), 0);
  }
}

TEST(Roundtrip, EditingExistingAnnotationsKeepsOthers) {
  auto doc = PdfiumDocument::open(testdata("annotations.pdf"));
  ASSERT_TRUE(doc);
  edit::SetAnnotationColorCommand color(0, "#0", {0, 255, 0, 255});
  ASSERT_TRUE(color.execute(*doc));
  edit::RemoveAnnotationCommand remove(0, "#1");  // Square
  ASSERT_TRUE(remove.execute(*doc));
  RenderOptions render;
  render.scale = 0.5f;
  ASSERT_TRUE(doc->render_page(0, render));
  ScopedTempDir dir;
  const auto target = dir / "edited.pdf";
  ASSERT_TRUE(save_document_safely(*doc, target, every_page()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 5u);
  int links = 0, highlights = 0, squares = 0;
  for (const auto& a : *list) {
    links += a.kind == engine::AnnotationKind::kLink;
    highlights += a.kind == engine::AnnotationKind::kHighlight;
    squares += a.kind == engine::AnnotationKind::kSquare;
  }
  EXPECT_EQ(links, 3);
  EXPECT_EQ(highlights, 1);
  EXPECT_EQ(squares, 0);
  auto text = reopened->load_text(0);
  ASSERT_TRUE(text);
  EXPECT_EQ(text->char_count(), 222);  // 본문 텍스트 불변
  expect_qpdf_ok(dir, target);
}

// 서명 문서에 메모를 달고 증분 저장: 원본 바이트가 앞부분에 그대로
TEST(Roundtrip, SignedDocumentNoteSavesIncrementally) {
  auto doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(doc);
  const std::size_t before_count = doc->annotations(0)->size();  // 서명 위젯 주석이 이미 있다
  engine::AnnotationSpec note;
  note.kind = engine::AnnotationKind::kText;
  note.rect = {50, 50, 20, 20};
  note.contents = "서명 문서 메모";
  edit::AddAnnotationsCommand add({{0, note}});
  ASSERT_TRUE(add.execute(*doc));
  ScopedTempDir dir;
  const auto target = dir / "signed-note.pdf";
  SaveOptions options = every_page();
  options.incremental = true;
  ASSERT_TRUE(save_document_safely(*doc, target, options));
  const auto original = onpdf::test::read_bytes(testdata("signed-dummy.pdf"));
  const auto after = onpdf::test::read_bytes(target);
  ASSERT_GT(after.size(), original.size());
  EXPECT_TRUE(std::equal(original.begin(), original.end(), after.begin()));
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), before_count + 1);
  const auto* n = annot_by_id(*list, add.items()[0].second.id);
  ASSERT_NE(n, nullptr);
  EXPECT_EQ(n->contents, "서명 문서 메모");
  expect_qpdf_ok(dir, target);
}

// 병합 결과를 PDFium 으로 다시 열어 쪽 순서(텍스트)·첫 쪽 렌더·목차가 입력과 같다 (#37)
TEST(Roundtrip, MergedDocumentMatchesInputs) {
  ScopedTempDir dir;
  const auto out = dir / "merged.pdf";
  auto report = engine::QpdfTools::merge(
      {{testdata("bookmarks.pdf"), ""}, {testdata("simple.pdf"), ""}}, out);
  ASSERT_TRUE(report) << report.error().message;
  auto merged = PdfiumDocument::open(out);
  auto bookmarks = PdfiumDocument::open(testdata("bookmarks.pdf"));
  auto simple = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(merged && bookmarks && simple);
  ASSERT_EQ(merged->page_count(), 12);
  EXPECT_EQ(page_text(*merged, 0), page_text(*bookmarks, 0));
  EXPECT_EQ(page_text(*merged, 9), page_text(*bookmarks, 9));
  EXPECT_EQ(page_text(*merged, 10), page_text(*simple, 0));
  EXPECT_EQ(page_text(*merged, 11), page_text(*simple, 1));
  EXPECT_EQ(merged->load_outline()->size(), 15);
  RenderOptions render;
  render.scale = 0.5f;
  auto a = merged->render_page(10, render);
  auto b = simple->render_page(0, render);
  ASSERT_TRUE(a && b);
  EXPECT_LE(onpdf::test::different_fraction(*a, *b), onpdf::test::kMaxDifferentFraction);
  expect_qpdf_ok(dir, out);
}

TEST(Roundtrip, SplitPiecesMatchSource) {
  ScopedTempDir dir;
  const engine::StructureInput in{testdata("mixed-sizes.pdf"), ""};
  auto source = PdfiumDocument::open(in.path);
  ASSERT_TRUE(source);
  const auto ranges = onpdf::ranges_every(3, source->page_count());  // 7쪽 → 3개
  ASSERT_EQ(ranges.size(), 3u);
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    const auto out = dir.path() / ("piece-" + std::to_string(i) + ".pdf");
    ASSERT_TRUE(engine::QpdfTools::extract(in, ranges[i], out));
    auto piece = PdfiumDocument::open(out);
    ASSERT_TRUE(piece);
    ASSERT_EQ(piece->page_count(), ranges[i].last - ranges[i].first + 1);
    for (int p = 0; p < piece->page_count(); ++p) {
      const int src = ranges[i].first - 1 + p;
      EXPECT_NEAR(piece->page_size(p)->width, source->page_size(src)->width, 0.01)
          << "piece " << i << " page " << p;
      EXPECT_EQ(page_text(*piece, p), page_text(*source, src));
    }
    expect_qpdf_ok(dir, out);
  }
}

// 폼 채우기 (#51): 값 → 저장(전체·증분) → 다시 열기 값·렌더 일치, qpdf check
TEST(Roundtrip, FormValuesSurviveSave) {
  struct Case {
    const char* file;
    bool incremental;
  };
  for (const Case c : {Case{"form-fields.pdf", false}, Case{"form-fields.pdf", true},
                       Case{"form-acro.pdf", false}}) {
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc) << c.file;
    const bool fields = std::string(c.file) == "form-fields.pdf";
    edit::SetFormTextCommand name(0, {"name", 0}, "Kim Chulsoo");
    ASSERT_TRUE(name.execute(*doc)) << c.file;
    if (fields) {
      edit::SetFormTextCommand address(0, {"address", 0}, "Seoul\nGangnam-gu");
      ASSERT_TRUE(address.execute(*doc));
      edit::SetFormCheckedCommand agree(0, {"agree", 0}, true);
      ASSERT_TRUE(agree.execute(*doc));
      edit::SetFormCheckedCommand gender(0, {"gender", 1}, true);
      ASSERT_TRUE(gender.execute(*doc));
      edit::SetFormChoiceCommand subjects(0, {"subjects", 0}, {0, 3});
      ASSERT_TRUE(subjects.execute(*doc));
    } else {
      edit::SetFormChoiceCommand city(0, {"city", 0}, {2});
      ASSERT_TRUE(city.execute(*doc));
    }
    RenderOptions render;
    render.scale = 1.0f;
    auto before_render = doc->render_page(0, render);
    ASSERT_TRUE(before_render);
    const auto before_values = *doc->form_values();
    ScopedTempDir dir;
    const auto target = dir / "form.pdf";
    engine::SaveOptions options = every_page();
    options.incremental = c.incremental;
    auto saved = save_document_safely(*doc, target, options);
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    auto reopened = PdfiumDocument::open(target);
    ASSERT_TRUE(reopened) << c.file;
    EXPECT_EQ(*reopened->form_values(), before_values) << c.file;
    auto after_render = reopened->render_page(0, render);
    ASSERT_TRUE(after_render);
    int diff = 0;
    for (std::size_t k = 0; k < before_render->pixels.size(); ++k)
      diff += before_render->pixels[k] != after_render->pixels[k];
    EXPECT_EQ(diff, 0) << c.file;
    auto check = engine::QpdfTools::check(target);
    EXPECT_TRUE(check) << c.file << ": " << (check ? "" : check.error().message);
  }
}

// 추가 → 취소 → 저장 → 다시 열기: 취소한 텍스트의 폰트가 파일을 불리지 않는다 (#61)
TEST(Roundtrip, UndoneTextDoesNotBloatFile) {
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  struct Case {
    const char* file;
    const char* password;
  };
  const Case cases[] = {
      {"simple.pdf", ""}, {"korean-embedded.pdf", ""}, {"encrypted-aes256.pdf", "owner"}};
  for (const Case& c : cases) {
    auto doc = PdfiumDocument::open(testdata(c.file), c.password);
    ASSERT_TRUE(doc) << c.file;
    const auto original_text = doc->load_text(0);
    ASSERT_TRUE(original_text);
    edit::TextBoxSpec spec;
    spec.page = 0;
    spec.origin = {60, 120};
    spec.utf8 = "한글 텍스트 추가 검증\nOnPdf (M3)";
    spec.face = *face;
    edit::AddTextCommand add(spec);
    ASSERT_TRUE(add.execute(*doc)) << c.file;
    ASSERT_TRUE(add.undo(*doc)) << c.file;
    ScopedTempDir dir;
    const auto target = dir / "undone.pdf";
    auto saved = save_document_safely(*doc, target, every_page());
    ASSERT_TRUE(saved) << c.file << ": " << saved.error().message;
    EXPECT_TRUE(saved->fonts_cleaned) << c.file;
    EXPECT_LT(saved->bytes, std::filesystem::file_size(testdata(c.file)) + 2000) << c.file;
    auto reopened = PdfiumDocument::open(target, c.password);
    ASSERT_TRUE(reopened) << c.file;
    auto text = reopened->load_text(0);
    ASSERT_TRUE(text);
    EXPECT_EQ(text->all_text(), original_text->all_text()) << c.file;
    EXPECT_TRUE(reopened->text_objects(0)->empty()) << c.file;
    auto check = engine::QpdfTools::check(target, c.password);
    ASSERT_TRUE(check) << c.file << ": " << check.error().message;
    EXPECT_TRUE(check->warnings.empty()) << c.file;
  }
}

// 리댁션(#207): 글리프·이미지를 지우고 저장하면 다시 연 파일의 영역에 글자·이미지가 없고, 덮개가
// 그려지며, 되돌린 문서를 저장하면 원본 글이 그대로다. 증분 저장은 거절
TEST(Roundtrip, RedactionsSurviveSave) {
  auto doc = PdfiumDocument::open(testdata("redact-quote.pdf"));
  ASSERT_TRUE(doc);
  const std::string original = page_text(*doc, 0);
  auto index = doc->load_text(0);
  ASSERT_TRUE(index);
  Rect mark;
  for (const auto& ch : index->chars) {
    if (ch.code == U'한' || ch.code == U'글') mark = mark.united(ch.box);
  }
  ASSERT_FALSE(mark.empty());
  edit::ApplyRedactionsCommand cmd({{0, mark}}, {});
  ASSERT_TRUE(cmd.execute(*doc)) << "redact";
  EXPECT_EQ(cmd.result().glyphs(), 2);
  ScopedTempDir dir;
  const auto target = dir / "redacted.pdf";
  SaveOptions incremental = every_page();
  incremental.incremental = true;
  EXPECT_FALSE(save_document_safely(*doc, dir / "incremental.pdf", incremental));
  auto saved = save_document_safely(*doc, target, every_page());
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(target);
  ASSERT_TRUE(reopened);
  const std::string text = page_text(*reopened, 0);
  EXPECT_EQ(text.find("한글"), std::string::npos) << text;
  EXPECT_NE(text.find("텍스트 줄"), std::string::npos) << text;
  EXPECT_NE(text.find("Plain line that stays"), std::string::npos) << text;
  auto after = reopened->load_text(0);
  ASSERT_TRUE(after);
  for (const auto& ch : after->chars)
    if (!ch.box.empty()) EXPECT_FALSE(ch.box.intersects(mark)) << "글자가 영역에 남았다";
  RenderOptions render;
  render.scale = 1.0f;
  auto bitmap = reopened->render_page(0, render);
  ASSERT_TRUE(bitmap);
  const auto* px = bitmap->row(static_cast<int>(mark.y + mark.h / 2)) +
                   static_cast<int>(mark.x + mark.w / 2) * 4;
  EXPECT_EQ(px[0], 0);
  EXPECT_EQ(px[1], 0);
  EXPECT_EQ(px[2], 0);
  expect_qpdf_ok(dir, target);
  onpdf::test::expect_roundtrip(target, "", "redacted.pdf");
  // 되돌리기 → 저장 → 원본 글 그대로
  ASSERT_TRUE(cmd.undo(*doc));
  const auto restored = dir / "restored.pdf";
  ASSERT_TRUE(save_document_safely(*doc, restored, every_page()));
  auto reopened2 = PdfiumDocument::open(restored);
  ASSERT_TRUE(reopened2);
  EXPECT_EQ(page_text(*reopened2, 0), original);
}

// 복구 저장 (#281): 손상 입력의 복구 사본이 PDFium 으로 다시 열리고 왕복(저장·비교·qpdf)이 맞다 —
// repair_file_safely 는 PDFium 없이 돌므로 PDFium 재열기 검증은 여기서 맡는다 (설계 결정)
TEST(Roundtrip, RepairedCopyRoundtrips) {
  ScopedTempDir dir;
  for (const char* name : {"bad-xref.pdf", "garbage-header.pdf"}) {
    const auto copy = dir.path() / ("repaired-" + std::string(name));
    std::vector<std::string> warnings;
    auto saved = engine::repair_file_safely({testdata(name), ""}, copy, {}, {}, &warnings);
    ASSERT_TRUE(saved) << name << ": " << saved.error().message;
    EXPECT_FALSE(warnings.empty()) << name;
    onpdf::test::expect_roundtrip(copy, "", "repaired " + std::string(name));
  }
}

}  // namespace
}  // namespace onpdf::engine

// 렌더링 회귀 테스트: testdata/*.pdf 를 그려 testdata/expected/*.png 와 비교한다.
//
// 기준 이미지 갱신: ONPDF_UPDATE_REFERENCES=1 로 실행하면 현재 결과를 기준으로 덮어쓴다.
// 비교 허용치는 tests/test_support.h 의 expect_bitmap_matches_png 참고.

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/render_process.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/page_decoration_command.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_line_commands.h"

#include "../test_support.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <gtest/gtest.h>
#include <string>

namespace onpdf {
namespace {

using engine::AnnotationKind;
using engine::AnnotationSpec;
using engine::Color;
using engine::kAnnotFlagNoRotate;
using engine::kAnnotFlagNoZoom;
using engine::kAnnotFlagPrint;
using engine::PdfiumDocument;
using engine::RenderOptions;
using onpdf::test::expect_bitmap_matches_png;
using onpdf::test::testdata;

struct RenderCase {
  const char* pdf;
  int page;
  float scale;
  const char* expected;
  bool printing = false;  // FPDF_PRINTING (인쇄 플래그 주석 규칙)
  int rotation = 0;
  bool dark_paper = false;  // 어두운 종이 (#479) — 기본 색
};

bool update_references() {
  const char* v = std::getenv("ONPDF_UPDATE_REFERENCES");
  return v != nullptr && std::string(v) == "1";
}

void expect_matches_reference(const RenderCase& c) {
  auto doc = PdfiumDocument::open(testdata(c.pdf));
  ASSERT_TRUE(doc) << doc.error().message;
  RenderOptions options;
  options.scale = c.scale;
  options.printing = c.printing;
  options.rotation = c.rotation;
  if (c.dark_paper) options.dark_paper = engine::DarkPaper{};
  auto actual = doc->render_page(c.page, options);
  ASSERT_TRUE(actual) << actual.error().message;

  const auto expected_path = testdata("expected") / c.expected;
  if (update_references()) {
    auto written = image::write_png(*actual, expected_path);
    ASSERT_TRUE(written) << written.error().message;
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  expect_bitmap_matches_png(*actual, expected_path, c.expected);
}

// 기준 PNG 와 비교하는 쪽 렌더 전부 — 아래 개별 TEST 와 같은 목록. 자식 프로세스 경로(#137)도
// 같은 기준을 지켜야 한다
constexpr RenderCase kReferenceCases[] = {
    {"simple.pdf", 0, 1.0f, "simple-p0.png"},
    {"simple.pdf", 1, 0.5f, "simple-p1.png"},
    {"korean-embedded.pdf", 0, 1.0f, "korean-embedded-p0.png"},
    {"scanned.pdf", 0, 0.5f, "scanned-p0.png"},
    {"form-acro.pdf", 0, 1.0f, "form-acro-p0.png"},
    {"annotations.pdf", 0, 1.0f, "annotations-p0.png"},
    {"annotation-replies.pdf", 0, 1.0f, "annotation-replies-p0.png"},  // 답글 아이콘 없음 (#389)
    {"annotation-reply-icons.pdf", 0, 1.0f,
     "annotation-reply-icons-p0.png"},  // 기본은 그린다 (#417)
    {"annotation-freetext.pdf", 0, 1.0f, "annotation-freetext-p0.png"},  // 외부 상자 4종 (#390)
    {"annotation-lines.pdf", 0, 1.0f, "annotation-lines-p0.png"},  // 외부 선 5종 (#391)
    {"annotation-stamps.pdf", 0, 1.0f, "annotation-stamps-p0.png"},  // 외부 도장 3종 (#392)
    {"mixed-sizes.pdf", 5, 0.5f, "mixed-sizes-p5.png"},
    {"print-flags.pdf", 0, 0.5f, "print-flags-p0-screen.png"},
    {"print-flags.pdf", 0, 0.5f, "print-flags-p0-print.png", true},
    {"simple.pdf", 1, 0.5f, "simple-p1-rot270.png", true, 270},
    // 어두운 종이 (#479): 그림은 원래 색, 폼 위젯(FFLDraw)·주석 AP 도 같이 바뀐다
    {"dark-paper.pdf", 0, 1.0f, "dark-paper-p0-dark.png", false, 0, true},
    {"form-acro.pdf", 0, 1.0f, "form-acro-p0-dark.png", false, 0, true},
    {"annotations.pdf", 0, 1.0f, "annotations-p0-dark.png", false, 0, true},
    {"annotation-stamps.pdf", 0, 1.0f, "annotation-stamps-p0-dark.png", false, 0, true},
};

// 렌더 자식 프로세스(#137)로 그려도 기준 PNG 와 같다 — 자식은 이 테스트 바이너리 자신
// (render_test_main.cpp 의 --render-child 분기). 자식은 자기 PdfiumLibrary(내장 글꼴만)를 만든다
TEST(RenderRegression, ChildProcessMatchesReferences) {
  if (update_references()) GTEST_SKIP() << "reference update runs in-process only";
  engine::RenderProcess::Options options;
  options.exe = std::filesystem::absolute(::testing::internal::GetArgvs().front());
  options.use_system_fonts = false;
  engine::RenderProcess process(options);
  std::string current_pdf;
  for (const RenderCase& c : kReferenceCases) {
    if (current_pdf != c.pdf) {
      process.open(testdata(c.pdf), "");
      current_pdf = c.pdf;
    }
    RenderOptions o;
    o.scale = c.scale;
    o.printing = c.printing;
    o.rotation = c.rotation;
    if (c.dark_paper) o.dark_paper = engine::DarkPaper{};
    std::promise<Result<Bitmap>> promise;
    auto future = promise.get_future();
    process.render_page(c.page, o, engine::Priority::kNormal,
                        [&promise](Result<Bitmap> r) { promise.set_value(std::move(r)); });
    ASSERT_EQ(future.wait_for(std::chrono::seconds(60)), std::future_status::ready) << c.expected;
    auto actual = future.get();
    ASSERT_TRUE(actual) << c.expected << ": " << actual.error().message;
    expect_bitmap_matches_png(*actual, testdata("expected") / c.expected, c.expected);
  }
  EXPECT_EQ(process.stats().restarts, 0);
}

TEST(RenderRegression, DarkPaper) {
  for (const RenderCase& c : kReferenceCases)
    if (c.dark_paper) expect_matches_reference(c);
}

TEST(RenderRegression, SimplePage0) {
  expect_matches_reference({"simple.pdf", 0, 1.0f, "simple-p0.png"});
}

TEST(RenderRegression, SimplePage1Landscape) {
  expect_matches_reference({"simple.pdf", 1, 0.5f, "simple-p1.png"});
}

// 한글 CID 폰트 임베딩 — 서브셋 TrueType 이 들어 있어 플랫폼 무관하게 같은 결과
TEST(RenderRegression, KoreanEmbeddedFont) {
  expect_matches_reference({"korean-embedded.pdf", 0, 1.0f, "korean-embedded-p0.png"});
}

TEST(RenderRegression, ScannedImagePage) {
  expect_matches_reference({"scanned.pdf", 0, 0.5f, "scanned-p0.png"});
}

TEST(RenderRegression, AcroFormWidgets) {
  expect_matches_reference({"form-acro.pdf", 0, 1.0f, "form-acro-p0.png"});
}

TEST(RenderRegression, Annotations) {
  expect_matches_reference({"annotations.pdf", 0, 1.0f, "annotations-p0.png"});
}

// 답글·검토 상태 주석(#389): 빈 AP 라 부모 주석만 보이고 답글 아이콘은 그려지지 않는다
TEST(RenderRegression, AnnotationReplies) {
  expect_matches_reference({"annotation-replies.pdf", 0, 1.0f, "annotation-replies-p0.png"});
}

// 다른 프로그램의 FreeText 상자 4종(#390): AP 없는 상자는 PDFium 의 /Helv 자동 AP(배경 /C·테두리
// /BS·글자 /DA), AP 있는 상자는 그 AP 그대로
TEST(RenderRegression, FreeTextBoxes) {
  expect_matches_reference({"annotation-freetext.pdf", 0, 1.0f, "annotation-freetext-p0.png"});
}

// 다른 프로그램의 선·화살표 5종(#391): AP 있는 넷은 그 AP 그대로, AP 없는 선(ln-noap)은 PDFium 이
// 그리지 않는다 — 기준 이미지에 없는 것이 기대값(엔진이 만든 선은 우리 AP 라 늘 그려진다)
TEST(RenderRegression, LineAnnotations) {
  expect_matches_reference({"annotation-lines.pdf", 0, 1.0f, "annotation-lines-p0.png"});
}

// 다른 프로그램의 도장 3종(#392): 이미지 AP·벡터 AP 는 그 AP 그대로(/CA 0.6 은 반투명), AP 없는
// 이름만 도장(st-name-only)은 PDFium 이 그리지 않는다 — 기준 이미지에 없는 것이 기대값
TEST(RenderRegression, StampAnnotations) {
  expect_matches_reference({"annotation-stamps.pdf", 0, 1.0f, "annotation-stamps-p0.png"});
}

// Reader 가 붙인 답글 아이콘 AP(#417): hide_replies 를 끈 기본 렌더(CLI·기준 이미지)는 PDFium
// 그대로 그린다 — 숨기는 쪽은 reply_hiding_test 가 본다
TEST(RenderRegression, AnnotationReplyIconsDrawnByDefault) {
  expect_matches_reference(
      {"annotation-reply-icons.pdf", 0, 1.0f, "annotation-reply-icons-p0.png"});
}

// /Rotate 90 쪽: 가로·세로가 바뀐 비트맵
TEST(RenderRegression, RotatedPage) {
  expect_matches_reference({"mixed-sizes.pdf", 5, 0.5f, "mixed-sizes-p5.png"});
}

// 인쇄 플래그: 화면 렌더는 녹색(화면 전용)만, 인쇄 렌더는 빨강(인쇄 전용)만
TEST(RenderRegression, PrintFlagsScreen) {
  expect_matches_reference({"print-flags.pdf", 0, 0.5f, "print-flags-p0-screen.png"});
}

TEST(RenderRegression, PrintFlagsPrint) {
  expect_matches_reference({"print-flags.pdf", 0, 0.5f, "print-flags-p0-print.png", true});
}

// 인쇄 자동 회전: 가로 쪽을 반시계 90° 로 렌더
TEST(RenderRegression, PrintRotatedLandscape) {
  expect_matches_reference({"simple.pdf", 1, 0.5f, "simple-p1-rot270.png", true, 270});
}

// 편집 → 저장 → 다시 열기: 회전해 저장한 쪽이 다른 뷰어와 같은 모양으로 그려진다 (#31)
TEST(RenderRegression, RotatedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_TRUE(doc->set_page_rotation(0, 1));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "rotated.pdf";
  auto saved = engine::save_document_safely(*doc, saved_path, {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 0.5f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-rotated-saved.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-rotated-saved.png");
}

// 쪽 이동(마지막 쪽을 맨 앞으로) 뒤 저장한 문서의 첫 쪽: 저장이 쪽 순서를 보존한다
TEST(RenderRegression, MovedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("mixed-sizes.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_TRUE(doc->move_pages({6}, 0));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "moved.pdf";
  auto saved = engine::save_document_safely(*doc, saved_path, {});
  ASSERT_TRUE(saved) << saved.error().message;
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  ASSERT_EQ(reopened->page_count(), 7);
  RenderOptions options;
  options.scale = 0.5f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "mixed-sizes-p0-moved-saved.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "mixed-sizes-p0-moved-saved.png");
}

// 주석 5종(하이라이트·밑줄·취소선·메모·펜)을 달아 저장한 문서의 첫 쪽: PDFium 이 만든 모양이 기준과
// 같다
TEST(RenderRegression, AnnotatedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  const int n = text->char_count();
  auto markup = [&](AnnotationKind kind, int from, int to, Color color) {
    AnnotationSpec s;
    s.kind = kind;
    s.quads = text->selection_rects({std::min(from, n), std::min(to, n)});
    s.color = color;
    ASSERT_TRUE(doc->add_annotation(0, s));
  };
  markup(AnnotationKind::kHighlight, 0, 8, {255, 255, 0, 255});
  markup(AnnotationKind::kUnderline, 10, 18, {0, 0, 255, 255});
  markup(AnnotationKind::kStrikeOut, 20, 28, {255, 0, 0, 255});
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {420, 80, 20, 20};
  note.flags = kAnnotFlagPrint | kAnnotFlagNoZoom | kAnnotFlagNoRotate;
  note.color = {255, 200, 0, 255};
  note.contents = "메모";
  ASSERT_TRUE(doc->add_annotation(0, note));
  AnnotationSpec ink;
  ink.kind = AnnotationKind::kInk;
  ink.ink = {{{100, 400}, {140, 380}, {180, 400}, {220, 380}, {260, 400}}};
  ink.rect = {98, 378, 164, 24};
  ink.border_width = 2.0;
  ink.color = {200, 0, 120, 255};
  ASSERT_TRUE(doc->add_annotation(0, ink));
  AnnotationSpec square;  // 도형 (#39): 두께 4, 반투명 빨강, 채움 없음
  square.kind = AnnotationKind::kSquare;
  square.rect = {80, 450, 180, 100};
  square.border_width = 4.0;
  square.color = {255, 0, 0, 128};
  ASSERT_TRUE(doc->add_annotation(0, square));
  AnnotationSpec circle;  // 두께 2, 파랑, 연한 채움
  circle.kind = AnnotationKind::kCircle;
  circle.rect = {300, 450, 120, 120};
  circle.border_width = 2.0;
  circle.color = {0, 0, 255, 255};
  circle.interior = Color{220, 230, 255, 255};
  ASSERT_TRUE(doc->add_annotation(0, circle));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "annotated.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-annotated.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-annotated.png");
}

// 텍스트 추가(#45): 서브셋 임베딩 폰트만으로(시스템 폰트 없음) 한글·영문이 그려진다. 저장 → 다시
// 열어 렌더
TEST(RenderRegression, TextAddedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  edit::TextBoxSpec big;
  big.page = 0;
  big.origin = {72, 420};
  big.size = 24;
  big.color = {0, 0, 0, 255};
  big.utf8 = "한글 텍스트 추가\n둘째 줄 임베딩";
  big.face = *face;
  edit::AddTextCommand add_big(big);
  ASSERT_TRUE(add_big.execute(*doc));
  edit::TextBoxSpec small = big;
  small.origin = {72, 520};
  small.size = 12;
  small.color = {200, 0, 0, 255};
  small.utf8 = "OnPdf 2026 빨강 12pt";
  edit::AddTextCommand add_small(small);
  ASSERT_TRUE(add_small.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "text-added.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-text-added.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-text-added.png");
}

// 텍스트 편집(#47): 추가 → 이동(60, 40) → 크기 36·빨강으로 수정 → 저장 → 다시 열어 렌더
TEST(RenderRegression, TextEditedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  edit::TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {72, 420};
  spec.size = 24;
  spec.utf8 = "한글 텍스트 추가\n둘째 줄 임베딩";
  spec.face = *face;
  edit::AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  edit::MoveObjectsCommand move(0, add.object_ids(), {60, 40});
  ASSERT_TRUE(move.execute(*doc));
  edit::ReplaceTextBoxCommand replace(0, add.box_id(), *face, std::string("저장 열기"), 36.0,
                                      engine::Color{200, 0, 0, 255});
  ASSERT_TRUE(replace.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "text-edited.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-text-edited.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-text-edited.png");
}

// 기존 줄 수정(#65): Tc/Tw·굵게 섞인 줄은 그대로 두고 "Hello world line" 을 대체 글꼴로 고치고
// "Delete me entirely" 를 지운다 → 저장 → 다시 열어 렌더 (원본 스트림이 재생성되지 않았음을 기준
// PNG 가 증명한다)
TEST(RenderRegression, LineEditedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto find = [&](const char* needle) -> std::string {
    auto lines = doc->text_lines(0);
    EXPECT_TRUE(lines);
    for (const auto& l : *lines)
      if (l.text.find(needle) != std::string::npos) return l.id;
    return {};
  };
  edit::ReplaceTextLineCommand replace(0, find("Hello world line"),
                                       std::string("Hello edited line"), std::nullopt, std::nullopt,
                                       *face);
  ASSERT_TRUE(replace.execute(*doc));
  edit::RemoveTextLineCommand remove(0, find("Delete me entirely"));
  ASSERT_TRUE(remove.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "line-edited.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "text-lines-basic-p0-line-edited.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path,
                                         "text-lines-basic-p0-line-edited.png");
}

// 서식 구간 보존(#239): 굵게·보통 구간 줄의 글을 늘리고, 크기 구간 줄을 키우고, 색 구간 줄을
// 파랑으로, 구간별 자간 줄(#242)의 글을 늘림 → 저장 → 다시 열어 렌더. 임베딩 글꼴만이라 플랫폼과
// 무관하다
TEST(RenderRegression, RunsPreservedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto line = [&](const char* needle) -> engine::TextLineInfo {
    auto lines = doc->text_lines(0);
    EXPECT_TRUE(lines);
    for (const auto& l : *lines)
      if (l.text.find(needle) != std::string::npos) return l;
    return {};
  };
  auto faces = [&](const engine::TextLineInfo& l) {
    return std::vector<std::shared_ptr<const edit::FontFace>>(l.runs.size(), *face);
  };
  const auto bold = line("한글 제목");
  edit::ReplaceTextLineCommand text(0, bold.id, std::string("한글 제목 둘째 메모 작성자"),
                                    std::nullopt, std::nullopt, *face, faces(bold));
  ASSERT_TRUE(text.execute(*doc));
  const auto sizes = line("첫째");
  edit::ReplaceTextLineCommand size(0, sizes.id, std::nullopt, 18.0, std::nullopt, *face,
                                    faces(sizes));
  ASSERT_TRUE(size.execute(*doc));
  const auto colors = line("빨강");
  edit::ReplaceTextLineCommand color(0, colors.id, std::nullopt, std::nullopt,
                                     engine::Color{0, 0, 200, 255}, *face, faces(colors));
  ASSERT_TRUE(color.execute(*doc));
  const auto spaced = line("저장 열기");  // 구간별 자간 (#242)
  edit::ReplaceTextLineCommand spacing(0, spaced.id, std::string("저장 열기 회전 쪽 입력 저장"),
                                       std::nullopt, std::nullopt, *face, faces(spaced));
  ASSERT_TRUE(spacing.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "runs.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "text-lines-runs-p0-edited.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "text-lines-runs-p0-edited.png");
}

// 문단 리플로우(#248): 영문 문단에 문장을 늘리고(굵은 낱말·들여쓰기 유지), 한글 양쪽 맞춤 문단을
// 고침 → 저장 → 다시 열어 렌더. 임베딩 글꼴만이라 플랫폼과 무관하다
TEST(RenderRegression, ParagraphReflowedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto paragraph = [&](const char* needle) -> std::shared_ptr<const engine::TextParagraphInfo> {
    auto lines = doc->text_lines(0);
    EXPECT_TRUE(lines);
    for (const auto& l : *lines)
      if (l.text.find(needle) != std::string::npos) return l.paragraph;
    return nullptr;
  };
  auto faces = [&](const engine::TextParagraphInfo& p) {
    return std::vector<std::shared_ptr<const edit::FontFace>>(p.runs.size(), *face);
  };
  const auto english = paragraph("quick brown");
  ASSERT_NE(english, nullptr);
  edit::ReplaceParagraphCommand first(0, english->id,
                                      english->text + " And one more sentence to wrap.",
                                      std::nullopt, std::nullopt, *face, faces(*english), true);
  ASSERT_TRUE(first.execute(*doc));
  const auto korean = paragraph("한글 텍스트");
  ASSERT_NE(korean, nullptr);
  edit::ReplaceParagraphCommand second(0, korean->id, "둘째 " + korean->text, std::nullopt,
                                       std::nullopt, *face, faces(*korean), true);
  ASSERT_TRUE(second.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "paragraphs.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "text-paragraphs-p0-reflowed.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "text-paragraphs-p0-reflowed.png");
}

// 문단 리플로우 2차 (#252): 가운데·오른쪽 맞춤 문단을 고치고, 늘어난 왼쪽 문단이 아래 내용을 내린다
TEST(RenderRegression, AlignedAndPushedParagraphsAfterSave) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  auto paragraph = [&](const char* needle) -> std::shared_ptr<const engine::TextParagraphInfo> {
    auto lines = doc->text_lines(0);
    EXPECT_TRUE(lines);
    for (const auto& l : *lines)
      if (l.text.find(needle) != std::string::npos) return l.paragraph;
    return nullptr;
  };
  auto faces = [&](const engine::TextParagraphInfo& p) {
    return std::vector<std::shared_ptr<const edit::FontFace>>(p.runs.size(), *face);
  };
  std::vector<std::unique_ptr<edit::ReplaceParagraphCommand>> done;
  const auto run = [&](const char* needle, const std::string& extra, bool push) {
    const auto p = paragraph(needle);
    ASSERT_NE(p, nullptr) << needle;
    auto cmd = std::make_unique<edit::ReplaceParagraphCommand>(
        0, p->id, p->text + extra, std::nullopt, std::nullopt, *face, faces(*p), !push, push);
    auto r = cmd->execute(*doc);
    ASSERT_TRUE(r) << needle << ": " << r.error().message;
    done.push_back(std::move(cmd));
  };
  run("the lazy dog when", " over the lazy dog", false);
  run("and ends.", " over the lazy dog", false);
  run("quick brown fox jumps over", " while the paragraph wraps to the same width again", true);
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "flow.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "text-paragraphs-flow-p0-edited.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path,
                                         "text-paragraphs-flow-p0-edited.png");
  for (auto& cmd : done) cmd->discard(*doc);
}

// 이미지(#49): 투명 PNG(파란 사각형 위) + JPEG → 이동·크기 조절 → 저장 → 다시 열어 렌더
TEST(RenderRegression, ImageAddedAndSavedPage) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  engine::ImagePixels alpha;
  alpha.width = 64;
  alpha.height = 48;
  alpha.bgra.resize(64 * 48 * 4);
  for (int y = 0; y < 48; ++y)
    for (int x = 0; x < 64; ++x) {
      std::uint8_t* px = alpha.bgra.data() + (y * 64 + x) * 4;
      if (x < 32) {
        px[0] = 0;
        px[1] = 0;
        px[2] = 255;
        px[3] = 255;
      } else if (y < 16) {
        px[0] = 0;
        px[1] = 160;
        px[2] = 0;
        px[3] = 128;
      } else {
        px[0] = px[1] = px[2] = px[3] = 0;
      }
    }
  engine::ImageSpec png;
  png.source = alpha;
  png.rect = {72, 162, 200, 150};
  edit::AddImageCommand add_png(0, png);
  ASSERT_TRUE(add_png.execute(*doc));
  Bitmap green;
  green.width = 80;
  green.height = 60;
  green.stride = 80 * 4;
  green.pixels.resize(80 * 60 * 4);
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 80; ++x) {
      std::uint8_t* px = green.pixels.data() + (y * 80 + x) * 4;
      px[0] = static_cast<std::uint8_t>(x * 3);
      px[1] = 160;
      px[2] = static_cast<std::uint8_t>(y * 4);
      px[3] = 255;
    }
  auto jpeg = image::encode_jpeg(green, 90);
  ASSERT_TRUE(jpeg);
  engine::ImageSpec jpg;
  jpg.source = engine::JpegBytes{*jpeg, 80, 60};
  jpg.rect = {320, 420, 160, 120};
  edit::AddImageCommand add_jpg(0, jpg);
  ASSERT_TRUE(add_jpg.execute(*doc));
  edit::MoveObjectsCommand move(0, {add_jpg.object_id()}, {-20, 60});
  ASSERT_TRUE(move.execute(*doc));
  edit::ResizeObjectCommand resize(0, add_jpg.object_id(), {300, 480, 160, 120},
                                   {300, 480, 200, 150});
  ASSERT_TRUE(resize.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved_path = dir / "image-added.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved_path, {}));
  auto reopened = PdfiumDocument::open(saved_path);
  ASSERT_TRUE(reopened) << reopened.error().message;
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = reopened->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-image-added.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-image-added.png");
}

// 회전(90°)된 쪽에 넣은 텍스트: 화면 기준으로 바로 선다
TEST(RenderRegression, RotatedPageTextAdded) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_TRUE(doc->set_page_rotation(0, 1));
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  edit::TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {100, 100};
  spec.size = 24;
  spec.utf8 = "회전 쪽 텍스트";
  spec.face = *face;
  edit::AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = doc->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "rotated-p0-text-added.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "rotated-p0-text-added.png");
}

// 쪽 꾸밈 (#260): 쪽 번호·머리말·꼬리말·반투명 45° 워터마크를 세로·회전·가로·CropBox 쪽에 넣고
// 저장 → 다시 연 렌더 (보이는 쪽 기준 자리, 알파 ExtGState)
TEST(RenderRegression, PageDecorationsAfterSave) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  edit::PageDecorationSpec spec;
  spec.number = true;
  spec.number_format = "- {page} -";
  spec.texts[0] = "한글 제목";
  spec.texts[5] = "{page} / {pages}";
  spec.watermark = "DRAFT";
  spec.watermark_color = {255, 0, 0, 64};
  edit::ApplyPageDecorationsCommand apply(spec, *face, {});
  ASSERT_TRUE(apply.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved = dir / "deco.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved, {}));
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  RenderOptions options;
  options.scale = 1.0f;
  for (int page = 0; page < reopened->page_count(); ++page) {
    auto actual = reopened->render_page(page, options);
    ASSERT_TRUE(actual) << actual.error().message;
    const std::string name = "deco-pages-p" + std::to_string(page) + "-decorated.png";
    const auto expected_path = testdata("expected") / name;
    if (update_references()) {
      ASSERT_TRUE(image::write_png(*actual, expected_path));
      continue;
    }
    expect_bitmap_matches_png(*actual, expected_path, name.c_str());
  }
  apply.discard(*doc);
}

// 이미지 워터마크 + 로마 숫자 (#268): 투명 타원 이미지(공유 Form XObject, 40%, 20°)와 "- iv -"
// 꼬리말을 세로·회전·가로·CropBox 쪽에 넣고 저장 → 다시 연 렌더
TEST(RenderRegression, ImageWatermarkAfterSave) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  auto face = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  engine::ImagePixels px;
  px.width = 100;
  px.height = 60;
  px.bgra.resize(100 * 60 * 4);
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 100; ++x) {
      const double dx = (x - 49.5) / 50.0, dy = (y - 29.5) / 30.0;
      std::uint8_t* p = &px.bgra[static_cast<std::size_t>((y * 100 + x) * 4)];
      p[0] = static_cast<std::uint8_t>(x * 2);
      p[1] = 0;
      p[2] = 230;
      p[3] = dx * dx + dy * dy < 1.0 ? 255 : 0;
    }
  auto source = std::make_shared<const edit::DecorationImageSource>(std::move(px));
  edit::PageDecorationSpec spec;
  spec.number = true;
  spec.number_format = "- {page:roman} -";
  edit::DecorationImageRef ref;
  ref.fingerprint = edit::image_fingerprint(*source);
  ref.width_px = 100;
  ref.height_px = 60;
  ref.angle = 20;
  ref.opacity = 40;
  spec.image = ref;
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand apply(spec, *face, {}, options);
  ASSERT_TRUE(apply.execute(*doc));
  onpdf::test::ScopedTempDir dir;
  const auto saved = dir / "image.pdf";
  ASSERT_TRUE(engine::save_document_safely(*doc, saved, {}));
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  RenderOptions options1;
  options1.scale = 1.0f;
  for (int page = 0; page < reopened->page_count(); ++page) {
    auto actual = reopened->render_page(page, options1);
    ASSERT_TRUE(actual) << actual.error().message;
    const std::string name = "deco-pages-p" + std::to_string(page) + "-image.png";
    const auto expected_path = testdata("expected") / name;
    if (update_references()) {
      ASSERT_TRUE(image::write_png(*actual, expected_path));
      continue;
    }
    expect_bitmap_matches_png(*actual, expected_path, name.c_str());
  }
  apply.discard(*doc);
}

// 회전(90°)된 쪽의 하이라이트: 글자 위에 정확히 놓인다
TEST(RenderRegression, RotatedPageHighlight) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_TRUE(doc->set_page_rotation(0, 1));
  auto text = doc->load_text(0);  // 회전 반영 쪽 포인트
  ASSERT_TRUE(text);
  AnnotationSpec s;
  s.kind = AnnotationKind::kHighlight;
  s.quads = text->selection_rects({0, std::min(12, text->char_count())});
  ASSERT_TRUE(doc->add_annotation(0, s));
  RenderOptions options;
  options.scale = 1.0f;
  auto actual = doc->render_page(0, options);
  ASSERT_TRUE(actual) << actual.error().message;
  const auto expected_path = testdata("expected") / "simple-p0-rotated-highlight.png";
  if (update_references()) {
    ASSERT_TRUE(image::write_png(*actual, expected_path));
    GTEST_SKIP() << "reference updated: " << expected_path;
  }
  onpdf::test::expect_bitmap_matches_png(*actual, expected_path, "simple-p0-rotated-highlight.png");
}

}  // namespace
}  // namespace onpdf

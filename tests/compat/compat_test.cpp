// 독립 엔진 호환 (#173·#179): v1.0 QA 체크리스트 E 절(타 뷰어 표시)의 저장본을 테스트가 만들고
// PDFium 과 다른 구현으로 렌더·텍스트 추출해 비교한다 — Poppler(Linux CI 필수)와 CoreGraphics(macOS
// 미리보기·Safari·Quick Look 엔진, macOS CI 필수). 글꼴 목록·문법 경고는 Poppler 만. Chrome·Edge 는
// PDFium 이라 같은 엔진이고 Adobe Reader 는 자동화하지 않는다(수동 QA). 엔진이 없으면 그 엔진만
// SKIP, ONPDF_POPPLER_REQUIRED=1 / ONPDF_COREGRAPHICS_REQUIRED=1 이면 실패

#include "onpdf/core/engine/compress.h"
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/form_appearance.h"
#include "onpdf/edit/form_commands.h"
#include "onpdf/edit/insert_pages.h"
#include "onpdf/edit/line_appearance.h"
#include "onpdf/edit/move_pages.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/page_decoration_command.h"
#include "onpdf/edit/redaction_commands.h"
#include "onpdf/edit/replace_matches.h"
#include "onpdf/edit/text_line_commands.h"

#include "../test_support.h"
#include "engine.h"
#include <algorithm>
#include <cstdlib>
#include <gtest/gtest.h>
#include <iostream>
#include <set>
#include <string>
#include <tuple>

namespace onpdf::engine {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;
namespace pp = onpdf::test::poppler;
namespace cx = onpdf::test::compat;

std::shared_ptr<const edit::FontFace> korean_font() {
  static const auto face = [] {
    auto loaded = edit::FontFace::load(testdata("fonts") / "NotoSansKR-subset.ttf");
    EXPECT_TRUE(loaded);
    return loaded ? *loaded : nullptr;
  }();
  return face;
}

class CompatTest : public ::testing::TestWithParam<std::string> {
 protected:
  void SetUp() override {
    if (!engine().available(scratch_.path())) {
      const char* require = std::getenv(engine().required_env());
      if (require != nullptr && std::string(require) == "1")
        FAIL() << engine().name() << " is required (" << engine().required_env() << "=1)";
      GTEST_SKIP() << engine().install_hint();
    }
    static std::set<std::string> printed;
    if (printed.insert(GetParam()).second)
      std::cout << "[compat:" << engine().name() << "] " << engine().version(scratch_.path())
                << "\n";
  }

  // ONPDF_COMPAT_KEEP=<폴더> 면 저장본을 남긴다 — 수동 QA(Adobe Reader 등)·실패 조사용
  void TearDown() override {
    const char* keep = std::getenv("ONPDF_COMPAT_KEEP");
    if (keep == nullptr || *keep == '\0') return;
    const auto target = path_from_utf8(keep);
    std::error_code ec;
    std::filesystem::create_directories(target, ec);
    for (const auto& entry : std::filesystem::directory_iterator(dir_.path(), ec))
      std::filesystem::copy_file(entry.path(), target / entry.path().filename(),
                                 std::filesystem::copy_options::overwrite_existing, ec);
  }

  const cx::Engine& engine() const { return cx::engine_named(GetParam()); }

  // 엔진 추출 텍스트에 needle 이 있는가 (공백 정규화, 글자를 띄우는 엔진은 공백 무시)
  bool contains(const std::string& haystack, std::string_view needle) const {
    if (engine().splits_spaced_letters())
      return cx::strip_space(haystack).find(cx::strip_space(needle)) != std::string::npos;
    return cx::normalize_space(haystack).find(cx::normalize_space(needle)) != std::string::npos;
  }
  bool lists_fonts() const { return engine().lists_fonts(); }

  std::filesystem::path out(const char* name) const { return dir_ / name; }

  // 쪽(1부터)의 엔진 추출 텍스트. 실패면 테스트 실패 + 빈 문자열
  std::string text_of(const std::filesystem::path& pdf, int page, std::string_view password = {}) {
    pp::Result result;
    std::string text = engine().text(pdf, page, scratch_.path(), &result, password);
    EXPECT_TRUE(result.ok) << engine().name() << " text p" << page << ": " << result.stderr_text;
    return text;
  }

  std::vector<pp::Font> fonts_of(const std::filesystem::path& pdf) {
    pp::Result result;
    auto fonts = pp::fonts(pdf, scratch_.path(), &result);
    EXPECT_TRUE(result.ok) << result.stderr_text;
    return fonts;
  }

  // 원본에 없던 Poppler 문법 오류·경고가 없어야 한다 (testdata 자체의 경고는 저장 탓이 아니다)
  void expect_no_new_syntax_problems(const std::filesystem::path& original,
                                     const std::filesystem::path& saved) {
    if (!lists_fonts()) return;
    pp::Result before, after;
    (void)pp::text(original, 1, scratch_.path(), &before);
    (void)pp::text(saved, 1, scratch_.path(), &after);
    const auto old_lines = pp::syntax_problems(before.stderr_text);
    const auto new_lines = pp::syntax_problems(after.stderr_text);
    EXPECT_LE(new_lines.size(), old_lines.size()) << saved.filename() << ":\n" << after.stderr_text;
  }

  Bitmap render_of(const std::filesystem::path& pdf, int page, std::string_view password = {}) {
    pp::Result result;
    Bitmap bitmap = engine().render(pdf, page, 72, scratch_.path(), &result, password);
    EXPECT_TRUE(result.ok && !bitmap.empty())
        << engine().name() << " render p" << page << ": " << result.stderr_text;
    return bitmap;
  }

  // 쪽마다 PDFium(저장본을 다시 연 것)과 엔진 렌더를 블록 평균으로 비교한다
  void expect_same_rendering(const std::filesystem::path& saved, const char* label,
                             std::string_view password = {}) {
    auto doc = PdfiumDocument::open(saved, password);
    ASSERT_TRUE(doc) << label;
    const cx::Limits limits = engine().limits();
    for (int page = 0; page < doc->page_count(); ++page) {
      RenderOptions o;
      o.scale = 1.0f;
      auto ours = doc->render_page(page, o);
      ASSERT_TRUE(ours) << label << " p" << page;
      const Bitmap theirs = render_of(saved, page + 1, password);
      ASSERT_FALSE(theirs.empty()) << label << " p" << page;
      const pp::BlockDiff d = pp::block_diff(*ours, theirs);
      std::cout << "[compat:" << engine().name() << "] " << label << " p" << page << " mean "
                << d.mean << " max " << d.max << " size " << d.width_delta << "," << d.height_delta
                << "\n";
      EXPECT_LE(std::abs(d.width_delta), 2) << label << " p" << page;
      EXPECT_LE(std::abs(d.height_delta), 2) << label << " p" << page;
      EXPECT_LE(d.mean, limits.mean) << label << " p" << page;
      EXPECT_LE(d.max, limits.max) << label << " p" << page;
    }
  }

  // OnPdf 가 넣은 텍스트 객체(상자·교체한 줄) 자리에 엔진도 PDFium 만큼 잉크를 그린다. 쪽 전체 블록
  // 비교는 한 줄이 통째로 빠져도 한도를 겨우 넘는다 — CFF charset 회귀(#73)는 CoreGraphics 에서 그
  // 줄만 사라진다(블록 최대 92.7 vs 한도 90, 이 검사로는 잉크 0)
  void expect_inserted_text_drawn(const std::filesystem::path& saved, const char* label,
                                  std::string_view password = {}) {
    auto doc = PdfiumDocument::open(saved, password);
    ASSERT_TRUE(doc) << label;
    int checked = 0;
    for (int page = 0; page < doc->page_count(); ++page) {
      auto objects = doc->text_objects(page);
      ASSERT_TRUE(objects) << label << " p" << page;
      if (objects->empty()) continue;
      RenderOptions o;
      o.scale = 1.0f;
      auto ours = doc->render_page(page, o);
      ASSERT_TRUE(ours) << label << " p" << page;
      const Bitmap theirs = render_of(saved, page + 1, password);
      ASSERT_FALSE(theirs.empty()) << label << " p" << page;
      for (const auto& object : *objects) {
        const auto x0 = static_cast<int>(object.bbox.x) - 1;
        const auto y0 = static_cast<int>(object.bbox.y) - 1;
        const auto x1 = static_cast<int>(object.bbox.right()) + 2;
        const auto y1 = static_cast<int>(object.bbox.bottom()) + 2;
        const int ink_ours = pp::ink(*ours, x0, y0, x1, y1);
        const int ink_theirs = pp::ink(theirs, x0, y0, x1, y1);
        EXPECT_GT(ink_ours, 0) << label << " p" << page << " " << object.text;
        EXPECT_GE(ink_theirs * 2, ink_ours)
            << label << " p" << page << " \"" << object.text << "\": " << engine().name() << " ink "
            << ink_theirs << " vs pdfium " << ink_ours;
        ++checked;
      }
    }
    EXPECT_GT(checked, 0) << label << ": no OnPdf text objects";
  }

  // 우리가 넣은 글꼴: 임베딩·ToUnicode·서브셋 태그(Poppler 의 sub 열은 BaseFont 의 "ABCDEF+" 로
  // 판정 — #175). 비임베딩 CID(PDFium 의 Adobe-Korea1 대체) 없음
  static void expect_embedded_cid(const std::vector<pp::Font>& fonts, const std::string& type,
                                  const char* label) {
    int ours = 0;
    for (const auto& f : fonts) {
      if (f.type.find(type) != std::string::npos && f.embedded) {
        ++ours;
        EXPECT_TRUE(f.subset) << label << ": " << f.name << " (subset tag)";
        EXPECT_TRUE(f.unicode) << label << ": " << f.name << " (ToUnicode)";
      }
      if (f.type.find("CID") != std::string::npos)
        EXPECT_TRUE(f.embedded) << label << ": non-embedded CID font " << f.name << " " << f.type;
    }
    EXPECT_GE(ours, 1) << label << ": no embedded " << type << " font";
  }

  ScopedTempDir scratch_;
  ScopedTempDir dir_;
};

// E-1: 기존 줄 수정·삭제 — 엔진 추출에도 새 문장이 단어 그대로(자간 Tc, 글자 사이 공백 없음 #79)
TEST_P(CompatTest, EditedLines) {
  auto face = korean_font();
  struct Case {
    const char* file;
    const char* target;
    const char* replacement;
    const char* removed;
  };
  for (const Case c :
       {Case{"text-lines-basic.pdf", "Hello world line", "Hello saved line", "Delete me entirely"},
        Case{"text-lines-kern.pdf", "Char spaced line here", "Char spaced saved",
             "Plain line without spacing"}}) {
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc) << c.file;
    // 줄 id 는 같은 문서 바이트에서만 유효하다 — 수술(교체) 뒤에는 목록을 다시 받는다
    auto find = [&](const char* needle) {
      auto lines = doc->text_lines(0);
      EXPECT_TRUE(lines) << c.file;
      if (lines)
        for (const auto& l : *lines)
          if (l.text.find(needle) != std::string::npos) return l.id;
      return std::string();
    };
    edit::ReplaceTextLineCommand replace(0, find(c.target), std::string(c.replacement),
                                         std::nullopt, std::nullopt, face);
    ASSERT_TRUE(replace.execute(*doc)) << c.file;
    edit::RemoveTextLineCommand remove(0, find(c.removed));
    ASSERT_TRUE(remove.execute(*doc)) << c.file;
    EXPECT_FALSE(doc->settle_letter_spacing().lost) << c.file;
    const auto saved = out(c.file);
    ASSERT_TRUE(save_document_safely(*doc, saved, {})) << c.file;
    const std::string text = text_of(saved, 1);
    EXPECT_TRUE(contains(text, c.replacement)) << c.file << ":\n" << text;
    EXPECT_FALSE(contains(text, c.target)) << c.file;
    EXPECT_FALSE(contains(text, c.removed)) << c.file;
    expect_no_new_syntax_problems(testdata(c.file), saved);
    expect_same_rendering(saved, c.file);
    expect_inserted_text_drawn(saved, c.file);
  }
}

// E-1: 글자 수가 같은 수정 (#394) — 문자열 안의 코드만 바꾼 줄도 다른 엔진이 새 글로 읽는다
TEST_P(CompatTest, SwappedLineCodes) {
  auto doc = PdfiumDocument::open(testdata("text-lines-cells.pdf"));
  ASSERT_TRUE(doc);
  for (const auto& [from, to] : {std::pair<std::string, std::string>{"Item (1)", "Item (7)"},
                                 std::pair<std::string, std::string>{"640", "840"}}) {
    auto lines = doc->text_lines(0);
    ASSERT_TRUE(lines);
    const auto line = std::find_if(lines->begin(), lines->end(), [&](const auto& l) {
      return l.text.find(from) != std::string::npos;
    });
    ASSERT_NE(line, lines->end()) << from;
    engine::LineReplacement r;
    r.utf8 = line->text;
    r.utf8.replace(r.utf8.find(from), from.size(), to);
    auto result = doc->replace_text_line(0, line->id, r);
    ASSERT_TRUE(result) << result.error().message;
    EXPECT_TRUE(result->box.empty()) << "코드 치환 경로가 아니다";
  }
  const auto saved = out("swapped.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  const std::string text = text_of(saved, 1);
  for (const char* now : {"Item (7)", "840", "1200", "900"})
    EXPECT_TRUE(contains(text, now)) << now << ":\n" << text;
  for (const char* gone : {"Item (1)", "640"}) EXPECT_FALSE(contains(text, gone)) << gone;
  expect_no_new_syntax_problems(testdata("text-lines-cells.pdf"), saved);
  expect_same_rendering(saved, "swapped");
}

// 서식 구간 보존 (#239): 굵게·보통 두 임베딩 글꼴 구간을 고친 줄 — 구간마다 자기 글꼴, 추출 문장
// 그대로
TEST_P(CompatTest, PreservedRuns) {
  auto doc = PdfiumDocument::open(testdata("text-lines-runs.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  const engine::TextLineInfo* bold = nullptr;
  for (const auto& l : *lines)
    if (l.text.find("한글 제목") != std::string::npos) bold = &l;
  ASSERT_NE(bold, nullptr);
  ASSERT_EQ(bold->runs.size(), 2u);
  edit::ReplaceTextLineCommand replace(
      0, bold->id, std::string("한글 제목 둘째 메모 작성자"), std::nullopt, std::nullopt,
      korean_font(), std::vector<std::shared_ptr<const edit::FontFace>>(2, korean_font()));
  ASSERT_TRUE(replace.execute(*doc));
  EXPECT_EQ(replace.run_count(), 2);
  const auto saved = out("text-lines-runs.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  const std::string text = text_of(saved, 1);
  EXPECT_TRUE(contains(text, "한글 제목 둘째 메모 작성자")) << text;
  if (lists_fonts()) {
    int bold_fonts = 0;
    for (const auto& f : fonts_of(saved)) {
      EXPECT_TRUE(f.embedded) << f.name;
      if (f.name.find("-Bold") != std::string::npos) ++bold_fonts;
    }
    EXPECT_GE(bold_fonts, 1) << "굵은 구간 글꼴이 남는다";
  }
  expect_no_new_syntax_problems(testdata("text-lines-runs.pdf"), saved);
  expect_same_rendering(saved, "runs");
  expect_inserted_text_drawn(saved, "runs");
}

// 문단 리플로우 (#248): 고친 영문 문단·한글 양쪽 맞춤 문단 — 엔진 추출에 낱말 사이 공백이 하나,
// 렌더 일치
TEST_P(CompatTest, ReflowedParagraph) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
  ASSERT_TRUE(doc);
  auto paragraph = [&](const char* needle) -> std::shared_ptr<const engine::TextParagraphInfo> {
    for (const auto& l : *doc->text_lines(0))
      if (l.text.find(needle) != std::string::npos) return l.paragraph;
    return nullptr;
  };
  for (const char* needle : {"quick brown", "한글 텍스트"}) {
    auto para = paragraph(needle);
    ASSERT_NE(para, nullptr) << needle;
    edit::ReplaceParagraphCommand cmd(
        0, para->id, "둘째 " + para->text, std::nullopt, std::nullopt, korean_font(),
        std::vector<std::shared_ptr<const edit::FontFace>>(para->runs.size(), korean_font()), true);
    ASSERT_TRUE(cmd.execute(*doc)) << needle;
  }
  const auto saved = out("text-paragraphs.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  std::string text = text_of(saved, 1);
  for (char& c : text)
    if (c == '\n' || c == '\r') c = ' ';
  EXPECT_TRUE(contains(text, "important word")) << text;
  EXPECT_TRUE(contains(text, "서울특별시 메모")) << text;
  // contains 는 공백을 무시하므로 글자 사이 공백은 직접 찾는다
  EXPECT_EQ(text.find("서 울"), std::string::npos) << "양쪽 맞춤 줄의 글자 사이에 공백이 없다:\n"
                                                   << text;
  expect_no_new_syntax_problems(testdata("text-paragraphs.pdf"), saved);
  expect_same_rendering(saved, "paragraphs");
  expect_inserted_text_drawn(saved, "paragraphs");
}

// #252: 가운데·오른쪽 맞춤 문단 리플로우 + 늘어난 문단이 아래 내용(배율 CTM 안 글·이미지·사각형·
// Form)을 제자리 수술로 내린 저장본 — 다른 엔진도 같은 그림·같은 글
TEST_P(CompatTest, AlignedAndPushedParagraphs) {
  auto doc = PdfiumDocument::open(testdata("text-paragraphs-flow.pdf"));
  ASSERT_TRUE(doc);
  auto paragraph = [&](const char* needle) -> std::shared_ptr<const engine::TextParagraphInfo> {
    for (const auto& l : *doc->text_lines(0))
      if (l.text.find(needle) != std::string::npos) return l.paragraph;
    return nullptr;
  };
  const auto run = [&](const char* needle, const std::string& extra, bool push) {
    auto para = paragraph(needle);
    ASSERT_NE(para, nullptr) << needle;
    edit::ReplaceParagraphCommand cmd(
        0, para->id, para->text + extra, std::nullopt, std::nullopt, korean_font(),
        std::vector<std::shared_ptr<const edit::FontFace>>(para->runs.size(), korean_font()), !push,
        push);
    auto r = cmd.execute(*doc);
    ASSERT_TRUE(r) << needle << ": " << r.error().message;
  };
  run("the lazy dog when", " over the lazy dog", false);
  run("and ends.", " over the lazy dog", false);
  run("quick brown fox jumps over", " while the paragraph wraps to the same width", true);
  const auto saved = out("text-paragraphs-flow.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  std::string text = text_of(saved, 1);
  for (char& c : text)
    if (c == '\n' || c == '\r') c = ' ';
  for (const char* expected : {"Helvetica line below the paragraph", "and its second line",
                               "Form text below", "Right column first line"})
    EXPECT_TRUE(contains(text, expected)) << expected << "\n" << text;
  expect_no_new_syntax_problems(testdata("text-paragraphs-flow.pdf"), saved);
  expect_same_rendering(saved, "paragraphs-flow");
  expect_inserted_text_drawn(saved, "paragraphs-flow");
}

// 쪽 꾸밈 (#260): 쪽 번호·머리말·꼬리말·반투명 45° 워터마크(ExtGState /ca)를 세로·회전·가로·
// CropBox 쪽에 넣은 저장본을 다른 엔진도 같은 자리·투명도로 그리고 번호·머리말을 추출한다
TEST_P(CompatTest, PageDecorations) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc);
  edit::PageDecorationSpec spec;
  spec.number = true;
  spec.number_format = "- {page} -";
  spec.texts[0] = "한글 제목";
  spec.texts[5] = "{page} / {pages}";
  spec.watermark = "DRAFT";
  spec.watermark_color = {255, 0, 0, 64};
  edit::ApplyPageDecorationsCommand apply(spec, korean_font(), {});
  ASSERT_TRUE(apply.execute(*doc));
  const auto saved = out("deco-pages.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  for (int page = 1; page <= 4; ++page) {
    const std::string text = text_of(saved, page);
    // Poppler 는 하이픈·빗금 옆 좁은 공백을 빼고 "-1-" 로 낸다 — 공백을 지우고 본다
    std::string compact = text;
    std::erase(compact, ' ');
    EXPECT_TRUE(contains(compact, "-" + std::to_string(page) + "-")) << page << "\n" << text;
    EXPECT_TRUE(contains(compact, std::to_string(page) + "/4")) << page << "\n" << text;
    EXPECT_TRUE(contains(text, "한글 제목")) << page << "\n" << text;
  }
  expect_no_new_syntax_problems(testdata("deco-pages.pdf"), saved);
  expect_same_rendering(saved, "page-decorations");
  apply.discard(*doc);
}

// 이미지 워터마크 + 로마 숫자 (#268): 공유 Form XObject 안 반투명 이미지를 다른 엔진도 같은
// 자리·투명도로 그리고, 로마 숫자 쪽 번호를 추출한다
TEST_P(CompatTest, ImageWatermark) {
  auto doc = PdfiumDocument::open(testdata("deco-pages.pdf"));
  ASSERT_TRUE(doc);
  engine::ImagePixels px;
  px.width = 120;
  px.height = 80;
  px.bgra.resize(120 * 80 * 4);
  for (int y = 0; y < 80; ++y)
    for (int x = 0; x < 120; ++x) {
      std::uint8_t* p = &px.bgra[static_cast<std::size_t>((y * 120 + x) * 4)];
      p[0] = 200;
      p[1] = static_cast<std::uint8_t>(y * 3);
      p[2] = 30;
      p[3] = (x / 20 + y / 20) % 2 == 0 ? 255 : 0;  // 체크 무늬 투명
    }
  auto source = std::make_shared<const edit::DecorationImageSource>(std::move(px));
  edit::PageDecorationSpec spec;
  spec.number = true;
  spec.number_format = "- {page:roman} -";
  edit::DecorationImageRef ref;
  ref.fingerprint = edit::image_fingerprint(*source);
  ref.width_px = 120;
  ref.height_px = 80;
  ref.angle = 15;
  ref.opacity = 50;
  spec.image = ref;
  edit::DecorationApplyOptions options;
  options.image_source = source;
  edit::ApplyPageDecorationsCommand apply(spec, korean_font(), {}, options);
  ASSERT_TRUE(apply.execute(*doc));
  const auto saved = out("deco-image.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  const char* romans[] = {"i", "ii", "iii", "iv"};
  for (int page = 1; page <= 4; ++page) {
    std::string compact = text_of(saved, page);
    std::erase(compact, ' ');
    EXPECT_TRUE(contains(compact, std::string("-") + romans[page - 1] + "-")) << page << "\n"
                                                                              << compact;
  }
  expect_no_new_syntax_problems(testdata("deco-pages.pdf"), saved);
  expect_same_rendering(saved, "image-watermark");
  apply.discard(*doc);
}

// E-11 목차 편집 (#256): 이름 바꾸기(한글·이모지)·새 하위 항목·순서 바꾸기·닫힌 장을 저장한 목차를
// 다른 엔진이 PDFium 과 같은 트리·대상 쪽으로 읽는다 (원본의 이름 있는 목적지·GoTo 액션 포함)
TEST_P(CompatTest, OutlineEdits) {
  auto doc = PdfiumDocument::open(testdata("outline-edit.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_outline_title("s0", "바뀐 첫 장 😀"));
  engine::OutlineInsert spec;
  spec.parent_id = "s0";
  spec.title = "새 하위 책갈피";
  spec.target = engine::OutlineTarget{3, {0, 200}};
  ASSERT_TRUE(doc->add_outline_item(spec));
  ASSERT_TRUE(doc->move_outline_item("s5", "", 0));
  const auto saved = out("outline-edit.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  std::vector<std::string> expected;
  for (const auto& item : reopened->load_outline()->items) {
    std::string page = "-";
    if (item.target && item.target->kind == view::LinkKind::kPage)
      page = std::to_string(item.target->page + 1);
    expected.push_back(std::to_string(item.depth) + "|" + item.title + "|" + page);
  }
  ASSERT_EQ(expected.size(), 7u);
  pp::Result result;
  auto actual = engine().outline(saved, scratch_.path(), &result);
  ASSERT_TRUE(result.ok) << engine().name() << ": " << result.stderr_text;
  // URI 항목은 엔진마다 쪽 표기가 다르다 — 쪽 칸만 지운다
  for (auto* list : {&expected, &actual})
    for (auto& line : *list)
      if (line.starts_with("0|Link|")) line = "0|Link|*";
  EXPECT_EQ(actual, expected) << engine().name();
  expect_no_new_syntax_problems(testdata("outline-edit.pdf"), saved);
}

// E-2: 한글+영문 텍스트 상자(번들 글꼴 서브셋) — 회전 쪽 포함. 추출이 한글(ToUnicode), 글꼴 임베딩
TEST_P(CompatTest, AddedKoreanText) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_page_rotation(1, 1));
  const std::string sentence = "한글 텍스트 추가 검증 임베딩 왕복";
  for (int page : {0, 1}) {
    edit::TextBoxSpec spec;
    spec.page = page;
    spec.origin = {60, 120};
    spec.size = 18;
    spec.utf8 = sentence + "\nOnPdf 2026 (M3)";
    spec.face = korean_font();
    edit::AddTextCommand add(spec);
    ASSERT_TRUE(add.execute(*doc)) << page;
  }
  const auto saved = out("text.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  for (int page : {1, 2}) {
    const std::string text = text_of(saved, page);
    EXPECT_TRUE(contains(text, sentence)) << "p" << page << ":\n" << text;
    EXPECT_TRUE(contains(text, "OnPdf 2026 (M3)")) << "p" << page << ":\n" << text;
  }
  if (lists_fonts()) expect_embedded_cid(fonts_of(saved), "CID TrueType", "text");
  expect_no_new_syntax_problems(testdata("simple.pdf"), saved);
  expect_same_rendering(saved, "text");
  expect_inserted_text_drawn(saved, "text");
}

// E-3: 주석(마크업·메모·펜·채운 사각형·원) — 다른 엔진도 저장된 AP 를 그린다
TEST_P(CompatTest, Annotations) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  auto text = doc->load_text(0);
  ASSERT_TRUE(text);
  const std::vector<Rect> line = text->selection_rects({0, std::min(12, text->char_count())});
  std::vector<std::pair<int, AnnotationSpec>> items;
  for (auto kind : {AnnotationKind::kHighlight, AnnotationKind::kUnderline}) {
    AnnotationSpec s;
    s.kind = kind;
    s.quads = line;
    items.emplace_back(0, s);
  }
  AnnotationSpec note;
  note.kind = AnnotationKind::kText;
  note.rect = {400, 100, 20, 20};
  note.flags = kAnnotFlagPrint | kAnnotFlagNoZoom | kAnnotFlagNoRotate;
  note.contents = "검토 필요: 한글 메모";
  items.emplace_back(0, note);
  AnnotationSpec ink;
  ink.kind = AnnotationKind::kInk;
  ink.ink = {{{100, 300}, {140, 280}, {180, 300}, {220, 280}}};
  ink.rect = {98, 278, 124, 24};
  ink.border_width = 2.0;
  ink.color = {255, 0, 0, 255};
  items.emplace_back(0, ink);
  AnnotationSpec square;
  square.kind = AnnotationKind::kSquare;
  square.rect = {100, 400, 200, 80};
  square.border_width = 2.0;
  square.color = {255, 0, 0, 128};
  square.interior = Color{255, 230, 230, 128};
  items.emplace_back(0, square);
  AnnotationSpec circle;
  circle.kind = AnnotationKind::kCircle;
  circle.rect = {320, 100, 120, 120};
  circle.border_width = 2.0;
  circle.color = {0, 0, 255, 255};
  items.emplace_back(1, circle);
  edit::AddAnnotationsCommand add(items);
  ASSERT_TRUE(add.execute(*doc));
  // 잉크 지우개 (#395): 둘째 펜을 가운데에서 잘라 두 조각으로 — 세 엔진이 같은 조각을 그린다
  AnnotationSpec pen2 = ink;
  pen2.ink = {{{300, 300}, {350, 280}, {400, 300}}};
  pen2.rect = {298, 278, 104, 24};
  edit::AddAnnotationsCommand add_pen({{0, pen2}});
  ASSERT_TRUE(add_pen.execute(*doc));
  edit::SetInkStrokesCommand cut(0, add_pen.items()[0].second.id,
                                 {{{300, 300}, {330, 288}}, {{370, 288}, {400, 300}}});
  ASSERT_TRUE(cut.execute(*doc));
  const auto saved = out("annotations.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));  // save_to 가 AP 를 만든다 (#53)
  expect_no_new_syntax_problems(testdata("simple.pdf"), saved);
  expect_same_rendering(saved, "annotations");
}

// E-14: 답글·검토 상태(#389). 다른 프로그램 답글이 든 픽스처에 OnPdf 답글과 상태 주석을 더해 저장
// → 세 엔진이 답글 아이콘을 그리지 않고(공백 AP), PDFKit 이 /IRT 로 부모를 찾아 댓글 목록을 만든다.
// NM 없는 메모는 상태를 달면서 NM 을 받는다 — 픽스처의 기존 답글(r3)도 그 NM 으로 부모를 가리킨다
TEST_P(CompatTest, AnnotationReplies) {
  auto doc = PdfiumDocument::open(testdata("annotation-replies.pdf"));
  ASSERT_TRUE(doc);
  edit::AddReplyCommand reply(0, "hl", "세 번째 답글 — OnPdf", "작성자");
  ASSERT_TRUE(reply.execute(*doc));
  edit::SetReviewStateCommand state(0, "#3", ReviewState::kCompleted, "검토자");
  ASSERT_TRUE(state.execute(*doc));
  const auto saved = out("annotation-replies.pdf");
  auto result = save_document_safely(*doc, saved, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->replies_written);
  expect_no_new_syntax_problems(testdata("annotation-replies.pdf"), saved);
  expect_same_rendering(saved, "replies");

  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  auto list = reopened->annotations(0);
  ASSERT_TRUE(list);
  // 메모(Text) 주석만 비교한다 — Subtype 이름은 엔진마다 표기가 다를 수 있다
  std::vector<std::string> expected;
  for (const auto& a : *list) {
    if (a.kind != AnnotationKind::kText) continue;
    expected.push_back("1|Text|" + a.id + "|" + a.in_reply_to + "|" + a.state + "|" +
                       a.state_model + "|" + a.contents);
  }
  ASSERT_EQ(expected.size(), 8u);  // 메모 + r1·r2·r3 + 상태 2(Accepted·Marked) + 새 답글 + 새 상태
  pp::Result annots_result;
  bool supported = false;
  auto actual = engine().annots(saved, scratch_.path(), &annots_result, &supported);
  if (!supported) GTEST_SKIP() << engine().name() << " does not list annotation dictionaries";
  ASSERT_TRUE(annots_result.ok) << engine().name() << ": " << annots_result.stderr_text;
  std::erase_if(actual, [](const std::string& line) { return !line.starts_with("1|Text|"); });
  std::sort(expected.begin(), expected.end());
  std::sort(actual.begin(), actual.end());
  EXPECT_EQ(actual, expected) << engine().name();
}

// E-15: 텍스트 상자(#390). 다른 프로그램 상자 4종이 든 픽스처에 OnPdf 상자 둘(채움·테두리·가운데 라틴,
// 50% 채움 한글)을 더하고 Reader 식 AP 상자를 옮겨 저장 → 세 엔진이 글리프 외곽선 AP 를 같은 그림으로
// 그리고(글꼴 자원 없음), PDFKit 이 /Contents 를 읽는다. 저장본엔 우리 글꼴이 들어가지 않는다
TEST_P(CompatTest, FreeTextBoxes) {
  auto doc = PdfiumDocument::open(testdata("annotation-freetext.pdf"));
  ASSERT_TRUE(doc);
  FreeTextStyle latin;
  latin.text_color = {180, 0, 0, 255};
  latin.font_size = 14.0;
  latin.fill = Color{255, 250, 200, 255};
  latin.border_width = 2.0;
  latin.align = TextAlign::kCenter;
  FreeTextStyle korean;
  korean.text_color = {0, 0, 160, 255};
  korean.font_size = 16.0;
  korean.fill = Color{200, 230, 255, 255};
  korean.border_width = 0.0;
  korean.opacity = 128;
  std::vector<std::pair<int, AnnotationSpec>> items;
  for (const auto& [style, rect, text] :
       {std::tuple{latin, Rect{72, 380, 240, 50}, std::string("Text box by OnPdf")},
        std::tuple{korean, Rect{320, 380, 220, 60}, std::string("한글 텍스트\n둘째 줄")}}) {
    AnnotationSpec spec;
    spec.kind = AnnotationKind::kFreeText;
    spec.rect = rect;
    spec.contents = text;
    spec.flags = kAnnotFlagPrint;
    spec.freetext = style;
    items.emplace_back(0, spec);
  }
  edit::AddAnnotationsCommand add(items, korean_font());
  ASSERT_TRUE(add.execute(*doc));
  edit::MoveAnnotationCommand move(0, "ft-ap", {0, 200}, false, korean_font());  // 쪽 포인트(아래로)
  ASSERT_TRUE(move.execute(*doc));
  const auto saved = out("freetext.pdf");
  auto result = save_document_safely(*doc, saved, {});
  ASSERT_TRUE(result) << result.error().message;
  expect_no_new_syntax_problems(testdata("annotation-freetext.pdf"), saved);
  // AP 없는 외부 상자(ft-plain·ft-callout·ft-rich)는 엔진마다 제 방식으로 그려 원본부터 블록 차이가
  // 한도를 넘는다(CoreGraphics 94.7) — 쪽 전체는 "원본보다 나빠지지 않음", 우리가 AP 를 쓴 상자
  // 세 개의 영역은 엔진 한도로 본다
  {
    const cx::Limits limits = engine().limits();
    auto diff_of = [&](const std::filesystem::path& pdf) {
      auto d = PdfiumDocument::open(pdf);
      EXPECT_TRUE(d);
      RenderOptions o;
      o.scale = 1.0f;
      auto ours = d->render_page(0, o);
      EXPECT_TRUE(ours);
      const Bitmap theirs = render_of(pdf, 1);
      EXPECT_FALSE(theirs.empty());
      return std::tuple{std::move(*ours), theirs, pp::block_diff(*ours, theirs)};
    };
    const auto [before_ours, before_theirs, before] = diff_of(testdata("annotation-freetext.pdf"));
    const auto [ours, theirs, after] = diff_of(saved);
    std::cout << "[compat:" << engine().name() << "] freetext p0 mean " << after.mean << " max "
              << after.max << " (original " << before.mean << " / " << before.max << ")\n";
    EXPECT_LE(std::abs(after.width_delta), 2);
    EXPECT_LE(std::abs(after.height_delta), 2);
    EXPECT_LE(after.mean, std::max(limits.mean, before.mean + 0.2));
    EXPECT_LE(after.max, std::max(limits.max, before.max + 2.0));
    // 우리 상자 영역: 8×8 블록 평균 차
    const auto region_max = [&](const Rect& r) {
      double worst = 0.0;
      for (int by = static_cast<int>(r.y); by + 8 <= static_cast<int>(r.bottom()); by += 8)
        for (int bx = static_cast<int>(r.x); bx + 8 <= static_cast<int>(r.right()); bx += 8) {
          long sa = 0, sb = 0;
          for (int y = by; y < by + 8; ++y)
            for (int x = bx; x < bx + 8; ++x) {
              sa += pp::gray_at(ours, x, y);
              sb += pp::gray_at(theirs, x, y);
            }
          worst = std::max(worst, std::abs(static_cast<double>(sa - sb)) / 64.0);
        }
      return worst;
    };
    for (const Rect& r : {Rect{72, 380, 240, 50}, Rect{320, 380, 220, 60},
                          Rect{320, 792 - 540 + 200, 220, 60}})  // 새 상자 둘 + 옮긴 ft-ap
      EXPECT_LE(region_max(r), limits.max) << engine().name() << " box at " << r.x << "," << r.y;
  }
  if (lists_fonts()) {
    for (const auto& f : fonts_of(saved))
      EXPECT_FALSE(f.embedded) << "텍스트 상자는 글꼴을 넣지 않는다: " << f.name;
  }
  pp::Result annots_result;
  bool supported = false;
  auto actual = engine().annots(saved, scratch_.path(), &annots_result, &supported);
  if (!supported) return;
  ASSERT_TRUE(annots_result.ok) << engine().name() << ": " << annots_result.stderr_text;
  std::erase_if(actual, [](const std::string& line) { return !line.starts_with("1|FreeText|"); });
  EXPECT_EQ(actual.size(), 6u) << engine().name();
  const auto has_contents = [&](std::string_view contents) {
    return std::any_of(actual.begin(), actual.end(), [&](const std::string& line) {
      return line.ends_with(std::string("|") + std::string(contents));
    });
  };
  EXPECT_TRUE(has_contents("Text box by OnPdf")) << engine().name();
  EXPECT_TRUE(has_contents("한글 텍스트 둘째 줄")) << engine().name();  // 도구가 개행을 공백으로
  EXPECT_TRUE(has_contents("Box with appearance")) << engine().name();
}

// E-16: 선·화살표 주석(#391) — 우리가 만든 선(열린 화살표·점선 반투명 닫힌 화살표·폴리라인)과
// 끝점을 옮긴 다른 프로그램 화살표(ln-plain)를 저장하면 /Square 운반체가 /Line·/PolyLine 으로
// 재작성되고, Poppler·CoreGraphics 가 우리 AP 를 PDFium 과 같게 그린다. 선 영역별 블록 비교 + 주석
// 목록(쪽|Subtype|NM)에 /Line·/PolyLine 로 보인다
TEST_P(CompatTest, LineAnnotations) {
  auto doc = PdfiumDocument::open(testdata("annotation-lines.pdf"));
  ASSERT_TRUE(doc);
  const auto line_spec = [](std::vector<Point> points, engine::LineStyle style, Color color,
                            double width) {
    AnnotationSpec spec;
    spec.kind = points.size() > 2 ? AnnotationKind::kPolyLine : AnnotationKind::kLine;
    spec.line_points = std::move(points);
    spec.line_style = std::move(style);
    spec.color = color;
    spec.border_width = width;
    spec.flags = kAnnotFlagPrint;
    spec.contents = "OnPdf line";
    return spec;
  };
  engine::LineStyle arrow;
  arrow.end = engine::LineEnding::kOpenArrow;
  engine::LineStyle dashed;
  dashed.start = engine::LineEnding::kCircle;
  dashed.end = engine::LineEnding::kClosedArrow;
  dashed.dash = {6, 3};
  dashed.interior = Color{255, 255, 0, 255};
  const std::vector<std::vector<Point>> points = {
      {{72, 380}, {300, 420}}, {{72, 470}, {300, 470}}, {{350, 380}, {420, 430}, {490, 380}, {560, 430}}};
  edit::AddAnnotationsCommand add({{0, line_spec(points[0], arrow, {200, 0, 0, 255}, 2.0)},
                                   {0, line_spec(points[1], dashed, {0, 0, 200, 128}, 4.0)},
                                   {0, line_spec(points[2], {}, {0, 120, 0, 255}, 1.5)}});
  ASSERT_TRUE(add.execute(*doc));
  auto plain = doc->line_info(0, "ln-plain");
  ASSERT_TRUE(plain);
  engine::LineUpdate update;
  update.points = plain->info.points;
  (*update.points)[1].y += 40;
  edit::SetLineCommand move_end(0, "ln-plain", update);
  ASSERT_TRUE(move_end.execute(*doc));
  const auto saved = out("lines.pdf");
  auto result = save_document_safely(*doc, saved, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->lines_written);
  expect_no_new_syntax_problems(testdata("annotation-lines.pdf"), saved);
  // AP 없는 외부 선(ln-noap)은 엔진마다 다르게(또는 안) 그릴 수 있다 — 쪽 전체는 "원본보다 나빠지지
  // 않음", 우리가 AP 를 쓴 선 네 개의 영역은 엔진 한도로 본다
  {
    const cx::Limits limits = engine().limits();
    auto diff_of = [&](const std::filesystem::path& pdf) {
      auto d = PdfiumDocument::open(pdf);
      EXPECT_TRUE(d);
      RenderOptions o;
      o.scale = 1.0f;
      auto ours = d->render_page(0, o);
      EXPECT_TRUE(ours);
      const Bitmap theirs = render_of(pdf, 1);
      EXPECT_FALSE(theirs.empty());
      return std::tuple{std::move(*ours), theirs, pp::block_diff(*ours, theirs)};
    };
    const auto [before_ours, before_theirs, before] = diff_of(testdata("annotation-lines.pdf"));
    const auto [ours, theirs, after] = diff_of(saved);
    std::cout << "[compat:" << engine().name() << "] lines p0 mean " << after.mean << " max "
              << after.max << " (original " << before.mean << " / " << before.max << ")\n";
    EXPECT_LE(std::abs(after.width_delta), 2);
    EXPECT_LE(std::abs(after.height_delta), 2);
    EXPECT_LE(after.mean, std::max(limits.mean, before.mean + 0.2));
    EXPECT_LE(after.max, std::max(limits.max, before.max + 2.0));
    const auto region_max = [&](const Rect& r) {
      double worst = 0.0;
      for (int by = static_cast<int>(r.y); by + 8 <= static_cast<int>(r.bottom()); by += 8)
        for (int bx = static_cast<int>(r.x); bx + 8 <= static_cast<int>(r.right()); bx += 8) {
          long sa = 0, sb = 0;
          for (int y = by; y < by + 8; ++y)
            for (int x = bx; x < bx + 8; ++x) {
              sa += pp::gray_at(ours, x, y);
              sb += pp::gray_at(theirs, x, y);
            }
          worst = std::max(worst, std::abs(static_cast<double>(sa - sb)) / 64.0);
        }
      return worst;
    };
    std::vector<Rect> regions;
    regions.push_back(edit::line_rect(points[0], 2.0, arrow));
    regions.push_back(edit::line_rect(points[1], 4.0, dashed));
    regions.push_back(edit::line_rect(points[2], 1.5, {}));
    regions.push_back(edit::line_rect(*update.points, plain->border_width,
                                      static_cast<const engine::LineStyle&>(plain->info)));
    for (const Rect& r : regions) {
      const int ink = pp::ink(theirs, static_cast<int>(r.x), static_cast<int>(r.y),
                              static_cast<int>(r.right()), static_cast<int>(r.bottom()));
      EXPECT_GT(ink, 20) << engine().name() << " draws nothing at " << r.x << "," << r.y;
      EXPECT_LE(region_max(r), limits.max) << engine().name() << " line at " << r.x << "," << r.y;
    }
  }
  if (lists_fonts()) {
    for (const auto& f : fonts_of(saved))
      EXPECT_FALSE(f.embedded) << "선은 글꼴을 넣지 않는다: " << f.name;
  }
  pp::Result annots_result;
  bool supported = false;
  auto actual = engine().annots(saved, scratch_.path(), &annots_result, &supported);
  if (!supported) return;
  ASSERT_TRUE(annots_result.ok) << engine().name() << ": " << annots_result.stderr_text;
  int lines = 0, polylines = 0, squares = 0;
  for (const std::string& row : actual) {
    if (row.starts_with("1|Line|")) ++lines;
    if (row.starts_with("1|PolyLine|")) ++polylines;
    if (row.starts_with("1|Square|")) ++squares;
  }
  EXPECT_EQ(lines, 4 + 2) << engine().name();  // 픽스처 4 + 우리 선 2
  EXPECT_EQ(polylines, 1 + 1) << engine().name();
  EXPECT_EQ(squares, 0) << engine().name() << ": 운반체가 남았다";
  const auto has_nm = [&](std::string_view nm) {
    return std::any_of(actual.begin(), actual.end(), [&](const std::string& row) {
      return row.find("|" + std::string(nm) + "|") != std::string::npos;
    });
  };
  EXPECT_TRUE(has_nm("ln-plain")) << engine().name();
  EXPECT_TRUE(has_nm(add.items()[0].second.id)) << engine().name();
}

// E-4: 대체 글꼴이 OTF(CFF) — 저장 후처리가 FontFile3/OpenType + CIDFontType0 으로 바꾼다(#71).
// Poppler·CoreGraphics 는 CFF charset 을 따르므로 charset 이 틀리면 글자가 사라진다(#73)
TEST_P(CompatTest, CffFallbackFont) {
  auto cff = edit::FontFace::load(testdata("fonts") / "NotoSansCJKkr-subset.otf");
  ASSERT_TRUE(cff);
  auto doc = PdfiumDocument::open(testdata("text-lines-basic.pdf"));
  ASSERT_TRUE(doc);
  auto lines = doc->text_lines(0);
  ASSERT_TRUE(lines);
  std::string target;
  for (const auto& l : *lines)
    if (l.text.find("Hello world line") != std::string::npos) target = l.id;
  ASSERT_FALSE(target.empty());
  edit::ReplaceTextLineCommand replace(0, target, std::string("Hello 한글 CID"), std::nullopt,
                                       std::nullopt, *cff);
  ASSERT_TRUE(replace.execute(*doc));
  const auto saved = out("cff.pdf");
  auto result_save = save_document_safely(*doc, saved, {});
  ASSERT_TRUE(result_save);
  EXPECT_TRUE(result_save->fonts_converted);
  if (lists_fonts()) expect_embedded_cid(fonts_of(saved), "CID Type 0C", "cff");
  const std::string text = text_of(saved, 1);
  EXPECT_TRUE(contains(text, "Hello 한글 CID")) << text;
  expect_no_new_syntax_problems(testdata("text-lines-basic.pdf"), saved);
  expect_same_rendering(saved, "cff");
  expect_inserted_text_drawn(saved, "cff");
}

// E-5/5b: 폼 한글 값 — 임베딩 서브셋 AP(#163). 다른 엔진도 한글 글꼴 없이 칸에 글자를 그린다
TEST_P(CompatTest, KoreanFormValues) {
  auto doc = PdfiumDocument::open(testdata("form-appearance.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_form_text(0, {"left", 0}, "서울특별시"));
  ASSERT_TRUE(doc->set_form_text(0, {"center", 0}, "한글 텍스트"));
  ASSERT_TRUE(doc->set_form_selection(0, {"pick", 0}, {0}));  // 표시 문자열 서울특별시
  auto widgets = doc->form_widgets(0);
  ASSERT_TRUE(widgets);
  Rect left{};
  for (const auto& w : *widgets)
    if (w.ref.name == "left") left = w.rect;
  ASSERT_FALSE(left.empty());
  SaveOptions options;
  options.form_appearances = std::make_shared<edit::FontFormAppearanceBuilder>(korean_font());
  const auto saved = out("form.pdf");
  auto result_save = save_document_safely(*doc, saved, options);
  ASSERT_TRUE(result_save) << result_save.error().message;
  EXPECT_EQ(result_save->form_appearances, 3);
  if (lists_fonts()) expect_embedded_cid(fonts_of(saved), "CID TrueType", "form");
  const Bitmap theirs = render_of(saved, 1);
  ASSERT_FALSE(theirs.empty());
  EXPECT_GT(pp::ink(theirs, static_cast<int>(left.x) + 2, static_cast<int>(left.y) + 2,
                    static_cast<int>(left.right()) - 2, static_cast<int>(left.bottom()) - 2),
            30)
      << "left 칸에 글자가 그려진다";
  expect_no_new_syntax_problems(testdata("form-appearance.pdf"), saved);
  expect_same_rendering(saved, "form");
}

// E-6: 쪽 회전·삭제·삽입·이동 — 쪽 크기·순서·내용
TEST_P(CompatTest, PageOperations) {
  auto doc = PdfiumDocument::open(testdata("bookmarks.pdf"));
  ASSERT_TRUE(doc);
  ASSERT_TRUE(doc->set_page_rotation(1, 1));
  edit::DeletePagesCommand del({4});
  ASSERT_TRUE(del.execute(*doc));
  edit::InsertPagesCommand insert(testdata("simple.pdf"), "", {}, doc->page_count());
  ASSERT_TRUE(insert.execute(*doc));
  edit::MovePagesCommand move({2}, 0);
  ASSERT_TRUE(move.execute(*doc));
  const auto saved = out("pages.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  for (int page = 0; page < reopened->page_count(); ++page) {
    auto index = reopened->load_text(page);
    ASSERT_TRUE(index) << "p" << page;
    const std::string ours = index->all_text();
    const std::string theirs = text_of(saved, page + 1);
    const std::string first = cx::normalize_space(ours.substr(0, ours.find('\n')));
    if (!first.empty())
      EXPECT_TRUE(contains(theirs, first.substr(0, std::min<std::size_t>(first.size(), 12))))
          << "p" << page << " pdfium: " << first << "\n"
          << engine().name() << ": " << theirs;
  }
  expect_no_new_syntax_problems(testdata("bookmarks.pdf"), saved);
  expect_same_rendering(saved, "pages");
}

// E-7: 스캔본에 투명 PNG·JPEG 추가 — 투명 영역이 아래를 비친다(/SMask), JPEG 원본 그대로
TEST_P(CompatTest, AddedImages) {
  auto doc = PdfiumDocument::open(testdata("scanned.pdf"));
  ASSERT_TRUE(doc);
  ImagePixels pixels;
  pixels.width = 40;
  pixels.height = 20;
  pixels.bgra.assign(40 * 20 * 4, 0);
  for (std::size_t k = 0; k < pixels.bgra.size(); k += 4) {
    pixels.bgra[k + 2] = 255;
    pixels.bgra[k + 3] = (k / 4) % 40 < 20 ? 255 : 0;  // 오른쪽 절반 투명
  }
  ImageSpec png;
  png.source = pixels;
  png.rect = {60, 60, 160, 80};
  edit::AddImageCommand add_png(0, png);
  ASSERT_TRUE(add_png.execute(*doc));
  Bitmap gray;
  gray.width = gray.height = 16;
  gray.stride = 64;
  gray.pixels.assign(16 * 16 * 4, 96);
  auto jpeg = image::encode_jpeg(gray);
  ASSERT_TRUE(jpeg);
  ImageSpec jpg;
  jpg.source = JpegBytes{*jpeg, 16, 16};
  jpg.rect = {300, 300, 96, 96};
  edit::AddImageCommand add_jpg(0, jpg);
  ASSERT_TRUE(add_jpg.execute(*doc));
  const auto saved = out("images.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  expect_no_new_syntax_problems(testdata("scanned.pdf"), saved);
  expect_same_rendering(saved, "images");
}

// 이미지 교체·회전·맨 뒤로 (#331). 쪽 0 은 닫히지 않은 cm, 쪽 1 은 흰 배경(뒤로 보내면 가려진다)
// E-17 도장 (#392): 텍스트 도장(15°, 반투명)·JPEG 도장(−30°)·PNG 알파 도장·다른 프로그램 도장 이동·
// 1.3배 균등 크기. /Subtype /Stamp 를 직접 쓰고 AP 는 우리 것(텍스트 = 글리프 외곽선, 이미지 =
// AppendObject 이미지)이라 세 엔진이 같은 그림을 그려야 한다
TEST_P(CompatTest, StampAnnotations) {
  auto doc = PdfiumDocument::open(testdata("annotation-stamps.pdf"));
  ASSERT_TRUE(doc);
  engine::StampTextStyle style;
  style.label = "APPROVED";
  style.subtitle = "reviewer";
  style.color = Color{0x2E, 0x7D, 0x32, 255};
  style.name = "Approved";
  AnnotationSpec text;
  text.kind = AnnotationKind::kStamp;
  text.rect = {72, 300, 180, 48};
  text.stamp_text = style;
  text.stamp_angle = 15;
  text.stamp_base_width = 180;
  text.stamp_base_height = 48;
  text.color = style.color;
  text.color.a = 160;
  text.flags = kAnnotFlagPrint;
  text.contents = "APPROVED";
  // 80×60 초록 JPEG, 64×32 파랑(왼쪽)·투명(오른쪽) 픽셀
  Bitmap jpeg_bmp;
  jpeg_bmp.width = 80;
  jpeg_bmp.height = 60;
  jpeg_bmp.stride = 80 * 4;
  jpeg_bmp.pixels.resize(80 * 60 * 4);
  for (std::size_t i = 0; i < jpeg_bmp.pixels.size(); i += 4) {
    jpeg_bmp.pixels[i] = 40;
    jpeg_bmp.pixels[i + 1] = 160;
    jpeg_bmp.pixels[i + 2] = 40;
    jpeg_bmp.pixels[i + 3] = 255;
  }
  auto jpeg_bytes = image::encode_jpeg(jpeg_bmp);
  ASSERT_TRUE(jpeg_bytes);
  AnnotationSpec jpeg;
  jpeg.kind = AnnotationKind::kStamp;
  jpeg.rect = {330, 300, 160, 120};
  jpeg.stamp_image = std::make_shared<const ImageSource>(JpegBytes{*jpeg_bytes, 80, 60});
  jpeg.stamp_image_px[0] = 80;
  jpeg.stamp_image_px[1] = 60;
  jpeg.stamp_angle = -30;
  jpeg.color = {0, 0, 0, 255};
  jpeg.flags = kAnnotFlagPrint;
  ImagePixels px;
  px.width = 64;
  px.height = 32;
  px.bgra.resize(64 * 32 * 4);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 64; ++x) {
      std::uint8_t* p = px.bgra.data() + (y * 64 + x) * 4;
      if (x < 32) {
        p[0] = 220;
        p[1] = 0;
        p[2] = 0;
        p[3] = 255;
      } else {
        p[0] = p[1] = p[2] = p[3] = 0;
      }
    }
  AnnotationSpec png;
  png.kind = AnnotationKind::kStamp;
  png.rect = {72, 450, 192, 96};
  png.stamp_image = std::make_shared<const ImageSource>(std::move(px));
  png.stamp_image_px[0] = 64;
  png.stamp_image_px[1] = 32;
  png.color = {0, 0, 0, 200};
  png.flags = kAnnotFlagPrint;
  edit::AddAnnotationsCommand add({{0, text}, {0, jpeg}, {0, png}}, korean_font());
  ASSERT_TRUE(add.execute(*doc)) << add.execute(*doc).error().message;
  // 다른 프로그램 도장을 아래로 옮기고(/Rect 만), PNG 도장을 1.3배로
  edit::MoveAnnotationCommand move(0, "st-image", {0, 500});
  ASSERT_TRUE(move.execute(*doc)) << move.execute(*doc).error().message;
  const std::string png_id = add.items()[2].second.id;
  auto png_info = doc->stamp_info(0, png_id);
  ASSERT_TRUE(png_info);
  const Rect grown{png_info->rect.x, png_info->rect.y, png_info->rect.w * 1.3,
                   png_info->rect.h * 1.3};
  edit::ResizeAnnotationCommand resize(0, png_id, grown, nullptr);
  ASSERT_TRUE(resize.execute(*doc)) << resize.execute(*doc).error().message;
  const auto saved = out("stamps.pdf");
  auto result = save_document_safely(*doc, saved, {});
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->stamps_named);
  expect_no_new_syntax_problems(testdata("annotation-stamps.pdf"), saved);
  // 쪽 전체는 "원본보다 나빠지지 않음", 우리 도장 세 개 + 옮긴 외부 도장의 영역은 엔진 한도로
  {
    const cx::Limits limits = engine().limits();
    auto diff_of = [&](const std::filesystem::path& pdf) {
      auto d = PdfiumDocument::open(pdf);
      EXPECT_TRUE(d);
      RenderOptions o;
      o.scale = 1.0f;
      auto ours = d->render_page(0, o);
      EXPECT_TRUE(ours);
      const Bitmap theirs = render_of(pdf, 1);
      EXPECT_FALSE(theirs.empty());
      return std::tuple{std::move(*ours), theirs, pp::block_diff(*ours, theirs)};
    };
    const auto [before_ours, before_theirs, before] = diff_of(testdata("annotation-stamps.pdf"));
    const auto [ours, theirs, after] = diff_of(saved);
    std::cout << "[compat:" << engine().name() << "] stamps p0 mean " << after.mean << " max "
              << after.max << " (original " << before.mean << " / " << before.max << ")\n";
    EXPECT_LE(std::abs(after.width_delta), 2);
    EXPECT_LE(std::abs(after.height_delta), 2);
    EXPECT_LE(after.mean, std::max(limits.mean, before.mean + 0.2));
    EXPECT_LE(after.max, std::max(limits.max, before.max + 2.0));
    const auto region_max = [&](const Rect& r) {
      double worst = 0.0;
      for (int by = static_cast<int>(r.y); by + 8 <= static_cast<int>(r.bottom()); by += 8)
        for (int bx = static_cast<int>(r.x); bx + 8 <= static_cast<int>(r.right()); bx += 8) {
          long sa = 0, sb = 0;
          for (int y = by; y < by + 8; ++y)
            for (int x = bx; x < bx + 8; ++x) {
              sa += pp::gray_at(ours, x, y);
              sb += pp::gray_at(theirs, x, y);
            }
          worst = std::max(worst, std::abs(static_cast<double>(sa - sb)) / 64.0);
        }
      return worst;
    };
    std::vector<Rect> regions;
    for (const auto& [page, spec] : add.items()) {
      auto info = doc->stamp_info(0, spec.id);
      ASSERT_TRUE(info);
      regions.push_back(info->rect);
    }
    auto moved = doc->stamp_info(0, "st-image");
    ASSERT_TRUE(moved);
    EXPECT_NEAR(moved->rect.y, 108 + 500, 0.5);
    regions.push_back(moved->rect);
    for (const Rect& r : regions) {
      const int ink = pp::ink(theirs, static_cast<int>(r.x), static_cast<int>(r.y),
                              static_cast<int>(r.right()), static_cast<int>(r.bottom()));
      EXPECT_GT(ink, 20) << engine().name() << " draws nothing at " << r.x << "," << r.y;
      EXPECT_LE(region_max(r), limits.max) << engine().name() << " stamp at " << r.x << "," << r.y;
    }
  }
  if (lists_fonts()) {
    for (const auto& f : fonts_of(saved))
      EXPECT_FALSE(f.embedded) << "도장은 글꼴을 넣지 않는다(글리프 외곽선): " << f.name;
  }
  pp::Result annots_result;
  bool supported = false;
  auto actual = engine().annots(saved, scratch_.path(), &annots_result, &supported);
  if (!supported) return;
  ASSERT_TRUE(annots_result.ok) << engine().name() << ": " << annots_result.stderr_text;
  int stamps = 0;
  for (const std::string& row : actual)
    if (row.starts_with("1|Stamp|")) ++stamps;
  EXPECT_EQ(stamps, 3 + 3) << engine().name();  // 픽스처 3 + 우리 도장 3
}

TEST_P(CompatTest, RearrangedImages) {
  auto doc = PdfiumDocument::open(testdata("image-order.pdf"));
  ASSERT_TRUE(doc);
  ImagePixels red;
  red.width = 40;
  red.height = 20;
  for (int k = 0; k < 40 * 20; ++k)
    red.bgra.insert(red.bgra.end(),
                    {0, 0, static_cast<std::uint8_t>(k % 40 < 20 ? 255 : 120), 255});
  for (int page : {0, 1}) {
    ImageSpec spec;
    spec.source = red;
    spec.rect = {60, 60, 160, 80};
    edit::AddImageCommand add(page, spec);
    ASSERT_TRUE(add.execute(*doc));
    const std::string id = add.object_id();
    ImagePixels blue = red;
    for (std::size_t k = 0; k < blue.bgra.size(); k += 4) std::swap(blue.bgra[k], blue.bgra[k + 2]);
    edit::ReplaceImageCommand replace(page, id, blue);
    auto replaced = replace.execute(*doc);
    ASSERT_TRUE(replaced) << replaced.error().message;
    edit::RotateObjectCommand rotate(page, id);
    ASSERT_TRUE(rotate.execute(*doc));
    edit::ReorderObjectCommand back(page, id, engine::ObjectOrder::kToBack);
    auto moved = back.execute(*doc);
    ASSERT_TRUE(moved) << moved.error().message;
    EXPECT_EQ(back.hidden(), page == 1);
  }
  const auto saved = out("image-order.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  auto checked = QpdfTools::check(saved);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_TRUE(checked->warnings.empty());
  expect_no_new_syntax_problems(testdata("image-order.pdf"), saved);
  expect_same_rendering(saved, "image-order");
}

// 원본 이미지 옮기기·크기·삭제 (#463)
TEST_P(CompatTest, EditedOriginalImages) {
  auto doc = PdfiumDocument::open(testdata("original-images.pdf"));
  ASSERT_TRUE(doc);
  for (const auto& [page, index] :
       std::vector<std::pair<int, int>>{{0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 5}, {1, 0}, {1, 1}}) {
    const auto image = doc->page_objects(page)->at(static_cast<std::size_t>(index));
    edit::MoveObjectsCommand move(page, {image.id}, {12, -9});
    auto moved = move.execute(*doc);
    ASSERT_TRUE(moved) << moved.error().message;
    const Rect b = doc->page_objects(page)->at(static_cast<std::size_t>(index)).bbox;
    edit::ResizeObjectCommand resize(page, image.id, b, {b.x, b.y, b.w * 0.8, b.h * 0.9});
    auto sized = resize.execute(*doc);
    ASSERT_TRUE(sized) << sized.error().message;
  }
  edit::RemoveObjectsCommand remove(0, {doc->page_objects(0)->at(4).id});
  ASSERT_TRUE(remove.execute(*doc));
  const auto saved = out("original-images.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  auto checked = QpdfTools::check(saved);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_TRUE(checked->warnings.empty());
  expect_no_new_syntax_problems(testdata("original-images.pdf"), saved);
  expect_same_rendering(saved, "original-images");
}

// 원본 글 옮기기 (#465): 이어지는 Tj·' "·배율·클립·세로 방향 글을 모두 옮겨도 다른 뷰어와 같다
TEST_P(CompatTest, MovedOriginalText) {
  auto doc = PdfiumDocument::open(testdata("text-move.pdf"));
  ASSERT_TRUE(doc);
  for (int page = 0; page < 2; ++page) {
    const auto lines = *doc->text_lines(page);
    for (const TextLineInfo& line : lines) {
      if (line.text == "Shared cell") continue;
      edit::MoveOriginalTextCommand move(page, line.id, {18, 7});
      auto moved = move.execute(*doc);
      ASSERT_TRUE(moved) << line.text << ": " << moved.error().message;
    }
  }
  const auto saved = out("text-move.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  auto checked = QpdfTools::check(saved);
  ASSERT_TRUE(checked) << checked.error().message;
  EXPECT_TRUE(checked->warnings.empty());
  expect_no_new_syntax_problems(testdata("text-move.pdf"), saved);
  expect_same_rendering(saved, "text-move");
}

// 찾아 바꾸기 (#467): 원래 글꼴로 바꾼 줄과 대체 글꼴로 바꾼 줄이 섞여도 다른 뷰어와 같다
TEST_P(CompatTest, ReplacedMatches) {
  const edit::FaceProvider faces = [](const std::string&, FontStyle, const std::string&) {
    return edit::FaceChoice{korean_font(), false};
  };
  for (const auto& [query, replacement] :
       std::vector<std::pair<std::string, std::string>>{{"the", "that"}, {"and", "한글"}}) {
    auto doc = PdfiumDocument::open(testdata("text-paragraphs.pdf"));
    ASSERT_TRUE(doc);
    edit::ReplaceRequest request;
    request.query = query;
    request.replacement = replacement;
    for (int page = 0; page < doc->page_count(); ++page)
      request.pages.push_back({page, doc->search_page(page, query, {})->rects});
    auto plan = edit::plan_replacements(*doc, request, faces);
    ASSERT_TRUE(plan) << plan.error().message;
    edit::ReplaceMatchesCommand command(*plan, faces);
    auto done = command.execute(*doc);
    ASSERT_TRUE(done) << done.error().message;
    EXPECT_GT(command.replaced(), 0);
    const auto saved = out("replaced.pdf");
    ASSERT_TRUE(save_document_safely(*doc, saved, {}));
    auto checked = QpdfTools::check(saved);
    ASSERT_TRUE(checked) << checked.error().message;
    EXPECT_TRUE(checked->warnings.empty());
    EXPECT_TRUE(contains(text_of(saved, 1), replacement));
    expect_no_new_syntax_problems(testdata("text-paragraphs.pdf"), saved);
    expect_same_rendering(saved, "replaced");
  }
}

// 새 글꼴·가운데·오른쪽 정렬 상자 (#331)
TEST_P(CompatTest, RestyledTextBoxes) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  edit::TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {60, 120};
  spec.size = 18;
  spec.utf8 = "한글 텍스트 추가 검증\nOnPdf 2026";
  spec.face = korean_font();
  edit::AddTextCommand add(spec);
  ASSERT_TRUE(add.execute(*doc));
  const std::string box = doc->text_objects(0)->front().box;
  for (auto align : {engine::ParagraphAlign::kRight, engine::ParagraphAlign::kCenter}) {
    edit::ReplaceTextBoxCommand cmd(0, box, korean_font(), std::nullopt, std::nullopt, std::nullopt,
                                    std::nullopt, std::nullopt, {korean_font(), align});
    auto done = cmd.execute(*doc);
    ASSERT_TRUE(done) << done.error().message;
  }
  const auto saved = out("restyled.pdf");
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  EXPECT_TRUE(contains(text_of(saved, 1), "한글 텍스트 추가 검증"));
  expect_no_new_syntax_problems(testdata("simple.pdf"), saved);
  expect_same_rendering(saved, "restyled");
  expect_inserted_text_drawn(saved, "restyled");
}

// ---------------------------------------------------------------- 암호 저장본 (#191)

// 한글 텍스트 상자를 넣은 simple.pdf 를 security 로 저장한다
std::filesystem::path save_protected(const std::filesystem::path& target,
                                     const DocumentSecurity& security) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  EXPECT_TRUE(doc);
  if (!doc) return {};
  edit::TextBoxSpec spec;
  spec.page = 0;
  spec.origin = {60, 120};
  spec.size = 18;
  spec.utf8 = "한글 텍스트 추가 검증";
  spec.face = korean_font();
  edit::AddTextCommand add(spec);
  EXPECT_TRUE(add.execute(*doc));
  SaveOptions options;
  options.security = security;
  auto saved = save_document_safely(*doc, target, options);
  EXPECT_TRUE(saved) << (saved ? "" : saved.error().message);
  return target;
}

// E-9: ASCII 열기 암호 + 권한 암호 + 복사 금지·인쇄 저품질 — 엔진이 열기 암호로 같은 내용·같은 권한
TEST_P(CompatTest, PasswordProtected) {
  DocumentSecurity security;
  security.user_password = "open-pw";
  security.owner_password = "owner-pw";
  security.permissions.copy = false;
  security.permissions.print = PrintPermission::kLowResolution;
  const auto saved = save_protected(out("protected.pdf"), security);
  ASSERT_FALSE(saved.empty());
  {
    pp::Result result;
    (void)engine().render(saved, 1, 72, scratch_.path(), &result, "");
    EXPECT_FALSE(result.ok) << engine().name() << ": opened without the password";
  }
  EXPECT_TRUE(contains(text_of(saved, 1, "open-pw"), "한글 텍스트 추가 검증"))
      << "암호화 뒤에도 ToUnicode";
  expect_same_rendering(saved, "protected", "open-pw");
  expect_inserted_text_drawn(saved, "protected", "open-pw");
  const cx::EnginePermissions user = engine().permissions(saved, "open-pw", scratch_.path());
  EXPECT_TRUE(user.opened) << user.detail;
  EXPECT_TRUE(user.encrypted) << user.detail;
  EXPECT_FALSE(user.copy) << "복사 금지: " << user.detail;
  EXPECT_TRUE(user.print) << "인쇄 저품질은 허용: " << user.detail;
  if (lists_fonts()) EXPECT_NE(user.detail.find("AES-256"), std::string::npos) << user.detail;
  const cx::EnginePermissions owner = engine().permissions(saved, "owner-pw", scratch_.path());
  EXPECT_TRUE(owner.opened) << owner.detail;
  if (!lists_fonts()) EXPECT_TRUE(owner.copy) << "권한 암호로는 전부 허용: " << owner.detail;
}

// E-9b: 한글 열기 암호 — 규격(R6 = UTF-8)대로 Poppler 는 연다. PDFKit(macOS 미리보기·Safari)은
// ASCII 가 아닌 열기 암호를 풀지 못한다(macOS 26.6 실측, Quartz 도 그런 암호로는 만들지 못한다) —
// 앱은 대화상자에서 경고한다(security_ascii_warning). 이 기대가 깨지면 Apple 이 고친 것이니 경고를
// 다시 본다
TEST_P(CompatTest, KoreanPassword) {
  DocumentSecurity security;
  security.user_password = "한글암호";
  security.owner_password = "owner-pw";
  const auto saved = save_protected(out("korean-password.pdf"), security);
  ASSERT_FALSE(saved.empty());
  const cx::EnginePermissions user = engine().permissions(saved, "한글암호", scratch_.path());
  if (!engine().opens_non_ascii_passwords()) {
    EXPECT_FALSE(user.opened) << "PDFKit 이 비ASCII 열기 암호를 풀었다 — 경고 문구를 다시 볼 때: "
                              << user.detail;
  } else {
    EXPECT_TRUE(user.opened) << user.detail;
    EXPECT_TRUE(contains(text_of(saved, 1, "한글암호"), "한글 텍스트 추가 검증"));
    expect_same_rendering(saved, "korean-password", "한글암호");
  }
  const cx::EnginePermissions owner = engine().permissions(saved, "owner-pw", scratch_.path());
  EXPECT_TRUE(owner.opened) << "ASCII 권한 암호로는 어느 엔진이든 열린다: " << owner.detail;
}

// E-10: 리댁션 저장본(#207) — 지운 글은 엔진 추출에도 없고 남은 글은 있으며, 덮개와 함께 렌더가
// PDFium 과 같다(글리프 분할 TJ 보정·이미지 제거가 다른 엔진에서도 같은 자리). 문법 경고 없음
TEST_P(CompatTest, Redacted) {
  struct Case {
    const char* file;
    const char* removed;  // 지울 글 (추출 글자 상자로 표시)
    const char* kept;     // 같은 줄에 남는 글
  };
  for (const Case c : {Case{"redact-quote.pdf", "spaced words", "in this line"},
                       Case{"redact-image.pdf", "between the", "images"}}) {
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc) << c.file;
    auto index = doc->load_text(0);
    ASSERT_TRUE(index) << c.file;
    std::u32string want;
    for (char ch : std::string_view(c.removed)) want.push_back(static_cast<unsigned char>(ch));
    Rect mark;
    for (const auto& line : index->lines) {
      std::u32string text;
      for (int i = line.chars.start; i < line.chars.end; ++i)
        text.push_back(index->chars[static_cast<std::size_t>(i)].code);
      const auto at = text.find(want);
      if (at == std::u32string::npos) continue;
      for (std::size_t k = 0; k < want.size(); ++k)
        mark = mark.united(index->chars[static_cast<std::size_t>(line.chars.start) + at + k].box);
      break;
    }
    ASSERT_FALSE(mark.empty()) << c.file;
    std::vector<RedactionMark> marks = {{0, mark}};
    if (std::string_view(c.file) == "redact-image.pdf")
      marks.push_back({0, Rect{398, 410, 124, 84}});  // /Im2 (이 쪽만 쓰는 XObject)
    edit::ApplyRedactionsCommand cmd(marks, {});
    ASSERT_TRUE(cmd.execute(*doc)) << c.file;
    const auto saved = out(c.file);
    ASSERT_TRUE(save_document_safely(*doc, saved, {})) << c.file;
    const std::string text = text_of(saved, 1);
    EXPECT_FALSE(contains(text, c.removed)) << c.file << ":\n" << text;
    EXPECT_TRUE(contains(text, c.kept)) << c.file << ":\n" << text;
    expect_no_new_syntax_problems(testdata(c.file), saved);
    expect_same_rendering(saved, c.file);
  }
}

// E-18: 용량 줄인 사본 (#473) — 다시 부호화한 JPEG(RGB·Gray·Adobe 표식 없는 CMYK·16→8비트)·같은
// 배율 SMask·Form·주석 AP 안 그림을 엔진도 PDFium 처럼 그린다. 손대지 않은 그림(Indexed·ImageMask·
// 패턴)도 그대로
TEST_P(CompatTest, CompressedCopy) {
  const auto saved = out("compressed-balanced.pdf");
  CompressOptions options;
  options.level = CompressLevel::kBalanced;
  auto result = compress_file_safely({testdata("compress-images.pdf"), ""}, saved, options);
  ASSERT_TRUE(result && result->saved) << (result ? "not smaller" : result.error().message);
  expect_same_rendering(saved, "compressed");
  expect_no_new_syntax_problems(testdata("compress-images.pdf"), saved);
}

INSTANTIATE_TEST_SUITE_P(Engines, CompatTest, ::testing::Values("poppler", "coregraphics"),
                         [](const ::testing::TestParamInfo<std::string>& info) {
                           return info.param;
                         });

}  // namespace
}  // namespace onpdf::engine

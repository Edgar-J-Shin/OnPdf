// 코퍼스 왕복 테스트 (#119): testdata/corpus.tsv 의 공개 PDF(라이선스 확인, 커밋 SHA·sha256 고정)를
// `python3 testdata/gen/fetch_corpus.py` 로 받아 두면 파일마다 열기 → 안전 저장 → 다시 열기 비교 →
// qpdf 검사를 돈다(검사 본문은 roundtrip_checks.h). 계획서 성공 기준 "200개 이상에서 깨지는 파일
// 0건". 파일이 없으면 SKIP, ONPDF_CORPUS_REQUIRED 가 설정돼 있으면(CI) FAIL.

#include "onpdf/core/engine/compress.h"
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/engine/structure.h"
#include "onpdf/edit/replace_matches.h"

#include "../manifest.h"
#include "../test_support.h"
#include "roundtrip_checks.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::every_page;
using onpdf::test::parse_number;
using onpdf::test::split_tabs;
using onpdf::test::testdata;

struct CorpusEntry {
  std::string name;
  std::string source;
  std::string path;
  std::string sha256;
  std::uint64_t size = 0;
  std::string expect;  // ok | password | invalid
  std::string password;
  std::string note;
};

struct Corpus {
  std::vector<CorpusEntry> entries;
  std::vector<std::string> bad_rows;
};

// 정적 초기화 시점에 호출되므로 절대 던지지 않는다. 잘못된 행은 bad_rows 에 기록만 한다.
const Corpus& corpus() {
  static const Corpus c = [] {
    Corpus result;
    std::ifstream in(testdata("corpus.tsv"));
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
      ++line_no;
      if (line.empty() || line[0] == '#') continue;
      auto cols = split_tabs(line);
      if (cols[0] == "name") continue;
      if (cols.size() != 8) {
        result.bad_rows.push_back("line " + std::to_string(line_no) + ": expected 8 columns");
        continue;
      }
      CorpusEntry e;
      e.name = cols[0];
      e.source = cols[1];
      e.path = cols[2];
      e.sha256 = cols[3];
      if (!parse_number(cols[4], e.size)) {
        result.bad_rows.push_back("line " + std::to_string(line_no) + ": size not numeric");
        continue;
      }
      e.expect = cols[5];
      e.password = cols[6];
      e.note = cols[7];
      result.entries.push_back(std::move(e));
    }
    return result;
  }();
  return c;
}

std::filesystem::path corpus_file(const CorpusEntry& e) {
  return testdata("corpus") / path_from_utf8(e.source) / path_from_utf8(e.name);
}

// gtest 파라미터 이름: 영숫자 외는 '_'. 두 파일이 같은 이름이 되면 gtest 가 실행 때 중단하므로
// CorpusList.IsWellFormed 가 유일성을 검사한다
std::string gtest_name_of(const CorpusEntry& e) {
  std::string name;
  for (char c : e.source + "_" + e.name) {
    const auto ch = static_cast<unsigned char>(c);
    name += std::isalnum(ch) ? static_cast<char>(ch) : '_';
  }
  return name;
}

std::string corpus_test_name(const ::testing::TestParamInfo<CorpusEntry>& info) {
  return gtest_name_of(info.param);
}

bool corpus_required() {
  const char* env = std::getenv("ONPDF_CORPUS_REQUIRED");
  return env != nullptr && *env != '\0' && std::string(env) != "0";
}

class CorpusRoundtrip : public ::testing::TestWithParam<CorpusEntry> {};

TEST_P(CorpusRoundtrip, SaveAndReopenMatches) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  const std::string label = e.name + " [" + e.source + "]";
  if (!std::filesystem::is_regular_file(file)) {
    if (corpus_required()) {
      FAIL() << label << " stage=fetch: file missing — run python3 testdata/gen/fetch_corpus.py";
    }
    GTEST_SKIP() << "corpus file not downloaded (python3 testdata/gen/fetch_corpus.py)";
  }

  if (e.expect == "invalid") {
    auto doc = PdfiumDocument::open(file, e.password);
    EXPECT_FALSE(doc) << label << " stage=open: expected to fail but opened";
    return;
  }
  if (e.expect == "password") {
    auto without = PdfiumDocument::open(file);
    ASSERT_FALSE(without) << label << " stage=open: opened without a password";
    EXPECT_EQ(without.error().code, ErrorCode::kPasswordRequired) << label << " stage=open";
  }
  onpdf::test::expect_roundtrip(file, e.password, label);
}

// 줄 분석의 객체 글(한 번 훑기, #252)이 옛 방식(FPDFTextObj_GetText)과 같다 — 쪽 앞 30쪽
TEST_P(CorpusRoundtrip, ObjectTextsMatchReference) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  for (int page = 0; page < std::min(doc->page_count(), 30); ++page) {
    auto mismatches = doc->debug_check_object_texts(page);
    ASSERT_TRUE(mismatches) << e.name << " p" << page << ": " << mismatches.error().message;
    EXPECT_EQ(*mismatches, 0) << e.name << " p" << page;
  }
}

// 순번 ↔ 위치 대조 (#393): qpdf 로 계산한 위치가 PDFium 객체 위치와 맞는다 — 틀린 거절이 없다
TEST_P(CorpusRoundtrip, ObjectPlacesMatchPdfium) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  const auto bytes = onpdf::test::read_bytes(file);
  for (int page = 0; page < std::min(doc->page_count(), 30); ++page) {
    auto check = doc->debug_check_object_map(page, bytes);
    // qpdf 가 쪽 트리를 못 읽는 손상 문서(수술도 거절한다)
    if (!check) GTEST_SKIP() << check.error().message;
    EXPECT_EQ(check->mismatches, 0) << e.name << " p" << page << ": " << check->first;
  }
}

// 글자 수가 같은 수정 (#394): 임베딩 글꼴 줄마다 이미 있는 글자로 한 글자를 바꾼다 — 코드 치환이면
// 새 글이 추출되고, 취소하면 원래 글이다. 치환할 수 없으면 보통 수술(또는 그 거절)로 간다
TEST_P(CorpusRoundtrip, SameLengthLineEdit) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  if (e.size > 1'000'000) GTEST_SKIP() << "줄마다 문서를 다시 저장한다 — 큰 파일은 뺀다";
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  int swapped = 0;
  for (int page = 0; page < std::min(doc->page_count(), 3); ++page) {
    auto lines = doc->text_lines(page);
    ASSERT_TRUE(lines) << e.name;
    int on_page = 0;
    for (std::size_t i = 0; i < lines->size() && on_page < 5; ++i) {
      const TextLineInfo line = (*lines)[i];
      if (!line.editable || !line.font_embedded || line.font_type3 || line.runs.size() != 1)
        continue;
      // 서로 다른 ASCII 글자 둘: 뒤 글자를 앞 자리에
      std::string text = line.text;
      std::size_t a = 0;
      const auto plain = [](char c) { return c > ' ' && c < 0x7F; };
      while (a < text.size() && !plain(text[a])) ++a;
      std::size_t b = a;
      while (b < text.size() && (!plain(text[b]) || text[b] == text[a])) ++b;
      if (b >= text.size()) continue;
      text[a] = text[b];
      ++on_page;
      LineReplacement r;
      r.utf8 = text;
      auto result = doc->replace_text_line(page, line.id, r);
      if (!result) continue;  // 보통 수술의 거절 (대체 글꼴을 주지 않았다)
      if (result->box.empty()) {
        ++swapped;
        auto now = doc->text_lines(page);
        ASSERT_TRUE(now);
        EXPECT_TRUE(
            std::any_of(now->begin(), now->end(), [&](const auto& l) { return l.text == text; }))
            << e.name << " p" << page << ": " << text;
      }
      ASSERT_TRUE(doc->restore_document_state(result->before)) << e.name;
      doc->drop_document_state(result->before);
      auto back = doc->text_lines(page);
      ASSERT_TRUE(back);
      ASSERT_EQ(back->size(), lines->size()) << e.name;
      EXPECT_EQ((*back)[i].id, line.id) << e.name;
    }
  }
  RecordProperty("swapped", swapped);
}

// 원본 이미지 옮기기·삭제 (#463): 거절이 아니면 새 자리에 놓이고, 취소하면 원래 그림이다. 다른
// 내용이 바뀌지 않는지는 엔진이 스스로 확인한다
TEST_P(CorpusRoundtrip, OriginalImageEdits) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  if (e.size > 1'000'000) GTEST_SKIP() << "이미지마다 문서를 다시 저장한다 — 큰 파일은 뺀다";
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  int placed = 0, removed = 0, refused = 0;
  std::string reasons;
  const auto refuse = [&](const Error& error) {
    ++refused;
    reasons += error.message + "; ";
  };
  for (int page = 0; page < std::min(doc->page_count(), 3); ++page) {
    auto objects = doc->page_objects(page);
    if (!objects) continue;
    int on_page = 0;
    for (const PageObjectInfo& image : *objects) {
      if (image.kind != ObjectKind::kImage || image.marked || ++on_page > 3) continue;
      const Rect target{image.bbox.x + 4, image.bbox.y + 5, image.bbox.w * 0.9, image.bbox.h * 0.9};
      if (!(target.w > 0) || !(target.h > 0)) continue;
      if (auto before = doc->place_original_image(page, image.id, target); before) {
        ++placed;
        ASSERT_TRUE(doc->restore_document_state(*before)) << e.name;
        doc->drop_document_state(*before);
      } else {
        refuse(before.error());
      }
      if (auto before = doc->remove_original_image(page, image.id); before) {
        ++removed;
        ASSERT_TRUE(doc->restore_document_state(*before)) << e.name;
        doc->drop_document_state(*before);
      } else {
        refuse(before.error());
      }
      auto back = doc->page_objects(page);
      ASSERT_TRUE(back);
      EXPECT_EQ(back->size(), objects->size()) << e.name;
    }
  }
  RecordProperty("placed", placed);
  RecordProperty("removed", removed);
  RecordProperty("refused", refused);
  RecordProperty("reasons", reasons);
}

// 원본 글 옮기기 (#465): 쪽마다 앞·가운데·끝 줄과 첫 문단을 옮겨 본다. 옮겼으면 그 글만 Δ 만큼
// 움직였다는 것은 엔진이 확인하므로(아니면 되돌리고 거절) 여기서는 통계와 취소를 본다
TEST_P(CorpusRoundtrip, OriginalTextMoves) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  if (e.size > 1'000'000) GTEST_SKIP() << "줄마다 문서를 다시 저장한다 — 큰 파일은 뺀다";
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  int moved = 0, refused = 0;
  std::string reasons;
  for (int page = 0; page < std::min(doc->page_count(), 2); ++page) {
    auto lines = doc->text_lines(page);
    if (!lines || lines->empty()) continue;
    std::set<std::string> ids{lines->front().id, (*lines)[lines->size() / 2].id, lines->back().id};
    for (const auto& l : *lines)
      if (l.paragraph) {
        ids.insert(l.paragraph->id);
        break;
      }
    for (const std::string& id : ids) {
      auto before = doc->move_original_text(page, id, {3, -4});
      if (!before) {
        ++refused;
        reasons += before.error().message + "; ";
        continue;
      }
      ++moved;
      ASSERT_TRUE(doc->restore_document_state(*before)) << e.name;
      doc->drop_document_state(*before);
      auto back = doc->text_lines(page);
      ASSERT_TRUE(back);
      EXPECT_EQ(back->size(), lines->size()) << e.name;
    }
  }
  RecordProperty("moved", moved);
  RecordProperty("refused", refused);
  RecordProperty("reasons", reasons);
}

// 찾아 바꾸기 (#467): 첫 쪽에서 가장 흔한 낱말을 한 글자 긴 글로 모두 바꾼다 → 통계, 취소하면 글이
// 그대로 돌아온다
TEST_P(CorpusRoundtrip, ReplaceAllMatches) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  if (e.size > 1'000'000) GTEST_SKIP() << "글마다 문서를 다시 저장한다 — 큰 파일은 뺀다";
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  auto lines = doc->text_lines(0);
  if (!lines || lines->empty()) GTEST_SKIP();
  std::map<std::string, int> words;
  for (const auto& l : *lines) {
    std::string word;
    for (const char c : l.text + " ") {
      if (std::isalpha(static_cast<unsigned char>(c)) != 0) {
        word += c;
      } else {
        if (word.size() >= 2) ++words[word];
        word.clear();
      }
    }
  }
  if (words.empty()) GTEST_SKIP();
  const auto common = std::max_element(
      words.begin(), words.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
  auto found = doc->search_page(0, common->first, {.match_case = true, .whole_word = true});
  ASSERT_TRUE(found);
  if (found->rects.empty()) GTEST_SKIP();
  if (found->rects.size() > 12) found->rects.resize(12);
  auto face = edit::FontFace::load(onpdf::test::testdata("fonts") / "NotoSansKR-subset.ttf");
  ASSERT_TRUE(face);
  const edit::FaceProvider faces = [&](const std::string&, FontStyle, const std::string&) {
    return edit::FaceChoice{*face, false};
  };
  edit::ReplaceRequest request{common->first,
                               common->first + common->first.back(),
                               {.match_case = true, .whole_word = true},
                               {{0, found->rects}},
                               {}};
  auto plan = edit::plan_replacements(*doc, request, faces);
  ASSERT_TRUE(plan) << e.name << ": " << plan.error().message;
  edit::ReplaceMatchesCommand command(*plan, faces);
  auto done = command.execute(*doc);
  std::string reasons;
  for (const auto& s : command.skipped())
    reasons += std::to_string(static_cast<int>(s.reason)) + "x" + std::to_string(s.count) + "; ";
  RecordProperty("replaced", command.replaced());
  RecordProperty("reasons", reasons);
  if (done) ASSERT_TRUE(command.undo(*doc)) << e.name;
  command.discard(*doc);
  auto back = doc->text_lines(0);
  ASSERT_TRUE(back);
  ASSERT_EQ(back->size(), lines->size()) << e.name;
  for (std::size_t i = 0; i < back->size(); ++i) EXPECT_EQ((*back)[i].text, (*lines)[i].text);
}

// 목차 편집(#256): 편집 가능한 문서마다 첫 항목 이름 바꾸기 + 최상위 항목 추가 → 저장 → 다시
// 연 목차가 편집 결과와 같다 (원본 순번 대응·재작성·검증 경로 전체)
TEST_P(CorpusRoundtrip, OutlineEditSurvivesSave) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  auto before = doc->load_outline();
  ASSERT_TRUE(before) << e.name;
  if (!before->editable) GTEST_SKIP() << "outline not editable: " << before->edit_block;
  if (!before->empty()) {
    auto renamed = doc->set_outline_title(before->items.front().id, "편집됨 #256");
    ASSERT_TRUE(renamed) << e.name << ": " << renamed.error().message;
  }
  OutlineInsert spec;
  spec.title = "Added by OnPdf";
  spec.target = OutlineTarget{doc->page_count() - 1, {0, 0}};
  auto added = doc->add_outline_item(spec);
  ASSERT_TRUE(added) << e.name << ": " << added.error().message;
  auto expected = doc->load_outline();
  ASSERT_TRUE(expected);
  onpdf::test::ScopedTempDir dir;
  const auto out = dir / "outline.pdf";
  auto saved = save_document_safely(*doc, out, every_page());
  ASSERT_TRUE(saved) << e.name << ": " << saved.error().message;
  EXPECT_TRUE(saved->outline_written);
  auto reopened = PdfiumDocument::open(out, e.password);
  ASSERT_TRUE(reopened) << e.name;
  auto actual = reopened->load_outline();
  ASSERT_TRUE(actual);
  ASSERT_EQ(actual->items.size(), expected->items.size()) << e.name;
  for (std::size_t i = 0; i < actual->items.size(); ++i) {
    EXPECT_EQ(actual->items[i].title, expected->items[i].title) << e.name << " #" << i;
    EXPECT_EQ(actual->items[i].depth, expected->items[i].depth) << e.name << " #" << i;
  }
}

// 복구 저장 (#281): qpdf 가 경고·오류를 내는 코퍼스 파일에 복구를 시도한다 — 성공이면 사본은
// 경고까지 깨끗해야 하고, 실패(복구 불가·qpdf 가 모르는 필터 등)는 오류 반환 + 출력 없음이면
// 된다(원본 불변이 핵심). 깨끗이 열리는 파일은 SKIP — 복구 대상이 아니다.
// 손상 판정은 제품과 같은 scan_document(QpdfHealth) 로 한다 — check 는 선형화 검사를 포함해
// 손상 선형화 파일(qpdf linearization-nshared-total)에서 200초 넘게 걸리고 CI 에서는 예외를
// 던졌다; 제품은 손상 입력에 check 를 돌리지 않는다(검증 check 는 갓 쓴 사본에만)
TEST_P(CorpusRoundtrip, RepairAttemptOnDamaged) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file)) GTEST_SKIP();
  auto health = QpdfTools::scan_document(onpdf::test::read_bytes(file), e.password);
  if (health && health->qpdf_health == QpdfHealth::kOk) GTEST_SKIP() << "qpdf opens it cleanly";
  const std::string label = e.name + " [" + e.source + "]";
  onpdf::test::ScopedTempDir dir;
  const auto out = dir / "repaired.pdf";
  const auto security =
      e.password.empty() ? OutputSecurity::plain() : OutputSecurity::copy(file, e.password);
  std::vector<std::string> warnings;
  auto saved = repair_file_safely({file, e.password}, out, security, {}, &warnings);
  if (!saved) {
    EXPECT_FALSE(std::filesystem::exists(out)) << label << ": 실패면 출력이 없어야 한다";
    return;
  }
  auto check = QpdfTools::check(out, security.reopen_password());
  ASSERT_TRUE(check) << label << ": " << check.error().message;
  EXPECT_TRUE(check->warnings.empty()) << label << ": 복구 사본은 경고까지 깨끗";
}

// 용량 줄인 사본 (#473): 무손실·최소 단계. 성공이면 쪽 수가 같고 첫 쪽이 거의 같게 그려진다(무손실은
// 그림을 건드리지 않으므로 더 엄격). 실패면 출력이 없다 — 쪽을 잃는 손상 입력(qpdf 가 다르게
// 읽는다)은 쪽 수 검증이 거절해야 한다. 1MB 넘는 파일은 뺀다(파일마다 사본 두 개)
TEST_P(CorpusRoundtrip, CompressKeepsDocument) {
  const CorpusEntry& e = GetParam();
  const auto file = corpus_file(e);
  if (!std::filesystem::is_regular_file(file) || e.expect == "invalid") GTEST_SKIP();
  if (e.size > 1'000'000) GTEST_SKIP() << "큰 파일은 뺀다";
  auto doc = PdfiumDocument::open(file, e.password);
  ASSERT_TRUE(doc) << e.name;
  const int pages = doc->page_count();
  RenderOptions ro;
  ro.scale = 0.5f;
  auto before = doc->render_page(0, ro);
  const std::string label = e.name + " [" + e.source + "]";
  const auto security =
      e.password.empty() ? OutputSecurity::plain() : OutputSecurity::copy(file, e.password);
  onpdf::test::ScopedTempDir dir;
  for (const auto level : {CompressLevel::kLossless, CompressLevel::kSmall}) {
    SCOPED_TRACE(std::string(compress_level_name(level)));
    const auto out = dir / (std::string(compress_level_name(level)) + ".pdf").c_str();
    CompressOptions options;
    options.level = level;
    options.expected_pages = pages;
    auto result = compress_file_safely({file, e.password}, out, options, security);
    if (!result || !result->saved) {
      EXPECT_FALSE(std::filesystem::exists(out)) << label << ": 쓰지 않았으면 출력이 없어야 한다";
      continue;
    }
    EXPECT_LT(std::filesystem::file_size(out), e.size) << label;
    auto copy = PdfiumDocument::open(out, security.reopen_password());
    ASSERT_TRUE(copy) << label << ": " << copy.error().message;
    EXPECT_EQ(copy->page_count(), pages) << label;
    auto after = copy->render_page(0, ro);
    if (!before || !after) continue;  // 렌더 폭탄 등 (#121)
    ASSERT_EQ(before->width, after->width) << label;
    ASSERT_EQ(before->height, after->height) << label;
    const auto d = onpdf::test::block_mean_diff(*before, *after);
    EXPECT_LT(d.mean, level == CompressLevel::kLossless ? 0.05 : 3.0) << label;
    RecordProperty(std::string("mean_") + std::string(compress_level_name(level)),
                   std::to_string(d.mean));
  }
}

INSTANTIATE_TEST_SUITE_P(Corpus, CorpusRoundtrip, ::testing::ValuesIn(corpus().entries),
                         corpus_test_name);

// 목록 자체: 행 형식, 200개 이상, 출처 안 이름 유일, 암호 행의 암호, 알려진 출처
TEST(CorpusList, IsWellFormed) {
  for (const auto& row : corpus().bad_rows) ADD_FAILURE() << "corpus.tsv " << row;
  EXPECT_GE(corpus().entries.size(), 200u);
  static const std::set<std::string> kSources = {"pdfium", "qpdf", "pdfjs", "pdfbox"};
  static const std::set<std::string> kExpects = {"ok", "password", "invalid"};
  std::set<std::pair<std::string, std::string>> names;
  std::set<std::string> gtest_names;
  for (const auto& e : corpus().entries) {
    EXPECT_TRUE(gtest_names.insert(gtest_name_of(e)).second)
        << e.source << "/" << e.name << ": gtest name collides with another file";
    EXPECT_TRUE(kSources.contains(e.source)) << e.name << ": unknown source " << e.source;
    EXPECT_TRUE(kExpects.contains(e.expect)) << e.name << ": unknown expect " << e.expect;
    EXPECT_EQ(e.sha256.size(), 64u) << e.name;
    EXPECT_GT(e.size, 0u) << e.name;
    if (e.expect == "password") EXPECT_FALSE(e.password.empty()) << e.name << ": no password";
    EXPECT_TRUE(names.insert({e.source, e.name}).second)
        << e.source << "/" << e.name << ": duplicate name";
  }
}

}  // namespace
}  // namespace onpdf::engine

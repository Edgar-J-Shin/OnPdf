// testdata/manifest.tsv 의 모든 파일을 열어 기대값(열림/암호/손상, 쪽 수, 첫 쪽 크기)과 비교한다.
// 새 테스트 PDF 는 manifest 에 한 줄 추가하면 자동으로 검증된다.

#include "onpdf/core/engine/pdfium_document.h"

#include "../manifest.h"
#include "../test_support.h"
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace onpdf::engine {
namespace {

using onpdf::test::testdata;

using onpdf::test::load_manifest;
using onpdf::test::manifest;
using onpdf::test::ManifestEntry;
using onpdf::test::test_name;

void expect_opened(const ManifestEntry& e, const Result<PdfiumDocument>& doc) {
  ASSERT_TRUE(doc) << e.file << ": " << doc.error().message;
  EXPECT_EQ(doc->page_count(), e.pages) << e.file;
  if (e.pages > 0) {
    auto size = doc->page_size(0);
    ASSERT_TRUE(size) << e.file;
    EXPECT_NEAR(size->width, e.width, 0.5) << e.file;
    EXPECT_NEAR(size->height, e.height, 0.5) << e.file;
    RenderOptions options;
    options.scale = 0.25f;
    auto bitmap = doc->render_page(0, options);
    EXPECT_TRUE(bitmap) << e.file << ": " << (bitmap ? "" : bitmap.error().message);
    // 텍스트 인덱스 추출이 모든 파일에서 크래시 없이 끝나고 글자 수가 기대와 같아야 한다
    auto text = doc->load_text(0);
    ASSERT_TRUE(text) << e.file << ": " << text.error().message;
    if (e.chars >= 0) EXPECT_EQ(text->char_count(), e.chars) << e.file;
    // 줄 분석의 객체 글(한 번 훑기, #252) = 옛 방식(FPDFTextObj_GetText)
    for (int page = 0; page < doc->page_count(); ++page) {
      auto mismatches = doc->debug_check_object_texts(page);
      ASSERT_TRUE(mismatches) << e.file << " p" << page;
      EXPECT_EQ(*mismatches, 0) << e.file << " p" << page;
    }
  }
}

class ManifestTest : public ::testing::TestWithParam<ManifestEntry> {};

TEST_P(ManifestTest, OpensAsExpected) {
  const ManifestEntry& e = GetParam();
  auto doc = PdfiumDocument::open(testdata(e.file.c_str()));

  if (e.expect == "ok") {
    expect_opened(e, doc);
    if (!e.owner_password.empty()) {
      // 소유자 암호만 있는 문서: 소유자 암호로도 열려야 한다
      auto owner = PdfiumDocument::open(testdata(e.file.c_str()), e.owner_password);
      EXPECT_TRUE(owner) << e.file << " (owner password)";
    }
    return;
  }
  if (e.expect == "password") {
    ASSERT_FALSE(doc) << e.file << ": opened without password";
    EXPECT_EQ(doc.error().code, ErrorCode::kPasswordRequired) << e.file;
    auto wrong = PdfiumDocument::open(testdata(e.file.c_str()), "wrong-password");
    ASSERT_FALSE(wrong) << e.file;
    EXPECT_EQ(wrong.error().code, ErrorCode::kPasswordRequired) << e.file;
    auto user = PdfiumDocument::open(testdata(e.file.c_str()), e.password);
    expect_opened(e, user);
    if (!e.owner_password.empty()) {
      auto owner = PdfiumDocument::open(testdata(e.file.c_str()), e.owner_password);
      expect_opened(e, owner);
    }
    return;
  }
  if (e.expect == "invalid") {
    ASSERT_FALSE(doc) << e.file << ": opened unexpectedly";
    EXPECT_EQ(doc.error().code, ErrorCode::kInvalidFormat) << e.file;
    return;
  }
  FAIL() << e.file << ": unknown expect '" << e.expect << "'";
}

INSTANTIATE_TEST_SUITE_P(Testdata, ManifestTest, ::testing::ValuesIn(load_manifest()), test_name);

TEST(Testdata, ManifestIsWellFormed) {
  for (const auto& row : manifest().bad_rows) ADD_FAILURE() << "manifest.tsv " << row;
  EXPECT_GE(manifest().entries.size(), 20u);
}

TEST(Testdata, LargeDocumentOpensQuickly) {
  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  auto doc = PdfiumDocument::open(testdata("large-1000.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  EXPECT_EQ(doc->page_count(), 1000);
  const auto t1 = clock::now();
  RenderOptions options;
  options.scale = 1.0f;
  auto bitmap = doc->render_page(999, options);
  ASSERT_TRUE(bitmap) << bitmap.error().message;
  const auto t2 = clock::now();
  const auto open_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
  const auto render_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  RecordProperty("open_ms", static_cast<int>(open_ms));
  RecordProperty("render_last_page_ms", static_cast<int>(render_ms));
  std::cout << "[ perf     ] large-1000.pdf open " << open_ms << " ms, render page 1000 "
            << render_ms << " ms\n";
  EXPECT_LT(open_ms, 10000);
}

}  // namespace
}  // namespace onpdf::engine

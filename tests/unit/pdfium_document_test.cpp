#include "onpdf/core/engine/pdfium_document.h"

#include "../test_support.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <utility>

namespace onpdf::engine {
namespace {

using onpdf::test::testdata;

TEST(PdfiumDocument, OpensSimplePdf) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  EXPECT_EQ(doc->page_count(), 2);

  auto size = doc->page_size(0);
  ASSERT_TRUE(size) << size.error().message;
  EXPECT_DOUBLE_EQ(size->width, 612.0);
  EXPECT_DOUBLE_EQ(size->height, 792.0);

  auto landscape = doc->page_size(1);
  ASSERT_TRUE(landscape) << landscape.error().message;
  EXPECT_DOUBLE_EQ(landscape->width, 792.0);
  EXPECT_DOUBLE_EQ(landscape->height, 612.0);
}

TEST(PdfiumDocument, MissingFileReportsFileNotFound) {
  auto doc = PdfiumDocument::open(testdata("does-not-exist.pdf"));
  ASSERT_FALSE(doc);
  EXPECT_EQ(doc.error().code, ErrorCode::kFileNotFound);
}

TEST(PdfiumDocument, NonPdfReportsInvalidFormat) {
  auto doc = PdfiumDocument::open(testdata("not_a_pdf.txt"));
  ASSERT_FALSE(doc);
  EXPECT_EQ(doc.error().code, ErrorCode::kInvalidFormat);
}

TEST(PdfiumDocument, EmptyBufferReportsInvalidFormat) {
  auto doc = PdfiumDocument::open_from_memory({});
  ASSERT_FALSE(doc);
  EXPECT_EQ(doc.error().code, ErrorCode::kInvalidFormat);
}

TEST(PdfiumDocument, PageIndexOutOfRange) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  EXPECT_EQ(doc->page_size(-1).error().code, ErrorCode::kPageNotFound);
  EXPECT_EQ(doc->page_size(2).error().code, ErrorCode::kPageNotFound);
  EXPECT_EQ(doc->render_page(2, {}).error().code, ErrorCode::kPageNotFound);
}

TEST(PdfiumDocument, RejectsInvalidRenderOptions) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  RenderOptions bad_scale;
  bad_scale.scale = 0.0f;
  EXPECT_EQ(doc->render_page(0, bad_scale).error().code, ErrorCode::kInvalidArgument);
  RenderOptions bad_rotation;
  bad_rotation.rotation = 45;
  EXPECT_EQ(doc->render_page(0, bad_rotation).error().code, ErrorCode::kInvalidArgument);
}

TEST(PdfiumDocument, RendersPageWithContent) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;

  RenderOptions options;
  options.scale = 0.5f;
  auto bitmap = doc->render_page(0, options);
  ASSERT_TRUE(bitmap) << bitmap.error().message;
  EXPECT_EQ(bitmap->width, 306);
  EXPECT_EQ(bitmap->height, 396);
  EXPECT_EQ(bitmap->stride, 306 * 4);

  // 좌상단 모서리는 여백이라 흰색
  const std::uint8_t* corner = bitmap->row(0);
  EXPECT_EQ(corner[0], 255);
  EXPECT_EQ(corner[1], 255);
  EXPECT_EQ(corner[2], 255);

  // 페이지 어딘가에는 흰색이 아닌 픽셀(텍스트·사각형)이 있어야 한다
  bool has_ink = false;
  for (int y = 0; y < bitmap->height && !has_ink; ++y) {
    const std::uint8_t* row = bitmap->row(y);
    for (int x = 0; x < bitmap->width; ++x) {
      if (row[x * 4] != 255 || row[x * 4 + 1] != 255 || row[x * 4 + 2] != 255) {
        has_ink = true;
        break;
      }
    }
  }
  EXPECT_TRUE(has_ink);
}

TEST(PdfiumDocument, RotationSwapsDimensions) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  RenderOptions options;
  options.scale = 0.25f;
  options.rotation = 90;
  auto bitmap = doc->render_page(0, options);
  ASSERT_TRUE(bitmap) << bitmap.error().message;
  EXPECT_EQ(bitmap->width, 198);
  EXPECT_EQ(bitmap->height, 153);
}

// 쪽 핸들 보관 (#375): 같은 쪽을 여러 번, 쪽을 오가며 그려도 매번 새로 연 것과 픽셀이 같다. 폼
// 위젯·주석·그림이 있는 저장소의 모든 시험 PDF 로 본다
TEST(PdfiumDocument, RenderPageCacheKeepsPixels) {
  int compared = 0;
  for (const auto& entry : std::filesystem::directory_iterator(testdata(""))) {
    if (entry.path().extension() != ".pdf") continue;
    auto plain = PdfiumDocument::open(entry.path());
    auto cached = PdfiumDocument::open(entry.path());
    if (!plain || !cached) continue;  // 암호·손상 파일
    cached->set_render_page_cache(2);
    const int pages = std::min(plain->page_count(), 3);
    for (int round = 0; round < 2; ++round) {
      for (int page = 0; page < pages; ++page) {
        RenderOptions options;
        options.scale = round == 0 ? 0.5f : 1.0f;
        for (const Rect& region : {Rect{0, 0, 200, 200}, Rect{150, 100, 200, 200}}) {
          auto expected = plain->render_region(page, options, region);
          auto actual = cached->render_region(page, options, region);
          ASSERT_EQ(expected.has_value(), actual.has_value()) << entry.path();
          if (!expected) continue;
          EXPECT_EQ(expected->pixels, actual->pixels)
              << entry.path() << " page " << page << " round " << round;
          ++compared;
        }
        auto expected = plain->render_page(page, options);
        auto actual = cached->render_page(page, options);
        ASSERT_EQ(expected.has_value(), actual.has_value()) << entry.path();
        if (expected) {
          EXPECT_EQ(expected->pixels, actual->pixels) << entry.path() << " page " << page;
        }
      }
    }
  }
  EXPECT_GT(compared, 100);
}

TEST(PdfiumDocument, RenderPageCacheSurvivesMoveAndCanBeTurnedOff) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  doc->set_render_page_cache(4);
  auto before = doc->render_page(0, {});
  ASSERT_TRUE(before);
  auto other = PdfiumDocument::open(testdata("form-fields.pdf"));
  ASSERT_TRUE(other);
  other->set_render_page_cache(4);
  ASSERT_TRUE(other->render_page(0, {}));
  *other = std::move(*doc);  // 옛 문서의 쪽을 닫고 새 문서의 쪽을 이어받는다
  auto after = other->render_page(0, {});
  ASSERT_TRUE(after);
  EXPECT_EQ(before->pixels, after->pixels);
  other->set_render_page_cache(0);
  auto off = other->render_page(0, {});
  ASSERT_TRUE(off);
  EXPECT_EQ(before->pixels, off->pixels);
}

// 블록 단위 읽기 (#377): 블록 경계 앞뒤 크기에서도 바이트가 그대로다
TEST(PdfiumDocument, ReadsFilesAroundTheBlockSize) {
  std::ifstream in(testdata("simple.pdf"), std::ios::binary);
  const std::string base((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const onpdf::test::ScopedTempDir dir;
  constexpr std::size_t kBlock = std::size_t{1} << 20;
  for (const std::size_t size : {kBlock - 1, kBlock, kBlock + 1, 2 * kBlock}) {
    // 앞쪽 1024바이트 안의 머리말은 그대로 두고 뒤를 빈 줄로 채운다 — xref 는 앞에서부터 센다
    std::string bytes = base;
    bytes.insert(bytes.rfind("startxref"), size - base.size(), '\n');
    const auto file = dir / "padded.pdf";
    std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
    auto doc = PdfiumDocument::open(file);
    ASSERT_TRUE(doc) << size << ": " << doc.error().message;
    const auto& read = doc->original_bytes();
    ASSERT_EQ(read.size(), size);
    EXPECT_TRUE(std::equal(read.begin(), read.end(), bytes.begin(), [](std::uint8_t a, char b) {
      return a == static_cast<std::uint8_t>(b);
    }));
  }
}

}  // namespace
}  // namespace onpdf::engine

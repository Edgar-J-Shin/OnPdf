// 새 PDF 만들기 (#351): 용지 표·이미지 쪽 크기(순수), 빈 쪽·이미지 쪽 파일 생성(PDFium + qpdf),
// 덮어쓰기·쓰기 실패·잘못된 입력에서 대상 불변, 한글 파일 이름, 손상 JPEG
#include "onpdf/edit/new_document.h"

#include "onpdf/core/engine/new_document.h"
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/core/platform/path.h"

#include "../test_support.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

namespace onpdf::edit {
namespace {

using engine::ImagePixels;
using engine::JpegBytes;
using engine::PageSize;
using engine::PdfiumDocument;
using onpdf::test::ScopedTempDir;

// w×h 단색 불투명 픽셀 (BGRA)
ImagePixels solid(int w, int h, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  ImagePixels p;
  p.width = w;
  p.height = h;
  p.bgra.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
  for (std::size_t i = 0; i < p.bgra.size(); i += 4) {
    p.bgra[i] = b;
    p.bgra[i + 1] = g;
    p.bgra[i + 2] = r;
    p.bgra[i + 3] = 255;
  }
  return p;
}

JpegBytes blue_jpeg(int w, int h) {
  Bitmap bmp;
  bmp.width = w;
  bmp.height = h;
  bmp.stride = w * 4;
  bmp.pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
  for (std::size_t i = 0; i < bmp.pixels.size(); i += 4) {
    bmp.pixels[i] = 200;
    bmp.pixels[i + 1] = 40;
    bmp.pixels[i + 2] = 40;
    bmp.pixels[i + 3] = 255;
  }
  auto bytes = image::encode_jpeg(bmp);
  EXPECT_TRUE(bytes);
  return JpegBytes{bytes ? *bytes : std::vector<std::uint8_t>{}, w, h};
}

std::vector<char> read_all(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// ---- 순수 ----

TEST(NewDocumentPlan, PaperSizesAndLandscape) {
  EXPECT_NEAR(paper_size(Paper::kA4, false).width, 595.276, 1e-3);
  EXPECT_NEAR(paper_size(Paper::kA4, false).height, 841.890, 1e-3);
  EXPECT_DOUBLE_EQ(paper_size(Paper::kLetter, false).width, 612.0);
  EXPECT_DOUBLE_EQ(paper_size(Paper::kLegal, false).height, 1008.0);
  EXPECT_NEAR(paper_size(Paper::kA5, false).width, 419.528, 1e-3);
  EXPECT_NEAR(paper_size(Paper::kA3, false).height, 1190.551, 1e-3);
  const PageSize wide = paper_size(Paper::kLetter, true);
  EXPECT_DOUBLE_EQ(wide.width, 792.0);
  EXPECT_DOUBLE_EQ(wide.height, 612.0);
}

TEST(NewDocumentPlan, NaturalImagePageUses96DpiAndClamps) {
  const ImagePageLayout photo = natural_image_page(960, 480);  // 10×5 인치
  EXPECT_DOUBLE_EQ(photo.page.width, 720.0);
  EXPECT_DOUBLE_EQ(photo.page.height, 360.0);
  EXPECT_DOUBLE_EQ(photo.image.w, 720.0);
  EXPECT_DOUBLE_EQ(photo.image.x, 0.0);
  // 긴 변 14400pt 상한: 비율 유지
  const ImagePageLayout huge = natural_image_page(40000, 20000);
  EXPECT_DOUBLE_EQ(huge.page.width, 14400.0);
  EXPECT_DOUBLE_EQ(huge.page.height, 7200.0);
  // 짧은 변 1pt 하한
  const ImagePageLayout strip = natural_image_page(2000, 1);
  EXPECT_DOUBLE_EQ(strip.page.height, 1.0);
  // 잘못된 크기 → A4 세로
  EXPECT_NEAR(natural_image_page(0, 10).page.width, 595.276, 1e-3);
}

TEST(NewDocumentPlan, BlankAndImagePages) {
  const auto blank = blank_pages(Paper::kA5, true, 3);
  ASSERT_EQ(blank.size(), 3U);
  EXPECT_FALSE(blank[0].image.has_value());
  EXPECT_NEAR(blank[2].size.width, 595.276, 1e-3);
  EXPECT_TRUE(blank_pages(Paper::kA4, false, 0).empty());

  std::vector<engine::ImageSource> images;
  images.emplace_back(solid(200, 100, 0, 0, 255));
  images.emplace_back(blue_jpeg(30, 60));
  const auto fitted = image_pages(std::move(images), Paper::kLetter, ImageFit::kPaper);
  ASSERT_EQ(fitted.size(), 2U);
  // 가로 이미지 → 가로 Letter, #349 배치와 같다
  const ImagePageLayout expect = image_page_layout(paper_size(Paper::kLetter, false), 200, 100);
  EXPECT_DOUBLE_EQ(fitted[0].size.width, 792.0);
  EXPECT_DOUBLE_EQ(fitted[0].image_rect.y, expect.image.y);
  EXPECT_DOUBLE_EQ(fitted[1].size.width, 612.0) << "세로 이미지 → 세로 쪽";
  ASSERT_TRUE(fitted[1].image.has_value());
  EXPECT_TRUE(std::holds_alternative<JpegBytes>(*fitted[1].image));

  std::vector<engine::ImageSource> one;
  one.emplace_back(solid(96, 192, 0, 0, 0));
  const auto natural = image_pages(std::move(one), Paper::kA4, ImageFit::kNatural);
  EXPECT_DOUBLE_EQ(natural[0].size.width, 72.0);
  EXPECT_DOUBLE_EQ(natural[0].size.height, 144.0);
}

// ---- 파일 생성 (PDFium + qpdf) ----

TEST(CreateDocument, BlankPagesFileReopensWithSizesAndPassesCheck) {
  ScopedTempDir dir;
  const auto target = dir / "blank.pdf";
  auto saved = engine::create_document_safely(target, blank_pages(Paper::kA4, true, 3));
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(saved->path, target);
  auto doc = PdfiumDocument::open(target);
  ASSERT_TRUE(doc) << doc.error().message;
  ASSERT_EQ(doc->page_count(), 3);
  for (int k = 0; k < 3; ++k) {
    EXPECT_NEAR(doc->page_size(k)->width, 841.890, 0.01);
    EXPECT_NEAR(doc->page_size(k)->height, 595.276, 0.01);
  }
  auto checked = engine::QpdfTools::check(target);
  ASSERT_TRUE(checked);
  EXPECT_TRUE(checked->warnings.empty());
  EXPECT_EQ(doc->page_ids().front(), 1U);
}

TEST(CreateDocument, ImagePagesKeepJpegAndCenterTheImage) {
  ScopedTempDir dir;
  const auto target = dir / "images.pdf";
  std::vector<engine::ImageSource> images;
  images.emplace_back(solid(200, 100, 0, 0, 255));  // 빨강 가로
  images.emplace_back(blue_jpeg(30, 60));           // 파랑 세로
  int last_done = 0;
  auto saved = engine::create_document_safely(
      target, image_pages(std::move(images), Paper::kA4, ImageFit::kPaper),
      [&](int done, int total) {
        EXPECT_EQ(total, 2);
        last_done = done;
      });
  ASSERT_TRUE(saved) << saved.error().message;
  EXPECT_EQ(last_done, 2);
  auto doc = PdfiumDocument::open(target);
  ASSERT_TRUE(doc);
  ASSERT_EQ(doc->page_count(), 2);
  EXPECT_GT(doc->page_size(0)->width, doc->page_size(0)->height) << "가로 이미지 → 가로 쪽";
  auto jpeg = doc->page_objects(1);
  ASSERT_TRUE(jpeg);
  ASSERT_EQ(jpeg->size(), 1U);
  EXPECT_EQ((*jpeg)[0].filter, "DCTDecode") << "JPEG 원본 그대로";
  auto bmp = doc->render_page(0, engine::RenderOptions{});
  ASSERT_TRUE(bmp);
  const auto at = [&](int x, int y) {
    const std::uint8_t* p = bmp->pixels.data() +
                            static_cast<std::size_t>(y) * static_cast<std::size_t>(bmp->stride) +
                            static_cast<std::size_t>(x) * 4;
    return std::array<int, 3>{p[2], p[1], p[0]};  // RGB
  };
  const auto center = at(bmp->width / 2, bmp->height / 2);
  EXPECT_GT(center[0], 200);
  EXPECT_LT(center[1], 60) << "가운데는 빨강";
  EXPECT_TRUE(engine::QpdfTools::check(target));
}

TEST(CreateDocument, OverwritesAnExistingFile) {
  ScopedTempDir dir;
  const auto target = dir / "old.pdf";
  ASSERT_TRUE(engine::create_document_safely(target, blank_pages(Paper::kA4, false, 1)));
  ASSERT_TRUE(engine::create_document_safely(target, blank_pages(Paper::kA4, false, 4)));
  auto doc = PdfiumDocument::open(target);
  ASSERT_TRUE(doc);
  EXPECT_EQ(doc->page_count(), 4);
}

TEST(CreateDocument, FailureLeavesTheTargetUntouched) {
  ScopedTempDir dir;
  const auto target = dir / "keep.pdf";
  ASSERT_TRUE(engine::create_document_safely(target, blank_pages(Paper::kA4, false, 2)));
  const auto before = read_all(target);
  // 잘못된 입력: 0쪽·101쪽·크기 0
  EXPECT_EQ(engine::create_document_safely(target, {}).error().code, ErrorCode::kInvalidArgument);
  EXPECT_EQ(
      engine::create_document_safely(target, blank_pages(Paper::kA4, false, 101)).error().code,
      ErrorCode::kInvalidArgument);
  std::vector<engine::NewPageSpec> zero;
  zero.push_back({{0.0, 100.0}, {}, {}});
  EXPECT_FALSE(engine::create_document_safely(target, std::move(zero)));
  // 손상 JPEG: PDFium 이 거절 → 원래 코드, 파일 그대로
  std::vector<engine::NewPageSpec> broken;
  broken.push_back({{200, 200}, JpegBytes{{0xFF, 0xD8, 0xFF, 0x00, 0x01}, 10, 10}, {0, 0, 10, 10}});
  broken.push_back({{200, 200}, {}, {}});
  auto bad = engine::create_document_safely(target, std::move(broken));
  ASSERT_FALSE(bad);
  EXPECT_TRUE(bad.error().message.starts_with("page 1: ")) << bad.error().message;
  EXPECT_EQ(read_all(target), before);
  // 없는 폴더에는 쓰지 못한다 — 파일이 생기지 않는다
  const auto nowhere = dir / "missing" / "new.pdf";
  EXPECT_FALSE(engine::create_document_safely(nowhere, blank_pages(Paper::kA4, false, 1)));
  EXPECT_FALSE(std::filesystem::exists(nowhere));
}

TEST(CreateDocument, KoreanFileName) {
  ScopedTempDir dir;
  const auto target = dir / "새 문서.pdf";
  ASSERT_TRUE(engine::create_document_safely(target, blank_pages(Paper::kLetter, false, 1)));
  EXPECT_TRUE(std::filesystem::exists(target));
}

}  // namespace
}  // namespace onpdf::edit

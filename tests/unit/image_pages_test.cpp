// 이미지 파일을 새 쪽으로 (#349): 쪽 크기·배치(순수), Command 실행 → 취소 → 다시 실행 (가짜 +
// PDFium), 쪽 id 유지, 투명·JPEG, 중간 실패 보상, 상한, 저장 왕복
#include "onpdf/edit/image_pages.h"

#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/image/png_io.h"

#include "../fake_document.h"
#include "../test_support.h"
#include <gtest/gtest.h>

namespace onpdf::edit {
namespace {

using engine::ImagePixels;
using engine::JpegBytes;
using engine::PageSize;
using onpdf::test::FakeDocument;
using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

constexpr PageSize kA4{595, 842};

// 가로 64×32: 왼쪽 절반 불투명 빨강, 오른쪽 절반 완전 투명
ImagePixels half_transparent() {
  ImagePixels p;
  p.width = 64;
  p.height = 32;
  p.bgra.resize(64 * 32 * 4);
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 64; ++x) {
      std::uint8_t* px = p.bgra.data() + (y * 64 + x) * 4;
      if (x < 32) {
        px[0] = 0;
        px[1] = 0;
        px[2] = 255;
        px[3] = 255;
      } else {
        px[0] = px[1] = px[2] = px[3] = 0;
      }
    }
  return p;
}

// 세로 40×60 초록 JPEG
JpegBytes green_jpeg() {
  Bitmap bmp;
  bmp.width = 40;
  bmp.height = 60;
  bmp.stride = 40 * 4;
  bmp.pixels.resize(40 * 60 * 4);
  for (std::size_t i = 0; i < bmp.pixels.size(); i += 4) {
    bmp.pixels[i] = 40;
    bmp.pixels[i + 1] = 160;
    bmp.pixels[i + 2] = 40;
    bmp.pixels[i + 3] = 255;
  }
  auto bytes = image::encode_jpeg(bmp);
  EXPECT_TRUE(bytes);
  return JpegBytes{*bytes, 40, 60};
}

TEST(ImagePageLayout, PortraitImageOnPortraitPageFitsWidth) {
  const ImagePageLayout l = image_page_layout(kA4, 100, 200);
  EXPECT_DOUBLE_EQ(l.page.width, 595);
  EXPECT_DOUBLE_EQ(l.page.height, 842);
  EXPECT_DOUBLE_EQ(l.image.h, 842);  // 높이에 맞춤 (595/100 > 842/200)
  EXPECT_DOUBLE_EQ(l.image.w, 421);
  EXPECT_DOUBLE_EQ(l.image.x, (595 - 421) / 2.0);
  EXPECT_DOUBLE_EQ(l.image.y, 0);
}

TEST(ImagePageLayout, LandscapeImageTurnsThePage) {
  const ImagePageLayout l = image_page_layout(kA4, 400, 300);
  EXPECT_DOUBLE_EQ(l.page.width, 842);
  EXPECT_DOUBLE_EQ(l.page.height, 595);
  EXPECT_DOUBLE_EQ(l.image.h, 595);
  EXPECT_DOUBLE_EQ(l.image.w, 595 * 4.0 / 3.0);
  EXPECT_NEAR(l.image.x + l.image.w / 2, 421, 1e-9) << "가로 가운데";
}

TEST(ImagePageLayout, SquareAndPanoramaAndBadInput) {
  const ImagePageLayout square = image_page_layout(kA4, 50, 50);
  EXPECT_DOUBLE_EQ(square.page.width, 595) << "정사각은 쪽 방향 그대로";
  EXPECT_DOUBLE_EQ(square.image.w, 595);
  EXPECT_DOUBLE_EQ(square.image.y, (842 - 595) / 2.0);
  const ImagePageLayout pano = image_page_layout(kA4, 4000, 500);
  EXPECT_DOUBLE_EQ(pano.page.width, 842);
  EXPECT_DOUBLE_EQ(pano.image.w, 842);
  EXPECT_DOUBLE_EQ(pano.image.h, 842 / 8.0);
  const ImagePageLayout bad = image_page_layout(kA4, 0, 10);
  EXPECT_DOUBLE_EQ(bad.page.width, 595);
  EXPECT_EQ(bad.image, (Rect{0, 0, 595, 842}));
}

TEST(InsertImagePagesCommand, ExecuteUndoRedoOnFake) {
  FakeDocument doc({{612, 792}, {612, 792}});
  InsertImagePagesCommand cmd(1, {612, 792}, {half_transparent(), green_jpeg()});
  EXPECT_EQ(cmd.id(), "insert_image_pages");
  EXPECT_FALSE(cmd.undo(doc)) << "실행 전 취소";
  auto done = cmd.execute(doc);
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_FALSE(cmd.holds_images()) << "실행 뒤 소스를 놓는다";
  EXPECT_TRUE(done->structural);
  EXPECT_EQ(done->selected_pages, (std::vector<int>{1, 2}));
  ASSERT_EQ(doc.page_count(), 4);
  EXPECT_DOUBLE_EQ(doc.page_size(1)->width, 792) << "가로 이미지 → 가로 쪽";
  EXPECT_DOUBLE_EQ(doc.page_size(2)->width, 612) << "세로 이미지 → 세로 쪽";
  ASSERT_TRUE(cmd.undo(doc));
  EXPECT_EQ(doc.page_count(), 2);
  ASSERT_TRUE(cmd.execute(doc));
  EXPECT_EQ(doc.page_count(), 4);
  EXPECT_DOUBLE_EQ(doc.page_size(1)->width, 792);
  ASSERT_TRUE(cmd.undo(doc));
  cmd.discard(doc);
  EXPECT_FALSE(cmd.execute(doc)) << "스냅샷을 놓은 뒤에는 다시 실행할 것이 없다";
}

TEST(InsertImagePagesCommand, FailureMidwayRestoresDocument) {
  FakeDocument doc({{612, 792}});
  InsertImagePagesCommand cmd(0, {612, 792}, {green_jpeg(), green_jpeg(), green_jpeg()});
  doc.fail_add_image_after = 1;  // 첫 이미지는 들어가고 두 번째에서 실패
  auto r = cmd.execute(doc);
  ASSERT_FALSE(r);
  EXPECT_NE(r.error().message.find("image 2"), std::string::npos) << r.error().message;
  EXPECT_EQ(doc.page_count(), 1) << "넣은 쪽을 되돌린다";
}

TEST(InsertImagePagesCommand, RejectsBadCountAndPosition) {
  FakeDocument doc({{612, 792}});
  InsertImagePagesCommand none(0, {612, 792}, {});
  EXPECT_FALSE(none.execute(doc));
  std::vector<engine::ImageSource> many(kMaxImagePages + 1, green_jpeg());
  InsertImagePagesCommand too_many(0, {612, 792}, std::move(many));
  EXPECT_FALSE(too_many.execute(doc));
  InsertImagePagesCommand past_end(5, {612, 792}, {green_jpeg()});
  EXPECT_FALSE(past_end.execute(doc));
  EXPECT_EQ(doc.page_count(), 1);
}

// 빨강 픽셀인가 (BGRA)
bool is_red(const Bitmap& b, int x, int y) {
  const std::uint8_t* p = b.pixels.data() +
                          static_cast<std::size_t>(y) * static_cast<std::size_t>(b.stride) +
                          static_cast<std::size_t>(x) * 4;
  return p[2] > 200 && p[1] < 60 && p[0] < 60;
}
bool is_white(const Bitmap& b, int x, int y) {
  const std::uint8_t* p = b.pixels.data() +
                          static_cast<std::size_t>(y) * static_cast<std::size_t>(b.stride) +
                          static_cast<std::size_t>(x) * 4;
  return p[0] > 240 && p[1] > 240 && p[2] > 240;
}

TEST(InsertImagePagesCommand, ExecuteUndoRedoOnPdfiumKeepsPageIdsAndPixels) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  const int before = doc->page_count();
  const PageSize neighbor = *doc->page_size(0);
  InsertImagePagesCommand cmd(1, neighbor, {half_transparent(), green_jpeg()});
  auto done = cmd.execute(*doc);
  ASSERT_TRUE(done) << done.error().message;
  ASSERT_EQ(doc->page_count(), before + 2);
  const auto ids = doc->page_ids();
  auto objects = doc->page_objects(1);
  ASSERT_TRUE(objects);
  ASSERT_EQ(objects->size(), 1u);
  EXPECT_EQ((*objects)[0].pixel_width, 64);
  auto jpeg_objects = doc->page_objects(2);
  ASSERT_TRUE(jpeg_objects);
  ASSERT_EQ(jpeg_objects->size(), 1u);
  EXPECT_EQ((*jpeg_objects)[0].filter, "DCTDecode") << "JPEG 원본 그대로";

  // 투명 PNG 쪽: 왼쪽은 빨강, 오른쪽 투명 부분은 흰 종이
  const auto check_render = [&] {
    auto bmp = doc->render_page(1, engine::RenderOptions{});
    ASSERT_TRUE(bmp);
    const int y = bmp->height / 2;
    EXPECT_TRUE(is_red(*bmp, bmp->width / 4, y));
    EXPECT_TRUE(is_white(*bmp, bmp->width * 3 / 4, y));
  };
  check_render();

  ASSERT_TRUE(cmd.undo(*doc));
  EXPECT_EQ(doc->page_count(), before);
  ASSERT_TRUE(cmd.execute(*doc));
  ASSERT_EQ(doc->page_count(), before + 2);
  EXPECT_EQ(doc->page_ids(), ids) << "다시 실행이 같은 쪽 id 를 되살린다";
  EXPECT_EQ(doc->page_objects(1)->size(), 1u);
  check_render();

  // 저장 왕복 + qpdf 검사
  ScopedTempDir dir;
  const auto out = dir / "image-pages.pdf";
  ASSERT_TRUE(doc->save_to(out, false));
  auto report = engine::QpdfTools::check(out);
  ASSERT_TRUE(report) << report.error().message;
  auto reopened = engine::PdfiumDocument::open(out);
  ASSERT_TRUE(reopened) << reopened.error().message;
  EXPECT_EQ(reopened->page_count(), before + 2);
  EXPECT_EQ(reopened->page_objects(2)->size(), 1u);
}

TEST(InsertImagePagesCommand, BrokenJpegOnPdfiumRestoresDocument) {
  auto doc = engine::PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc) << doc.error().message;
  const int before = doc->page_count();
  InsertImagePagesCommand cmd(0, *doc->page_size(0),
                              {green_jpeg(), JpegBytes{{0xFF, 0xD8, 0xFF, 0x00, 1, 2, 3}, 2, 2}});
  auto r = cmd.execute(*doc);
  ASSERT_FALSE(r);
  EXPECT_NE(r.error().message.find("image 2"), std::string::npos) << r.error().message;
  EXPECT_EQ(doc->page_count(), before);
}

}  // namespace
}  // namespace onpdf::edit

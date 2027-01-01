// PdfiumDocument 이미지·쪽 객체 API (#49): 픽셀(+SMask)·JPEG(DCT) 추가, 목록(기존 이미지 #obj),
// 마크 부여, 이동·크기, 분리 보관
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/image/png_io.h"

#include "../test_support.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

namespace onpdf::engine {
namespace {

using onpdf::test::ScopedTempDir;
using onpdf::test::testdata;

// 64×48: 왼쪽 절반 불투명 빨강, 오른쪽 위 1/3 반투명 파랑, 오른쪽 아래 완전 투명
ImagePixels alpha_pixels() {
  ImagePixels p;
  p.width = 64;
  p.height = 48;
  p.bgra.resize(64 * 48 * 4);
  for (int y = 0; y < 48; ++y) {
    for (int x = 0; x < 64; ++x) {
      std::uint8_t* px = p.bgra.data() + (y * 64 + x) * 4;
      if (x < 32) {
        px[0] = 0;
        px[1] = 0;
        px[2] = 255;
        px[3] = 255;
      } else if (y < 16) {
        px[0] = 255;
        px[1] = 0;
        px[2] = 0;
        px[3] = 128;
      } else {
        px[0] = px[1] = px[2] = px[3] = 0;
      }
    }
  }
  return p;
}

JpegBytes test_jpeg() {
  Bitmap bmp;
  bmp.width = 80;
  bmp.height = 60;
  bmp.stride = 80 * 4;
  bmp.pixels.resize(80 * 60 * 4);
  for (int y = 0; y < 60; ++y)
    for (int x = 0; x < 80; ++x) {
      std::uint8_t* px = bmp.pixels.data() + (y * 80 + x) * 4;
      px[0] = 40;
      px[1] = 160;
      px[2] = 40;
      px[3] = 255;  // 초록
    }
  auto bytes = image::encode_jpeg(bmp);
  EXPECT_TRUE(bytes);
  return JpegBytes{*bytes, 80, 60};
}

double fraction(const Bitmap& b, Rect r, bool (*pred)(int, int, int)) {
  int hit = 0, total = 0;
  for (int y = static_cast<int>(r.y); y < static_cast<int>(r.bottom()); ++y)
    for (int x = static_cast<int>(r.x); x < static_cast<int>(r.right()); ++x) {
      const auto* p = b.pixels.data() +
                      static_cast<std::size_t>(y) * static_cast<std::size_t>(b.stride) +
                      static_cast<std::size_t>(x) * 4;
      ++total;
      hit += pred(p[2], p[1], p[0]) ? 1 : 0;
    }
  return total ? static_cast<double>(hit) / total : 0;
}

std::string file_bytes(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

TEST(PageObjects, AlphaPixelsShowContentBelowAndJpegStaysDct) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  // simple.pdf 파란 사각형(쪽 포인트 72..272 × 172..292) 위에 덮는다
  ImageSpec png;
  png.source = alpha_pixels();
  png.rect = {72, 162, 200, 150};
  auto png_id = doc->add_image_object(0, png);
  ASSERT_TRUE(png_id) << png_id.error().message;
  ImageSpec jpg;
  jpg.source = test_jpeg();
  jpg.rect = {320, 400, 160, 120};
  auto jpg_id = doc->add_image_object(0, jpg);
  ASSERT_TRUE(jpg_id) << jpg_id.error().message;
  auto list = doc->page_objects(0);
  ASSERT_TRUE(list);
  std::vector<PageObjectInfo> images;
  for (const auto& o : *list)
    if (o.kind == ObjectKind::kImage) images.push_back(o);
  ASSERT_EQ(images.size(), 2u);
  EXPECT_EQ(images[0].id, *png_id);
  EXPECT_TRUE(images[0].marked);
  EXPECT_EQ(images[0].pixel_width, 64);
  EXPECT_NEAR(images[0].bbox.x, 72, 0.5);
  EXPECT_NEAR(images[0].bbox.y, 162, 0.5);
  EXPECT_NEAR(images[0].bbox.w, 200, 0.5);
  EXPECT_EQ(images[1].filter, "DCTDecode") << "JPEG 원본 그대로";
  EXPECT_EQ(images[1].pixel_width, 80);
  ScopedTempDir dir;
  const auto saved = dir / "images.pdf";
  ASSERT_TRUE(save_document_safely(*doc, saved, {}));
  EXPECT_NE(file_bytes(saved).find("/SMask"), std::string::npos);
  auto reopened = PdfiumDocument::open(saved);
  ASSERT_TRUE(reopened);
  RenderOptions o;
  o.scale = 1.0f;
  auto r = reopened->render_page(0, o);
  ASSERT_TRUE(r);
  // 오른쪽 아래(투명) → 아래 파란 사각형이 보인다, 왼쪽 → 빨강
  EXPECT_GT(fraction(*r, {182, 222, 80, 60},
                     [](int R, int G, int B) { return B > 200 && R < 60 && G < 60; }),
            0.95);
  EXPECT_GT(fraction(*r, {82, 222, 80, 60},
                     [](int R, int G, int B) { return R > 200 && G < 60 && B < 60; }),
            0.95);
  EXPECT_GT(fraction(*r, {330, 410, 140, 100},
                     [](int R, int G, int B) { return G > 120 && R < 90 && B < 90; }),
            0.9);
  EXPECT_TRUE(QpdfTools::check(saved));
  EXPECT_EQ(reopened->page_objects(0)->size(), list->size()) << "마크가 남아 저장 검증 통과";
  std::string png_filter;
  for (const auto& obj : *reopened->page_objects(0))
    if (obj.id == *png_id) png_filter = obj.filter;
  EXPECT_EQ(png_filter, "FlateDecode") << "픽셀 이미지는 저장 때 압축된다";
  // 잘못된 입력
  ImageSpec bad = png;
  bad.rect.w = 0;
  EXPECT_FALSE(doc->add_image_object(0, bad));
  ImagePixels mismatch = alpha_pixels();
  mismatch.bgra.pop_back();
  bad = png;
  bad.source = mismatch;
  EXPECT_FALSE(doc->add_image_object(0, bad));
  ImageSpec garbage;
  garbage.source = JpegBytes{{0xFF, 0xD8, 0xFF, 0x00, 1, 2, 3}, 2, 2};  // SOI 뒤가 깨진 JPEG
  EXPECT_FALSE(doc->add_image_object(0, garbage));
  garbage.source = JpegBytes{{1, 2, 3, 4}, 2, 2};
  garbage.rect = {10, 10, 10, 10};
  EXPECT_FALSE(doc->add_image_object(0, garbage));
}

TEST(PageObjects, OriginalImagesMoveResizeAndRemoveInPlace) {
  RenderOptions o;
  o.scale = 1.0f;
  for (const auto& [page, index] : std::vector<std::pair<int, int>>{
           {0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {1, 0}, {1, 1}}) {
    SCOPED_TRACE("page " + std::to_string(page) + " image " + std::to_string(index));
    auto doc = PdfiumDocument::open(testdata("original-images.pdf"));
    ASSERT_TRUE(doc);
    auto images = doc->page_objects(page);
    ASSERT_TRUE(images);
    const PageObjectInfo image = images->at(static_cast<std::size_t>(index));
    ASSERT_FALSE(image.marked);
    ASSERT_TRUE(is_original_image_id(image.id));
    auto first = doc->render_page(page, o);
    ASSERT_TRUE(first);
    const auto others_unchanged = [&](const std::vector<PageObjectInfo>& now) {
      ASSERT_EQ(now.size(), images->size());
      for (std::size_t k = 0; k < now.size(); ++k) {
        if (static_cast<int>(k) == index) continue;
        EXPECT_NEAR(now[k].bbox.x, (*images)[k].bbox.x, 0.01);
        EXPECT_NEAR(now[k].bbox.y, (*images)[k].bbox.y, 0.01);
        EXPECT_NEAR(now[k].bbox.w, (*images)[k].bbox.w, 0.01);
      }
    };
    // 옮기기: 그림이 그대로 따라간다 (자기 클립도 함께). id 는 바뀌지 않고 마크도 붙지 않는다
    const Rect moved{image.bbox.x + 6, image.bbox.y - 8, image.bbox.w, image.bbox.h};
    auto before = doc->place_original_image(page, image.id, moved);
    ASSERT_TRUE(before) << before.error().message;
    auto now = doc->page_objects(page);
    ASSERT_TRUE(now);
    others_unchanged(*now);
    const PageObjectInfo& after = now->at(static_cast<std::size_t>(index));
    EXPECT_EQ(after.id, image.id);
    EXPECT_FALSE(after.marked);
    EXPECT_NEAR(after.bbox.x, moved.x, 0.02);
    EXPECT_NEAR(after.bbox.y, moved.y, 0.02);
    EXPECT_NEAR(after.bbox.w, moved.w, 0.02);
    auto second = doc->render_page(page, o);
    ASSERT_TRUE(second);
    int differs = 0, total = 0;
    for (int y = static_cast<int>(moved.y) + 2; y < static_cast<int>(moved.bottom()) - 2; ++y) {
      for (int x = static_cast<int>(moved.x) + 2; x < static_cast<int>(moved.right()) - 2; ++x) {
        const auto* a = second->pixels.data() + y * second->stride + x * 4;
        const auto* b = first->pixels.data() + (y + 8) * first->stride + (x - 6) * 4;
        ++total;
        differs += std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 40;
      }
    }
    EXPECT_LT(differs, total / 20) << "옮긴 그림은 같다 (클립 포함, 표본 경계만 다르다)";
    // 이어서 크기 (중첩되지 않는다)
    const Rect sized{moved.x + 3, moved.y + 4, moved.w * 0.5, moved.h * 0.75};
    auto middle = doc->place_original_image(page, image.id, sized);
    ASSERT_TRUE(middle) << middle.error().message;
    now = doc->page_objects(page);
    others_unchanged(*now);
    EXPECT_NEAR(now->at(static_cast<std::size_t>(index)).bbox.w, sized.w, 0.02);
    EXPECT_NEAR(now->at(static_cast<std::size_t>(index)).bbox.y, sized.y, 0.02);
    // 저장하고 다시 열어도 같다
    ScopedTempDir dir;
    ASSERT_TRUE(save_document_safely(*doc, dir / "placed.pdf", {}));
    auto reopened = PdfiumDocument::open(dir / "placed.pdf");
    ASSERT_TRUE(reopened);
    EXPECT_NEAR(reopened->page_objects(page)->at(static_cast<std::size_t>(index)).bbox.right(),
                sized.right(), 0.02);
    // 되돌리면 처음 그림
    ASSERT_TRUE(doc->restore_document_state(*before));
    auto restored = doc->render_page(page, o);
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->pixels, first->pixels);
    // 지우기
    auto removed = doc->remove_original_image(page, image.id);
    ASSERT_TRUE(removed) << removed.error().message;
    now = doc->page_objects(page);
    ASSERT_EQ(now->size(), images->size() - 1);
    ASSERT_TRUE(doc->restore_document_state(*removed));
    EXPECT_EQ(doc->render_page(page, o)->pixels, first->pixels);
  }
}

// 연타해도 콘텐츠가 쌓이지 않고, 나머지 연산자의 바이트는 그대로다
TEST(PageObjects, RepeatedOriginalImageMovesKeepContentSize) {
  const auto source = onpdf::test::read_bytes(testdata("original-images.pdf"));
  auto original = QpdfTools::page_content(source, {}, 0);
  ASSERT_TRUE(original);
  for (const int index : {0, 1, 5}) {
    auto doc = PdfiumDocument::open(testdata("original-images.pdf"));
    ASSERT_TRUE(doc);
    const PageObjectInfo image = doc->page_objects(0)->at(static_cast<std::size_t>(index));
    Rect rect = image.bbox;
    for (int k = 0; k < 20; ++k) {
      rect.x += 1;
      auto token = doc->place_original_image(0, image.id, rect);
      ASSERT_TRUE(token) << token.error().message;
      doc->drop_document_state(*token);
    }
    auto content = QpdfTools::page_content(*doc->save_to_memory(), {}, 0);
    ASSERT_TRUE(content);
    EXPECT_LT(content->size(), original->size() + 120) << index;
    EXPECT_NE(content->find("0 0.6 0.9 0.1 k 200 420 100 60 re f"), std::string::npos);
    EXPECT_NE(content->find("0.5 Tc 72 720 Td (Original images stay put) Tj"), std::string::npos);
  }
}

TEST(PageObjects, OriginalImageRefusals) {
  auto doc = PdfiumDocument::open(testdata("original-images.pdf"));
  ASSERT_TRUE(doc);
  const auto images = *doc->page_objects(0);
  // 다른 내용과 함께 쓰는 클립 밖으로는 옮길 수 없다 — 잘린 채로 두지 않고 거절한다
  Rect outside = images[3].bbox;
  outside.y -= 200;
  auto clipped = doc->place_original_image(0, images[3].id, outside);
  ASSERT_FALSE(clipped);
  EXPECT_EQ(clipped.error().code, ErrorCode::kUnsupported);
  EXPECT_EQ(clipped.error().message, kImageClipped);
  // 자기 클립은 함께 따라가므로 멀리도 간다
  Rect away = images[1].bbox;
  away.y += 300;
  auto moved = doc->place_original_image(0, images[1].id, away);
  ASSERT_TRUE(moved) << moved.error().message;
  ASSERT_TRUE(doc->restore_document_state(*moved));
  // 두 쪽이 함께 쓰는 콘텐츠: 다른 쪽까지 바뀐다
  const auto shared = *doc->page_objects(2);
  EXPECT_FALSE(doc->place_original_image(2, shared[0].id, {10, 10, 50, 40}));
  EXPECT_FALSE(doc->remove_original_image(2, shared[0].id));
  // 잘못된 대상
  EXPECT_FALSE(doc->place_original_image(0, "#obj99", {10, 10, 50, 40}));
  EXPECT_FALSE(doc->place_original_image(0, "onpdf-image-1", {10, 10, 50, 40}));
  EXPECT_FALSE(doc->place_original_image(0, images[0].id, {10, 10, 0, 40}));
  EXPECT_FALSE(doc->remove_original_image(0, "#obj0")) << "글 객체";
  EXPECT_EQ(doc->page_objects(0)->size(), images.size());
  // OnPdf 이미지를 넣고 떼어 둔 뒤에도 원본 이미지 편집이 된다 (분리 보관 객체가 살아남는다)
  ImageSpec spec;
  spec.source = alpha_pixels();
  spec.rect = {400, 300, 64, 48};
  auto added = doc->add_image_object(0, spec);
  ASSERT_TRUE(added);
  auto detached = doc->detach_objects(0, {*added});
  ASSERT_TRUE(detached);
  Rect nudged = images[0].bbox;
  nudged.x += 5;
  ASSERT_TRUE(doc->place_original_image(0, images[0].id, nudged));
  EXPECT_EQ(doc->page_objects(0)->size(), images.size());
  ASSERT_TRUE(doc->reattach_objects(*detached));
  EXPECT_EQ(doc->page_objects(0)->size(), images.size() + 1);
  EXPECT_NEAR(doc->page_objects(0)->front().bbox.x, nudged.x, 0.02);
  // 서명된 문서
  auto signed_doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(signed_doc);
  EXPECT_EQ(signed_doc->remove_original_image(0, "#obj0").error().code, ErrorCode::kUnsupported);
}

TEST(PageObjects, ExistingImagesListMarkAndKeepRendering) {
  auto doc = PdfiumDocument::open(testdata("scanned.pdf"));
  ASSERT_TRUE(doc);
  RenderOptions o;
  o.scale = 1.0f;
  auto before = doc->render_page(0, o);
  ASSERT_TRUE(before);
  auto list = doc->page_objects(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 1u);
  const PageObjectInfo foreign = list->front();
  EXPECT_EQ(foreign.kind, ObjectKind::kImage);
  EXPECT_FALSE(foreign.marked);
  EXPECT_EQ(foreign.id.rfind("#obj", 0), 0u);
  auto id = doc->mark_object(0, foreign.id);
  ASSERT_TRUE(id) << id.error().message;
  EXPECT_EQ(id->rfind("onpdf-image-", 0), 0u);
  EXPECT_EQ(*doc->mark_object(0, *id), *id) << "이미 마크면 그대로";
  auto after = doc->render_page(0, o);
  ASSERT_TRUE(after);
  int diff = 0;
  for (std::size_t k = 0; k < before->pixels.size(); ++k)
    diff += before->pixels[k] != after->pixels[k];
  EXPECT_EQ(diff, 0) << "마크 부여 + 콘텐츠 재생성 뒤 렌더 불변";
  auto marked = doc->page_objects(0);
  EXPECT_TRUE(marked->front().marked);
  EXPECT_EQ(marked->front().id, *id);
  EXPECT_FALSE(doc->mark_object(0, "#obj99"));
}

TEST(PageObjects, MoveAndResizeOnAnyRotation) {
  for (int rotation = 0; rotation < 4; ++rotation) {
    auto doc = PdfiumDocument::open(testdata("simple.pdf"));
    ASSERT_TRUE(doc);
    if (rotation) ASSERT_TRUE(doc->set_page_rotation(0, rotation));
    ImageSpec spec;
    spec.source = alpha_pixels();
    spec.rect = {100, 120, 64, 48};
    auto id = doc->add_image_object(0, spec);
    ASSERT_TRUE(id) << "rotation " << rotation;
    auto bbox = [&] {
      for (const auto& o : *doc->page_objects(0))
        if (o.id == *id) return o.bbox;
      return Rect{};
    };
    EXPECT_NEAR(bbox().x, 100, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().y, 120, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().w, 64, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().h, 48, 0.5) << "rotation " << rotation;
    ASSERT_TRUE(doc->move_page_objects(0, {*id}, {30, 20}));
    EXPECT_NEAR(bbox().x, 130, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().y, 140, 0.5) << "rotation " << rotation;
    ASSERT_TRUE(doc->set_object_rect(0, *id, {50, 60, 128, 96}));
    EXPECT_NEAR(bbox().x, 50, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().y, 60, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().w, 128, 0.5) << "rotation " << rotation;
    EXPECT_NEAR(bbox().h, 96, 0.5) << "rotation " << rotation;
    EXPECT_FALSE(doc->set_object_rect(0, *id, {0, 0, 0, 10}));
    EXPECT_FALSE(doc->set_object_rect(0, "onpdf-image-ffffffffffffffff", {0, 0, 10, 10}));
  }
}

TEST(PageObjects, DetachReattachKeepsOrderAndRender) {
  auto doc = PdfiumDocument::open(testdata("simple.pdf"));
  ASSERT_TRUE(doc);
  ImageSpec a;
  a.source = alpha_pixels();
  a.rect = {72, 162, 200, 150};
  auto first = doc->add_image_object(0, a);
  ImageSpec b = a;
  b.rect = {150, 200, 100, 75};
  auto second = doc->add_image_object(0, b);
  ASSERT_TRUE(first && second);
  RenderOptions o;
  o.scale = 1.0f;
  auto before = doc->render_page(0, o);
  const auto order_before = *doc->page_objects(0);
  auto detached = doc->detach_objects(0, {*first});
  ASSERT_TRUE(detached);
  EXPECT_EQ(doc->detached_count(), 1);
  EXPECT_EQ(doc->page_objects(0)->size(), order_before.size() - 1);
  ASSERT_TRUE(doc->reattach_objects(*detached));
  EXPECT_EQ(doc->detached_count(), 0);
  const auto order_after = *doc->page_objects(0);
  ASSERT_EQ(order_after.size(), order_before.size());
  for (std::size_t k = 0; k < order_after.size(); ++k) {
    EXPECT_EQ(order_after[k].id, order_before[k].id) << "z 순서 유지";
    EXPECT_EQ(order_after[k].index, order_before[k].index);
  }
  auto after = doc->render_page(0, o);
  int diff = 0;
  for (std::size_t k = 0; k < before->pixels.size(); ++k)
    diff += before->pixels[k] != after->pixels[k];
  EXPECT_EQ(diff, 0);
  // 여러 개 동시 + drop
  auto both = doc->detach_objects(0, {*first, *second});
  ASSERT_TRUE(both);
  EXPECT_FALSE(doc->reattach_objects(*both + 100));
  doc->drop_detached(*both);
  EXPECT_EQ(doc->detached_count(), 0);
  for (const auto& obj : *doc->page_objects(0)) EXPECT_NE(obj.kind, ObjectKind::kImage);
  EXPECT_FALSE(doc->detach_objects(0, {"onpdf-image-ffffffffffffffff"}));
}

// 다른 프로그램이 뒤집어 넣은 이미지 (cm 의 d < 0): 1×2 회색, 저장 순서로 위 검정·아래 흰색 →
// 화면에서는 위 흰색·아래 검정
std::vector<std::uint8_t> flipped_image_pdf() {
  std::vector<std::string> objects = {
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /XObject << /Im0 5 0 R "
      ">> >> /Contents 4 0 R >>",
  };
  const std::string content = "q 100 0 0 -200 100 600 cm /Im0 Do Q";
  objects.push_back("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content +
                    "\nendstream");
  const std::string pixels("\x00\xff", 2);
  objects.push_back(
      "<< /Type /XObject /Subtype /Image /Width 1 /Height 2 /ColorSpace /DeviceGray "
      "/BitsPerComponent 8 /Length 2 >>\nstream\n" +
      pixels + "\nendstream");
  std::string pdf = "%PDF-1.7\n";
  std::vector<std::size_t> offsets;
  for (std::size_t i = 0; i < objects.size(); ++i) {
    offsets.push_back(pdf.size());
    pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
  }
  const std::size_t xref = pdf.size();
  pdf += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
  for (std::size_t off : offsets) {
    char line[21];
    std::snprintf(line, sizeof line, "%010zu 00000 n \n", off);
    pdf += line;
  }
  pdf += "trailer\n<< /Size " + std::to_string(objects.size() + 1) +
         " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
  return {pdf.begin(), pdf.end()};
}

// 크기 조절은 기존 행렬의 회전·뒤집기를 유지하고, 이전 사각형으로 되돌리면 렌더가 원래와 같다 (리뷰
// W2)
TEST(PageObjects, ResizeKeepsForeignFlipAndUndoRestoresRender) {
  auto doc = PdfiumDocument::open_from_memory(flipped_image_pdf());
  ASSERT_TRUE(doc) << doc.error().message;
  RenderOptions o;
  o.scale = 1.0f;
  auto before = doc->render_page(0, o);
  ASSERT_TRUE(before);
  auto dark = [](int R, int G, int B) { return R < 60 && G < 60 && B < 60; };
  auto light = [](int R, int G, int B) { return R > 200 && G > 200 && B > 200; };
  // 쪽 포인트: 이미지는 x 100..200, y 192..392. 위 절반 흰색, 아래 절반 검정
  EXPECT_GT(fraction(*before, {110, 300, 80, 80}, dark), 0.95);
  auto list = doc->page_objects(0);
  ASSERT_TRUE(list);
  ASSERT_EQ(list->size(), 1u);
  const PageObjectInfo image = list->front();
  EXPECT_NEAR(image.bbox.x, 100, 0.5);
  EXPECT_NEAR(image.bbox.y, 192, 0.5);
  // 기준: 같은 사각형으로 한 번 (콘텐츠 재생성 뒤 렌더 — 원본 스트림과 경계 보간이 1px 다를 수
  // 있다)
  ASSERT_TRUE(doc->set_object_rect(0, image.id, image.bbox));
  before = doc->render_page(0, o);
  ASSERT_TRUE(before);
  ASSERT_TRUE(doc->set_object_rect(0, image.id, {300, 100, 200, 300}));
  auto resized = doc->render_page(0, o);
  ASSERT_TRUE(resized);
  EXPECT_GT(fraction(*resized, {310, 260, 180, 130}, dark), 0.95)
      << "뒤집기 유지: 아래 절반이 검정";
  EXPECT_GT(fraction(*resized, {310, 110, 180, 130}, light), 0.95);
  ASSERT_TRUE(doc->set_object_rect(0, image.id, image.bbox));
  auto restored = doc->render_page(0, o);
  ASSERT_TRUE(restored);
  int diff = 0;
  for (std::size_t k = 0; k < before->pixels.size(); ++k)
    diff += before->pixels[k] != restored->pixels[k];
  EXPECT_EQ(diff, 0) << "이전 사각형으로 되돌리면 원래 렌더";
}

// ---------------------------------------------------------------- 회전·교체·순서·추출 (#331)

ImagePixels solid(int w, int h, std::uint8_t b, std::uint8_t g, std::uint8_t r) {
  ImagePixels p;
  p.width = w;
  p.height = h;
  for (int i = 0; i < w * h; ++i) p.bgra.insert(p.bgra.end(), {b, g, r, 255});
  return p;
}

std::vector<std::uint8_t> pixels_of(const PdfiumDocument& doc, int page = 0) {
  RenderOptions o;
  o.scale = 1.0f;
  auto bmp = doc.render_page(page, o);
  EXPECT_TRUE(bmp);
  return bmp ? bmp->pixels : std::vector<std::uint8_t>{};
}

std::string content_of(const PdfiumDocument& doc, int page) {
  auto bytes = doc.save_to_memory();
  EXPECT_TRUE(bytes);
  auto text = QpdfTools::page_content(*bytes, "", page);
  EXPECT_TRUE(text);
  return text.value_or("");
}

const PageObjectInfo* find_info(const std::vector<PageObjectInfo>& v, const std::string& id) {
  for (const auto& o : v)
    if (o.id == id) return &o;
  return nullptr;
}

std::array<int, 3> pixel(const Bitmap& b, double x, double y) {
  const std::uint8_t* p = b.row(static_cast<int>(y)) + static_cast<int>(x) * 4;
  return {p[2], p[1], p[0]};
}

// 쪽마다·회전마다: 왼쪽 절반이 빨강인 그림을 시계 방향으로 돌리면 빨강이 위로 온다
TEST(PageObjects, RotateIsClockwiseOnAnyPageRotation) {
  for (int rotation = 0; rotation < 4; ++rotation) {
    auto doc = PdfiumDocument::open(testdata("empty-page.pdf"));
    ASSERT_TRUE(doc);
    ASSERT_TRUE(doc->set_page_rotation(0, rotation));
    ImageSpec spec;
    auto p = solid(40, 20, 255, 0, 0);  // 파랑
    for (int y = 0; y < 20; ++y)
      for (int x = 0; x < 20; ++x) {
        p.bgra[static_cast<std::size_t>((y * 40 + x) * 4)] = 0;
        p.bgra[static_cast<std::size_t>((y * 40 + x) * 4 + 2)] = 255;  // 왼쪽 빨강
      }
    spec.source = p;
    spec.rect = {100, 100, 80, 40};
    auto id = doc->add_image_object(0, spec);
    ASSERT_TRUE(id);
    const auto before = pixels_of(*doc);
    ASSERT_TRUE(doc->rotate_object(0, *id, 1, {10, 5}));
    auto objects = doc->page_objects(0);
    ASSERT_TRUE(objects);
    const Rect box = find_info(*objects, *id)->bbox;
    EXPECT_NEAR(box.x, 130, 0.01);
    EXPECT_NEAR(box.y, 85, 0.01);
    EXPECT_NEAR(box.w, 40, 0.01);
    EXPECT_NEAR(box.h, 80, 0.01);
    RenderOptions o;
    auto bmp = doc->render_page(0, o);
    ASSERT_TRUE(bmp);
    EXPECT_GT(pixel(*bmp, 150, 95)[0], 200) << "위가 빨강, rotation " << rotation;
    EXPECT_GT(pixel(*bmp, 150, 155)[2], 200) << "아래가 파랑";
    ASSERT_TRUE(doc->rotate_object(0, *id, -1, {-10, -5}));
    // 처음 자리의 float 오차(50.000004) 때문에 가장자리 한 줄은 달라질 수 있다
    const auto after = pixels_of(*doc);
    ASSERT_EQ(after.size(), before.size());
    std::size_t differing = 0;
    for (std::size_t i = 0; i < after.size(); i += 4)
      if (!std::equal(after.begin() + static_cast<std::ptrdiff_t>(i),
                      after.begin() + static_cast<std::ptrdiff_t>(i + 4),
                      before.begin() + static_cast<std::ptrdiff_t>(i)))
        ++differing;
    EXPECT_LE(differing, 160u);
    EXPECT_FALSE(doc->rotate_object(0, "#obj0", 1, {}));
  }
}

TEST(PageObjects, ReplaceImageKeepsFrameOrderAndOriginalContent) {
  auto doc = PdfiumDocument::open(testdata("image-order.pdf"));
  ASSERT_TRUE(doc);
  ImageSpec spec;
  spec.source = solid(40, 40, 0, 0, 255);
  spec.rect = {100, 100, 80, 80};
  auto id = doc->add_image_object(0, spec);
  ASSERT_TRUE(id);
  spec.rect = {140, 140, 80, 80};
  spec.source = solid(4, 4, 0, 255, 0);
  auto above = doc->add_image_object(0, spec);
  ASSERT_TRUE(above);
  const std::string original = content_of(*doc, 0).substr(0, 80);
  ASSERT_TRUE(doc->rotate_object(0, *id, 1, {}));
  const auto before = pixels_of(*doc);

  auto token = doc->replace_image_object(0, *id, test_jpeg());  // 80×60 → 정사각 틀에 비율 유지
  ASSERT_TRUE(token) << token.error().message;
  auto objects = doc->page_objects(0);
  ASSERT_TRUE(objects);
  const PageObjectInfo* now = find_info(*objects, *id);
  ASSERT_NE(now, nullptr);
  EXPECT_EQ(now->filter, "DCTDecode");
  EXPECT_NEAR(now->bbox.w, 60, 0.05) << "돌린 채로 (높이가 긴 쪽)";
  EXPECT_NEAR(now->bbox.h, 80, 0.05);
  EXPECT_NEAR(now->bbox.x, 110, 0.05) << "틀 가운데";
  EXPECT_LT(now->index, find_info(*objects, *above)->index) << "순서 유지";
  EXPECT_EQ(content_of(*doc, 0).substr(0, 80), original) << "원본 스트림은 다시 쓰지 않는다";
  EXPECT_NE(pixels_of(*doc), before);
  ASSERT_TRUE(doc->restore_document_state(*token));
  doc->drop_document_state(*token);
  EXPECT_EQ(pixels_of(*doc), before);

  JpegBytes broken;
  broken.bytes = {1, 2, 3, 4, 5};
  EXPECT_FALSE(doc->replace_image_object(0, *id, broken));
  EXPECT_EQ(pixels_of(*doc), before) << "실패하면 그대로";
}

// 맨 뒤로 → 저장·다시 열기에도 순서가 남고, 원본 콘텐츠 바이트와 이미지 밖 픽셀은 그대로다
TEST(PageObjects, SendToBackKeepsEverythingElse) {
  struct Case {
    const char* file;
    int page;
    const char* keep;  // 원본 콘텐츠 조각
  };
  for (const Case& c :
       {Case{"simple.pdf", 0, nullptr}, Case{"text-lines-kern.pdf", 0, nullptr},
        Case{"text-lines-split.pdf", 0, nullptr}, Case{"redact-shared.pdf", 0, nullptr},
        Case{"image-order.pdf", 0, nullptr}}) {
    SCOPED_TRACE(c.file);
    auto doc = PdfiumDocument::open(testdata(c.file));
    ASSERT_TRUE(doc);
    const std::string original = content_of(*doc, c.page);
    const auto page_count_before = doc->page_count();
    const auto other = page_count_before > 1 ? pixels_of(*doc, 1) : std::vector<std::uint8_t>{};
    ImageSpec spec;
    spec.source = solid(8, 8, 0, 200, 255);
    spec.rect = {60, 60, 400, 300};
    auto id = doc->add_image_object(c.page, spec);
    ASSERT_TRUE(id);
    const auto on_top = pixels_of(*doc, c.page);
    auto result = doc->reorder_object(c.page, *id, ObjectOrder::kToBack);
    ASSERT_TRUE(result) << result.error().message;
    EXPECT_FALSE(result->hidden);
    const auto behind = pixels_of(*doc, c.page);
    EXPECT_NE(behind, on_top) << "글·도형이 이미지 위로";
    auto objects = doc->page_objects(c.page);
    ASSERT_TRUE(objects);
    EXPECT_EQ(find_info(*objects, *id)->index, 0);
    EXPECT_NEAR(find_info(*objects, *id)->bbox.x, 60, 0.05);
    EXPECT_NEAR(find_info(*objects, *id)->bbox.h, 300, 0.05);
    EXPECT_NE(content_of(*doc, c.page).find(original), std::string::npos) << "원본 바이트 그대로";
    if (!other.empty()) EXPECT_EQ(pixels_of(*doc, 1), other) << "다른 쪽";

    // 저장 → 다시 열기
    auto bytes = doc->save_to_memory();
    ASSERT_TRUE(bytes);
    auto again = PdfiumDocument::open_from_memory(*bytes);
    ASSERT_TRUE(again);
    EXPECT_EQ(pixels_of(*again, c.page), behind);

    // 뒤에 깔린 이미지의 이동·삭제·취소는 원본을 다시 쓰지 않는다
    ASSERT_TRUE(again->move_page_objects(c.page, {*id}, {12, 0}));
    ASSERT_TRUE(again->move_page_objects(c.page, {*id}, {-12, 0}));
    EXPECT_EQ(pixels_of(*again, c.page), behind);
    auto detached = again->detach_objects(c.page, {*id});
    ASSERT_TRUE(detached) << detached.error().message;
    EXPECT_NE(content_of(*again, c.page).find(original), std::string::npos);
    ASSERT_TRUE(again->reattach_objects(*detached));
    EXPECT_NE(content_of(*again, c.page).find(original), std::string::npos);
    EXPECT_EQ(pixels_of(*again, c.page), behind);

    // 교체도 뒤에 남는다. 맨 앞으로는 처음 모습
    auto token = again->replace_image_object(c.page, *id, solid(8, 6, 0, 200, 255));
    ASSERT_TRUE(token);
    objects = again->page_objects(c.page);
    EXPECT_EQ(find_info(*objects, *id)->index, 0);
    EXPECT_NE(content_of(*again, c.page).find(original), std::string::npos);
    ASSERT_TRUE(again->restore_document_state(*token));
    auto front = again->reorder_object(c.page, *id, ObjectOrder::kToFront);
    ASSERT_TRUE(front) << front.error().message;
    EXPECT_EQ(pixels_of(*again, c.page), on_top);
    auto unchanged = again->reorder_object(c.page, *id, ObjectOrder::kToFront);
    ASSERT_FALSE(unchanged);
    EXPECT_EQ(unchanged.error().message, kOrderUnchanged);

    // 토큰 복원
    ASSERT_TRUE(doc->restore_document_state(result->before));
    EXPECT_EQ(pixels_of(*doc, c.page), on_top);
  }
}

TEST(PageObjects, SendToBackReportsHiddenAndRefusals) {
  auto doc = PdfiumDocument::open(testdata("image-order.pdf"));
  ASSERT_TRUE(doc);
  ImageSpec spec;
  spec.source = solid(8, 8, 0, 0, 255);
  spec.rect = {100, 300, 100, 100};
  auto id = doc->add_image_object(1, spec);
  ASSERT_TRUE(id);
  auto result = doc->reorder_object(1, *id, ObjectOrder::kToBack);
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_TRUE(result->hidden) << "흰 배경이 덮는다";
  // 원래 문서의 이미지는 대상이 아니다 (#57)
  auto scanned = PdfiumDocument::open(testdata("scanned.pdf"));
  ASSERT_TRUE(scanned);
  EXPECT_FALSE(scanned->reorder_object(0, "#obj0", ObjectOrder::kToFront));
  EXPECT_FALSE(scanned->replace_image_object(0, "#obj0", solid(2, 2, 0, 0, 0)));
  auto signed_doc = PdfiumDocument::open(testdata("signed-dummy.pdf"));
  ASSERT_TRUE(signed_doc);
  auto sid = signed_doc->add_image_object(0, spec);
  ASSERT_TRUE(sid);
  auto refused = signed_doc->reorder_object(0, *sid, ObjectOrder::kToBack);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);
}

// 떼어 둔 다른 이미지가 있어도 순서 바꾸기와 그 취소 뒤에 다시 붙는다
TEST(PageObjects, ReorderCarriesDetachedObjects) {
  auto doc = PdfiumDocument::open(testdata("image-order.pdf"));
  ASSERT_TRUE(doc);
  ImageSpec spec;
  spec.source = solid(8, 8, 0, 0, 255);
  spec.rect = {300, 300, 100, 100};
  auto a = doc->add_image_object(0, spec);
  spec.source = solid(8, 8, 0, 255, 0);
  spec.rect = {200, 180, 160, 160};
  auto b = doc->add_image_object(0, spec);
  ASSERT_TRUE(a && b);
  const std::string original = "200 400 300 200 re f";
  const auto both = pixels_of(*doc);
  auto detached = doc->detach_objects(0, {*a});
  ASSERT_TRUE(detached);
  auto result = doc->reorder_object(0, *b, ObjectOrder::kToBack);
  ASSERT_TRUE(result) << result.error().message;
  EXPECT_NE(content_of(*doc, 0).find(original), std::string::npos);
  EXPECT_EQ(doc->page_objects(0)->size(), 1u);
  ASSERT_TRUE(doc->restore_document_state(result->before));
  ASSERT_TRUE(doc->reattach_objects(*detached));
  EXPECT_EQ(pixels_of(*doc), both);
  EXPECT_NE(content_of(*doc, 0).find(original), std::string::npos);
}

TEST(PageObjects, ExtractImageReturnsTheOriginal) {
  auto doc = PdfiumDocument::open(testdata("empty-page.pdf"));
  ASSERT_TRUE(doc);
  ImageSpec spec;
  const JpegBytes jpeg = test_jpeg();
  spec.source = jpeg;
  spec.rect = {100, 100, 30, 200};
  auto j = doc->add_image_object(0, spec);
  ASSERT_TRUE(j);
  ASSERT_TRUE(doc->rotate_object(0, *j, 1, {}));
  spec.source = alpha_pixels();
  auto p = doc->add_image_object(0, spec);
  ASSERT_TRUE(p);
  const std::string content = content_of(*doc, 0);
  auto got = doc->extract_image(0, *j);
  ASSERT_TRUE(got) << got.error().message;
  ASSERT_TRUE(std::holds_alternative<JpegBytes>(*got));
  EXPECT_EQ(std::get<JpegBytes>(*got).bytes, jpeg.bytes) << "원본 바이트 그대로";
  got = doc->extract_image(0, *p);
  ASSERT_TRUE(got) << got.error().message;
  ASSERT_TRUE(std::holds_alternative<ImagePixels>(*got));
  const auto& px = std::get<ImagePixels>(*got);
  EXPECT_EQ(px.width, 64);
  EXPECT_EQ(px.height, 48);
  const auto at = [&](int x, int y, int c) {
    return px.bgra[static_cast<std::size_t>((y * 64 + x) * 4 + c)];
  };
  EXPECT_EQ(at(5, 5, 2), 255);
  EXPECT_EQ(at(5, 5, 3), 255);
  EXPECT_NEAR(at(50, 5, 3), 128, 1) << "반투명 유지";
  EXPECT_NEAR(at(50, 5, 0), 255, 1);
  EXPECT_EQ(at(50, 40, 3), 0);
  EXPECT_EQ(content_of(*doc, 0), content) << "문서 불변";
  // 원래 문서의 이미지
  auto scanned = PdfiumDocument::open(testdata("scanned.pdf"));
  ASSERT_TRUE(scanned);
  auto objects = scanned->page_objects(0);
  ASSERT_TRUE(objects);
  ASSERT_FALSE(objects->empty());
  auto foreign = scanned->extract_image(0, objects->front().id);
  ASSERT_TRUE(foreign) << foreign.error().message;
  EXPECT_FALSE(scanned->extract_image(0, "missing"));
}

// 꺼내지 않는 이미지: JPEG 2000 은 풀지 않고(손상 파일이 디코더 CHECK 로 죽는다, 리뷰 W1), 복사
// 금지 문서는 엔진도 거절한다 (리뷰 I2)
TEST(PageObjects, ExtractImageRefusesJpeg2000AndCopyProtection) {
  // 디코딩하면 안 되는 엉터리 JPX 바이트: 거절은 필터만 보고 한다
  const std::string data = "not a jpeg 2000 stream";
  std::string pdf = "%PDF-1.7\n";
  std::vector<std::size_t> offsets;
  const auto object = [&](const std::string& body) {
    offsets.push_back(pdf.size());
    pdf += std::to_string(offsets.size()) + " 0 obj\n" + body + "\nendobj\n";
  };
  const std::string content = "q 100 0 0 100 50 50 cm /Im0 Do Q";
  object("<< /Type /Catalog /Pages 2 0 R >>");
  object("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
  object(
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R "
      "/Resources << /XObject << /Im0 5 0 R >> >> >>");
  object("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content +
         "\nendstream");
  object(
      "<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 8 "
      "/ColorSpace /DeviceRGB /Filter /JPXDecode /Length " +
      std::to_string(data.size()) + " >>\nstream\n" + data + "\nendstream");
  const std::size_t xref = pdf.size();
  pdf += "xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n";
  for (const std::size_t at : offsets) {
    char line[24];
    std::snprintf(line, sizeof line, "%010zu 00000 n \n", at);
    pdf += line;
  }
  pdf += "trailer\n<< /Size " + std::to_string(offsets.size() + 1) +
         " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
  auto jpx = PdfiumDocument::open_from_memory(std::vector<std::uint8_t>(pdf.begin(), pdf.end()));
  ASSERT_TRUE(jpx) << jpx.error().message;
  auto objects = jpx->page_objects(0);
  ASSERT_TRUE(objects);
  ASSERT_EQ(objects->size(), 1u);
  auto refused = jpx->extract_image(0, objects->front().id);
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, ErrorCode::kUnsupported);

  auto locked = PdfiumDocument::open(testdata("perm-no-extract.pdf"));
  ASSERT_TRUE(locked);
  ImageSpec spec;
  spec.source = test_jpeg();
  spec.rect = {100, 100, 30, 30};
  auto id = locked->add_image_object(0, spec);
  ASSERT_TRUE(id) << id.error().message;
  auto denied = locked->extract_image(0, *id);
  ASSERT_FALSE(denied);
  EXPECT_EQ(denied.error().code, ErrorCode::kPermissionDenied);
}

}  // namespace
}  // namespace onpdf::engine

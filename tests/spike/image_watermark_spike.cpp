// Spike (#268): 이미지 워터마크 — (A) 쪽마다 이미지 객체 vs (B) Form XObject 하나를 모든 쪽이 참조
// (FPDF_NewXObjectFromPage) 의 시간·파일 크기, (C) 이미지·Form 객체에 채움 알파가 ExtGState /ca 로
// 들어가는가. PDFium 직접. 제품 코드 아님.
#include <fpdf_edit.h>
#include <fpdf_ppo.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

struct Writer : FPDF_FILEWRITE {
  std::string out;
};
int write_block(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
  static_cast<Writer*>(self)->out.append(static_cast<const char*>(data), size);
  return 1;
}
std::string save(FPDF_DOCUMENT doc) {
  Writer w;
  w.version = 1;
  w.WriteBlock = write_block;
  FPDF_SaveAsCopy(doc, &w, 0);
  return w.out;
}
double ms_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// 400×400 BGRA: 빨간 원 + 바깥 투명 (직선 알파). 잡음을 섞어 압축이 잘 안 되게 (실제 로고 흉내)
FPDF_BITMAP make_logo() {
  const int n = 400;
  FPDF_BITMAP bmp = FPDFBitmap_Create(n, n, 1);
  auto* p = static_cast<unsigned char*>(FPDFBitmap_GetBuffer(bmp));
  const int stride = FPDFBitmap_GetStride(bmp);
  unsigned seed = 1;
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x) {
      seed = seed * 1103515245 + 12345;
      const double d = std::hypot(x - n / 2.0, y - n / 2.0);
      unsigned char* px = p + y * stride + x * 4;
      px[0] = static_cast<unsigned char>((seed >> 16) & 0x3f);  // B
      px[1] = static_cast<unsigned char>((seed >> 8) & 0x3f);   // G
      px[2] = 220;                                              // R
      px[3] = d < n * 0.45 ? 255 : 0;                           // A
    }
  return bmp;
}

FPDF_PAGEOBJECT make_image(FPDF_DOCUMENT doc, FPDF_PAGE* page_for_cache, FPDF_BITMAP bmp, double x,
                           double y, double size, unsigned alpha, bool* alpha_ok) {
  FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
  FPDFImageObj_SetBitmap(page_for_cache, 1, img, bmp);
  FPDFImageObj_SetMatrix(img, size, 0, 0, size, x, y);
  *alpha_ok = FPDFPageObj_SetFillColor(img, 0, 0, 0, alpha);
  return img;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s <large.pdf> <out-dir>\n", argv[0]);
    return 1;
  }
  FPDF_LIBRARY_CONFIG config{};
  config.version = 2;
  FPDF_InitLibraryWithConfig(&config);
  const std::string out_dir = argv[2];
  FPDF_BITMAP logo = make_logo();

  // ---- (C) 한 쪽: 이미지 알파 / Form 알파
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
    bool ok = false;
    FPDF_PAGEOBJECT img = make_image(doc, &page, logo, 100, 400, 200, 77, &ok);
    std::printf("(C) image SetFillColor alpha accepted: %d\n", ok);
    FPDFPage_InsertObject(page, img);
    FPDFPage_GenerateContent(page);
    const std::string bytes = save(doc);
    std::ofstream(out_dir + "/alpha-image.pdf", std::ios::binary) << bytes;
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  // ---- (A) 쪽마다 이미지 객체
  for (int mode = 1; mode < 2; ++mode) {
    FPDF_DOCUMENT doc = FPDF_LoadDocument(argv[1], nullptr);
    const int n = FPDF_GetPageCount(doc);
    const std::size_t before = save(doc).size();
    const auto t0 = std::chrono::steady_clock::now();
    FPDF_XOBJECT xobj = nullptr;
    FPDF_DOCUMENT src = nullptr;
    if (mode == 1) {  // (B) 원본 쪽(로고 + 알파)을 담은 임시 문서 → Form XObject 하나
      src = FPDF_CreateNewDocument();
      FPDF_PAGE sp = FPDFPage_New(src, 0, 200, 200);
      bool ok = false;
      FPDF_PAGEOBJECT img =
          make_image(src, &sp, logo, 0, 0, 200, 77, &ok);  // 알파를 공유 Form 안에
      FPDFPage_InsertObject(sp, img);
      FPDFPage_GenerateContent(sp);
      FPDF_ClosePage(sp);
      xobj = FPDF_NewXObjectFromPage(doc, src, 0);
      std::printf("(B) xobject created: %d\n", xobj != nullptr);
    }
    int form_alpha_ok = -1;
    for (int p = 0; p < n; ++p) {
      FPDF_PAGE page = FPDF_LoadPage(doc, p);
      FPDF_PAGEOBJECT obj = nullptr;
      if (mode == 0) {
        bool ok = false;
        obj = make_image(doc, &page, logo, 206, 296, 200, 77, &ok);
      } else {
        obj = FPDF_NewFormObjectFromXObject(xobj);
        FS_MATRIX m{1, 0, 0, 1, 206, 296};
        FPDFPageObj_SetMatrix(obj, &m);
        if (form_alpha_ok < 0) form_alpha_ok = 1;  // 바깥 알파는 쓰지 않는다 (안쪽 gs 가 덮는다)
      }
      FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(obj, "OnPdf");
      FPDFPageObjMark_SetStringParam(doc, obj, mark, "deco", "spike");
      FPDFPage_InsertObject(page, obj);
      FPDFPage_GenerateContent(page);
      FPDF_ClosePage(page);
    }
    const double add_ms = ms_since(t0);
    const std::string bytes = save(doc);
    std::printf("(%c) %d pages: %.0f ms, +%.1f KB total (+%.2f KB/page)%s\n", mode ? 'B' : 'A', n,
                add_ms, (bytes.size() - before) / 1024.0, (bytes.size() - before) / 1024.0 / n,
                mode ? (form_alpha_ok ? ", form alpha accepted" : ", form alpha rejected") : "");
    std::ofstream(out_dir + (mode ? "/shared-form.pdf" : "/per-page-image.pdf"), std::ios::binary)
        << bytes;
    if (xobj) FPDF_CloseXObject(xobj);
    if (src) FPDF_CloseDocument(src);
    FPDF_CloseDocument(doc);
  }
  FPDFBitmap_Destroy(logo);
  FPDF_DestroyLibrary();
  return 0;
}

// Spike (#392): 도장(/Stamp) 주석 실측 — PDFium 직접 호출. 제품 코드 아님.
//  S1 FPDFPage_CreateAnnot(STAMP) 이 되는가, 만든 직후 AP 가 없고 아무것도 안 그리는가
//  S2 텍스트 도장: Stamp + SetRect + SetColor(alpha) + SetAP(둥근 테두리 + 경로, "/GS gs") 렌더·저장본 /ExtGState
//  S3 이미지 도장: Stamp + SetRect + NewImageObj + SetBitmap(알파) / LoadJpegFileInline + SetMatrix(회전) +
//     SetFillColor(alpha) + FPDFAnnot_AppendObject → 렌더, GetAP 본문, 저장본 AP 스트림의 /Resources /XObject·/SMask·
//     /DCTDecode, 다시 열어 렌더 동일
//  S4 SetRect 만으로 이동·크기: 텍스트·이미지 도장의 렌더가 옮겨지고(픽셀 수 같음) 늘어나는가(픽셀 수 ≈ 4배),
//     AP 본문·BBox 는 그대로인가, 저장 → 다시 열어도 같은가
//  S5 1×1 렌더(ensure_annotation_appearances 흉내)가 도장 AP 를 바꾸지 않는가
//  S6 손으로 만든 다른 프로그램 도장(/Stamp + 이미지 XObject AP, /Name 만 있는 도장): 렌더·SetRect 이동·GetAP 가
//     /Resources 를 잃는지·RemoveAnnot
//  S7 AppendObject 뒤 FPDFAnnot_GetObjectCount/GetObject 로 이미지 객체를 되읽어 원본 바이트를 꺼낼 수 있는가
//     (회전 재생성 때 소스 표가 없어도 되는지)
//  S8 제자리 회전 시도: GetObject + SetMatrix(BBox→Rect 매핑의 역을 미리 곱함) + UpdateObject + SetRect(회전 경계)
//  S9 비율을 지킨 크기 변경(SetRect 만)
//  S10 같은 주석에서 SetAP(nullptr) → SetRect → 새 핸들로 AppendObject(새 이미지 객체) — 재생성 없이 AP 교체
//  S11 JPEG 도장의 원본 바이트를 GetImageDataRaw 로 되읽을 수 있는가
// 실행: onpdf_spike_stamp <out-dir> [jpeg-file]
//
// 결과(2026-12-27, chromium/8193; 세 엔진 비교는 pdftoppm·onpdf_cg_tool 렌더를 8×8 블록 평균으로 — compat 문턱 평균 ≤ 2·최대 ≤ 90):
//  S1 CreateAnnot(STAMP) OK(IsSupportedSubtype=1, IsObjectSupportedSubtype=1), AP 없음, 렌더 0px — 운반체 불필요, AP 는 우리 몫
//  S2 텍스트 도장(SetColor(a=128) → SetAP("/GS gs" 본문)): 반투명 렌더 OK, 저장본 /ExtGState. 세 엔진 블록 평균 0.03/0.00
//  S3 이미지 도장(AppendObject): AP = "q 0 0 0 rg 200 0 0 100 40 40 cm /FXX1 Do Q", 저장본 AP 스트림에 /Resources
//     /XObject /FXX1 + /ExtGState(GS: /CA·/ca 1, 알파 객체는 FXE1 /ca .50), 비트맵은 /SMask, JPEG 은 /DCTDecode 그대로,
//     다시 열어 렌더 동일(objects=1). 세 엔진 블록 평균 0.49/0.45 (최대 22/13)
//  S4 SetRect 만으로 이동: 텍스트·이미지 모두 옮긴 그림과 픽셀 차 0, AP 불변, 저장·다시 열어도 같다. 세 엔진 동일(0.03/0.00)
//     **비균등** 크기(높이 2배): PDFium·Poppler 는 규격대로 늘리지만(차 0.12) **PDFKit 은 균등 맞춤 + 가운데**(차 40.3) →
//     /Rect 만 바꾸는 크기 변경은 반드시 비율을 지켜야 한다(S9: 1.3배 균등 — 세 엔진 0.15/0.20)
//  S5 1×1 렌더(FPDF_ANNOT)는 텍스트·이미지 도장 AP 를 바꾸지 않는다
//  S6 다른 프로그램 도장(이미지 XObject AP): 렌더 OK, SetRect 이동 차 0, **GetAP→SetAP 되돌리기는 /Resources 를 잃어 0px**
//     (스냅샷 복원 불가 → 상태 토큰), /Name 만 있는 도장은 AP 없음·0px, RemoveAnnot OK. (PDFium 은 2×2 이미지를 보간 없이,
//     Poppler·PDFKit 은 보간해 차 5.1/3.5 — 픽스처 이미지는 32px 이상으로)
//  S7 AppendObject 뒤 GetObjectCount=1, GetObject(0) 은 이미지(type 3), GetImageDataRaw/Decoded 5400(60×30 RGB), filters 0
//  S8 BBox≠Rect 로 두는 제자리 회전은 PDFium 자신과는 같지만(차 0) PDFKit 이 균등 맞춤이라 깨진다(차 16.7) → **쓰지 않는다**
//  S10 SetAP(nullptr) → SetRect(회전 경계) → 새 핸들 → AppendObject(새 이미지): 처음부터 만든 것과 차 0, 세 엔진 0.57/0.75,
//     같은 NM·같은 /Annots 자리. 옛 XObject 는 고아로 남는다(저장본 /Subtype /Image 4개 → #61 정리 재작성 대상)
//  S11 JPEG 원본 바이트 되읽기 OK(29,104 = 원본, filter DCTDecode) — JPEG 도장은 소스 표 없이도 재생성 가능
//  S12 AppendObject 전에 FPDFPageObj_AddMark("OnPdf") + SetIntParam/SetStringParam 을 걸면 AP 본문에
//     "/OnPdf <</Angle 1500/Label(…)/Stamp(image)>> BDC … EMC" 로 써진다. 저장 → 다시 열어 GetObject(0) →
//     CountMarks=1, GetParamIntValue(Angle)=1500 — 이미지 도장 매개변수를 PDFium 마크로 보존·복원할 수 있다
//  S13 GetStringValue("Name") 이 이름 객체 /Approved 를 "Approved" 로 돌려준다. 텍스트 도장 본문에 직접 쓴
//     "/OnPdf << … >> BDC" 도 다시 열면 경로 객체의 마크로 읽힌다(Angle·W 정수 OK). **문자열 파라미터는 비ASCII
//     가 깨진다**(UTF-16 16진 <FEFF…> 가 낮은 바이트로, 이름 값은 type 4) → 문자열은 ASCII 만: 라벨·부제는
//     UTF-8 의 16진, 색은 "2E7D32", 종류는 (text)/(image). qpdf 로 AP 를 파싱할 필요가 없다
#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <cmath>
#include <cstdio>
#include <cstring>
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
std::string save(FPDF_DOCUMENT doc, const std::string& path) {
  Writer w;
  w.version = 1;
  w.WriteBlock = write_block;
  FPDF_SaveAsCopy(doc, &w, 0);
  std::ofstream(path, std::ios::binary) << w.out;
  return w.out;
}

std::vector<unsigned short> utf16_of(const std::string& s) {
  std::vector<unsigned short> v;
  for (unsigned char c : s) v.push_back(c);
  v.push_back(0);
  return v;
}

struct Bitmap {
  int w = 0, h = 0;
  std::vector<unsigned char> px;  // BGRA
};
Bitmap render(FPDF_PAGE page, double scale) {
  Bitmap b;
  b.w = static_cast<int>(FPDF_GetPageWidthF(page) * scale);
  b.h = static_cast<int>(FPDF_GetPageHeightF(page) * scale);
  FPDF_BITMAP bm = FPDFBitmap_Create(b.w, b.h, 0);
  FPDFBitmap_FillRect(bm, 0, 0, b.w, b.h, 0xFFFFFFFF);
  FPDF_RenderPageBitmap(bm, page, 0, 0, b.w, b.h, 0, FPDF_ANNOT);
  const auto* buf = static_cast<const unsigned char*>(FPDFBitmap_GetBuffer(bm));
  int stride = FPDFBitmap_GetStride(bm);
  b.px.resize(static_cast<size_t>(b.w) * b.h * 4);
  for (int y = 0; y < b.h; ++y)
    std::memcpy(&b.px[static_cast<size_t>(y) * b.w * 4], buf + y * stride, b.w * 4);
  FPDFBitmap_Destroy(bm);
  return b;
}
struct Count {
  int nonwhite = 0, red = 0, pink = 0;
  int minx = 1 << 30, miny = 1 << 30, maxx = -1, maxy = -1;  // 비백색 경계 상자 (px)
};
Count count_all(const Bitmap& b) {
  Count c;
  for (int y = 0; y < b.h; ++y) {
    for (int x = 0; x < b.w; ++x) {
      size_t i = (static_cast<size_t>(y) * b.w + x) * 4;
      unsigned B = b.px[i], G = b.px[i + 1], R = b.px[i + 2];
      if (R < 240 || G < 240 || B < 240) {
        c.nonwhite++;
        c.minx = std::min(c.minx, x);
        c.maxx = std::max(c.maxx, x);
        c.miny = std::min(c.miny, y);
        c.maxy = std::max(c.maxy, y);
      }
      if (R > 200 && G < 60 && B < 60) c.red++;
      if (R > 200 && G > 100 && G < 160 && B > 100 && B < 160) c.pink++;
    }
  }
  return c;
}
void print_count(const char* tag, const Count& c) {
  std::printf("%s nonwhite=%d red=%d pink=%d bbox=[%d,%d]-[%d,%d]\n", tag, c.nonwhite, c.red, c.pink, c.minx,
              c.miny, c.maxx, c.maxy);
}
// b 를 (dx,dy) px 옮긴 것이 a 와 같은지 (다른 픽셀 수)
int diff_shifted(const Bitmap& a, const Bitmap& b, int dx, int dy, int tol = 48) {
  int n = 0;
  for (int y = 0; y < a.h; ++y) {
    for (int x = 0; x < a.w; ++x) {
      int sx = x - dx, sy = y - dy;
      unsigned char pa[3] = {255, 255, 255}, pb[3] = {255, 255, 255};
      size_t ia = (static_cast<size_t>(y) * a.w + x) * 4;
      pa[0] = a.px[ia], pa[1] = a.px[ia + 1], pa[2] = a.px[ia + 2];
      if (sx >= 0 && sy >= 0 && sx < b.w && sy < b.h) {
        size_t ib = (static_cast<size_t>(sy) * b.w + sx) * 4;
        pb[0] = b.px[ib], pb[1] = b.px[ib + 1], pb[2] = b.px[ib + 2];
      }
      if (std::abs(int(pa[0]) - int(pb[0])) > tol || std::abs(int(pa[1]) - int(pb[1])) > tol ||
          std::abs(int(pa[2]) - int(pb[2])) > tol)
        n++;
    }
  }
  return n;
}

std::string get_ap(FPDF_ANNOTATION a) {
  unsigned long n = FPDFAnnot_GetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0);
  std::vector<unsigned short> buf(n / 2 + 1);
  FPDFAnnot_GetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, buf.data(), n);
  std::string s;
  for (auto c : buf)
    if (c) s.push_back(static_cast<char>(c));
  return s;
}
bool contains(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }
int count_of(const std::string& hay, const char* needle) {
  int n = 0;
  for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
  return n;
}

// 상자 로컬 좌표 본문: 둥근 사각 테두리(빨강) + 안쪽 가로 막대(글 대신), 선택적 /GS
std::string stamp_body(double w, double h, bool gs) {
  char buf[2048];
  double r = h * 0.15, bw = h * 0.06;
  double k = 0.5523 * r;
  // 둥근 사각형: 왼쪽 아래부터 반시계
  std::snprintf(buf, sizeof buf,
                "%s1 0 0 RG 1 0 0 rg %.2f w 1 J 1 j\n"
                "%.2f %.2f m %.2f %.2f l %.2f %.2f %.2f %.2f %.2f %.2f c\n"
                "%.2f %.2f l %.2f %.2f %.2f %.2f %.2f %.2f c\n"
                "%.2f %.2f l %.2f %.2f %.2f %.2f %.2f %.2f c\n"
                "%.2f %.2f l %.2f %.2f %.2f %.2f %.2f %.2f c h S\n"
                "%.2f %.2f %.2f %.2f re f\n",
                gs ? "/GS gs\n" : "", bw,
                // bottom edge
                r, bw / 2, w - r, bw / 2, w - r + k, bw / 2, w - bw / 2, r - k, w - bw / 2, r,
                // right edge
                w - bw / 2, h - r, w - bw / 2, h - r + k, w - r + k, h - bw / 2, w - r, h - bw / 2,
                // top edge
                r, h - bw / 2, r - k, h - bw / 2, bw / 2, h - r + k, bw / 2, h - r,
                // left edge
                bw / 2, r, bw / 2, r - k, r - k, bw / 2, r, bw / 2,
                // 글 대신 막대
                w * 0.2, h * 0.4, w * 0.6, h * 0.2);
  return buf;
}
std::string wrap(double l, double b, const std::string& body) {
  char buf[128];
  std::snprintf(buf, sizeof buf, "q 1 0 0 1 %.2f %.2f cm\n", l, b);
  return buf + body + "Q";
}

struct MemFile : FPDF_FILEACCESS {
  const std::vector<unsigned char>* bytes;
};
int get_block(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
  auto* mf = static_cast<MemFile*>(param);
  if (pos + size > mf->bytes->size()) return 0;
  std::memcpy(buf, mf->bytes->data() + pos, size);
  return 1;
}

// 빨강 사각 이미지 (가운데 구멍은 투명, 왼쪽 띠는 반투명)
std::vector<unsigned char> red_bgra(int w, int h) {
  std::vector<unsigned char> px(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      size_t i = (static_cast<size_t>(y) * w + x) * 4;
      px[i] = 0, px[i + 1] = 0, px[i + 2] = 255;
      bool hole = x > w / 3 && x < 2 * w / 3 && y > h / 3 && y < 2 * h / 3;
      px[i + 3] = hole ? 0 : (x < w / 6 ? 128 : 255);
    }
  return px;
}

// 이미지 도장 만들기: rect(l,b,r,t) 사용자 좌표, 회전 angle(도, 반시계), 채움 알파
FPDF_ANNOTATION image_stamp(FPDF_DOCUMENT doc, FPDF_PAGE page, double l, double b, double r, double t,
                            double angle_deg, unsigned alpha, const std::vector<unsigned char>* bgra, int iw,
                            int ih, const std::vector<unsigned char>* jpeg, const char* nm) {
  FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP);
  if (!a) return nullptr;
  FS_RECTF rect{static_cast<float>(l), static_cast<float>(t), static_cast<float>(r), static_cast<float>(b)};
  bool ok_rect = FPDFAnnot_SetRect(a, &rect);
  FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
  FPDFAnnot_SetStringValue(a, "NM", utf16_of(nm).data());
  FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
  bool ok_img = false;
  if (bgra) {
    FPDF_BITMAP bm = FPDFBitmap_CreateEx(iw, ih, FPDFBitmap_BGRA, const_cast<unsigned char*>(bgra->data()), iw * 4);
    ok_img = FPDFImageObj_SetBitmap(&page, 1, img, bm);
    FPDFBitmap_Destroy(bm);
  } else {
    MemFile mf;
    mf.m_FileLen = jpeg->size();
    mf.m_GetBlock = get_block;
    mf.m_Param = &mf;
    mf.bytes = jpeg;
    ok_img = FPDFImageObj_LoadJpegFileInline(&page, 1, img, &mf);
  }
  // 행렬: 상자 가운데 기준 회전 × 크기 (이미지 단위 정사각 → rect 크기)
  const double w = r - l, h = t - b, cx = (l + r) / 2, cy = (b + t) / 2;
  const double th = angle_deg * M_PI / 180, c = std::cos(th), s = std::sin(th);
  // 이미지 로컬 (0..1) → 가운데 정렬: translate(-0.5,-0.5) → scale(w,h) → rotate → translate(cx,cy)
  FS_MATRIX m;
  m.a = static_cast<float>(w * c);
  m.b = static_cast<float>(w * s);
  m.c = static_cast<float>(-h * s);
  m.d = static_cast<float>(h * c);
  m.e = static_cast<float>(cx - 0.5 * (w * c) - 0.5 * (-h * s));
  m.f = static_cast<float>(cy - 0.5 * (w * s) - 0.5 * (h * c));
  bool ok_mat = FPDFPageObj_SetMatrix(img, &m);
  bool ok_fill = FPDFPageObj_SetFillColor(img, 0, 0, 0, alpha);
  bool ok_append = FPDFAnnot_AppendObject(a, img);
  std::printf("  image stamp %s: SetRect=%d img=%d matrix=%d fill=%d AppendObject=%d objects=%d\n", nm, ok_rect,
              ok_img, ok_mat, ok_fill, ok_append, FPDFAnnot_GetObjectCount(a));
  return a;
}

void write_raw_pdf(const std::string& path) {
  // 다른 프로그램 도장 흉내: /Stamp + AP(이미지 XObject 참조) + /Name, 그리고 /Name 만 있는 도장(AP 없음)
  // 2×2 회색 RGB 이미지 (원시 바이트)
  std::string img = std::string("\x80\x80\x80\x40\x40\x40\x40\x40\x40\x80\x80\x80", 12);
  std::string ap = "q 200 0 0 100 0 0 cm /Im1 Do Q";
  std::vector<std::string> objs = {
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [4 0 R 7 0 R] >>",
      "<< /Type /Annot /Subtype /Stamp /Rect [40 40 240 140] /Name /Approved /CA 1 /F 4 /NM (st-foreign) "
      "/AP << /N 5 0 R >> >>",
      "<< /Type /XObject /Subtype /Form /BBox [0 0 200 100] /Resources << /XObject << /Im1 6 0 R >> >> /Length " +
          std::to_string(ap.size()) + " >>\nstream\n" + ap + "\nendstream",
      "<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB /BitsPerComponent 8 /Length 12 "
      ">>\nstream\n" +
          img + "\nendstream",
      "<< /Type /Annot /Subtype /Stamp /Rect [40 200 140 260] /Name /Draft /F 4 /NM (st-noap) >>",
  };
  std::string out = "%PDF-1.7\n";
  std::vector<size_t> offs;
  for (size_t i = 0; i < objs.size(); ++i) {
    offs.push_back(out.size());
    out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
  }
  size_t xref = out.size();
  char buf[64];
  out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
  for (auto o : offs) {
    std::snprintf(buf, sizeof buf, "%010zu 00000 n \n", o);
    out += buf;
  }
  out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
         std::to_string(xref) + "\n%%EOF\n";
  std::ofstream(path, std::ios::binary) << out;
}

std::vector<unsigned char> read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

}  // namespace

int main(int argc, char** argv) {
  std::string out = argc > 1 ? argv[1] : ".";
  std::vector<unsigned char> jpeg;
  if (argc > 2) jpeg = read_file(argv[2]);
  FPDF_InitLibrary();

  // ---- S1: Stamp 생성, AP 없음
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP);
    FS_RECTF rect{40, 140, 240, 40};
    FPDFAnnot_SetRect(a, &rect);
    std::printf("S1 CreateAnnot(STAMP)=%p supported=%d objsupported=%d subtype=%d ap_len=%zu\n", (void*)a,
                FPDFAnnot_IsSupportedSubtype(FPDF_ANNOT_STAMP), FPDFAnnot_IsObjectSupportedSubtype(FPDF_ANNOT_STAMP),
                a ? FPDFAnnot_GetSubtype(a) : -1, get_ap(a).size());
    print_count("S1 render(no AP)", count_all(render(page, 2)));
    FPDFPage_CloseAnnot(a);
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  // ---- S2 + S4(텍스트): 우리 AP 텍스트 도장, SetRect 이동·크기, 1×1 렌더
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    const double l = 40, bt = 40, r = 240, t = 140;
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP);
    FS_RECTF rect{static_cast<float>(l), static_cast<float>(t), static_cast<float>(r), static_cast<float>(bt)};
    FPDFAnnot_SetRect(a, &rect);
    FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
    bool ok_color = FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 255, 0, 0, 128);
    FPDFAnnot_SetStringValue(a, "NM", utf16_of("onpdf-stamp-1").data());
    FPDFAnnot_SetStringValue(a, "Contents", utf16_of("APPROVED").data());
    std::string body = wrap(l, bt, stamp_body(r - l, t - bt, true));
    bool ok_ap = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
    std::printf("S2 text stamp: SetColor(a=128)=%d SetAP=%d subtype=%d\n", ok_color, ok_ap, FPDFAnnot_GetSubtype(a));
    Bitmap r1 = render(page, 2);
    print_count("S2 render", count_all(r1));
    std::string ap_before = get_ap(a);

    // S5: 1×1 렌더가 AP 를 바꾸는가
    {
      FPDF_BITMAP bm = FPDFBitmap_Create(1, 1, 0);
      FPDF_RenderPageBitmap(bm, page, 0, 0, 1, 1, 0, FPDF_ANNOT);
      FPDFBitmap_Destroy(bm);
      std::printf("S5 text stamp AP unchanged after 1x1 render: %d\n", get_ap(a) == ap_before);
    }

    // S4: 이동 (+50, +30) — SetRect 만
    FS_RECTF moved{static_cast<float>(l + 50), static_cast<float>(t + 30), static_cast<float>(r + 50),
                   static_cast<float>(bt + 30)};
    FPDFAnnot_SetRect(a, &moved);
    Bitmap r2 = render(page, 2);
    print_count("S4 text moved", count_all(r2));
    std::printf("S4 text moved: diff vs shifted original=%d (0 = 그대로 옮겨짐), AP same=%d\n",
                diff_shifted(r2, r1, 100, -60), get_ap(a) == ap_before);
    // S4: 크기 2배 (왼쪽 아래 고정)
    FS_RECTF big{static_cast<float>(l), static_cast<float>(bt + 2 * (t - bt)), static_cast<float>(l + 2 * (r - l)),
                 static_cast<float>(bt)};
    FPDFAnnot_SetRect(a, &big);
    Bitmap r3 = render(page, 2);
    print_count("S4 text 2x", count_all(r3));
    std::printf("S4 text 2x: nonwhite ratio=%.2f (≈4 면 늘어남), AP same=%d\n",
                double(count_all(r3).nonwhite) / std::max(1, count_all(r1).nonwhite), get_ap(a) == ap_before);
    FPDFAnnot_SetRect(a, &rect);
    FPDFPage_CloseAnnot(a);
    std::string bytes = save(doc, out + "/s2-text-stamp.pdf");
    std::printf("S2 saved: /Subtype /Stamp=%d /ExtGState=%d /BBox=%d /Matrix=%d\n", contains(bytes, "/Stamp"),
                contains(bytes, "/ExtGState"), contains(bytes, "/BBox"), contains(bytes, "/Matrix"));
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);

    // 다시 열어 렌더 동일·SetRect 이동 뒤 저장 → 다시 열기
    FPDF_DOCUMENT d2 = FPDF_LoadDocument((out + "/s2-text-stamp.pdf").c_str(), nullptr);
    FPDF_PAGE p2 = FPDF_LoadPage(d2, 0);
    Bitmap r4 = render(p2, 2);
    std::printf("S2 reopened: diff vs memory=%d subtype=%d\n", diff_shifted(r4, r1, 0, 0),
                FPDFAnnot_GetSubtype(FPDFPage_GetAnnot(p2, 0)));
    FPDF_ANNOTATION a2 = FPDFPage_GetAnnot(p2, 0);
    FPDFAnnot_SetRect(a2, &moved);
    FPDFPage_CloseAnnot(a2);
    save(d2, out + "/s4-text-moved.pdf");
    FPDF_ClosePage(p2);
    FPDF_CloseDocument(d2);
    FPDF_DOCUMENT d3 = FPDF_LoadDocument((out + "/s4-text-moved.pdf").c_str(), nullptr);
    FPDF_PAGE p3 = FPDF_LoadPage(d3, 0);
    std::printf("S4 text moved+saved+reopened: diff vs shifted original=%d\n", diff_shifted(render(p3, 2), r1, 100, -60));
    FPDF_ClosePage(p3);
    FPDF_CloseDocument(d3);
  }

  // ---- S3 + S4(이미지) + S7: AppendObject 이미지 도장
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    const int iw = 60, ih = 30;
    std::vector<unsigned char> bgra = red_bgra(iw, ih);
    std::printf("S3 bitmap stamp (alpha 255, angle 0):\n");
    FPDF_ANNOTATION a = image_stamp(doc, page, 40, 40, 240, 140, 0, 255, &bgra, iw, ih, nullptr, "onpdf-stamp-img");
    Bitmap r1 = render(page, 2);
    print_count("S3 render bitmap", count_all(r1));
    std::string ap1 = get_ap(a);
    std::printf("S3 GetAP (%zu bytes): %.120s\n", ap1.size(), ap1.c_str());

    // 1×1 렌더 뒤 AP 불변
    {
      FPDF_BITMAP bm = FPDFBitmap_Create(1, 1, 0);
      FPDF_RenderPageBitmap(bm, page, 0, 0, 1, 1, 0, FPDF_ANNOT);
      FPDFBitmap_Destroy(bm);
      std::printf("S5 image stamp AP unchanged after 1x1 render: %d\n", get_ap(a) == ap1);
    }

    // S4: 이동
    FS_RECTF moved{90, 170, 290, 70};
    FPDFAnnot_SetRect(a, &moved);
    Bitmap r2 = render(page, 2);
    print_count("S4 image moved", count_all(r2));
    std::printf("S4 image moved: diff vs shifted original=%d, AP same=%d\n", diff_shifted(r2, r1, 100, -60),
                get_ap(a) == ap1);
    FS_RECTF big{40, 240, 240, 40};  // 높이 2배 (비율 깨짐 — 늘어나는지)
    FPDFAnnot_SetRect(a, &big);
    Bitmap r3 = render(page, 2);
    print_count("S4 image 2x height", count_all(r3));
    std::printf("S4 image 2x height: nonwhite ratio=%.2f (≈2 면 늘어남)\n",
                double(count_all(r3).nonwhite) / std::max(1, count_all(r1).nonwhite));
    FPDFPage_CloseAnnot(a);
    save(doc, out + "/s4-image-2x.pdf");  // 비균등 크기 변경이 다른 엔진에서도 같은지
    a = FPDFPage_GetAnnot(page, 0);
    // S9: 비율을 지킨 1.3배 (BBox 와 Rect 의 비율이 같다 — PDFKit 이 균등 맞춤만 하는지 가르는 시험)
    FS_RECTF uni{40, 40 + 130, 40 + 260, 40};
    FPDFAnnot_SetRect(a, &uni);
    print_count("S9 image uniform 1.3x", count_all(render(page, 2)));
    FPDFPage_CloseAnnot(a);
    save(doc, out + "/s9-image-uniform.pdf");
    a = FPDFPage_GetAnnot(page, 0);
    FS_RECTF orig{40, 140, 240, 40};
    FPDFAnnot_SetRect(a, &orig);

    // S8: 제자리 회전 — GetObject + SetMatrix(BBox→Rect 매핑의 역을 미리 곱함) + UpdateObject + SetRect(회전 경계)
    {
      const double w = 200, h = 100, cx = 140, cy = 90, th = 30 * M_PI / 180, c = std::cos(th), s = std::sin(th);
      // 회전한 네 모서리의 경계 상자 = 새 /Rect
      const double hw = (std::abs(w * c) + std::abs(h * s)) / 2, hh = (std::abs(w * s) + std::abs(h * c)) / 2;
      const double rl = cx - hw, rb = cy - hh, rr = cx + hw, rt = cy + hh;
      // 원하는 배치 D (쪽 좌표): 가운데 기준 회전
      FS_MATRIX d;
      d.a = static_cast<float>(w * c), d.b = static_cast<float>(w * s), d.c = static_cast<float>(-h * s),
      d.d = static_cast<float>(h * c);
      d.e = static_cast<float>(cx - 0.5 * d.a - 0.5 * d.c), d.f = static_cast<float>(cy - 0.5 * d.b - 0.5 * d.d);
      // BBox(= 옛 /Rect 40 40 240 140) → 새 Rect 매핑 A 의 역: x = bl + (x' - rl)·bw/rw
      const double bl = 40, bb = 40, bw = 200, bh = 100, sx = bw / (rr - rl), sy = bh / (rt - rb);
      const double ex = bl - rl * sx, fy = bb - rb * sy;
      FS_MATRIX cm;
      cm.a = static_cast<float>(d.a * sx), cm.b = static_cast<float>(d.b * sy), cm.c = static_cast<float>(d.c * sx),
      cm.d = static_cast<float>(d.d * sy);
      cm.e = static_cast<float>(d.e * sx + ex), cm.f = static_cast<float>(d.f * sy + fy);
      FPDF_PAGEOBJECT o = FPDFAnnot_GetObject(a, 0);
      bool ok_m = FPDFPageObj_SetMatrix(o, &cm);
      bool ok_u = FPDFAnnot_UpdateObject(a, o);
      FS_RECTF nr{static_cast<float>(rl), static_cast<float>(rt), static_cast<float>(rr), static_cast<float>(rb)};
      bool ok_r = FPDFAnnot_SetRect(a, &nr);
      Bitmap rot_inplace = render(page, 2);
      print_count("S8 in-place rotate 30°", count_all(rot_inplace));
      std::printf("S8 SetMatrix=%d UpdateObject=%d SetRect=%d AP=%.100s\n", ok_m, ok_u, ok_r, get_ap(a).c_str());
      FPDFPage_CloseAnnot(a);
      save(doc, out + "/s8-rotated-inplace.pdf");
      // 비교 대상: 같은 배치를 처음부터 만든 도장 (BBox = 회전 경계)
      FPDF_DOCUMENT d2 = FPDF_CreateNewDocument();
      FPDF_PAGE p2 = FPDFPage_New(d2, 0, 300, 300);
      FPDF_ANNOTATION fresh = FPDFPage_CreateAnnot(p2, FPDF_ANNOT_STAMP);
      FPDFAnnot_SetRect(fresh, &nr);
      FPDFAnnot_SetFlags(fresh, FPDF_ANNOT_FLAG_PRINT);
      FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(d2);
      FPDF_BITMAP bm = FPDFBitmap_CreateEx(iw, ih, FPDFBitmap_BGRA, bgra.data(), iw * 4);
      FPDFImageObj_SetBitmap(&p2, 1, img, bm);
      FPDFBitmap_Destroy(bm);
      FPDFPageObj_SetMatrix(img, &d);
      FPDFPageObj_SetFillColor(img, 0, 0, 0, 255);
      FPDFAnnot_AppendObject(fresh, img);
      Bitmap rot_fresh = render(p2, 2);
      print_count("S8 fresh rotate 30°", count_all(rot_fresh));
      std::printf("S8 in-place vs fresh diff=%d\n", diff_shifted(rot_inplace, rot_fresh, 0, 0));
      FPDFPage_CloseAnnot(fresh);
      save(d2, out + "/s8-rotated-fresh.pdf");
      FPDF_ClosePage(p2);
      FPDF_CloseDocument(d2);
      a = FPDFPage_GetAnnot(page, 0);
      // S10: 같은 주석에서 AP 를 지우고(SetAP nullptr) 새 핸들로 다시 AppendObject — BBox 가 새 /Rect 가 되는가
      {
        bool ok_clear = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr);
        FPDFAnnot_SetRect(a, &nr);
        FPDFPage_CloseAnnot(a);
        a = FPDFPage_GetAnnot(page, 0);  // 새 핸들 (옛 CPDF_Form 을 쥐지 않게)
        FPDF_PAGEOBJECT img2 = FPDFPageObj_NewImageObj(doc);
        FPDF_BITMAP bm2 = FPDFBitmap_CreateEx(iw, ih, FPDFBitmap_BGRA, bgra.data(), iw * 4);
        FPDFImageObj_SetBitmap(&page, 1, img2, bm2);
        FPDFBitmap_Destroy(bm2);
        FPDFPageObj_SetMatrix(img2, &d);
        FPDFPageObj_SetFillColor(img2, 0, 0, 0, 255);
        bool ok_app = FPDFAnnot_AppendObject(a, img2);
        Bitmap reap = render(page, 2);
        std::printf("S10 clear AP + re-append: SetAP(null)=%d AppendObject=%d objects=%d diff vs fresh=%d AP=%.80s\n",
                    ok_clear, ok_app, FPDFAnnot_GetObjectCount(a), diff_shifted(reap, rot_fresh, 0, 0),
                    get_ap(a).c_str());
        FPDFPage_CloseAnnot(a);
        std::string bytes10 = save(doc, out + "/s10-reappended.pdf");
        std::printf("S10 saved: /XObject refs=%d (고아 XObject 는 #61 정리 재작성 대상)\n", count_of(bytes10, "/Subtype /Image") + count_of(bytes10, "/Subtype/Image"));
        a = FPDFPage_GetAnnot(page, 0);
      }
      // 원래대로: AP 지우고 회전 없는 이미지 다시 (뒤 S3 저장본이 회전 없는 첫 도장을 담도록)
      FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr);
      FPDFAnnot_SetRect(a, &orig);
      FPDFPage_CloseAnnot(a);
      a = FPDFPage_GetAnnot(page, 0);
      {
        FPDF_PAGEOBJECT img3 = FPDFPageObj_NewImageObj(doc);
        FPDF_BITMAP bm3 = FPDFBitmap_CreateEx(iw, ih, FPDFBitmap_BGRA, bgra.data(), iw * 4);
        FPDFImageObj_SetBitmap(&page, 1, img3, bm3);
        FPDFBitmap_Destroy(bm3);
        FS_MATRIX back{200, 0, 0, 100, 40, 40};
        FPDFPageObj_SetMatrix(img3, &back);
        FPDFPageObj_SetFillColor(img3, 0, 0, 0, 255);
        FPDFAnnot_AppendObject(a, img3);
      }
    }

    // S7: 객체 되읽기
    {
      int n = FPDFAnnot_GetObjectCount(a);
      FPDF_PAGEOBJECT o = n > 0 ? FPDFAnnot_GetObject(a, 0) : nullptr;
      unsigned long raw = o ? FPDFImageObj_GetImageDataRaw(o, nullptr, 0) : 0;
      unsigned long dec = o ? FPDFImageObj_GetImageDataDecoded(o, nullptr, 0) : 0;
      unsigned pw = 0, ph = 0;
      if (o) FPDFImageObj_GetImagePixelSize(o, &pw, &ph);
      std::printf("S7 objects=%d type=%d raw=%lu decoded=%lu px=%ux%u filters=%d\n", n, o ? FPDFPageObj_GetType(o) : -1,
                  raw, dec, pw, ph, o ? FPDFImageObj_GetImageFilterCount(o) : -1);
    }
    FPDFPage_CloseAnnot(a);

    // 회전 30° + 알파 128 비트맵 도장, JPEG 도장
    std::printf("S3 bitmap stamp (alpha 128, angle 30):\n");
    FPDF_ANNOTATION b = image_stamp(doc, page, 40, 160, 240, 260, 30, 128, &bgra, iw, ih, nullptr, "onpdf-stamp-rot");
    FPDFPage_CloseAnnot(b);
    if (!jpeg.empty()) {
      std::printf("S3 jpeg stamp (alpha 255, angle 0):\n");
      FPDF_ANNOTATION c = image_stamp(doc, page, 160, 10, 290, 60, 0, 255, nullptr, 0, 0, &jpeg, "onpdf-stamp-jpg");
      // S11: JPEG 원본 바이트를 되읽을 수 있는가 (회전 재생성 때 소스 표 없이)
      {
        FPDF_PAGEOBJECT o = FPDFAnnot_GetObject(c, 0);
        unsigned long raw = FPDFImageObj_GetImageDataRaw(o, nullptr, 0);
        std::vector<unsigned char> buf(raw);
        FPDFImageObj_GetImageDataRaw(o, buf.data(), raw);
        char filter[32] = {};
        FPDFImageObj_GetImageFilter(o, 0, filter, sizeof filter);
        std::printf("S11 jpeg raw=%lu original=%zu equal=%d filters=%d filter0=%s\n", raw, jpeg.size(),
                    raw == jpeg.size() && std::memcmp(buf.data(), jpeg.data(), raw) == 0,
                    FPDFImageObj_GetImageFilterCount(o), filter);
      }
      FPDFPage_CloseAnnot(c);
    }
    Bitmap r5 = render(page, 2);
    print_count("S3 render all", count_all(r5));
    std::string bytes = save(doc, out + "/s3-image-stamps.pdf");
    std::printf("S3 saved: /XObject=%d /Subtype /Image=%d /SMask=%d /DCTDecode=%d /ExtGState=%d /ca=%d "
                "/Resources count=%d bytes=%zu\n",
                contains(bytes, "/XObject"), contains(bytes, "/Subtype /Image") || contains(bytes, "/Subtype/Image"),
                contains(bytes, "/SMask"), contains(bytes, "/DCTDecode"), contains(bytes, "/ExtGState"),
                contains(bytes, "/ca "), count_of(bytes, "/Resources"), bytes.size());
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);

    FPDF_DOCUMENT d2 = FPDF_LoadDocument((out + "/s3-image-stamps.pdf").c_str(), nullptr);
    FPDF_PAGE p2 = FPDF_LoadPage(d2, 0);
    std::printf("S3 reopened: diff vs memory=%d annots=%d\n", diff_shifted(render(p2, 2), r5, 0, 0),
                FPDFPage_GetAnnotCount(p2));
    for (int i = 0; i < FPDFPage_GetAnnotCount(p2); ++i) {
      FPDF_ANNOTATION x = FPDFPage_GetAnnot(p2, i);
      std::printf("  annot %d subtype=%d objects=%d ap_len=%zu\n", i, FPDFAnnot_GetSubtype(x),
                  FPDFAnnot_GetObjectCount(x), get_ap(x).size());
      FPDFPage_CloseAnnot(x);
    }
    FPDF_ClosePage(p2);
    FPDF_CloseDocument(d2);
  }

  // ---- S6: 다른 프로그램 도장
  {
    write_raw_pdf(out + "/s6-foreign.pdf");
    FPDF_DOCUMENT doc = FPDF_LoadDocument((out + "/s6-foreign.pdf").c_str(), nullptr);
    FPDF_PAGE page = FPDF_LoadPage(doc, 0);
    Bitmap r1 = render(page, 2);
    print_count("S6 foreign render", count_all(r1));
    FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, 0);
    std::string ap = get_ap(a);
    std::printf("S6 foreign: subtype=%d objects=%d GetAP=\"%s\" HasKey(Name)=%d\n", FPDFAnnot_GetSubtype(a),
                FPDFAnnot_GetObjectCount(a), ap.c_str(), FPDFAnnot_HasKey(a, "Name"));
    FS_RECTF moved{90, 170, 290, 70};
    FPDFAnnot_SetRect(a, &moved);
    Bitmap r2 = render(page, 2);
    std::printf("S6 foreign moved: diff vs shifted=%d\n", diff_shifted(r2, r1, 100, -60));
    // GetAP 텍스트를 SetAP 로 되돌리면 /Resources 를 잃는가 (스냅샷 복원 흉내)
    FS_RECTF orig{40, 140, 240, 40};
    FPDFAnnot_SetRect(a, &orig);
    bool ok = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(ap).data());
    Bitmap r3 = render(page, 2);
    std::printf("S6 foreign SetAP(GetAP text)=%d → render nonwhite=%d (원래 %d; 0 이면 자원 잃음)\n", ok,
                count_all(r3).nonwhite, count_all(r1).nonwhite);
    FPDFPage_CloseAnnot(a);
    FPDF_ANNOTATION noap = FPDFPage_GetAnnot(page, 1);
    std::printf("S6 /Name-only stamp: subtype=%d ap_len=%zu\n", FPDFAnnot_GetSubtype(noap), get_ap(noap).size());
    FPDFPage_CloseAnnot(noap);
    std::printf("S6 RemoveAnnot(0)=%d count=%d\n", FPDFPage_RemoveAnnot(page, 0), FPDFPage_GetAnnotCount(page));
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  // ---- S12: AppendObject 경로에서 FPDFPageObj_AddMark 가 AP 본문에 BDC … EMC 로 써지는가 (매개변수 보존)
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP);
    FS_RECTF rect{40, 140, 240, 40};
    FPDFAnnot_SetRect(a, &rect);
    FPDFAnnot_SetStringValue(a, "NM", utf16_of("onpdf-stamp-mark").data());
    std::vector<unsigned char> bgra = red_bgra(60, 30);
    FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
    FPDF_BITMAP bm = FPDFBitmap_CreateEx(60, 30, FPDFBitmap_BGRA, bgra.data(), 60 * 4);
    FPDFImageObj_SetBitmap(&page, 1, img, bm);
    FPDFBitmap_Destroy(bm);
    FS_MATRIX m{200, 0, 0, 100, 40, 40};
    FPDFPageObj_SetMatrix(img, &m);
    FPDF_PAGEOBJECTMARK mark = FPDFPageObj_AddMark(img, "OnPdf");
    bool ok_s = FPDFPageObjMark_SetStringParam(doc, img, mark, "Stamp", "image");
    bool ok_i = FPDFPageObjMark_SetIntParam(doc, img, mark, "Angle", 1500);
    bool ok_l = FPDFPageObjMark_SetStringParam(doc, img, mark, "Label", "승인");
    bool ok_append = FPDFAnnot_AppendObject(a, img);
    std::string ap = get_ap(a);
    std::printf("S12 AddMark: mark=%d str=%d int=%d label=%d append=%d AP has /OnPdf=%d BDC=%d EMC=%d\n  AP=\"%s\"\n",
                mark != nullptr, ok_s, ok_i, ok_l, ok_append, contains(ap, "/OnPdf"), contains(ap, "BDC"),
                contains(ap, "EMC"), ap.c_str());
    FPDFPage_CloseAnnot(a);
    std::string bytes = save(doc, out + "/s12-mark.pdf");
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
    FPDF_DOCUMENT d2 = FPDF_LoadDocument((out + "/s12-mark.pdf").c_str(), nullptr);
    FPDF_PAGE p2 = FPDF_LoadPage(d2, 0);
    FPDF_ANNOTATION a2 = FPDFPage_GetAnnot(p2, 0);
    FPDF_PAGEOBJECT o2 = FPDFAnnot_GetObject(a2, 0);
    int marks = o2 ? FPDFPageObj_CountMarks(o2) : -1;
    int angle = 0;
    bool got = false;
    if (marks > 0) {
      FPDF_PAGEOBJECTMARK m2 = FPDFPageObj_GetMark(o2, 0);
      got = FPDFPageObjMark_GetParamIntValue(m2, "Angle", &angle);
    }
    std::printf("S12 reopened: objects=%d marks=%d Angle got=%d value=%d AP has /OnPdf=%d render nonwhite=%d\n",
                FPDFAnnot_GetObjectCount(a2), marks, got, angle, contains(get_ap(a2), "/OnPdf"),
                count_all(render(p2, 2)).nonwhite);
    FPDFPage_CloseAnnot(a2);
    FPDF_ClosePage(p2);
    FPDF_CloseDocument(d2);
  }

  // ---- S13: /Name(이름 객체)을 FPDFAnnot_GetStringValue 로 읽을 수 있는가, SetAP 본문(텍스트 도장)에 직접 쓴
  // "/OnPdf <<…>> BDC" 마크를 다시 연 뒤 GetMark 로 읽을 수 있는가 (문자열은 UTF-16BE BOM 16진)
  {
    FPDF_DOCUMENT doc = FPDF_LoadDocument((out + "/s6-foreign.pdf").c_str(), nullptr);
    FPDF_PAGE page = FPDF_LoadPage(doc, 0);
    FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, 0);
    unsigned long n = FPDFAnnot_GetStringValue(a, "Name", nullptr, 0);
    std::u16string name(n / 2, u'\0');
    FPDFAnnot_GetStringValue(a, "Name", reinterpret_cast<FPDF_WCHAR*>(name.data()), n);
    std::string name8;
    for (char16_t ch : name)
      if (ch) name8.push_back(static_cast<char>(ch));
    std::printf("S13 GetStringValue(Name) len=%lu value=\"%s\"\n", n, name8.c_str());
    FPDFPage_CloseAnnot(a);
    // 텍스트 도장 본문에 마크를 직접 쓴다 (라벨 "승인" = FEFF C2B9 C778)
    FPDF_ANNOTATION t = FPDFPage_CreateAnnot(page, FPDF_ANNOT_STAMP);
    FS_RECTF rect{40, 280, 240, 180};
    FPDFAnnot_SetRect(t, &rect);
    FPDFAnnot_SetStringValue(t, "NM", utf16_of("onpdf-stamp-text-mark").data());
    FPDFAnnot_SetColor(t, FPDFANNOT_COLORTYPE_Color, 200, 0, 0, 128);
    std::string body = "/OnPdf << /Stamp /text /Angle 1500 /W 20000 /H 10000 /Alpha 128 /Label <FEFFC2B9C778> >> BDC\n"
                       "/GS gs 1 0 0 rg 0 0 200 100 re f\nEMC\n";
    FPDFAnnot_SetAP(t, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
    FPDFPage_CloseAnnot(t);
    save(doc, out + "/s13-text-mark.pdf");
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
    FPDF_DOCUMENT d2 = FPDF_LoadDocument((out + "/s13-text-mark.pdf").c_str(), nullptr);
    FPDF_PAGE p2 = FPDF_LoadPage(d2, 0);
    FPDF_ANNOTATION a2 = FPDFPage_GetAnnot(p2, 2);
    FPDF_PAGEOBJECT o2 = FPDFAnnot_GetObject(a2, 0);
    int marks = o2 ? FPDFPageObj_CountMarks(o2) : -1;
    int angle = 0, w = 0;
    unsigned long out_len = 0;
    std::u16string label(16, u'\0');
    bool got_a = false, got_w = false, got_l = false;
    std::string kind;
    if (marks > 0) {
      FPDF_PAGEOBJECTMARK m2 = FPDFPageObj_GetMark(o2, 0);
      got_a = FPDFPageObjMark_GetParamIntValue(m2, "Angle", &angle);
      got_w = FPDFPageObjMark_GetParamIntValue(m2, "W", &w);
      got_l = FPDFPageObjMark_GetParamStringValue(m2, "Label", reinterpret_cast<FPDF_WCHAR*>(label.data()), 32,
                                                  &out_len);
      // 이름 값(/text)은 어떤 타입으로 보이는가
      int type = FPDFPageObjMark_GetParamValueType(m2, "Stamp");
      kind = "type=" + std::to_string(type);
    }
    std::printf("S13 text-mark reopened: objects=%d marks=%d Angle=%d(%d) W=%d(%d) Label got=%d len=%lu "
                "utf16=%04x %04x Stamp %s\n",
                FPDFAnnot_GetObjectCount(a2), marks, got_a, angle, got_w, w, got_l, out_len,
                static_cast<unsigned>(label[0]), static_cast<unsigned>(label[1]), kind.c_str());
    FPDFPage_CloseAnnot(a2);
    FPDF_ClosePage(p2);
    FPDF_CloseDocument(d2);
  }

  FPDF_DestroyLibrary();
  return 0;
}

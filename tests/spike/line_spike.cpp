// Spike (#391): 선·화살표 주석의 메모리 운반체 실측 — PDFium 직접 호출. 제품 코드 아님.
//  L1 FPDFPage_CreateAnnot(LINE|POLYLINE) 은 정말 실패하는가
//  L2 /Square 운반체 + 우리 AP(경로) 렌더, SetColor(alpha) 뒤 SetAP 가 /ExtGState /GS 를 만드는가(불투명도)
//  L3 FPDFAnnot_SetStringValue("Subtype","Line") 덮어쓰기: GetSubtype 이 LINE 인가, 렌더·저장·다시 열기 뒤에도 그런가,
//     1×1 렌더(ensure_annotation_appearances 흉내)가 AP 를 바꾸는가, 저장 바이트의 /Subtype 모양
//  L4 손으로 만든 /Line + AP(규격대로)·/PolyLine 을 PDFium 이 그리고 GetLine/GetVertices 로 읽는가
//  L5 /Rect 밖으로 나간 AP 가 잘리는가(화살표 머리 여백 근거)
// 실행: onpdf_spike_line <out-dir>
//
// 결과(2026-12-26, chromium/8193):
//  L1 CreateAnnot(LINE)·(POLYLINE) 모두 nullptr, IsSupportedSubtype(LINE)=0 — 확정
//  L2 /Square 운반체 + SetColor(a=128) 뒤 SetAP(본문 "/GS gs"): 반투명 빨강 3,089px, 저장본에 /ExtGState — 불투명도 OK
//  L3 SetStringValue("Subtype","Line") 은 성공하지만 GetSubtype 이 UNKNOWN(0) 이 되고 저장본도 `/Subtype(Line)` 문자열
//     (다시 열어도 UNKNOWN; 렌더는 AP 라 그대로). → 덮어쓰기는 쓰지 않는다. 운반체는 /Square 그대로 두고 kind 는 엔진 표로
//  L4 규격 /Line·/PolyLine(AP 있음) 렌더 OK, GetLine·GetVertices·HasKey(LE·BS) OK, GetBorder 는 /BS 만 있으면 -1(폭은 스캔으로),
//     AP 없는 /Line 은 안 그림, 다른 프로그램 선에 SetAP OK, AP 가 있으면 SetColor 실패(기존 규칙 — SetAP(nullptr) 뒤 SetColor)
//  L5 /Rect 밖 AP 는 잘린다(inside 1,600 / outside 0) — /Rect 에 머리·굵기 여백 필수
#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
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
  int nonwhite = 0, red = 0, pink = 0;  // pink = 반투명 빨강(흰 바탕 위 50%)
};
Count count_all(const Bitmap& b) {
  Count c;
  for (size_t i = 0; i + 3 < b.px.size(); i += 4) {
    unsigned B = b.px[i], G = b.px[i + 1], R = b.px[i + 2];
    if (R < 240 || G < 240 || B < 240) c.nonwhite++;
    if (R > 200 && G < 60 && B < 60) c.red++;
    if (R > 200 && G > 100 && G < 160 && B > 100 && B < 160) c.pink++;
  }
  return c;
}
int diff_pixels(const Bitmap& a, const Bitmap& b, int tol = 48) {
  int n = 0;
  for (size_t i = 0; i + 3 < a.px.size() && i + 3 < b.px.size(); i += 4)
    if (std::abs(int(a.px[i]) - int(b.px[i])) > tol || std::abs(int(a.px[i + 1]) - int(b.px[i + 1])) > tol ||
        std::abs(int(a.px[i + 2]) - int(b.px[i + 2])) > tol)
      n++;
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

// 상자 로컬 좌표 본문: (0,0)-(w,h) 안의 선 + 닫힌 화살표 머리, 선택적 /GS
std::string line_body(double x0, double y0, double x1, double y1, double w, bool gs) {
  char buf[1024];
  double dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
  double ux = dx / len, uy = dy / len;
  double head = 3 * w + 6;  // 머리 길이 (후보 공식)
  double hx = x1 - ux * head, hy = y1 - uy * head;
  double px = -uy * head * 0.5, py = ux * head * 0.5;
  std::snprintf(buf, sizeof buf,
                "%s1 0 0 RG 1 0 0 rg %.2f w 0 J 0 j\n%.2f %.2f m %.2f %.2f l S\n"
                "%.2f %.2f m %.2f %.2f l %.2f %.2f l h f\n",
                gs ? "/GS gs\n" : "", w, x0, y0, hx, hy, x1, y1, hx + px, hy + py, hx - px, hy - py);
  return buf;
}
std::string wrap(double l, double b, const std::string& body) {
  char buf[128];
  std::snprintf(buf, sizeof buf, "q 1 0 0 1 %.2f %.2f cm\n", l, b);
  return buf + body + "Q";
}

bool contains(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

void write_raw_pdf(const std::string& path) {
  // 규격대로 만든 /Line(AP 있음) + /PolyLine(AP 있음) + /Line(AP 없음)
  std::string ap1 = "1 0 0 RG 3 w 50 50 m 250 250 l S";
  std::string ap2 = "0 0.5 0 RG 2 w 40 260 m 150 200 l 260 260 l S";
  std::vector<std::string> objs = {
      "<< /Type /Catalog /Pages 2 0 R >>",
      "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
      "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Annots [4 0 R 6 0 R 8 0 R] >>",
      "<< /Type /Annot /Subtype /Line /Rect [40 40 260 260] /L [50 50 250 250] /LE [/None /ClosedArrow] /BS << /W 3 >> "
      "/C [1 0 0] /IC [1 0 0] /F 4 /NM (ln1) /AP << /N 5 0 R >> >>",
      "<< /Type /XObject /Subtype /Form /BBox [40 40 260 260] /Length " + std::to_string(ap1.size()) + " >>\nstream\n" +
          ap1 + "\nendstream",
      "<< /Type /Annot /Subtype /PolyLine /Rect [30 190 270 270] /Vertices [40 260 150 200 260 260] /BS << /W 2 >> "
      "/C [0 0.5 0] /F 4 /NM (pl1) /AP << /N 7 0 R >> >>",
      "<< /Type /XObject /Subtype /Form /BBox [30 190 270 270] /Length " + std::to_string(ap2.size()) + " >>\nstream\n" +
          ap2 + "\nendstream",
      "<< /Type /Annot /Subtype /Line /Rect [10 10 100 30] /L [10 20 100 20] /C [0 0 1] /F 4 /NM (ln-noap) >>",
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

}  // namespace

int main(int argc, char** argv) {
  std::string out = argc > 1 ? argv[1] : ".";
  FPDF_InitLibrary();

  // ---- L1: Line·PolyLine 생성 시도
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_LINE);
    FPDF_ANNOTATION b = FPDFPage_CreateAnnot(page, FPDF_ANNOT_POLYLINE);
    std::printf("L1 CreateAnnot(LINE)=%p CreateAnnot(POLYLINE)=%p supported(LINE)=%d\n", (void*)a, (void*)b,
                FPDFAnnot_IsSupportedSubtype(FPDF_ANNOT_LINE));
    if (a) FPDFPage_CloseAnnot(a);
    if (b) FPDFPage_CloseAnnot(b);
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  // ---- L2 + L3: /Square 운반체
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    const double l = 40, bt = 40, r = 260, t = 260;
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE);
    FS_RECTF rect{static_cast<float>(l), static_cast<float>(t), static_cast<float>(r), static_cast<float>(bt)};
    FPDFAnnot_SetRect(a, &rect);
    FPDFAnnot_SetBorder(a, 0, 0, 3);
    FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
    bool ok_color = FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 255, 0, 0, 128);
    bool ok_nm = FPDFAnnot_SetStringValue(a, "NM", utf16_of("onpdf-line-1").data());
    std::string body = wrap(l, bt, line_body(10, 10, 210, 210, 3, true));
    bool ok_ap = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
    std::printf("L2 Square carrier: SetColor(a=128)=%d NM=%d SetAP=%d subtype=%d\n", ok_color, ok_nm, ok_ap,
                FPDFAnnot_GetSubtype(a));
    Bitmap r1 = render(page, 2);
    Count c1 = count_all(r1);
    std::printf("L2 render carrier+AP(/GS gs): nonwhite=%d red=%d pink=%d\n", c1.nonwhite, c1.red, c1.pink);
    std::string ap_before = get_ap(a);

    // L3: Subtype 덮어쓰기
    bool ok_sub = FPDFAnnot_SetStringValue(a, "Subtype", utf16_of("Line").data());
    int sub_after = FPDFAnnot_GetSubtype(a);
    std::printf("L3 SetStringValue(Subtype,Line)=%d GetSubtype=%d (LINE=%d SQUARE=%d)\n", ok_sub, sub_after,
                FPDF_ANNOT_LINE, FPDF_ANNOT_SQUARE);
    Bitmap r2 = render(page, 2);  // ensure_annotation_appearances 흉내(FPDF_ANNOT 렌더) — AP 가 바뀌는가
    Count c2 = count_all(r2);
    std::string ap_after = get_ap(a);
    std::printf("L3 render after override: nonwhite=%d red=%d pink=%d diff_vs_before=%d AP_same=%d\n", c2.nonwhite,
                c2.red, c2.pink, diff_pixels(r1, r2), ap_before == ap_after);
    // 덮어쓴 뒤에도 SetColor·SetBorder·SetRect·SetAP 가 되는가
    bool ok_color2 = FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 0, 0, 255, 255);
    bool ok_ap2 = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
    FS_RECTF got{};
    FPDFAnnot_GetRect(a, &got);
    FS_POINTF ls{}, le{};
    bool ok_line = FPDFAnnot_GetLine(a, &ls, &le);
    std::printf("L3 after override: SetColor=%d SetAP=%d GetRect=[%.0f %.0f %.0f %.0f] GetLine=%d\n", ok_color2, ok_ap2,
                got.left, got.bottom, got.right, got.top, ok_line);
    FPDFPage_CloseAnnot(a);
    FPDF_ClosePage(page);

    std::string bytes = save(doc, out + "/carrier.pdf");
    std::printf("L2 saved: has /ExtGState=%d has '/GS'=%d /Subtype(Line)=%d /Subtype /Line=%d /Subtype /Square=%d\n",
                contains(bytes, "/ExtGState"), contains(bytes, "/GS"), contains(bytes, "/Subtype (Line)"),
                contains(bytes, "/Subtype /Line"), contains(bytes, "/Subtype /Square"));
    FPDF_CloseDocument(doc);

    // 다시 열기
    FPDF_DOCUMENT doc2 = FPDF_LoadDocument((out + "/carrier.pdf").c_str(), nullptr);
    FPDF_PAGE page2 = FPDF_LoadPage(doc2, 0);
    FPDF_ANNOTATION a2 = FPDFPage_GetAnnot(page2, 0);
    Bitmap r3 = render(page2, 2);
    Count c3 = count_all(r3);
    std::printf("L3 reopened: count=%d subtype=%d render nonwhite=%d red=%d pink=%d diff_vs_memory=%d\n",
                FPDFPage_GetAnnotCount(page2), FPDFAnnot_GetSubtype(a2), c3.nonwhite, c3.red, c3.pink,
                diff_pixels(r2, r3));
    FPDFPage_CloseAnnot(a2);
    FPDF_ClosePage(page2);
    FPDF_CloseDocument(doc2);
  }

  // ---- L4: 규격대로 만든 /Line·/PolyLine
  {
    write_raw_pdf(out + "/raw.pdf");
    FPDF_DOCUMENT doc = FPDF_LoadDocument((out + "/raw.pdf").c_str(), nullptr);
    FPDF_PAGE page = FPDF_LoadPage(doc, 0);
    Bitmap r = render(page, 2);
    Count c = count_all(r);
    std::printf("L4 raw render: nonwhite=%d red=%d\n", c.nonwhite, c.red);
    for (int i = 0; i < FPDFPage_GetAnnotCount(page); ++i) {
      FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, i);
      FS_POINTF s{}, e{};
      bool ok = FPDFAnnot_GetLine(a, &s, &e);
      unsigned long nv = FPDFAnnot_GetVertices(a, nullptr, 0);
      std::vector<FS_POINTF> v(nv);
      if (nv) FPDFAnnot_GetVertices(a, v.data(), nv);
      float bw = -1;
      float hr, vr;
      FPDFAnnot_GetBorder(a, &hr, &vr, &bw);
      std::printf("L4 annot %d subtype=%d GetLine=%d (%.0f,%.0f)-(%.0f,%0.f) vertices=%lu hasLE=%d hasBS=%d border_w=%.1f "
                  "hasAP=%d\n",
                  i, FPDFAnnot_GetSubtype(a), ok, s.x, s.y, e.x, e.y, nv, FPDFAnnot_HasKey(a, "LE"),
                  FPDFAnnot_HasKey(a, "BS"), bw, FPDFAnnot_HasKey(a, "AP"));
      FPDFPage_CloseAnnot(a);
    }
    // 다른 프로그램 선에 SetAP(우리 본문) 가 되는가 + 색 바꾸기
    FPDF_ANNOTATION a0 = FPDFPage_GetAnnot(page, 0);
    bool ok_ap = FPDFAnnot_SetAP(a0, FPDF_ANNOT_APPEARANCEMODE_NORMAL,
                                 utf16_of(wrap(40, 40, line_body(10, 10, 210, 210, 3, false))).data());
    bool ok_col = FPDFAnnot_SetColor(a0, FPDFANNOT_COLORTYPE_Color, 0, 0, 255, 255);
    std::printf("L4 foreign line: SetAP=%d SetColor(after AP)=%d\n", ok_ap, ok_col);
    FPDFPage_CloseAnnot(a0);
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  // ---- L5: /Rect 밖 AP 클리핑
  {
    FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
    FPDF_PAGE page = FPDFPage_New(doc, 0, 300, 300);
    FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_SQUARE);
    FS_RECTF rect{100, 200, 200, 100};
    FPDFAnnot_SetRect(a, &rect);
    FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 255, 0, 0, 255);
    // 상자(100..200) 밖으로 60pt 나가는 선
    FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL,
                    utf16_of(wrap(100, 100, "1 0 0 RG 4 w -60 50 m 160 50 l S\n")).data());
    FPDFPage_CloseAnnot(a);
    Bitmap r = render(page, 2);
    int inside = 0, outside = 0;
    for (int y = 0; y < r.h; ++y)
      for (int x = 0; x < r.w; ++x) {
        const unsigned char* p = &r.px[(static_cast<size_t>(y) * r.w + x) * 4];
        if (p[2] > 200 && p[1] < 60) ((x >= 200 && x < 400) ? inside : outside)++;
      }
    std::printf("L5 AP outside /Rect: inside=%d outside=%d (0 outside = clipped to Rect)\n", inside, outside);
    FPDF_ClosePage(page);
    FPDF_CloseDocument(doc);
  }

  FPDF_DestroyLibrary();
  return 0;
}

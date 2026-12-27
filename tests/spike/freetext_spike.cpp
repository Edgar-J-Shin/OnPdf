// Spike (#390): FreeText 주석 AP 전략 실측 — PDFium 직접 호출. 제품 코드 아님.
//  E1 PDFium 자동 FreeText AP(한글): 저장본의 글꼴이 임베딩인가
//  E2 FPDFAnnot_SetAP 본문이 쪽 /Resources 의 글꼴(/FXFn)을 찾는가, 그 글꼴은 GenerateContent 뒤 남는가
//  E3 없는 글꼴 이름으로 SetAP 하면 무엇이 그려지는가
//  E4 SetAP 뒤 SetRect: 내용이 따라오는가, 잘리는가; SetRect→SetAP 순서
//  E5 글리프 외곽선 경로 AP(글꼴 자원 없음): 텍스트 객체 렌더와 픽셀 차, 크기
// 실행: onpdf_spike_freetext <out-dir>
#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>
#include <hb.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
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

std::vector<unsigned short> utf16_of(const std::string& utf8) {
  std::vector<unsigned short> v;
  for (size_t i = 0; i < utf8.size();) {
    unsigned char c = utf8[i];
    unsigned cp;
    int n;
    if (c < 0x80) cp = c, n = 1;
    else if ((c >> 5) == 6) cp = c & 0x1f, n = 2;
    else if ((c >> 4) == 14) cp = c & 0x0f, n = 3;
    else cp = c & 0x07, n = 4;
    for (int k = 1; k < n; ++k) cp = (cp << 6) | (utf8[i + k] & 0x3f);
    i += n;
    if (cp >= 0x10000) {
      cp -= 0x10000;
      v.push_back(0xD800 + (cp >> 10));
      v.push_back(0xDC00 + (cp & 0x3ff));
    } else {
      v.push_back(static_cast<unsigned short>(cp));
    }
  }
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
  for (int y = 0; y < b.h; ++y) std::memcpy(&b.px[static_cast<size_t>(y) * b.w * 4], buf + y * stride, b.w * 4);
  FPDFBitmap_Destroy(bm);
  return b;
}
// 사용자 좌표 사각형(l,b,r,t) 안의 비흰색 / 파랑 픽셀 수 (scale 2, 쪽 높이 792)
struct Count {
  int nonwhite = 0, blue = 0, red = 0;
};
Count count_in(const Bitmap& b, double l, double bt, double r, double t, double scale, double page_h) {
  Count c;
  int x0 = static_cast<int>(l * scale), x1 = static_cast<int>(r * scale);
  int y0 = static_cast<int>((page_h - t) * scale), y1 = static_cast<int>((page_h - bt) * scale);
  for (int y = std::max(0, y0); y < std::min(b.h, y1); ++y)
    for (int x = std::max(0, x0); x < std::min(b.w, x1); ++x) {
      const unsigned char* p = &b.px[(static_cast<size_t>(y) * b.w + x) * 4];
      unsigned B = p[0], G = p[1], R = p[2];
      if (R < 240 || G < 240 || B < 240) c.nonwhite++;
      if (B > 200 && R < 80 && G < 80) c.blue++;
      if (R > 200 && G < 80 && B < 80) c.red++;
    }
  return c;
}
int diff_pixels(const Bitmap& a, const Bitmap& b, int tol = 48) {
  int n = 0;
  for (size_t i = 0; i + 3 < a.px.size(); i += 4)
    if (std::abs(int(a.px[i]) - int(b.px[i])) > tol || std::abs(int(a.px[i + 1]) - int(b.px[i + 1])) > tol ||
        std::abs(int(a.px[i + 2]) - int(b.px[i + 2])) > tol)
      n++;
  return n;
}

void dump_fonts(const std::string& bytes, const char* label) {
  std::regex re(R"(/BaseFont\s*/([^\s/>\]]+))");
  std::set<std::string> names;
  for (auto it = std::sregex_iterator(bytes.begin(), bytes.end(), re); it != std::sregex_iterator(); ++it)
    names.insert((*it)[1]);
  std::printf("  [%s] bytes=%zu FontFile=%s Ordering=%s BaseFont={", label, bytes.size(),
              bytes.find("/FontFile") != std::string::npos ? "yes" : "no",
              bytes.find("/Ordering") != std::string::npos ? "yes" : "no");
  for (const auto& n : names) std::printf(" %s", n.c_str());
  std::printf(" }\n");
  std::regex bbox(R"(/BBox\s*\[([^\]]*)\])");
  for (auto it = std::sregex_iterator(bytes.begin(), bytes.end(), bbox); it != std::sregex_iterator(); ++it)
    std::printf("    BBox [%s]\n", std::string((*it)[1]).c_str());
  std::regex fx(R"(/(FXF\d+))");
  std::set<std::string> fxs;
  for (auto it = std::sregex_iterator(bytes.begin(), bytes.end(), fx); it != std::sregex_iterator(); ++it)
    fxs.insert((*it)[1]);
  std::printf("    page font names:");
  for (const auto& n : fxs) std::printf(" %s", n.c_str());
  std::printf("\n");
}

std::vector<unsigned char> read_file(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}

const char* kToUnicode =
    "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /Adobe-Identity-UCS def "
    "/CMapType 2 def 1 begincodespacerange <0000> <FFFF> endcodespacerange 1 beginbfchar <0001> <0020> "
    "endbfchar endcmap CMapName currentdict /CMap defineresource pop end end";
std::vector<unsigned char> identity_cid_to_gid(unsigned glyphs) {
  std::vector<unsigned char> v;
  for (unsigned g = 0; g < glyphs; ++g) {
    v.push_back(static_cast<unsigned char>(g >> 8));
    v.push_back(static_cast<unsigned char>(g & 0xff));
  }
  return v;
}
FPDF_FONT load_cid_font(FPDF_DOCUMENT doc, const std::vector<unsigned char>& ttf) {
  hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(ttf.data()), static_cast<unsigned>(ttf.size()),
                                   HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  hb_face_t* face = hb_face_create(blob, 0);
  unsigned glyphs = hb_face_get_glyph_count(face);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
  auto c2g = identity_cid_to_gid(glyphs);
  return FPDFText_LoadCidType2Font(doc, ttf.data(), static_cast<uint32_t>(ttf.size()), kToUnicode, c2g.data(),
                                   static_cast<uint32_t>(c2g.size()));
}

const double kPageH = 792;
const double kScale = 2;

FPDF_ANNOTATION make_freetext(FPDF_PAGE page, FS_RECTF rect, const char* da, const std::string& contents) {
  FPDF_ANNOTATION a = FPDFPage_CreateAnnot(page, FPDF_ANNOT_FREETEXT);
  FPDFAnnot_SetRect(a, &rect);
  FPDFAnnot_SetStringValue(a, "DA", utf16_of(da).data());
  FPDFAnnot_SetStringValue(a, "Contents", utf16_of(contents).data());
  FPDFAnnot_SetFlags(a, FPDF_ANNOT_FLAG_PRINT);
  return a;
}

// ---- E1 ----
void e1(const std::string& out) {
  std::printf("E1 auto AP, Korean contents, /DA Helv\n");
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  FPDF_ANNOTATION a = make_freetext(page, {50, 750, 350, 650}, "0 0 1 rg /Helv 14 Tf", "한글 텍스트 상자 Hello");
  std::printf("  AP len before render: %lu\n", FPDFAnnot_GetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0));
  auto bm = render(page, kScale);
  auto c = count_in(bm, 50, 650, 350, 750, kScale, kPageH);
  std::printf("  rendered: nonwhite=%d blue=%d\n", c.nonwhite, c.blue);
  std::printf("  AP len after render: %lu\n", FPDFAnnot_GetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0));
  FPDFPage_CloseAnnot(a);
  auto bytes = save(doc, out + "/e1-auto-korean.pdf");
  dump_fonts(bytes, "e1 saved");
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
}

// ---- E2 / E3 / E4 ----
std::string hex_cids(const std::vector<unsigned> cids) {
  std::string s = "<";
  char buf[8];
  for (unsigned c : cids) {
    std::snprintf(buf, sizeof buf, "%04X", c);
    s += buf;
  }
  return s + ">";
}

void e2_e3_e4(const std::string& out, const std::vector<unsigned char>& ttf, const std::vector<unsigned>& gids) {
  std::printf("E2 SetAP body with page-resource CID font\n");
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  FPDF_FONT font = load_cid_font(doc, ttf);
  std::printf("  LoadCidType2Font: %s\n", font ? "ok" : "FAIL");
  FPDF_PAGEOBJECT tobj = FPDFPageObj_CreateTextObj(doc, font, 14);
  std::vector<uint32_t> codes(gids.begin(), gids.end());
  FPDFText_SetCharcodes(tobj, codes.data(), codes.size());
  FPDFPageObj_SetFillColor(tobj, 0, 0, 255, 255);
  FPDFPageObj_Transform(tobj, 1, 0, 0, 1, 60, 500);
  FPDFPage_InsertObject(page, tobj);
  FPDFPage_GenerateContent(page);
  auto bytes0 = save(doc, out + "/e2-step0-textobj.pdf");
  dump_fonts(bytes0, "e2 after text object");
  // 쪽 글꼴 이름 찾기
  std::smatch m;
  std::string fxname = "FXF1";
  if (std::regex_search(bytes0, m, std::regex(R"(/(FXF\d+)\s+\d+ 0 R)"))) fxname = m[1];
  std::printf("  using page font name /%s\n", fxname.c_str());

  FPDF_ANNOTATION a = make_freetext(page, {50, 750, 350, 650}, "0 0 1 rg /Helv 14 Tf", "memory AP");
  std::string body = "BT 0 0 1 rg /" + fxname + " 14 Tf 1 0 0 1 60 700 Tm " + hex_cids(gids) + " Tj ET";
  bool ok = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
  std::printf("  SetAP: %s\n", ok ? "ok" : "FAIL");
  auto bm1 = render(page, kScale);
  auto c1 = count_in(bm1, 50, 650, 350, 750, kScale, kPageH);
  auto cobj = count_in(bm1, 50, 480, 350, 520, kScale, kPageH);
  std::printf("  AP rect: nonwhite=%d blue=%d | text object: blue=%d\n", c1.nonwhite, c1.blue, cobj.blue);
  auto bytes1 = save(doc, out + "/e2-step1-ap.pdf");
  dump_fonts(bytes1, "e2 with AP");

  // E3: 없는 글꼴 이름
  std::printf("E3 SetAP with unknown font name\n");
  FPDF_ANNOTATION a3 = make_freetext(page, {50, 600, 350, 540}, "0 0 1 rg /Helv 14 Tf", "x");
  FPDFAnnot_SetAP(a3, FPDF_ANNOT_APPEARANCEMODE_NORMAL,
                  utf16_of("BT 0 0 1 rg /Nope 14 Tf 1 0 0 1 60 560 Tm (Hello unknown) Tj ET").data());
  auto bm3 = render(page, kScale);
  auto c3 = count_in(bm3, 50, 540, 350, 600, kScale, kPageH);
  std::printf("  rect: nonwhite=%d blue=%d\n", c3.nonwhite, c3.blue);
  FPDFPage_CloseAnnot(a3);

  // E2 계속: 텍스트 객체 제거 + GenerateContent → 글꼴 자원이 남는가
  std::printf("E2b remove text object, GenerateContent\n");
  FPDFPage_RemoveObject(page, tobj);
  FPDFPageObj_Destroy(tobj);
  FPDFPage_GenerateContent(page);
  auto bm2 = render(page, kScale);
  auto c2 = count_in(bm2, 50, 650, 350, 750, kScale, kPageH);
  std::printf("  AP rect after removal: nonwhite=%d blue=%d\n", c2.nonwhite, c2.blue);
  auto bytes2 = save(doc, out + "/e2-step2-removed.pdf");
  dump_fonts(bytes2, "e2 after removal");

  // E4: SetRect 뒤 내용
  std::printf("E4 SetRect after SetAP\n");
  FS_RECTF moved{150, 450, 450, 350};
  FPDFAnnot_SetRect(a, &moved);
  dump_fonts(save(doc, out + "/e4-after-setrect-only.pdf"), "e4 after SetRect only");
  auto bm4 = render(page, kScale);
  auto old_c = count_in(bm4, 50, 650, 350, 750, kScale, kPageH);
  auto new_c = count_in(bm4, 150, 350, 450, 450, kScale, kPageH);
  std::printf("  after SetRect: old rect blue=%d new rect blue=%d\n", old_c.blue, new_c.blue);
  std::string body2 = "BT 0 0 1 rg /" + fxname + " 14 Tf 1 0 0 1 160 400 Tm " + hex_cids(gids) + " Tj ET";
  FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body2).data());
  auto bm5 = render(page, kScale);
  auto new_c2 = count_in(bm5, 150, 350, 450, 450, kScale, kPageH);
  std::printf("  after SetRect+SetAP(new coords): new rect blue=%d\n", new_c2.blue);
  auto bytes4 = save(doc, out + "/e4-moved.pdf");
  dump_fonts(bytes4, "e4 saved");
  FPDFPage_CloseAnnot(a);
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
}

// ---- E5 ----
struct PathSink {
  std::string ops;
  double sx = 1, sy = 1, ox = 0, oy = 0;
  void emit(const char* fmt, double a, double b) {
    char buf[64];
    std::snprintf(buf, sizeof buf, fmt, ox + a * sx, oy + b * sy);
    ops += buf;
  }
};
void move_to(hb_draw_funcs_t*, void* d, hb_draw_state_t*, float x, float y, void*) {
  static_cast<PathSink*>(d)->emit("%.2f %.2f m\n", x, y);
}
void line_to(hb_draw_funcs_t*, void* d, hb_draw_state_t*, float x, float y, void*) {
  static_cast<PathSink*>(d)->emit("%.2f %.2f l\n", x, y);
}
void cubic_to(hb_draw_funcs_t*, void* d, hb_draw_state_t*, float x1, float y1, float x2, float y2, float x3,
              float y3, void*) {
  auto* s = static_cast<PathSink*>(d);
  char buf[160];
  std::snprintf(buf, sizeof buf, "%.2f %.2f %.2f %.2f %.2f %.2f c\n", s->ox + x1 * s->sx, s->oy + y1 * s->sy,
                s->ox + x2 * s->sx, s->oy + y2 * s->sy, s->ox + x3 * s->sx, s->oy + y3 * s->sy);
  s->ops += buf;
}
void close_path(hb_draw_funcs_t*, void* d, hb_draw_state_t*, void*) { static_cast<PathSink*>(d)->ops += "h\n"; }

std::string outline_body(const std::vector<unsigned char>& ttf, const std::string& text, double size, double x0,
                         double y0, unsigned* glyphs_out) {
  hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(ttf.data()), static_cast<unsigned>(ttf.size()),
                                   HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  hb_face_t* face = hb_face_create(blob, 0);
  hb_font_t* hbfont = hb_font_create(face);
  unsigned upem = hb_face_get_upem(face);
  hb_font_set_scale(hbfont, static_cast<int>(upem), static_cast<int>(upem));
  hb_buffer_t* buf = hb_buffer_create();
  hb_buffer_add_utf8(buf, text.c_str(), -1, 0, -1);
  hb_buffer_guess_segment_properties(buf);
  hb_shape(hbfont, buf, nullptr, 0);
  unsigned n = hb_buffer_get_length(buf);
  hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buf, nullptr);
  hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, nullptr);
  hb_draw_funcs_t* dfuncs = hb_draw_funcs_create();
  hb_draw_funcs_set_move_to_func(dfuncs, move_to, nullptr, nullptr);
  hb_draw_funcs_set_line_to_func(dfuncs, line_to, nullptr, nullptr);
  hb_draw_funcs_set_cubic_to_func(dfuncs, cubic_to, nullptr, nullptr);
  hb_draw_funcs_set_close_path_func(dfuncs, close_path, nullptr, nullptr);
  PathSink sink;
  sink.sx = sink.sy = size / upem;
  double pen = 0;
  for (unsigned i = 0; i < n; ++i) {
    sink.ox = x0 + (pen + pos[i].x_offset) * size / upem;
    sink.oy = y0 + pos[i].y_offset * size / upem;
    hb_font_draw_glyph(hbfont, infos[i].codepoint, dfuncs, &sink);
    pen += pos[i].x_advance;
  }
  if (glyphs_out) *glyphs_out = n;
  hb_draw_funcs_destroy(dfuncs);
  hb_buffer_destroy(buf);
  hb_font_destroy(hbfont);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
  return sink.ops + "f\n";
}

// E7: 완성형 상자 — 채움(/C 노랑)·테두리 1pt·한글 외곽선 글, /CA 0.5 → 다른 엔진 비교용 저장본
void e7(const std::string& out, const std::vector<unsigned char>& ttf) {
  std::printf("E7 full box for cross-engine comparison\n");
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  // 바탕 글(검정) — 반투명 상자가 덮는 모양을 본다
  FPDF_FONT helv = FPDFText_LoadStandardFont(doc, "Helvetica");
  FPDF_PAGEOBJECT t = FPDFPageObj_CreateTextObj(doc, helv, 20);
  FPDFText_SetText(t, utf16_of("Background text under the box").data());
  FPDFPageObj_Transform(t, 1, 0, 0, 1, 60, 690);
  FPDFPage_InsertObject(page, t);
  FPDFPage_GenerateContent(page);
  auto make = [&](FS_RECTF r, const char* contents, unsigned char alpha, bool fill, double border) {
    FPDF_ANNOTATION a = make_freetext(page, r, "0 0 1 rg /Helv 14 Tf", contents);
    if (fill) FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 255, 255, 0, alpha);
    if (border > 0) FPDFAnnot_SetBorder(a, 0, 0, static_cast<float>(border));
    std::string body = "/GS gs\n";
    if (fill) {
      char buf[128];
      std::snprintf(buf, sizeof buf, "1 1 0 rg %g %g %g %g re f\n", r.left, r.bottom, r.right - r.left, r.top - r.bottom);
      body += buf;
    }
    if (border > 0) {
      char buf[160];
      std::snprintf(buf, sizeof buf, "0 0 1 RG %g w %g %g %g %g re S\n", border, r.left + border / 2,
                    r.bottom + border / 2, r.right - r.left - border, r.top - r.bottom - border);
      body += buf;
    }
    body += "0 0 1 rg\n" + outline_body(ttf, contents, 14, r.left + 4, r.top - 4 - 14 * 0.88, nullptr);
    bool ok = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
    std::printf("  box '%s' SetAP %s body=%zu\n", contents, ok ? "ok" : "FAIL", body.size());
    FPDFPage_CloseAnnot(a);
  };
  make({50, 750, 350, 650}, "반투명 상자 50% Hello", 128, true, 1);
  make({50, 600, 350, 500}, "불투명 테두리 2pt", 255, true, 2);
  make({50, 450, 350, 400}, "타자기: 채움·테두리 없음", 255, false, 0);
  auto bytes = save(doc, out + "/e7-full-boxes.pdf");
  std::printf("  saved %zu bytes\n", bytes.size());
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
}

void e5(const std::string& out, const std::vector<unsigned char>& ttf, const std::string& text) {
  std::printf("E5 outline-path AP vs text object\n");
  hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(ttf.data()), static_cast<unsigned>(ttf.size()),
                                   HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  hb_face_t* face = hb_face_create(blob, 0);
  hb_font_t* hbfont = hb_font_create(face);
  unsigned upem = hb_face_get_upem(face);
  hb_font_set_scale(hbfont, static_cast<int>(upem), static_cast<int>(upem));
  hb_buffer_t* buf = hb_buffer_create();
  hb_buffer_add_utf8(buf, text.c_str(), -1, 0, -1);
  hb_buffer_guess_segment_properties(buf);
  hb_shape(hbfont, buf, nullptr, 0);
  unsigned n = hb_buffer_get_length(buf);
  hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buf, nullptr);
  hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, nullptr);
  std::vector<unsigned> gids;
  for (unsigned i = 0; i < n; ++i) gids.push_back(infos[i].codepoint);

  const double size = 14, x0 = 60, y0 = 700;
  hb_draw_funcs_t* dfuncs = hb_draw_funcs_create();
  hb_draw_funcs_set_move_to_func(dfuncs, move_to, nullptr, nullptr);
  hb_draw_funcs_set_line_to_func(dfuncs, line_to, nullptr, nullptr);
  hb_draw_funcs_set_cubic_to_func(dfuncs, cubic_to, nullptr, nullptr);
  hb_draw_funcs_set_close_path_func(dfuncs, close_path, nullptr, nullptr);
  PathSink sink;
  sink.sx = sink.sy = size / upem;
  double pen = 0;
  for (unsigned i = 0; i < n; ++i) {
    sink.ox = x0 + (pen + pos[i].x_offset) * size / upem;
    sink.oy = y0 + pos[i].y_offset * size / upem;
    hb_font_draw_glyph(hbfont, infos[i].codepoint, dfuncs, &sink);
    pen += pos[i].x_advance;
  }
  std::string body = "0 0 1 rg\n" + sink.ops + "f\n";
  std::printf("  glyphs=%u path ops bytes=%zu\n", n, body.size());
  std::ofstream(out + "/e5-ap-body.txt", std::ios::binary) << body;

  // 문서 A: 텍스트 객체(같은 글꼴·자리)
  FPDF_DOCUMENT docA = FPDF_CreateNewDocument();
  FPDF_PAGE pageA = FPDFPage_New(docA, 0, 612, 792);
  FPDF_FONT font = load_cid_font(docA, ttf);
  FPDF_PAGEOBJECT tobj = FPDFPageObj_CreateTextObj(docA, font, static_cast<float>(size));
  std::vector<uint32_t> codes(gids.begin(), gids.end());
  FPDFText_SetCharcodes(tobj, codes.data(), codes.size());
  FPDFPageObj_SetFillColor(tobj, 0, 0, 255, 255);
  FPDFPageObj_Transform(tobj, 1, 0, 0, 1, x0, y0);
  FPDFPage_InsertObject(pageA, tobj);
  FPDFPage_GenerateContent(pageA);
  auto bmA = render(pageA, kScale);
  auto bmA4 = render(pageA, 4);
  // 문서 B: 외곽선 AP 의 FreeText
  FPDF_DOCUMENT docB = FPDF_CreateNewDocument();
  FPDF_PAGE pageB = FPDFPage_New(docB, 0, 612, 792);
  FPDF_ANNOTATION a = make_freetext(pageB, {50, 750, 400, 650}, "0 0 1 rg /Helv 14 Tf", text);
  bool ok = FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of(body).data());
  std::printf("  SetAP(outline): %s\n", ok ? "ok" : "FAIL");
  auto bmB = render(pageB, kScale);
  auto bmB4 = render(pageB, 4);
  auto cA = count_in(bmA, 50, 650, 400, 750, kScale, kPageH);
  auto cB = count_in(bmB, 50, 650, 400, 750, kScale, kPageH);
  std::printf("  text object blue=%d | outline AP blue=%d | differing px (scale2, tol48)=%d (scale4)=%d\n", cA.blue,
              cB.blue, diff_pixels(bmA, bmB), diff_pixels(bmA4, bmB4));
  auto bytesB = save(docB, out + "/e5-outline-ap.pdf");
  auto bytesA = save(docA, out + "/e5-textobj.pdf");
  std::printf("  saved sizes: textobj(doc with embedded subset)=%zu outline-ap=%zu\n", bytesA.size(), bytesB.size());
  FPDFPage_CloseAnnot(a);
  FPDF_ClosePage(pageA);
  FPDF_CloseDocument(docA);
  FPDF_ClosePage(pageB);
  FPDF_CloseDocument(docB);
  hb_draw_funcs_destroy(dfuncs);
  hb_buffer_destroy(buf);
  hb_font_destroy(hbfont);
  hb_face_destroy(face);
  hb_blob_destroy(blob);
}

// ---- E6: 불투명도 — 사용자 AP 에 /CA 가 먹는가, PDFium 생성 스트림의 /Resources 가 SetAP 뒤에도 남는가 ----
unsigned char sample_r(const Bitmap& b, double x, double y, double scale, double page_h) {
  int px = static_cast<int>(x * scale), py = static_cast<int>((page_h - y) * scale);
  return b.px[(static_cast<size_t>(py) * b.w + px) * 4 + 2];
}
void e6(const std::string& out) {
  std::printf("E6 opacity\n");
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  // a: /CA 0.5 + 사용자 AP(불투명 파랑 채움)
  FPDF_ANNOTATION a = make_freetext(page, {50, 750, 350, 650}, "0 0 1 rg /Helv 14 Tf", "alpha custom");
  FPDFAnnot_SetColor(a, FPDFANNOT_COLORTYPE_Color, 255, 255, 0, 128);  // /C + /CA 0.5
  FPDFAnnot_SetAP(a, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of("0 0 1 rg 50 650 300 100 re f").data());
  // b: PDFium 이 먼저 AP 를 만들게(렌더) 한 뒤 SetAP 로 본문 교체(/GS gs 참조)
  FPDF_ANNOTATION b = make_freetext(page, {50, 600, 350, 500}, "0 0 1 rg /Helv 14 Tf", "alpha regenerated");
  FPDFAnnot_SetColor(b, FPDFANNOT_COLORTYPE_Color, 255, 255, 0, 128);
  auto bm0 = render(page, kScale);  // b 의 AP 생성
  std::printf("  b AP len after render: %lu\n", FPDFAnnot_GetAP(b, FPDF_ANNOT_APPEARANCEMODE_NORMAL, nullptr, 0));
  FPDFAnnot_SetAP(b, FPDF_ANNOT_APPEARANCEMODE_NORMAL, utf16_of("/GS gs 0 0 1 rg 50 500 300 100 re f").data());
  // c: 비교용 — PDFium 생성 AP 그대로(/C 노랑 /CA 0.5)
  FPDF_ANNOTATION c = make_freetext(page, {50, 450, 350, 350}, "0 0 1 rg /Helv 14 Tf", "pdfium generated");
  FPDFAnnot_SetColor(c, FPDFANNOT_COLORTYPE_Color, 255, 255, 0, 128);
  auto bm = render(page, kScale);
  std::printf("  a custom AP center R=%u (opaque blue → 0, blended 50%% → ~127)\n", sample_r(bm, 200, 700, kScale, kPageH));
  std::printf("  b regenerated+SetAP center R=%u\n", sample_r(bm, 200, 550, kScale, kPageH));
  std::printf("  c pdfium generated fill center: B=%u (yellow 50%% over white → B≈127)\n",
              bm.px[((static_cast<size_t>((kPageH - 400) * kScale)) * bm.w + static_cast<size_t>(200 * kScale)) * 4]);
  auto bytes = save(doc, out + "/e6-opacity.pdf");
  dump_fonts(bytes, "e6 saved");
  FPDFPage_CloseAnnot(a);
  FPDFPage_CloseAnnot(b);
  FPDFPage_CloseAnnot(c);
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <out-dir>\n", argv[0]);
    return 2;
  }
  std::string out = argv[1];
  FPDF_LIBRARY_CONFIG cfg{};
  cfg.version = 2;
  FPDF_InitLibraryWithConfig(&cfg);
  auto ttf = read_file(std::string(ONPDF_TESTDATA_DIR) + "/fonts/NotoSansKR-subset.ttf");
  std::printf("font bytes=%zu\n", ttf.size());
  const std::string text = "한글 텍스트 상자 Hello";
  // HarfBuzz 로 gid 열을 구한다(E2 용)
  std::vector<unsigned> gids;
  {
    hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(ttf.data()), static_cast<unsigned>(ttf.size()),
                                     HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    hb_face_t* face = hb_face_create(blob, 0);
    hb_font_t* f = hb_font_create(face);
    hb_buffer_t* b = hb_buffer_create();
    hb_buffer_add_utf8(b, text.c_str(), -1, 0, -1);
    hb_buffer_guess_segment_properties(b);
    hb_shape(f, b, nullptr, 0);
    unsigned n = hb_buffer_get_length(b);
    auto* infos = hb_buffer_get_glyph_infos(b, nullptr);
    for (unsigned i = 0; i < n; ++i) gids.push_back(infos[i].codepoint);
    hb_buffer_destroy(b);
    hb_font_destroy(f);
    hb_face_destroy(face);
    hb_blob_destroy(blob);
  }
  e1(out);
  e2_e3_e4(out, ttf, gids);
  e5(out, ttf, text);
  e6(out);
  e7(out, ttf);
  FPDF_DestroyLibrary();
  return 0;
}

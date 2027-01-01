// Spike (#479): 어두운 종이 — 두 방식 비교 측정. 제품 코드 아님(gtest 아님, ctest 미등록).
//  A: PDFium FPDF_RenderPageBitmapWithColorScheme_Start (강제 색 — 경로 채움·획·글 채움·획 4색)
//  B: 보통 렌더 → 색상 유지 밝기 반전 → [배경, 글] 회색 사이로 선형 → 그림 객체 사각형(쪽 직속 +
//     Form 안 + 그림이 든 주석 AP 의 /Rect) 안은 원래 픽셀. 반전: B1 = HSL 명도
//     c' = c + 255 − (max+min), B2 = 휘도 c' = c + 255 − 2Y (Y = Rec.601, 세 채널에 같이) — 채택 B2
// 명령:
//   fixture <out.pdf>                          측정용 PDF (글·외곽선 글·흰 사각형·색 막대·어두운 머리·그림)
//   compare <in.pdf> <page> <out-dir> [scale]  normal·A·B PNG + 지표 ①②③⑤ (fixture 쪽은 ①② 도)
//   time <in.pdf> [page] [scale]               ⑥ 타일(512px) 렌더·A·B 변환·사각형 수집 시간
//
// 결과(2027-01-01, chromium/8244, macOS arm64, release) — 02-design.md 에 옮김:
//  ① 글 대비(바탕 30,30,28): 검은 글 A 13.99 · B1 13.99 · B2 13.99 / **외곽선 글(검은 채움 경로) A 1.00**
//     (경로 채움 = 바탕색이라 사라짐) · B 13.99 / 진한 파랑 머리의 흰 글 B1 6.12 · B2 9.71 /
//     파란 글(20,60,200) **B1 3.44** · B2 7.90 — HSL 명도는 파랑을 밝히지 못한다 → 휘도(B2)
//  ② 색 막대: A 는 다섯 막대가 모두 바탕색(30,30,28). B1·B2 는 색상 유지(빨강 0→1·2°, 초록 130→128°,
//     파랑 227→226·220°), 노랑은 B2 에서 갈색(48→38°, 밝은 노랑이 어두워져야 밝은 글이 읽힌다)
//  ③ 그림 사각형 안 불변: A·B 모두 100% (그림 도장 AP 포함). scanned.pdf 는 쪽 전체가 그림이라 B 는
//     **쪽이 흰 채로 남는다** → 설계: 쪽의 90% 이상을 덮는 그림은 보존하지 않는다
//  ④ 형광펜(B2) 은 올리브색 띠 위 밝은 글로 읽힌다. 폼 위젯은 스파이크에 폼 환경이 없어 못 봤다 —
//     B 는 FFLDraw 뒤 픽셀에 걸므로 위젯도 같이 바뀐다(A 는 FFLDraw 에 적용되지 않는다)
//  ⑤ 512 타일 vs 전체: normal·A·B 모두 차이 0 px (7개 파일)
//  ⑥ 타일당(512², 배율 2): B 변환 0.22~0.34ms(보통 렌더 0.14~6.6ms 의 위), 그림 사각형 수집은 쪽당
//     한 번 0.00~0.26ms, 도면(객체 205,000) 5.8ms — 쪽 핸들과 함께 캐시해야 한다
#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_progressive.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include "onpdf/core/bitmap.h"
#include "onpdf/core/image/png_io.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

struct Rgb {
  int r = 0, g = 0, b = 0;
};
constexpr Rgb kBg{30, 30, 28};     // kShellSurfaceDark
constexpr Rgb kFg{236, 235, 230};  // kShellTextDark

std::uint32_t argb(Rgb c) {
  return 0xFF000000u | (static_cast<std::uint32_t>(c.r) << 16) |
         (static_cast<std::uint32_t>(c.g) << 8) | static_cast<std::uint32_t>(c.b);
}

struct Writer : FPDF_FILEWRITE {
  std::ofstream out;
};
int write_block(FPDF_FILEWRITE* w, const void* data, unsigned long size) {
  static_cast<Writer*>(w)->out.write(static_cast<const char*>(data), static_cast<long>(size));
  return 1;
}

// ---------------------------------------------------------------- 비트맵
struct Bmp {
  FPDF_BITMAP h = nullptr;
  int w = 0, hgt = 0;
  Bmp(int width, int height) : w(width), hgt(height) {
    h = FPDFBitmap_Create(width, height, 0);
    FPDFBitmap_FillRect(h, 0, 0, width, height, 0xFFFFFFFF);
  }
  ~Bmp() { FPDFBitmap_Destroy(h); }
  Bmp(const Bmp&) = delete;
  Bmp& operator=(const Bmp&) = delete;
  std::uint8_t* data() const { return static_cast<std::uint8_t*>(FPDFBitmap_GetBuffer(h)); }
  int stride() const { return FPDFBitmap_GetStride(h); }
  std::uint8_t* px(int x, int y) const { return data() + y * stride() + x * 4; }
};

void save_png(const Bmp& b, const fs::path& p) {
  onpdf::Bitmap out;
  out.width = b.w;
  out.height = b.hgt;
  out.stride = b.w * 4;
  out.pixels.resize(static_cast<std::size_t>(out.stride) * static_cast<std::size_t>(b.hgt));
  for (int y = 0; y < b.hgt; ++y) {
    std::memcpy(out.pixels.data() + static_cast<std::size_t>(y) * out.stride, b.px(0, y),
                static_cast<std::size_t>(out.stride));
    for (int x = 0; x < b.w; ++x) out.pixels[static_cast<std::size_t>(y * out.stride + x * 4 + 3)] = 255;
  }
  (void)onpdf::image::write_png(out, p);
}

// ---------------------------------------------------------------- 방식 A
FPDF_BOOL never_pause(IFSDK_PAUSE*) { return 0; }

// full_w/h = 쪽 전체 px, (tx, ty) = 비트맵 왼쪽 위의 쪽 px 자리 (타일이면 음수 start)
bool render_a(const Bmp& b, FPDF_PAGE page, int tx, int ty, int full_w, int full_h,
              bool with_annots) {
  FPDF_COLORSCHEME cs{argb(kBg), argb(kFg), argb(kFg), argb(kFg)};
  IFSDK_PAUSE pause{1, &never_pause, nullptr};
  const int flags = with_annots ? FPDF_ANNOT : 0;
  // 바탕도 어둡게: 색 구성표는 바탕을 칠하지 않는다
  FPDFBitmap_FillRect(b.h, 0, 0, b.w, b.hgt, argb(kBg));
  int st = FPDF_RenderPageBitmapWithColorScheme_Start(b.h, page, -tx, -ty, full_w, full_h, 0,
                                                       flags, &cs, &pause);
  while (st == FPDF_RENDER_TOBECONTINUED) st = FPDF_RenderPage_Continue(page, &pause);
  FPDF_RenderPage_Close(page);
  return st == FPDF_RENDER_DONE;
}

// ---------------------------------------------------------------- 보통 렌더 (render_region 과 같게)
void render_normal(const Bmp& b, FPDF_PAGE page, int tx, int ty, double scale, bool with_annots) {
  FS_MATRIX m{static_cast<float>(scale), 0, 0, static_cast<float>(scale),
              static_cast<float>(-tx), static_cast<float>(-ty)};
  FS_RECTF clip{0, 0, static_cast<float>(b.w), static_cast<float>(b.hgt)};
  FPDF_RenderPageBitmapWithMatrix(b.h, page, &m, &clip, with_annots ? FPDF_ANNOT : 0);
}

// ---------------------------------------------------------------- 그림 사각형 (쪽 px, 회전 0)
struct RectPx {
  int x0, y0, x1, y1;  // 반열림 [x0, x1)
};
struct M6 {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};
M6 mul(const M6& m, const M6& n) {  // m 다음 n
  return {m.a * n.a + m.b * n.c,       m.a * n.b + m.b * n.d,       m.c * n.a + m.d * n.c,
          m.c * n.b + m.d * n.d,       m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}

struct Collector {
  FPDF_PAGE page;
  double scale;
  double page_h;  // 사용자 단위 (회전 0, MediaBox 원점 0 가정 — 스파이크)
  std::vector<RectPx> out;
  long visited = 0;

  void add_user_box(double l, double btm, double r, double t, const M6& to_page) {
    const double xs[4] = {l, r, l, r}, ys[4] = {btm, btm, t, t};
    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    for (int i = 0; i < 4; ++i) {
      const double x = to_page.a * xs[i] + to_page.c * ys[i] + to_page.e;
      const double y = to_page.b * xs[i] + to_page.d * ys[i] + to_page.f;
      x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
    }
    // 바깥으로 반올림 — 그림 가장자리 보간 픽셀까지 보존
    out.push_back({static_cast<int>(std::floor(x0 * scale)),
                   static_cast<int>(std::floor((page_h - y1) * scale)),
                   static_cast<int>(std::ceil(x1 * scale)),
                   static_cast<int>(std::ceil((page_h - y0) * scale))});
  }

  // 객체 목록을 훑는다. to_page = 이 목록의 좌표 → 쪽 사용자 좌표
  bool contains_image(FPDF_PAGEOBJECT o, int depth) {
    const int t = FPDFPageObj_GetType(o);
    if (t == FPDF_PAGEOBJ_IMAGE) return true;
    if (t != FPDF_PAGEOBJ_FORM || depth > 8) return false;
    const int n = FPDFFormObj_CountObjects(o);
    for (int i = 0; i < n; ++i)
      if (contains_image(FPDFFormObj_GetObject(o, static_cast<unsigned long>(i)), depth + 1))
        return true;
    return false;
  }

  void walk(FPDF_PAGEOBJECT o, const M6& to_page, int depth) {
    ++visited;
    const int t = FPDFPageObj_GetType(o);
    if (t == FPDF_PAGEOBJ_IMAGE) {
      float l, b, r, tp;
      if (FPDFPageObj_GetBounds(o, &l, &b, &r, &tp)) add_user_box(l, b, r, tp, to_page);
      return;
    }
    if (t != FPDF_PAGEOBJ_FORM || depth > 8) return;
    // Form 안 객체의 GetBounds 는 Form 공간 — Form 행렬을 곱해 바깥으로
    FS_MATRIX fm;
    M6 inner = to_page;
    if (FPDFPageObj_GetMatrix(o, &fm)) inner = mul(M6{fm.a, fm.b, fm.c, fm.d, fm.e, fm.f}, to_page);
    const int n = FPDFFormObj_CountObjects(o);
    for (int i = 0; i < n; ++i)
      walk(FPDFFormObj_GetObject(o, static_cast<unsigned long>(i)), inner, depth + 1);
  }

  void run(bool with_annots) {
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) walk(FPDFPage_GetObject(page, i), M6{}, 0);
    if (!with_annots) return;
    const int na = FPDFPage_GetAnnotCount(page);
    for (int i = 0; i < na; ++i) {
      FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, i);
      if (!a) continue;
      const int no = FPDFAnnot_GetObjectCount(a);
      bool img = false;
      for (int k = 0; k < no && !img; ++k) img = contains_image(FPDFAnnot_GetObject(a, k), 0);
      FS_RECTF r;
      if (img && FPDFAnnot_GetRect(a, &r)) add_user_box(r.left, r.bottom, r.right, r.top, M6{});
      FPDFPage_CloseAnnot(a);
    }
  }
};

// ---------------------------------------------------------------- 방식 B
struct Darken {
  bool luma = false;
  std::array<std::uint8_t, 256> lut_r{}, lut_g{}, lut_b{};
  Darken() {
    for (int v = 0; v < 256; ++v) {
      lut_r[v] = static_cast<std::uint8_t>(kBg.r + (kFg.r - kBg.r) * v / 255);
      lut_g[v] = static_cast<std::uint8_t>(kBg.g + (kFg.g - kBg.g) * v / 255);
      lut_b[v] = static_cast<std::uint8_t>(kBg.b + (kFg.b - kBg.b) * v / 255);
    }
  }
  // (tx, ty) = 비트맵 왼쪽 위의 쪽 px 자리, keep = 쪽 px 사각형
  void apply(const Bmp& b, int tx, int ty, const std::vector<RectPx>& keep) const {
    std::vector<std::pair<int, int>> spans;
    for (int y = 0; y < b.hgt; ++y) {
      const int py = y + ty;
      spans.clear();
      for (const auto& r : keep)
        if (py >= r.y0 && py < r.y1) {
          const int s = std::max(0, r.x0 - tx), e = std::min(b.w, r.x1 - tx);
          if (s < e) spans.emplace_back(s, e);
        }
      std::sort(spans.begin(), spans.end());
      std::uint8_t* p = b.px(0, y);
      std::size_t si = 0;
      for (int x = 0; x < b.w; ++x, p += 4) {
        while (si < spans.size() && spans[si].second <= x) ++si;
        if (si < spans.size() && x >= spans[si].first) {
          x = spans[si].second - 1;
          p = b.px(x, y);
          continue;
        }
        const int bl = p[0], g = p[1], r = p[2];
        int k;
        if (luma) {  // B2: 휘도(Rec.601, 정수) 를 뒤집는 만큼 세 채널을 같이 옮긴다
          const int y = (77 * r + 150 * g + 29 * bl + 128) >> 8;
          k = 255 - 2 * y;
        } else {  // B1: HSL 명도
          k = 255 - (std::max({r, g, bl}) + std::min({r, g, bl}));
        }
        p[0] = lut_b[static_cast<std::size_t>(std::clamp(bl + k, 0, 255))];
        p[1] = lut_g[static_cast<std::size_t>(std::clamp(g + k, 0, 255))];
        p[2] = lut_r[static_cast<std::size_t>(std::clamp(r + k, 0, 255))];
      }
    }
  }
};

// ---------------------------------------------------------------- 지표
double lin(int c) {
  const double v = c / 255.0;
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}
double lum(Rgb c) { return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b); }
double contrast(Rgb a, Rgb b) {
  double x = lum(a), y = lum(b);
  if (x < y) std::swap(x, y);
  return (x + 0.05) / (y + 0.05);
}
double hue(Rgb c) {
  const double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
  const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
  if (d < 1e-6) return -1;
  double h = mx == r ? std::fmod((g - b) / d, 6.0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
  h *= 60;
  return h < 0 ? h + 360 : h;
}
Rgb at(const Bmp& b, int x, int y) {
  const auto* p = b.px(x, y);
  return {p[2], p[1], p[0]};
}
Rgb mean(const Bmp& b, int x0, int y0, int x1, int y1) {
  long r = 0, g = 0, bl = 0, n = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) {
      const Rgb c = at(b, x, y);
      r += c.r, g += c.g, bl += c.b, ++n;
    }
  return n ? Rgb{static_cast<int>(r / n), static_cast<int>(g / n), static_cast<int>(bl / n)} : Rgb{};
}
// 사각형 안에서 바탕(bg_sample)과 가장 먼 픽셀 = "잉크"
Rgb ink(const Bmp& b, int x0, int y0, int x1, int y1, Rgb bg) {
  Rgb best = bg;
  int bd = -1;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) {
      const Rgb c = at(b, x, y);
      const int d = std::abs(c.r - bg.r) + std::abs(c.g - bg.g) + std::abs(c.b - bg.b);
      if (d > bd) bd = d, best = c;
    }
  return best;
}
long diff_px(const Bmp& a, const Bmp& b, int ox, int oy) {  // b 를 a 의 (ox, oy) 에 대어
  long n = 0;
  for (int y = 0; y < b.hgt; ++y)
    for (int x = 0; x < b.w; ++x) {
      if (x + ox >= a.w || y + oy >= a.hgt) continue;
      const auto* p = a.px(x + ox, y + oy);
      const auto* q = b.px(x, y);
      if (std::abs(p[0] - q[0]) > 2 || std::abs(p[1] - q[1]) > 2 || std::abs(p[2] - q[2]) > 2) ++n;
    }
  return n;
}

// ---------------------------------------------------------------- fixture
// 쪽 612×792. 사용자 좌표(좌하단). 지표가 쓰는 자리를 상수로.
struct Box {
  double l, b, r, t;
};
constexpr Box kText{40, 700, 400, 740};       // 검은 Helvetica
constexpr Box kOutline{40, 630, 400, 680};    // 외곽선 글(검은 채움 경로)
constexpr Box kWhiteRect{40, 420, 572, 600};  // 흰 채움 사각형(배경) 위 검은 글
constexpr Box kTextOnWhite{60, 540, 400, 580};
constexpr Box kHeader{40, 360, 572, 400};  // 진한 파랑 머리 + 흰 글
constexpr Box kBars[5] = {{40, 240, 130, 340},
                          {150, 240, 240, 340},
                          {260, 240, 350, 340},
                          {370, 240, 460, 340},
                          {480, 240, 570, 340}};
constexpr Rgb kBarColors[5] = {{220, 40, 40}, {40, 160, 60}, {40, 80, 220}, {240, 200, 40}, {230, 230, 230}};
constexpr Box kImage{40, 40, 240, 200};
constexpr Box kColorText{300, 150, 572, 200};  // 파란 글

FPDF_PAGEOBJECT rect(double l, double b, double r, double t, Rgb c) {
  FPDF_PAGEOBJECT o = FPDFPageObj_CreateNewRect(static_cast<float>(l), static_cast<float>(b),
                                                static_cast<float>(r - l), static_cast<float>(t - b));
  FPDFPageObj_SetFillColor(o, static_cast<unsigned>(c.r), static_cast<unsigned>(c.g),
                           static_cast<unsigned>(c.b), 255);
  FPDFPath_SetDrawMode(o, FPDF_FILLMODE_WINDING, 0);
  return o;
}
void text(FPDF_DOCUMENT doc, FPDF_PAGE page, const char* s, double x, double y, float size,
          Rgb c) {
  FPDF_PAGEOBJECT o = FPDFPageObj_NewTextObj(doc, "Helvetica", size);
  std::vector<unsigned short> w;
  for (const char* p = s; *p; ++p) w.push_back(static_cast<unsigned char>(*p));
  w.push_back(0);
  FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.data()));
  FPDFPageObj_SetFillColor(o, static_cast<unsigned>(c.r), static_cast<unsigned>(c.g),
                           static_cast<unsigned>(c.b), 255);
  FPDFPageObj_Transform(o, 1, 0, 0, 1, x, y);
  FPDFPage_InsertObject(page, o);
}

int make_fixture(const char* out) {
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  text(doc, page, "Plain black text 0123", kText.l, kText.b + 8, 28, {0, 0, 0});
  // 외곽선 글 흉내: 글자 획 모양의 검은 채움 경로(막대 여럿)
  for (int i = 0; i < 12; ++i) {
    const double x = kOutline.l + i * 30;
    FPDFPage_InsertObject(page, rect(x, kOutline.b, x + 6, kOutline.t, {0, 0, 0}));
    FPDFPage_InsertObject(page, rect(x, kOutline.t - 6, x + 20, kOutline.t, {0, 0, 0}));
  }
  FPDFPage_InsertObject(page, rect(kWhiteRect.l, kWhiteRect.b, kWhiteRect.r, kWhiteRect.t, {255, 255, 255}));
  text(doc, page, "Text on a white box", kTextOnWhite.l, kTextOnWhite.b + 8, 24, {0, 0, 0});
  FPDFPage_InsertObject(page, rect(kHeader.l, kHeader.b, kHeader.r, kHeader.t, {20, 40, 120}));
  text(doc, page, "White header text", kHeader.l + 20, kHeader.b + 12, 20, {255, 255, 255});
  for (int i = 0; i < 5; ++i)
    FPDFPage_InsertObject(page, rect(kBars[i].l, kBars[i].b, kBars[i].r, kBars[i].t, kBarColors[i]));
  text(doc, page, "Blue link-ish text", kColorText.l, kColorText.b + 10, 22, {20, 60, 200});
  // 그림: 색 그라데이션 200×160
  {
    const int w = 200, h = 160;
    FPDF_BITMAP bm = FPDFBitmap_Create(w, h, 0);
    auto* d = static_cast<std::uint8_t*>(FPDFBitmap_GetBuffer(bm));
    const int st = FPDFBitmap_GetStride(bm);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        std::uint8_t* p = d + y * st + x * 4;
        p[0] = static_cast<std::uint8_t>(y * 255 / h);        // B
        p[1] = static_cast<std::uint8_t>(255 - x * 255 / w);  // G
        p[2] = static_cast<std::uint8_t>(x * 255 / w);        // R
        p[3] = 255;
        if ((x / 20 + y / 20) % 2 == 0) p[0] = p[1] = p[2] = 255;  // 흰 칸(사진의 흰 부분)
      }
    FPDF_PAGEOBJECT img = FPDFPageObj_NewImageObj(doc);
    FPDFImageObj_SetBitmap(nullptr, 0, img, bm);
    FPDFImageObj_SetMatrix(img, kImage.r - kImage.l, 0, 0, kImage.t - kImage.b, kImage.l, kImage.b);
    FPDFPage_InsertObject(page, img);
    FPDFBitmap_Destroy(bm);
  }
  FPDFPage_GenerateContent(page);
  Writer w;
  w.version = 1;
  w.WriteBlock = &write_block;
  w.out.open(out, std::ios::binary);
  const bool ok = FPDF_SaveAsCopy(doc, &w, 0);
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
  std::printf("fixture %s %s\n", out, ok ? "ok" : "FAIL");
  return ok ? 0 : 1;
}

// 사용자 상자 → 쪽 px (회전 0)
void to_px(const Box& b, double scale, double page_h, int& x0, int& y0, int& x1, int& y1,
           int inset = 0) {
  x0 = static_cast<int>(b.l * scale) + inset;
  x1 = static_cast<int>(b.r * scale) - inset;
  y0 = static_cast<int>((page_h - b.t) * scale) + inset;
  y1 = static_cast<int>((page_h - b.b) * scale) - inset;
}

int compare(const char* in, int page_index, const fs::path& dir, double scale) {
  fs::create_directories(dir);
  FPDF_DOCUMENT doc = FPDF_LoadDocument(in, nullptr);
  if (!doc) return std::printf("open failed\n"), 1;
  FPDF_PAGE page = FPDF_LoadPage(doc, page_index);
  const double pw = FPDF_GetPageWidthF(page), ph = FPDF_GetPageHeightF(page);
  const int W = static_cast<int>(std::ceil(pw * scale)), H = static_cast<int>(std::ceil(ph * scale));
  const std::string stem = fs::path(in).stem().string() + "-p" + std::to_string(page_index);

  Bmp normal(W, H), a(W, H), bb(W, H), b2(W, H);
  render_normal(normal, page, 0, 0, scale, true);
  const bool a_ok = render_a(a, page, 0, 0, W, H, true);
  render_normal(bb, page, 0, 0, scale, true);
  Collector col{page, scale, ph, {}, 0};
  col.run(true);
  Darken dk, dk2;
  dk2.luma = true;
  dk.apply(bb, 0, 0, col.out);
  render_normal(b2, page, 0, 0, scale, true);
  dk2.apply(b2, 0, 0, col.out);
  save_png(b2, dir / (stem + "-B2.png"));
  save_png(normal, dir / (stem + "-normal.png"));
  save_png(a, dir / (stem + "-A.png"));
  save_png(bb, dir / (stem + "-B.png"));
  std::printf("%s: %dx%d A=%s image-rects=%zu\n", stem.c_str(), W, H, a_ok ? "ok" : "FAIL",
              col.out.size());

  // ③ 그림 사각형 안 불변 (B) / 변화 (A)
  long tot = 0, same_b = 0, same_a = 0;
  for (const auto& r : col.out)
    for (int y = std::max(0, r.y0); y < std::min(H, r.y1); ++y)
      for (int x = std::max(0, r.x0); x < std::min(W, r.x1); ++x) {
        ++tot;
        const auto* p = normal.px(x, y);
        if (!std::memcmp(p, bb.px(x, y), 3)) ++same_b;
        if (!std::memcmp(p, a.px(x, y), 3)) ++same_a;
      }
  if (tot)
    std::printf("  (3) image px unchanged: A %.1f%%  B %.1f%%  (of %ld)\n", 100.0 * same_a / tot,
                100.0 * same_b / tot, tot);

  // ⑤ 이음새: 512 타일로 그려 전체와 비교
  long seam_a = 0, seam_b = 0, seam_n = 0;
  for (int ty = 0; ty < H; ty += 512)
    for (int tx = 0; tx < W; tx += 512) {
      const int tw = std::min(512, W - tx), th = std::min(512, H - ty);
      Bmp ta(tw, th), tb(tw, th), tn(tw, th);
      render_a(ta, page, tx, ty, W, H, true);
      render_normal(tn, page, tx, ty, scale, true);
      render_normal(tb, page, tx, ty, scale, true);
      dk.apply(tb, tx, ty, col.out);
      seam_a += diff_px(a, ta, tx, ty);
      seam_b += diff_px(bb, tb, tx, ty);
      seam_n += diff_px(normal, tn, tx, ty);
    }
  std::printf("  (5) tile vs full differing px (>2): normal %ld  A %ld  B %ld  of %d\n", seam_n,
              seam_a, seam_b, W * H);

  if (stem.rfind("dark-paper-fixture", 0) == 0) {
    int x0, y0, x1, y1;
    auto report = [&](const char* name, const Box& box, const Box* bg_box) {
      to_px(box, scale, ph, x0, y0, x1, y1);
      for (const auto* bmp : {&a, &bb, &b2}) {
        // 바탕: 상자 밖 바로 위 띠 (bg_box 가 있으면 그 안의 빈 곳)
        Rgb bgc;
        if (bg_box) {
          int bx0, by0, bx1, by1;
          to_px(*bg_box, scale, ph, bx0, by0, bx1, by1, 2);
          bgc = mean(*bmp, bx1 - 20, by1 - 10, bx1 - 4, by1 - 4);
        } else {
          bgc = mean(*bmp, x0, std::max(0, y0 - 12), x1, std::max(1, y0 - 4));
        }
        const Rgb ik = ink(*bmp, x0, y0, x1, y1, bgc);
        std::printf("  (1) %-14s %s bg(%3d,%3d,%3d) ink(%3d,%3d,%3d) contrast %.2f\n", name,
                    bmp == &a ? "A " : bmp == &bb ? "B1" : "B2", bgc.r, bgc.g, bgc.b, ik.r, ik.g, ik.b, contrast(bgc, ik));
      }
    };
    report("text", kText, nullptr);
    report("outline-text", kOutline, nullptr);
    report("text-on-white", kTextOnWhite, &kWhiteRect);
    report("header-text", kHeader, nullptr);
    report("blue-text", kColorText, nullptr);
    for (int i = 0; i < 5; ++i) {
      to_px(kBars[i], scale, ph, x0, y0, x1, y1, 4);
      const Rgb n = mean(normal, x0, y0, x1, y1), ca = mean(a, x0, y0, x1, y1),
                cb = mean(bb, x0, y0, x1, y1), c2 = mean(b2, x0, y0, x1, y1);
      std::printf("  (2) bar%d normal(%3d,%3d,%3d) h%4.0f | A(%3d,%3d,%3d) | B1(%3d,%3d,%3d) h%4.0f |"
                  " B2(%3d,%3d,%3d) h%4.0f\n",
                  i, n.r, n.g, n.b, hue(n), ca.r, ca.g, ca.b, cb.r, cb.g, cb.b, hue(cb), c2.r, c2.g,
                  c2.b, hue(c2));
    }
  }
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
  return 0;
}

int time_cmd(const char* in, int page_index, double scale) {
  FPDF_DOCUMENT doc = FPDF_LoadDocument(in, nullptr);
  if (!doc) return std::printf("open failed\n"), 1;
  FPDF_PAGE page = FPDF_LoadPage(doc, page_index);
  const double pw = FPDF_GetPageWidthF(page), ph = FPDF_GetPageHeightF(page);
  const int W = static_cast<int>(std::ceil(pw * scale)), H = static_cast<int>(std::ceil(ph * scale));
  auto t = Clock::now();
  Collector col{page, scale, ph, {}, 0};
  col.run(true);
  const double t_collect = ms_since(t);
  Darken dk;
  double t_norm = 0, t_a = 0, t_b = 0;
  int tiles = 0;
  for (int ty = 0; ty < H; ty += 512)
    for (int tx = 0; tx < W; tx += 512) {
      const int tw = std::min(512, W - tx), th = std::min(512, H - ty);
      Bmp tn(tw, th), ta(tw, th);
      t = Clock::now();
      render_normal(tn, page, tx, ty, scale, true);
      t_norm += ms_since(t);
      t = Clock::now();
      dk.apply(tn, tx, ty, col.out);
      t_b += ms_since(t);
      t = Clock::now();
      render_a(ta, page, tx, ty, W, H, true);
      t_a += ms_since(t);
      ++tiles;
    }
  std::printf("%s p%d %dx%d tiles=%d objects=%ld image-rects=%zu collect=%.2fms\n", in, page_index,
              W, H, tiles, col.visited, col.out.size(), t_collect);
  std::printf("  per tile: normal %.2fms  B transform %.3fms  A render %.2fms\n", t_norm / tiles,
              t_b / tiles, t_a / tiles);
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  FPDF_LIBRARY_CONFIG cfg{};
  cfg.version = 2;
  FPDF_InitLibraryWithConfig(&cfg);
  int rc = 2;
  const std::string cmd = argc > 1 ? argv[1] : "";
  if (cmd == "fixture" && argc == 3) {
    rc = make_fixture(argv[2]);
  } else if (cmd == "compare" && argc >= 5) {
    rc = compare(argv[2], std::atoi(argv[3]), argv[4], argc > 5 ? std::atof(argv[5]) : 1.5);
  } else if (cmd == "time" && argc >= 3) {
    rc = time_cmd(argv[2], argc > 3 ? std::atoi(argv[3]) : 0, argc > 4 ? std::atof(argv[4]) : 2.0);
  } else {
    std::fprintf(stderr, "usage: fixture <out.pdf> | compare <in> <page> <dir> [scale] | time <in> [page] [scale]\n");
  }
  FPDF_DestroyLibrary();
  return rc;
}

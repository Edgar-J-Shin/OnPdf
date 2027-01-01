// Spike (#473): 용량 줄이기 측정 도구 — 제품 코드가 아니다(gtest 아님, ctest 미등록).
// qpdf 헤더를 직접 쓴다. 명령:
//   fixtures <photo.png> <scan.png> <out-dir>   측정용 PDF 만들기 (스캔형·사진·재사용·SMask·CMYK·16비트)
//   measure <lossless|balanced|small|all> <in.pdf> <out-dir> [--password P] [--no-unref]
//           [--flate-to-jpeg] [--cmyk-mode marker|nomarker|inverted]
//   blockdiff <a.png> <b.png>                   8×8 블록 평균 차 (평균·최대)
// measure 는 한 줄 요약(탭 구분)을 stdout 에 쓴다.

#include <qpdf/Buffer.hh>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/Pl_DCT.hh>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <stb_image.h>

#include <fstream>
#include <iterator>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// 코어의 stb 는 PNG 전용·stdio 없음 — 파일을 메모리로 읽어 넘긴다
unsigned char* load_png(const char* path, int* w, int* h, int* c, int want) {
  std::ifstream f(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(f)), {});
  return stbi_load_from_memory(reinterpret_cast<const unsigned char*>(bytes.data()),
                               static_cast<int>(bytes.size()), w, h, c, want);
}

using Clock = std::chrono::steady_clock;
double ms_since(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// ---------------------------------------------------------------- 행렬 (PDF 행 벡터 규약)
struct Mat {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};
Mat mul(const Mat& m, const Mat& n) {  // m 다음 n (m × n)
  return {m.a * n.a + m.b * n.c,       m.a * n.b + m.b * n.d,       m.c * n.a + m.d * n.c,
          m.c * n.b + m.d * n.d,       m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f};
}
Mat matrix_of(QPDFObjectHandle h) {
  Mat m;
  if (!h.isArray() || h.getArrayNItems() != 6) return m;
  double v[6];
  for (int i = 0; i < 6; ++i) {
    auto x = h.getArrayItem(i);
    if (!x.isNumber()) return Mat{};
    v[i] = x.getNumericValue();
  }
  return {v[0], v[1], v[2], v[3], v[4], v[5]};
}

// ---------------------------------------------------------------- 그림 자리 수집
struct Placement {
  double w_pt = 0, h_pt = 0;  // 그림 단위 정사각형이 그려지는 변 길이
};
struct ImageUse {
  std::vector<Placement> places;
  bool unknown = false;  // 패턴·Type3·SMask 그룹 안 등 — 크기를 모른다
};
using Uses = std::map<QPDFObjGen, ImageUse>;

struct WalkStats {
  int streams = 0;
  int ops = 0;
  int depth_cut = 0;
  bool over_budget = false;
  std::set<QPDFObjGen> unknown_seen;  // 문서 전체에서 한 번만 (스트림마다 새로 만들면 지수적)
};
constexpr int kOpBudget = 2'000'000;

void walk_resources_unknown(QPDFObjectHandle resources, Uses& uses, std::set<QPDFObjGen>& seen,
                            WalkStats& st, int depth);

class ContentWalker : public QPDFObjectHandle::ParserCallbacks {
 public:
  ContentWalker(QPDFObjectHandle resources, Mat base, bool unknown, Uses& uses,
                std::set<QPDFObjGen>& stack, WalkStats& st, int depth)
      : resources_(resources),
        ctm_(base),
        unknown_(unknown),
        uses_(uses),
        stack_(stack),
        st_(st),
        depth_(depth) {}

  void handleObject(QPDFObjectHandle obj) override {
    if (!obj.isOperator()) {
      operands_.push_back(obj);
      return;
    }
    if (++st_.ops > kOpBudget) {
      st_.over_budget = true;
      throw std::runtime_error("op budget");
    }
    const std::string op = obj.getOperatorValue();
    if (op == "q") {
      saved_.push_back(ctm_);
    } else if (op == "Q") {
      if (!saved_.empty()) {
        ctm_ = saved_.back();
        saved_.pop_back();
      }
    } else if (op == "cm" && operands_.size() == 6) {
      double v[6];
      bool ok = true;
      for (int i = 0; i < 6; ++i) {
        if (!operands_[i].isNumber()) ok = false;
        else v[i] = operands_[i].getNumericValue();
      }
      if (ok) ctm_ = mul({v[0], v[1], v[2], v[3], v[4], v[5]}, ctm_);
    } else if (op == "Do" && operands_.size() == 1 && operands_[0].isName()) {
      do_xobject(operands_[0].getName());
    }
    operands_.clear();
  }
  void handleEOF() override {}

 private:
  void do_xobject(const std::string& name) {
    if (!resources_.isDictionary()) return;
    auto xo = resources_.getKey("/XObject");
    if (!xo.isDictionary()) return;
    auto x = xo.getKey(name);
    if (!x.isStream()) return;
    auto dict = x.getDict();
    auto subtype = dict.getKey("/Subtype");
    if (subtype.isNameAndEquals("/Image")) {
      auto& use = uses_[x.getObjGen()];
      if (unknown_) {
        use.unknown = true;
        return;
      }
      use.places.push_back({std::hypot(ctm_.a, ctm_.b), std::hypot(ctm_.c, ctm_.d)});
    } else if (subtype.isNameAndEquals("/Form")) {
      const auto og = x.getObjGen();
      if (depth_ >= 32 || stack_.count(og)) {
        ++st_.depth_cut;
        return;
      }
      auto res = dict.getKey("/Resources");
      if (!res.isDictionary()) res = resources_;  // 없으면 부모 자원(옛 규칙)
      stack_.insert(og);
      walk_stream(x, res, mul(matrix_of(dict.getKey("/Matrix")), ctm_), unknown_, uses_, stack_,
                  st_, depth_ + 1);
      stack_.erase(og);
    }
  }

 public:
  static void walk_stream(QPDFObjectHandle stream, QPDFObjectHandle res, Mat base, bool unknown,
                          Uses& uses, std::set<QPDFObjGen>& stack, WalkStats& st, int depth) {
    ++st.streams;
    ContentWalker w(res, base, unknown, uses, stack, st, depth);
    try {
      QPDFObjectHandle::parseContentStream(stream, &w);
    } catch (const std::exception&) {
    }
    if (st.over_budget) return;
    walk_resources_unknown(res, uses, st.unknown_seen, st, depth);
  }

 private:
  QPDFObjectHandle resources_;
  Mat ctm_;
  bool unknown_;
  Uses& uses_;
  std::set<QPDFObjGen>& stack_;
  WalkStats& st_;
  int depth_;
  std::vector<QPDFObjectHandle> operands_;
  std::vector<Mat> saved_;
};

// 패턴·Type3 글리프·ExtGState SMask 그룹 안에서 그려지는 그림은 "크기 모름"
void walk_unknown_stream(QPDFObjectHandle s, QPDFObjectHandle parent_res, Uses& uses,
                         std::set<QPDFObjGen>& seen, WalkStats& st, int depth) {
  if (!s.isStream() || depth > 32) return;
  if (!seen.insert(s.getObjGen()).second) return;
  auto res = s.getDict().getKey("/Resources");
  if (!res.isDictionary()) res = parent_res;
  std::set<QPDFObjGen> stack;
  ContentWalker::walk_stream(s, res, Mat{}, true, uses, stack, st, depth + 1);
}

void walk_resources_unknown(QPDFObjectHandle resources, Uses& uses, std::set<QPDFObjGen>& seen,
                            WalkStats& st, int depth) {
  if (!resources.isDictionary() || depth > 32) return;
  auto pat = resources.getKey("/Pattern");
  if (pat.isDictionary()) {
    for (auto& k : pat.getKeys()) walk_unknown_stream(pat.getKey(k), resources, uses, seen, st, depth);
  }
  auto fonts = resources.getKey("/Font");
  if (fonts.isDictionary()) {
    for (auto& k : fonts.getKeys()) {
      auto f = fonts.getKey(k);
      if (!f.isDictionary() || !f.getKey("/Subtype").isNameAndEquals("/Type3")) continue;
      auto procs = f.getKey("/CharProcs");
      auto fres = f.getKey("/Resources");
      if (!fres.isDictionary()) fres = resources;
      if (procs.isDictionary()) {
        for (auto& p : procs.getKeys()) walk_unknown_stream(procs.getKey(p), fres, uses, seen, st, depth);
      }
    }
  }
  auto gs = resources.getKey("/ExtGState");
  if (gs.isDictionary()) {
    for (auto& k : gs.getKeys()) {
      auto g = gs.getKey(k);
      if (!g.isDictionary()) continue;
      auto sm = g.getKey("/SMask");
      if (sm.isDictionary()) walk_unknown_stream(sm.getKey("/G"), resources, uses, seen, st, depth);
    }
  }
}

// 주석 모양: BBox 를 Matrix 로 옮긴 상자를 /Rect 에 맞추는 A (규격 12.5.5)
Mat appearance_matrix(QPDFObjectHandle ap, QPDFObjectHandle rect) {
  auto dict = ap.getDict();
  Mat m = matrix_of(dict.getKey("/Matrix"));
  auto bbox = dict.getKey("/BBox");
  if (!bbox.isArray() || bbox.getArrayNItems() != 4 || !rect.isArray() ||
      rect.getArrayNItems() != 4)
    return m;
  double b[4], r[4];
  for (int i = 0; i < 4; ++i) {
    b[i] = bbox.getArrayItem(i).isNumber() ? bbox.getArrayItem(i).getNumericValue() : 0;
    r[i] = rect.getArrayItem(i).isNumber() ? rect.getArrayItem(i).getNumericValue() : 0;
  }
  double xs[4] = {b[0], b[2], b[0], b[2]}, ys[4] = {b[1], b[1], b[3], b[3]};
  double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
  for (int i = 0; i < 4; ++i) {
    const double x = xs[i] * m.a + ys[i] * m.c + m.e;
    const double y = xs[i] * m.b + ys[i] * m.d + m.f;
    x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
  }
  const double rw = std::abs(r[2] - r[0]), rh = std::abs(r[3] - r[1]);
  const double sx = x1 > x0 ? rw / (x1 - x0) : 1, sy = y1 > y0 ? rh / (y1 - y0) : 1;
  const Mat a{sx, 0, 0, sy, std::min(r[0], r[2]) - x0 * sx, std::min(r[1], r[3]) - y0 * sy};
  return mul(m, a);
}

Uses collect_uses(QPDF& q, WalkStats& st) {
  Uses uses;
  for (auto& page : QPDFPageDocumentHelper(q).getAllPages()) {
    auto res = page.getAttribute("/Resources", false);
    std::set<QPDFObjGen> stack;
    auto contents = page.getObjectHandle().getKey("/Contents");
    if (contents.isStream() || contents.isArray()) {
      ++st.streams;
      ContentWalker w(res, Mat{}, false, uses, stack, st, 0);
      try {
        page.parseContents(&w);
      } catch (const std::exception&) {
      }
      if (st.over_budget) break;
      walk_resources_unknown(res, uses, st.unknown_seen, st, 0);
    }
    auto annots = page.getObjectHandle().getKey("/Annots");
    if (!annots.isArray()) continue;
    for (auto& an : annots.getArrayAsVector()) {
      if (!an.isDictionary()) continue;
      auto ap = an.getKey("/AP");
      if (!ap.isDictionary()) continue;
      for (const char* kind : {"/N", "/R", "/D"}) {
        auto n = ap.getKey(kind);
        std::vector<QPDFObjectHandle> streams;
        if (n.isStream()) streams.push_back(n);
        else if (n.isDictionary())
          for (auto& k : n.getKeys())
            if (n.getKey(k).isStream()) streams.push_back(n.getKey(k));
        for (auto& s : streams) {
          auto sres = s.getDict().getKey("/Resources");
          std::set<QPDFObjGen> st2;
          ContentWalker::walk_stream(s, sres, appearance_matrix(s, an.getKey("/Rect")), false,
                                     uses, st2, st, 1);
        }
      }
    }
  }
  return uses;
}

// ---------------------------------------------------------------- 그림 분류·재압축
struct Level {
  const char* name;
  double threshold_dpi;  // 이보다 크면 줄인다
  double target_dpi;
  int quality;
};
constexpr Level kBalanced{"balanced", 225, 150, 80};
constexpr Level kSmall{"small", 144, 96, 60};

struct Stats {
  int images = 0;
  int recompressed = 0;
  int downsampled = 0;
  std::map<std::string, int> skipped;
  std::uintmax_t image_bytes_before = 0;
  std::uintmax_t image_bytes_after = 0;
  double decode_ms = 0, resample_ms = 0, encode_ms = 0;
};

enum class CmykMode { kMarker, kNoMarker, kInverted };

int components_of(QPDFObjectHandle cs, std::string* why) {
  if (cs.isName()) {
    const auto n = cs.getName();
    if (n == "/DeviceGray" || n == "/G") return 1;
    if (n == "/DeviceRGB" || n == "/RGB") return 3;
    if (n == "/DeviceCMYK" || n == "/CMYK") return 4;
    *why = "colorspace:" + n;
    return 0;
  }
  if (cs.isArray() && cs.getArrayNItems() >= 1 && cs.getArrayItem(0).isName()) {
    const auto n = cs.getArrayItem(0).getName();
    if (n == "/ICCBased" && cs.getArrayNItems() == 2 && cs.getArrayItem(1).isStream()) {
      auto nn = cs.getArrayItem(1).getDict().getKey("/N");
      if (nn.isInteger() && (nn.getIntValue() == 1 || nn.getIntValue() == 3 || nn.getIntValue() == 4))
        return static_cast<int>(nn.getIntValue());
    }
    *why = "colorspace:" + n;
    return 0;
  }
  *why = "colorspace:other";
  return 0;
}

bool default_decode(QPDFObjectHandle decode, int comps) {
  if (decode.isNull()) return true;
  if (!decode.isArray() || decode.getArrayNItems() != comps * 2) return false;
  for (int i = 0; i < comps; ++i) {
    auto lo = decode.getArrayItem(2 * i), hi = decode.getArrayItem(2 * i + 1);
    if (!lo.isNumber() || !hi.isNumber() || lo.getNumericValue() != 0 || hi.getNumericValue() != 1)
      return false;
  }
  return true;
}

std::string first_filter(QPDFObjectHandle f) {
  if (f.isName()) return f.getName();
  if (f.isArray() && f.getArrayNItems() >= 1 && f.getArrayItem(0).isName())
    return f.getArrayNItems() == 1 ? f.getArrayItem(0).getName() : "multi";
  return f.isNull() ? "none" : "other";
}

// 8비트 표본으로 (16비트는 상위 바이트)
std::vector<unsigned char> to8(const std::string& raw, int w, int h, int comps, int bpc) {
  const std::size_t n = static_cast<std::size_t>(w) * h * comps;
  std::vector<unsigned char> out(n);
  if (bpc == 8) std::memcpy(out.data(), raw.data(), std::min(n, raw.size()));
  else
    for (std::size_t i = 0; i < n && 2 * i < raw.size(); ++i) out[i] = static_cast<unsigned char>(raw[2 * i]);
  return out;
}

// 영역 평균(상자 필터) — 비정수 비율
std::vector<unsigned char> box_resample(const std::vector<unsigned char>& src, int w, int h,
                                        int comps, int nw, int nh) {
  std::vector<unsigned char> dst(static_cast<std::size_t>(nw) * nh * comps);
  std::vector<double> acc(static_cast<std::size_t>(nw) * comps);
  const double sx = static_cast<double>(w) / nw, sy = static_cast<double>(h) / nh;
  for (int y = 0; y < nh; ++y) {
    std::fill(acc.begin(), acc.end(), 0.0);
    const double y0 = y * sy, y1 = (y + 1) * sy;
    double wy_total = 0;
    for (int yy = static_cast<int>(y0); yy < std::min(h, static_cast<int>(std::ceil(y1))); ++yy) {
      const double wy = std::min<double>(yy + 1, y1) - std::max<double>(yy, y0);
      if (wy <= 0) continue;
      wy_total += wy;
      const unsigned char* row = src.data() + static_cast<std::size_t>(yy) * w * comps;
      for (int x = 0; x < nw; ++x) {
        const double x0 = x * sx, x1 = (x + 1) * sx;
        for (int xx = static_cast<int>(x0); xx < std::min(w, static_cast<int>(std::ceil(x1))); ++xx) {
          const double wx = (std::min<double>(xx + 1, x1) - std::max<double>(xx, x0)) * wy;
          if (wx <= 0) continue;
          for (int c = 0; c < comps; ++c) acc[static_cast<std::size_t>(x) * comps + c] += wx * row[xx * comps + c];
        }
      }
    }
    const double area = wy_total * sx;
    for (int i = 0; i < nw * comps; ++i)
      dst[static_cast<std::size_t>(y) * nw * comps + i] =
          static_cast<unsigned char>(std::clamp(acc[i] / area + 0.5, 0.0, 255.0));
  }
  return dst;
}

std::string encode_jpeg(const std::vector<unsigned char>& px, int w, int h, int comps, int quality,
                        CmykMode cmyk) {
  Pl_Buffer buf("jpeg");
  J_COLOR_SPACE cs = comps == 1 ? JCS_GRAYSCALE : comps == 3 ? JCS_RGB : JCS_CMYK;
  auto config = Pl_DCT::make_compress_config([&](jpeg_compress_struct* c) {
    jpeg_set_quality(c, quality, TRUE);
    if (comps == 4 && cmyk == CmykMode::kNoMarker) c->write_Adobe_marker = FALSE;
  });
  Pl_DCT dct("dct", &buf, static_cast<JDIMENSION>(w), static_cast<JDIMENSION>(h), comps, cs,
             config.get());
  if (comps == 4 && cmyk == CmykMode::kInverted) {
    std::vector<unsigned char> inv(px.size());
    for (std::size_t i = 0; i < px.size(); ++i) inv[i] = static_cast<unsigned char>(255 - px[i]);
    dct.write(inv.data(), inv.size());
  } else {
    dct.write(px.data(), px.size());
  }
  dct.finish();
  auto b = buf.getBufferSharedPointer();
  return std::string(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
}

std::string encode_flate(const std::vector<unsigned char>& px) {
  Pl_Buffer buf("flate");
  Pl_Flate fl("fl", &buf, Pl_Flate::a_deflate);
  fl.write(px.data(), px.size());
  fl.finish();
  auto b = buf.getBufferSharedPointer();
  return std::string(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
}

std::uintmax_t raw_len(QPDFObjectHandle s) {
  auto l = s.getDict().getKey("/Length");
  if (l.isInteger()) return static_cast<std::uintmax_t>(l.getIntValue());
  return s.getRawStreamData()->getSize();
}

constexpr std::int64_t kMaxPixels = 100'000'000;  // 해독 상한(측정용)

void recompress(QPDF& q, const Uses& uses, const Level& level, bool flate_to_jpeg, CmykMode cmyk,
                Stats& s) {
  std::set<QPDFObjGen> smasks;
  for (auto& obj : q.getAllObjects()) {
    if (obj.isStream() && obj.getDict().getKey("/SMask").isStream())
      smasks.insert(obj.getDict().getKey("/SMask").getObjGen());
  }
  for (auto& obj : q.getAllObjects()) {
    if (!obj.isStream()) continue;
    auto d = obj.getDict();
    if (!d.getKey("/Subtype").isNameAndEquals("/Image")) continue;
    if (smasks.count(obj.getObjGen())) continue;  // 본 그림과 함께
    ++s.images;
    const auto before = raw_len(obj) + (d.getKey("/SMask").isStream() ? raw_len(d.getKey("/SMask")) : 0);
    s.image_bytes_before += before;
    auto skip = [&](const std::string& why) {
      ++s.skipped[why];
      s.image_bytes_after += before;
    };
    if (d.getKey("/ImageMask").isBool() && d.getKey("/ImageMask").getBoolValue()) { skip("imagemask"); continue; }
    if (!d.getKey("/Mask").isNull()) { skip("mask"); continue; }
    const std::string filter = first_filter(d.getKey("/Filter"));
    if (filter == "/JPXDecode") { skip("jpx"); continue; }
    if (filter == "/JBIG2Decode" || filter == "/CCITTFaxDecode") { skip("bilevel"); continue; }
    if (filter == "multi" || filter == "other") { skip("filter:" + filter); continue; }
    std::string why;
    const int comps = components_of(d.getKey("/ColorSpace"), &why);
    if (comps == 0) { skip(why); continue; }
    const auto bpcv = d.getKey("/BitsPerComponent");
    const int bpc = bpcv.isInteger() ? static_cast<int>(bpcv.getIntValue()) : 0;
    if (bpc != 8 && bpc != 16) { skip("bpc:" + std::to_string(bpc)); continue; }
    if (!default_decode(d.getKey("/Decode"), comps)) { skip("decode-array"); continue; }
    const int w = d.getKey("/Width").isInteger() ? static_cast<int>(d.getKey("/Width").getIntValue()) : 0;
    const int h = d.getKey("/Height").isInteger() ? static_cast<int>(d.getKey("/Height").getIntValue()) : 0;
    if (w <= 0 || h <= 0) { skip("size"); continue; }
    if (static_cast<std::int64_t>(w) * h > kMaxPixels) { skip("too-large"); continue; }
    auto it = uses.find(obj.getObjGen());
    if (it == uses.end() || it->second.places.empty()) { skip("not-drawn"); continue; }
    if (it->second.unknown) { skip("unknown-place"); continue; }
    double dpi = 1e18;
    for (auto& p : it->second.places) {
      if (p.w_pt <= 1e-6 || p.h_pt <= 1e-6) continue;
      dpi = std::min({dpi, w / (p.w_pt / 72.0), h / (p.h_pt / 72.0)});
    }
    if (dpi > 1e17) { skip("degenerate"); continue; }
    const bool down = dpi > level.threshold_dpi;
    if (!down && filter == "/DCTDecode") { skip("dct-ok"); continue; }
    if (!down && !flate_to_jpeg) { skip("dpi-ok"); continue; }

    auto t0 = Clock::now();
    std::string raw;
    try {
      raw = obj.getStreamData(qpdf_dl_all)->getSize() ? [&] {
        auto b = obj.getStreamData(qpdf_dl_all);
        return std::string(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
      }() : std::string();
    } catch (const std::exception&) {
      skip("decode-failed");
      continue;
    }
    s.decode_ms += ms_since(t0);
    const std::size_t need = static_cast<std::size_t>(w) * h * comps * (bpc / 8);
    if (raw.size() < need) { skip("short-data"); continue; }
    auto px = to8(raw, w, h, comps, bpc);
    int nw = w, nh = h;
    t0 = Clock::now();
    if (down) {
      const double f = level.target_dpi / dpi;
      nw = std::max(1, static_cast<int>(std::lround(w * f)));
      nh = std::max(1, static_cast<int>(std::lround(h * f)));
      px = box_resample(px, w, h, comps, nw, nh);
    }
    s.resample_ms += ms_since(t0);
    t0 = Clock::now();
    const std::string jpg = encode_jpeg(px, nw, nh, comps, level.quality, cmyk);
    s.encode_ms += ms_since(t0);

    // SMask: 같은 배율, Flate
    std::string smask_data;
    int snw = 0, snh = 0;
    auto sm = d.getKey("/SMask");
    if (sm.isStream()) {
      auto sd = sm.getDict();
      const int sw = static_cast<int>(sd.getKey("/Width").getIntValue());
      const int sh = static_cast<int>(sd.getKey("/Height").getIntValue());
      const int sbpc = static_cast<int>(sd.getKey("/BitsPerComponent").getIntValue());
      std::string sraw;
      try {
        auto b = sm.getStreamData(qpdf_dl_all);
        sraw.assign(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
      } catch (const std::exception&) {
        skip("smask-decode");
        continue;
      }
      if ((sbpc != 8 && sbpc != 16) || sraw.size() < static_cast<std::size_t>(sw) * sh * (sbpc / 8)) {
        skip("smask-format");
        continue;
      }
      auto spx = to8(sraw, sw, sh, 1, sbpc);
      snw = sw, snh = sh;
      if (down) {
        snw = std::max(1, static_cast<int>(std::lround(sw * static_cast<double>(nw) / w)));
        snh = std::max(1, static_cast<int>(std::lround(sh * static_cast<double>(nh) / h)));
        spx = box_resample(spx, sw, sh, 1, snw, snh);
      }
      smask_data = encode_flate(spx);
    }
    const auto after = jpg.size() + smask_data.size();
    if (after >= before) { skip("not-smaller"); continue; }
    obj.replaceStreamData(jpg, QPDFObjectHandle::newName("/DCTDecode"), QPDFObjectHandle::newNull());
    d.replaceKey("/Width", QPDFObjectHandle::newInteger(nw));
    d.replaceKey("/Height", QPDFObjectHandle::newInteger(nh));
    d.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
    if (comps == 4 && cmyk == CmykMode::kInverted) {
      d.replaceKey("/Decode", QPDFObjectHandle::parse("[1 0 1 0 1 0 1 0]"));
    }
    if (sm.isStream()) {
      sm.replaceStreamData(smask_data, QPDFObjectHandle::newName("/FlateDecode"), QPDFObjectHandle::newNull());
      sm.getDict().replaceKey("/Width", QPDFObjectHandle::newInteger(snw));
      sm.getDict().replaceKey("/Height", QPDFObjectHandle::newInteger(snh));
      sm.getDict().replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
    }
    ++s.recompressed;
    if (down) ++s.downsampled;
    s.image_bytes_after += after;
  }
}

void write_pdf(QPDF& q, const fs::path& out, bool generate) {
  QPDFWriter w(q, out.string().c_str());
  w.setObjectStreamMode(generate ? qpdf_o_generate : qpdf_o_preserve);
  if (generate) {
    w.setCompressStreams(true);
    w.setRecompressFlate(true);
  }
  w.write();
}

int cmd_measure(int argc, char** argv) {
  if (argc < 5) return 2;
  const std::string which = argv[2];
  const fs::path in = argv[3], dir = argv[4];
  std::string password;
  bool unref = true, flate_to_jpeg = false;
  CmykMode cmyk = CmykMode::kMarker;
  for (int i = 5; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--password" && i + 1 < argc) password = argv[++i];
    else if (a == "--no-unref") unref = false;
    else if (a == "--flate-to-jpeg") flate_to_jpeg = true;
    else if (a == "--cmyk-mode" && i + 1 < argc) {
      const std::string m = argv[++i];
      cmyk = m == "nomarker" ? CmykMode::kNoMarker : m == "inverted" ? CmykMode::kInverted : CmykMode::kMarker;
    }
  }
  fs::create_directories(dir);
  const auto in_bytes = fs::file_size(in);
  const std::string stem = in.stem().string();
  int flate_level = 9;
  for (int i = 5; i < argc; ++i)
    if (std::string(argv[i]) == "--level6") flate_level = -1;
  Pl_Flate::setCompressionLevel(flate_level);

  auto run = [&](const char* name, const Level* level) {
    QPDF q;
    q.setSuppressWarnings(true);
    auto t0 = Clock::now();
    q.processFile(in.string().c_str(), password.empty() ? nullptr : password.c_str());
    const double open_ms = ms_since(t0);
    t0 = Clock::now();
    if (unref) QPDFPageDocumentHelper(q).removeUnreferencedResources();
    const double unref_ms = ms_since(t0);
    WalkStats ws;
    Stats st;
    double walk_ms = 0, rec_ms = 0;
    if (level) {
      t0 = Clock::now();
      auto uses = collect_uses(q, ws);
      if (ws.over_budget)
        for (auto& [k, u] : uses) u.unknown = true;
      walk_ms = ms_since(t0);
      t0 = Clock::now();
      recompress(q, uses, *level, flate_to_jpeg, cmyk, st);
      rec_ms = ms_since(t0);
    }
    const fs::path out = dir / (stem + "-" + name + ".pdf");
    t0 = Clock::now();
    write_pdf(q, out, true);
    const double write_ms = ms_since(t0);
    const auto out_bytes = fs::file_size(out);
    std::string skipped;
    for (auto& [k, v] : st.skipped) skipped += k + "=" + std::to_string(v) + ",";
    std::printf(
        "%s\t%s\tin=%ju\tout=%ju\tratio=%.3f\timages=%d\trecomp=%d\tdown=%d\timg_in=%ju\timg_out=%ju\t"
        "open=%.0f\tunref=%.0f\twalk=%.0f(streams=%d ops=%d)\trecomp_ms=%.0f(dec=%.0f res=%.0f enc=%.0f)\t"
        "write=%.0f\tbudget=%d\tskipped=%s\n",
        stem.c_str(), name, in_bytes, out_bytes, static_cast<double>(out_bytes) / in_bytes,
        st.images, st.recompressed, st.downsampled, st.image_bytes_before, st.image_bytes_after,
        open_ms, unref_ms, walk_ms, ws.streams, ws.ops, rec_ms, st.decode_ms, st.resample_ms,
        st.encode_ms, write_ms, ws.over_budget ? 1 : 0, skipped.c_str());
  };
  try {
    if (which == "preserve" || which == "all") {
      QPDF q;
      q.setSuppressWarnings(true);
      q.processFile(in.string().c_str(), password.empty() ? nullptr : password.c_str());
      const fs::path out = dir / (stem + "-preserve.pdf");
      write_pdf(q, out, false);
      std::printf("%s\tpreserve\tin=%ju\tout=%ju\tratio=%.3f\n", stem.c_str(), in_bytes,
                  fs::file_size(out), static_cast<double>(fs::file_size(out)) / in_bytes);
    }
    if (which == "lossless" || which == "all") run("lossless", nullptr);
    if (which == "balanced" || which == "all") run("balanced", &kBalanced);
    if (which == "small" || which == "all") run("small", &kSmall);
  } catch (const std::exception& e) {
    std::printf("%s\tERROR\t%s\n", stem.c_str(), e.what());
    return 1;
  }
  return 0;
}

// ---------------------------------------------------------------- 픽스처
QPDFObjectHandle image_stream(QPDF& q, const std::string& data, int w, int h, const char* cs,
                              int bpc, const char* filter) {
  auto s = QPDFObjectHandle::newStream(&q);
  s.replaceStreamData(data, filter ? QPDFObjectHandle::newName(filter) : QPDFObjectHandle::newNull(),
                      QPDFObjectHandle::newNull());
  auto d = s.getDict();
  d.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
  d.replaceKey("/Subtype", QPDFObjectHandle::newName("/Image"));
  d.replaceKey("/Width", QPDFObjectHandle::newInteger(w));
  d.replaceKey("/Height", QPDFObjectHandle::newInteger(h));
  d.replaceKey("/ColorSpace", QPDFObjectHandle::newName(cs));
  d.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(bpc));
  return s;
}

void add_page(QPDF& q, double pw, double ph, const std::map<std::string, QPDFObjectHandle>& images,
              const std::string& content) {
  auto xo = QPDFObjectHandle::newDictionary();
  for (auto& [k, v] : images) xo.replaceKey("/" + k, v);
  auto res = QPDFObjectHandle::newDictionary();
  res.replaceKey("/XObject", xo);
  auto page = QPDFObjectHandle::parse("<< /Type /Page >>");
  page.replaceKey("/MediaBox", QPDFObjectHandle::parse("[0 0 " + std::to_string(pw) + " " +
                                                       std::to_string(ph) + "]"));
  page.replaceKey("/Resources", res);
  page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, content));
  QPDFPageDocumentHelper(q).addPage(QPDFPageObjectHelper(q.makeIndirectObject(page)), false);
}

void save_fixture(QPDF& q, const fs::path& p) {
  QPDFWriter w(q, p.string().c_str());
  w.setObjectStreamMode(qpdf_o_disable);
  w.write();
  std::printf("fixture %s %ju\n", p.filename().string().c_str(), fs::file_size(p));
}

std::string place(const std::string& name, double w, double h, double x, double y) {
  char buf[200];
  std::snprintf(buf, sizeof buf, "q %.3f 0 0 %.3f %.3f %.3f cm /%s Do Q\n", w, h, x, y, name.c_str());
  return buf;
}

int cmd_fixtures(int argc, char** argv) {
  if (argc < 5) return 2;
  const fs::path dir = argv[4];
  fs::create_directories(dir);
  int pw = 0, ph = 0, pc = 0, sw = 0, sh = 0, sc = 0;
  unsigned char* photo = load_png(argv[2], &pw, &ph, &pc, 3);
  unsigned char* scan = load_png(argv[3], &sw, &sh, &sc, 3);
  if (!photo || !scan) return 1;
  const std::vector<unsigned char> prgb(photo, photo + static_cast<std::size_t>(pw) * ph * 3);
  std::vector<unsigned char> srgb(scan, scan + static_cast<std::size_t>(sw) * sh * 3);
  stbi_image_free(photo);
  stbi_image_free(scan);
  // 스캔답게: 종이 색 + 잡음
  std::mt19937 rng(473);
  std::normal_distribution<double> noise(0, 6);
  for (std::size_t i = 0; i < srgb.size(); i += 3) {
    const double n = noise(rng);
    const double tint[3] = {-6, -8, -16};
    for (int c = 0; c < 3; ++c)
      srgb[i + c] = static_cast<unsigned char>(std::clamp(srgb[i + c] + tint[c] + n, 0.0, 255.0));
  }
  const std::string photo_raw(prgb.begin(), prgb.end());
  const std::string scan_jpg = encode_jpeg(srgb, sw, sh, 3, 90, CmykMode::kMarker);

  {  // F1: 600dpi 스캔 10쪽 (쪽마다 다른 객체)
    QPDF q;
    q.emptyPDF();
    for (int i = 0; i < 10; ++i) {
      auto im = image_stream(q, scan_jpg, sw, sh, "/DeviceRGB", 8, "/DCTDecode");
      add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 612, 792, 0, 0));
    }
    save_fixture(q, dir / "f1-scan600.pdf");
  }
  {  // F2: Flate 사진 (3000px 를 4인치 = 750dpi)
    QPDF q;
    q.emptyPDF();
    auto im = image_stream(q, photo_raw, pw, ph, "/DeviceRGB", 8, nullptr);
    add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 288, 288, 162, 400));
    save_fixture(q, dir / "f2-photo-flate.pdf");
  }
  {  // F3: 같은 그림을 표지에 크게(7.5인치 = 400dpi), 둘째 쪽에 작게(1인치)
    QPDF q;
    q.emptyPDF();
    auto im = image_stream(q, photo_raw, pw, ph, "/DeviceRGB", 8, nullptr);
    add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 540, 540, 36, 200));
    add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 72, 72, 36, 36));
    save_fixture(q, dir / "f3-reuse.pdf");
  }
  {  // F4: SMask (원형 그라데이션 알파)
    QPDF q;
    q.emptyPDF();
    std::string alpha(static_cast<std::size_t>(pw) * ph, '\0');
    for (int y = 0; y < ph; ++y)
      for (int x = 0; x < pw; ++x) {
        const double r = std::hypot(x - pw / 2.0, y - ph / 2.0) / (pw / 2.0);
        alpha[static_cast<std::size_t>(y) * pw + x] = static_cast<char>(std::clamp((1.2 - r) * 255, 0.0, 255.0));
      }
    auto im = image_stream(q, photo_raw, pw, ph, "/DeviceRGB", 8, nullptr);
    auto sm = image_stream(q, alpha, pw, ph, "/DeviceGray", 8, nullptr);
    im.getDict().replaceKey("/SMask", sm);
    const std::string bg = "0.2 0.4 0.8 rg 0 0 612 792 re f\n";
    add_page(q, 612, 792, {{"Im0", im}}, bg + place("Im0", 360, 360, 126, 300));
    save_fixture(q, dir / "f4-smask.pdf");
  }
  {  // F5: CMYK Flate (단순 변환)
    QPDF q;
    q.emptyPDF();
    std::string cmyk(static_cast<std::size_t>(pw) * ph * 4, '\0');
    for (std::size_t i = 0, j = 0; i < prgb.size(); i += 3, j += 4) {
      const double r = prgb[i] / 255.0, g = prgb[i + 1] / 255.0, b = prgb[i + 2] / 255.0;
      const double k = 1 - std::max({r, g, b});
      const double den = k < 1 ? 1 - k : 1;
      cmyk[j] = static_cast<char>(std::lround((1 - r - k) / den * 255));
      cmyk[j + 1] = static_cast<char>(std::lround((1 - g - k) / den * 255));
      cmyk[j + 2] = static_cast<char>(std::lround((1 - b - k) / den * 255));
      cmyk[j + 3] = static_cast<char>(std::lround(k * 255));
    }
    auto im = image_stream(q, cmyk, pw, ph, "/DeviceCMYK", 8, nullptr);
    add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 540, 540, 36, 200));
    save_fixture(q, dir / "f5-cmyk.pdf");
  }
  {  // F6: 16비트 RGB Flate
    QPDF q;
    q.emptyPDF();
    std::string raw16(prgb.size() * 2, '\0');
    for (std::size_t i = 0; i < prgb.size(); ++i) {
      raw16[2 * i] = static_cast<char>(prgb[i]);
      raw16[2 * i + 1] = static_cast<char>(prgb[i]);
    }
    auto im = image_stream(q, raw16, pw, ph, "/DeviceRGB", 16, nullptr);
    add_page(q, 612, 792, {{"Im0", im}}, place("Im0", 540, 540, 36, 200));
    save_fixture(q, dir / "f6-rgb16.pdf");
  }
  return 0;
}

// ---------------------------------------------------------------- 블록 비교
int cmd_blockdiff(int argc, char** argv) {
  if (argc < 4) return 2;
  int aw, ah, ac, bw, bh, bc;
  unsigned char* a = load_png(argv[2], &aw, &ah, &ac, 3);
  unsigned char* b = load_png(argv[3], &bw, &bh, &bc, 3);
  if (!a || !b) return 1;
  if (aw != bw || ah != bh) {
    std::printf("size-mismatch %dx%d vs %dx%d\n", aw, ah, bw, bh);
    return 1;
  }
  double sum = 0, mx = 0;
  int blocks = 0;
  for (int by = 0; by + 8 <= ah; by += 8)
    for (int bx = 0; bx + 8 <= aw; bx += 8) {
      double d[3] = {0, 0, 0};
      for (int y = by; y < by + 8; ++y)
        for (int x = bx; x < bx + 8; ++x)
          for (int c = 0; c < 3; ++c) {
            const std::size_t i = (static_cast<std::size_t>(y) * aw + x) * 3 + c;
            d[c] += static_cast<double>(a[i]) - b[i];
          }
      const double diff = (std::abs(d[0]) + std::abs(d[1]) + std::abs(d[2])) / (64.0 * 3);
      sum += diff, mx = std::max(mx, diff), ++blocks;
    }
  std::printf("mean=%.2f max=%.2f blocks=%d\n", blocks ? sum / blocks : 0.0, mx, blocks);
  stbi_image_free(a);
  stbi_image_free(b);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: fixtures|measure|blockdiff ...\n");
    return 2;
  }
  const std::string cmd = argv[1];
  if (cmd == "fixtures") return cmd_fixtures(argc, argv);
  if (cmd == "measure") return cmd_measure(argc, argv);
  if (cmd == "blockdiff") return cmd_blockdiff(argc, argv);
  return 2;
}

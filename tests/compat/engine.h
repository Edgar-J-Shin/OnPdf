#pragma once

// 독립 렌더 엔진 (#173·#179): compat 테스트가 같은 저장본을 엔진마다 렌더·텍스트 추출해 PDFium 과
// 비교한다. 엔진은 외부 명령줄 도구다 — Poppler(pdftoppm·pdftotext·pdffonts, CI Linux 의 apt
// 도구)와 CoreGraphics(macOS 미리보기 엔진, 테스트 빌드가 만드는 onpdf_cg_tool). 도구가 없으면 그
// 엔진만 SKIP, 엔진의 필수 환경 변수가 1 이면 실패

#include "poppler.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef ONPDF_CG_TOOL
#define ONPDF_CG_TOOL ""  // macOS 밖에서는 CoreGraphics 엔진이 없다 (tests/CMakeLists.txt)
#endif

namespace onpdf::test::compat {

namespace pp = onpdf::test::poppler;
using Path = std::filesystem::path;

// 렌더 비교 한도 (72dpi, 8×8 블록 평균 회색 차, 0~255). 엔진 간 픽셀 일치는 기대하지 않고 "내용이
// 빠지거나 자리를 옮기지 않았다" 를 본다
struct Limits {
  double mean = 0.0;
  double max = 0.0;
};

// 엔진이 본 문서 보안 (#191)
struct EnginePermissions {
  bool opened = false;  // 주어진 암호로 열렸다(풀렸다)
  bool encrypted = false;
  bool copy = true;
  bool print = true;
  std::string detail;  // 엔진이 낸 원문 (실패 메시지용 — Poppler 는 Encrypted 줄)
};

class Engine {
 public:
  virtual ~Engine() = default;
  [[nodiscard]] virtual std::string_view name() const = 0;
  [[nodiscard]] virtual bool available(const Path& scratch) const = 0;
  [[nodiscard]] virtual std::string version(const Path& scratch) const = 0;
  [[nodiscard]] virtual const char* required_env() const = 0;
  [[nodiscard]] virtual std::string install_hint() const = 0;
  // 쪽(1부터)을 dpi 로 렌더 (BGRA). 실패하면 빈 비트맵. password 는 열기(사용자) 암호
  [[nodiscard]] virtual Bitmap render(const Path& pdf, int page, int dpi, const Path& scratch,
                                      pp::Result* result, std::string_view password) const = 0;
  // 쪽(1부터)의 텍스트, UTF-8
  [[nodiscard]] virtual std::string text(const Path& pdf, int page, const Path& scratch,
                                         pp::Result* result, std::string_view password) const = 0;
  // password(열기 또는 권한 암호 — 엔진이 맞는 쪽으로)로 연 문서의 암호화·권한 (#191)
  [[nodiscard]] virtual EnginePermissions permissions(const Path& pdf, std::string_view password,
                                                      const Path& scratch) const = 0;
  [[nodiscard]] virtual Limits limits() const = 0;
  // 목차 (#256): 전위 순서 "깊이|제목|쪽(1부터, 대상 없음 -)". 실패면 result.ok = false
  [[nodiscard]] virtual std::vector<std::string> outline(const Path& pdf, const Path& scratch,
                                                         pp::Result* result) const = 0;
  // 주석 목록 (#389): "쪽(1부터)|Subtype|NM|부모 NM(답글)|State|StateModel|Contents" 한 줄씩.
  // 엔진이 주석 사전을 덤프하지 못하면 supported=false (Poppler 명령줄 도구에는 없다)
  [[nodiscard]] virtual std::vector<std::string> annots(const Path& pdf, const Path& scratch,
                                                        pp::Result* result, bool* supported) const {
    (void)pdf;
    (void)scratch;
    if (result) *result = {true, {}};
    if (supported) *supported = false;
    return {};
  }
  // 글꼴 목록(pdffonts)·문법 경고를 낼 수 있는가 (Poppler 만)
  [[nodiscard]] virtual bool lists_fonts() const { return false; }
  // 자간(Tc)을 넓힌 줄을 글자마다 띄어 추출하는가 — PDFKit 은 원본 파일도 "C h a r s p a c e d" 로
  // 뽑는다(엔진 고유 동작). 그런 엔진은 공백을 모두 지우고 비교한다 (단어 그대로인지는 Poppler 가
  // 본다, #79)
  [[nodiscard]] virtual bool splits_spaced_letters() const { return false; }
  // ASCII 가 아닌 열기 암호(한글 등)로 풀 수 있는가 (#191) — 규격(R6 = UTF-8)대로면 참. PDFKit 은
  // 못 푼다(macOS 26.6 실측, Apple 한계)
  [[nodiscard]] virtual bool opens_non_ascii_passwords() const { return true; }
};

class PopplerEngine final : public Engine {
 public:
  std::string_view name() const override { return "poppler"; }
  bool available(const Path& scratch) const override { return pp::available(scratch); }
  std::string version(const Path& scratch) const override { return pp::version(scratch); }
  const char* required_env() const override { return "ONPDF_POPPLER_REQUIRED"; }
  std::string install_hint() const override {
    return "poppler-utils not installed (brew install poppler / apt install poppler-utils)";
  }
  Bitmap render(const Path& pdf, int page, int dpi, const Path& scratch, pp::Result* result,
                std::string_view password) const override {
    return pp::render(pdf, page, dpi, scratch, result, password);
  }
  std::string text(const Path& pdf, int page, const Path& scratch, pp::Result* result,
                   std::string_view password) const override {
    return pp::text(pdf, page, scratch, result, password);
  }
  // "Encrypted:       yes (print:yes copy:no change:yes addNotes:yes algorithm:AES-256)"
  EnginePermissions permissions(const Path& pdf, std::string_view password,
                                const Path& scratch) const override {
    EnginePermissions out;
    pp::Result result;
    // PDFKit unlockWithPassword 처럼 어느 암호든: 사용자(-upw)로 안 열리면 권한 암호(-opw)로
    std::string info = pp::info(pdf, password, scratch, &result);
    if (!result.ok && !password.empty()) info = pp::info(pdf, password, scratch, &result, true);
    out.opened = result.ok;
    const auto at = info.find("Encrypted:");
    if (at == std::string::npos) return out;
    out.detail = info.substr(at, info.find('\n', at) - at);
    out.encrypted = out.detail.find("yes") != std::string::npos;
    out.copy = out.detail.find("copy:no") == std::string::npos;
    out.print = out.detail.find("print:no") == std::string::npos;
    return out;
  }
  // 정상 저장본 측정 최대: 평균 0.96·최대 50.7 (#173 03-qa)
  Limits limits() const override { return {2.0, 80.0}; }
  // pdftohtml -xml 의 <outline> 중첩 = 깊이, <item page="N">제목</item>
  std::vector<std::string> outline(const Path& pdf, const Path& scratch,
                                   pp::Result* result) const override {
    const bool ok = pp::run("pdftohtml -xml -i -stdout -q " + pp::quoted(pdf), scratch / "pp.xml",
                            scratch / "pp.err");
    if (result) *result = {ok, pp::read_text(scratch / "pp.err")};
    std::vector<std::string> out;
    const std::string xml = pp::read_text(scratch / "pp.xml");
    int depth = -1;
    for (std::size_t at = xml.find("<outline"); at != std::string::npos;) {
      if (xml.compare(at, 9, "<outline>") == 0) {
        ++depth;
        at += 9;
      } else if (xml.compare(at, 10, "</outline>") == 0) {
        --depth;
        at += 10;
      } else if (xml.compare(at, 5, "<item") == 0) {
        const auto close = xml.find('>', at);
        const auto end = xml.find("</item>", close);
        if (close == std::string::npos || end == std::string::npos) break;
        const std::string tag = xml.substr(at, close - at);
        std::string page = "-";
        if (const auto p = tag.find("page=\""); p != std::string::npos)
          page = tag.substr(p + 6, tag.find('"', p + 6) - (p + 6));
        out.push_back(std::to_string(depth) + "|" +
                      unescape(xml.substr(close + 1, end - close - 1)) + "|" + page);
        at = end + 7;
      } else {
        ++at;
      }
      const auto next =
          std::min({xml.find("<outline", at), xml.find("</outline>", at), xml.find("<item", at)});
      at = next;
    }
    return out;
  }

 private:
  static std::string unescape(std::string s) {
    const std::pair<const char*, const char*> entities[] = {{"&lt;", "<"},    {"&gt;", ">"},
                                                            {"&quot;", "\""}, {"&#39;", "'"},
                                                            {"&apos;", "'"},  {"&amp;", "&"}};
    for (const auto& [from, to] : entities)
      for (auto at = s.find(from); at != std::string::npos; at = s.find(from, at + 1))
        s.replace(at, std::strlen(from), to);
    return s;
  }

 public:
  bool lists_fonts() const override { return true; }
};

class CoreGraphicsEngine final : public Engine {
 public:
  std::string_view name() const override { return "coregraphics"; }
  bool available(const Path& scratch) const override {
    return !tool().empty() &&
           pp::run(pp::quoted(tool()) + " --version", scratch / "cg.out", scratch / "cg.err");
  }
  std::string version(const Path& scratch) const override {
    pp::run(pp::quoted(tool()) + " --version", scratch / "cg.out", scratch / "cg.err");
    const std::string text = pp::read_text(scratch / "cg.out");
    return text.substr(0, text.find('\n'));
  }
  const char* required_env() const override { return "ONPDF_COREGRAPHICS_REQUIRED"; }
  std::string install_hint() const override {
    return "CoreGraphics tool not built (macOS only — onpdf_cg_tool)";
  }
  Bitmap render(const Path& pdf, int page, int dpi, const Path& scratch, pp::Result* result,
                std::string_view password) const override {
    const Path png = scratch / "cg.png";
    std::filesystem::remove(png);
    const bool ok =
        pp::run(pp::quoted(tool()) + " render " + pp::quoted(pdf) + " " + std::to_string(page) +
                    " " + std::to_string(dpi) + " " + pp::quoted(png) + password_arg(password),
                scratch / "cg.out", scratch / "cg.err");
    if (result) *result = {ok, pp::read_text(scratch / "cg.err")};
    if (!ok) return {};
    auto bitmap = image::read_png(png);
    return bitmap ? std::move(*bitmap) : Bitmap{};
  }
  std::string text(const Path& pdf, int page, const Path& scratch, pp::Result* result,
                   std::string_view password) const override {
    const bool ok = pp::run(pp::quoted(tool()) + " text " + pp::quoted(pdf) + " " +
                                std::to_string(page) + password_arg(password),
                            scratch / "cg.txt", scratch / "cg.err");
    if (result) *result = {ok, pp::read_text(scratch / "cg.err")};
    return pp::read_text(scratch / "cg.txt");
  }
  // "encrypted=1 locked=0 copy=0 print=1"
  EnginePermissions permissions(const Path& pdf, std::string_view password,
                                const Path& scratch) const override {
    EnginePermissions out;
    if (!pp::run(pp::quoted(tool()) + " info " + pp::quoted(pdf) + password_arg(password),
                 scratch / "cg.info", scratch / "cg.err"))
      return out;
    out.detail = pp::read_text(scratch / "cg.info");
    const auto flag = [&](std::string_view key) {
      return out.detail.find(std::string(key) + "=1") != std::string::npos;
    };
    out.opened = !flag("locked");
    out.encrypted = flag("encrypted");
    out.copy = flag("copy");
    out.print = flag("print");
    return out;
  }
  // 정상 저장본 측정 최대(macOS 26.6): 평균 1.28(이미지)·최대 73.5(메모 아이콘 — NoZoom 아이콘을
  // PDFKit 이 몇 px 옮겨 그린다). 주석을 통째로 빠뜨리면 최대 106 (03-qa)
  Limits limits() const override { return {2.0, 90.0}; }
  bool splits_spaced_letters() const override { return true; }
  bool opens_non_ascii_passwords() const override { return false; }
  std::vector<std::string> outline(const Path& pdf, const Path& scratch,
                                   pp::Result* result) const override {
    return run_lines("outline", pdf, scratch, result);
  }
  std::vector<std::string> annots(const Path& pdf, const Path& scratch, pp::Result* result,
                                  bool* supported) const override {
    if (supported) *supported = true;
    return run_lines("annots", pdf, scratch, result);
  }

 private:
  static Path tool() { return Path(ONPDF_CG_TOOL); }
  // 도구의 줄 단위 출력(outline·annots)을 줄 목록으로
  static std::vector<std::string> run_lines(const char* command, const Path& pdf,
                                            const Path& scratch, pp::Result* result) {
    const Path out_path = scratch / (std::string("cg.") + command);
    const bool ok = pp::run(pp::quoted(tool()) + " " + command + " " + pp::quoted(pdf), out_path,
                            scratch / "cg.err");
    if (result) *result = {ok, pp::read_text(scratch / "cg.err")};
    std::vector<std::string> out;
    const std::string text = pp::read_text(out_path);
    for (std::size_t at = 0; at < text.size();) {
      const auto end = text.find('\n', at);
      if (end == std::string::npos) break;
      out.push_back(text.substr(at, end - at));
      at = end + 1;
    }
    return out;
  }
  static std::string password_arg(std::string_view password) {
    return password.empty() ? std::string() : " --password " + pp::shell_quoted(password);
  }
};

inline const Engine& engine_named(std::string_view name) {
  static const PopplerEngine poppler;
  static const CoreGraphicsEngine coregraphics;
  if (name == coregraphics.name()) return coregraphics;
  return poppler;
}

// 연속 공백·개행·탭·NBSP(U+00A0)·폼 피드를 공백 하나로 — 엔진마다 줄바꿈·단어 간격 규칙이 다르다
inline std::string normalize_space(std::string_view text) {
  std::string out;
  bool space = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    bool blank = c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f';
    if (c == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0xA0) {
      blank = true;
      ++i;
    }
    if (blank) {
      space = !out.empty();
      continue;
    }
    if (space) out.push_back(' ');
    space = false;
    out.push_back(static_cast<char>(c));
  }
  return out;
}

// 공백류를 모두 지운다 (splits_spaced_letters 엔진의 비교용)
inline std::string strip_space(std::string_view text) {
  std::string out = normalize_space(text);
  std::erase(out, ' ');
  return out;
}

}  // namespace onpdf::test::compat

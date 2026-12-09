#pragma once

// 독립 엔진(Poppler) 호환 검사 보조 (#173): v1.0 QA 체크리스트 E 절(타 뷰어 표시)의 저장본을
// PDFium·qpdf 와 다른 구현으로 렌더·추출·글꼴 확인한다. Poppler 는 CI 의 apt
// 도구(poppler-utils)이지 제품 의존성이 아니다 — 명령줄 도구를 std::system 으로 부른다. 경로는
// ScopedTempDir(ASCII) 아래의 ASCII 이름만 쓰므로 셸 인용에 따옴표면 충분하다

#include "onpdf/core/bitmap.h"
#include "onpdf/core/image/png_io.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace onpdf::test::poppler {

inline std::string read_text(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

inline std::string quoted(const std::filesystem::path& path) {
  return "\"" + path.string() + "\"";
}

// 임의 문자열(암호 등)을 POSIX 셸 인자로 — 작은따옴표 안에서는 ' 만 특별하다 (#191). 엔진 도구는
// macOS·Linux 에서만 있다 (Windows 는 compat 엔진이 SKIP)
inline std::string shell_quoted(std::string_view text) {
  std::string out = "'";
  for (char c : text) {
    if (c == '\'') {
      out += "'\\''";
    } else {
      out += c;
    }
  }
  return out + "'";
}

// 비어 있지 않으면 " -upw '<암호>'" (Poppler 사용자 암호)
inline std::string user_password_arg(std::string_view password) {
  return password.empty() ? std::string() : " -upw " + shell_quoted(password);
}

// 명령을 실행해 표준 출력·오류를 파일로 받는다. 종료 코드 0 이면 참
inline bool run(const std::string& command, const std::filesystem::path& out,
                const std::filesystem::path& err) {
  const std::string full = command + " > " + quoted(out) + " 2> " + quoted(err);
  return std::system(full.c_str()) == 0;
}

// pdftoppm·pdftotext·pdffonts 가 모두 있는가 (-v 는 오류 출력으로 판을 찍고 0 으로 끝난다)
inline bool available(const std::filesystem::path& scratch) {
  for (const char* tool : {"pdftoppm", "pdftotext", "pdffonts"}) {
    if (!run(std::string(tool) + " -v", scratch / "v.out", scratch / "v.err")) return false;
  }
  return true;
}

inline std::string version(const std::filesystem::path& scratch) {
  run("pdftoppm -v", scratch / "v.out", scratch / "v.err");
  const std::string text = read_text(scratch / "v.err");
  return text.substr(0, text.find('\n'));
}

// Poppler 가 낸 문법 오류·경고 줄 (정상 파일이면 비어 있어야 한다)
inline std::vector<std::string> syntax_problems(const std::string& stderr_text) {
  std::vector<std::string> out;
  std::istringstream lines(stderr_text);
  for (std::string line; std::getline(lines, line);) {
    if (line.find("Syntax Error") != std::string::npos ||
        line.find("Syntax Warning") != std::string::npos ||
        line.find("Internal Error") != std::string::npos)
      out.push_back(line);
  }
  return out;
}

struct Font {
  std::string name;
  std::string type;
  std::string encoding;
  bool embedded = false;
  bool subset = false;
  bool unicode = false;
};

struct Result {
  bool ok = false;
  std::string stderr_text;
};

// pdffonts 표: 두 번째 줄의 대시 묶음이 열 폭을 정한다 (이름에 공백이 있을 수 있다)
inline std::vector<Font> parse_fonts(const std::string& table) {
  std::vector<std::string> lines;
  std::istringstream in(table);
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  std::vector<Font> fonts;
  if (lines.size() < 2) return fonts;
  std::vector<std::pair<std::size_t, std::size_t>> columns;  // [시작, 끝)
  const std::string& dashes = lines[1];
  for (std::size_t i = 0; i < dashes.size();) {
    if (dashes[i] != '-') {
      ++i;
      continue;
    }
    const std::size_t start = i;
    while (i < dashes.size() && dashes[i] == '-') ++i;
    columns.emplace_back(start, i);
  }
  if (columns.size() < 6) return fonts;
  auto cell = [](const std::string& line, std::pair<std::size_t, std::size_t> c, bool last) {
    if (c.first >= line.size()) return std::string();
    std::string s = line.substr(c.first, last ? std::string::npos : c.second - c.first);
    s.erase(s.find_last_not_of(' ') + 1);
    s.erase(0, s.find_first_not_of(' ') == std::string::npos ? s.size() : s.find_first_not_of(' '));
    return s;
  };
  for (std::size_t r = 2; r < lines.size(); ++r) {
    if (lines[r].empty()) continue;
    Font f;
    f.name = cell(lines[r], columns[0], false);
    f.type = cell(lines[r], columns[1], false);
    f.encoding = cell(lines[r], columns[2], false);
    f.embedded = cell(lines[r], columns[3], false) == "yes";
    f.subset = cell(lines[r], columns[4], false) == "yes";
    f.unicode = cell(lines[r], columns[5], false) == "yes";
    fonts.push_back(std::move(f));
  }
  return fonts;
}

inline std::vector<Font> fonts(const std::filesystem::path& pdf,
                               const std::filesystem::path& scratch, Result* result) {
  const bool ok = run("pdffonts " + quoted(pdf), scratch / "fonts.out", scratch / "fonts.err");
  if (result) *result = {ok, read_text(scratch / "fonts.err")};
  return parse_fonts(read_text(scratch / "fonts.out"));
}

// 쪽(1부터)의 텍스트, UTF-8
inline std::string text(const std::filesystem::path& pdf, int page,
                        const std::filesystem::path& scratch, Result* result,
                        std::string_view password = {}) {
  const auto out = scratch / "text.txt";
  std::filesystem::remove(out);
  const std::string p = std::to_string(page);
  const bool ok = run("pdftotext -enc UTF-8" + user_password_arg(password) + " -f " + p + " -l " +
                          p + " " + quoted(pdf) + " " + quoted(out),
                      scratch / "text.out", scratch / "text.err");
  if (result) *result = {ok, read_text(scratch / "text.err")};
  return read_text(out);
}

// 쪽(1부터)을 dpi 로 렌더 (BGRA). 실패하면 빈 비트맵
inline Bitmap render(const std::filesystem::path& pdf, int page, int dpi,
                     const std::filesystem::path& scratch, Result* result,
                     std::string_view password = {}) {
  const auto prefix = scratch / "page";
  std::filesystem::remove(scratch / "page.png");
  const std::string p = std::to_string(page);
  const bool ok = run("pdftoppm -png -singlefile -cropbox" + user_password_arg(password) + " -r " +
                          std::to_string(dpi) + " -f " + p + " -l " + p + " " + quoted(pdf) + " " +
                          quoted(prefix),
                      scratch / "ppm.out", scratch / "ppm.err");
  if (result) *result = {ok, read_text(scratch / "ppm.err")};
  if (!ok) return {};
  auto png = image::read_png(scratch / "page.png");
  return png ? std::move(*png) : Bitmap{};
}

// pdfinfo 출력. owner 면 password 를 권한(소유자) 암호(-opw)로, 아니면 사용자 암호(-upw)로.
// 실패하면 빈 문자열
inline std::string info(const std::filesystem::path& pdf, std::string_view password,
                        const std::filesystem::path& scratch, Result* result, bool owner = false) {
  const std::string arg = password.empty() ? std::string()
                          : owner          ? " -opw " + shell_quoted(password)
                                           : user_password_arg(password);
  const bool ok =
      run("pdfinfo" + arg + " " + quoted(pdf), scratch / "info.out", scratch / "info.err");
  if (result) *result = {ok, read_text(scratch / "info.err")};
  return ok ? read_text(scratch / "info.out") : std::string();
}

// ---------------------------------------------------------------- 비교

inline int gray_at(const Bitmap& b, int x, int y) {
  const std::uint8_t* p = b.row(y) + 4 * x;  // BGRA
  return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
}

struct BlockDiff {
  double mean = 0.0;  // 블록 평균 회색의 절대 차 평균 (0~255)
  double max = 0.0;
  int width_delta = 0;  // 크기 차 (px)
  int height_delta = 0;
};

// 엔진 간 안티에일리어싱·힌팅 차이를 견디도록 block×block 평균끼리 비교. 크기가 1~2px 다르면 겹치는
// 부분만
inline BlockDiff block_diff(const Bitmap& a, const Bitmap& b, int block = 8) {
  BlockDiff d;
  d.width_delta = a.width - b.width;
  d.height_delta = a.height - b.height;
  const int w = std::min(a.width, b.width), h = std::min(a.height, b.height);
  double sum = 0.0;
  int count = 0;
  for (int by = 0; by + block <= h; by += block) {
    for (int bx = 0; bx + block <= w; bx += block) {
      long sa = 0, sb = 0;
      for (int y = by; y < by + block; ++y)
        for (int x = bx; x < bx + block; ++x) {
          sa += gray_at(a, x, y);
          sb += gray_at(b, x, y);
        }
      const double diff = std::abs(static_cast<double>(sa - sb)) / (block * block);
      sum += diff;
      d.max = std::max(d.max, diff);
      ++count;
    }
  }
  d.mean = count > 0 ? sum / count : 0.0;
  return d;
}

// 픽셀 사각형 안의 잉크(회색 < 160) 픽셀 수
inline int ink(const Bitmap& b, int x0, int y0, int x1, int y1) {
  int n = 0;
  for (int y = std::max(0, y0); y < std::min(b.height, y1); ++y)
    for (int x = std::max(0, x0); x < std::min(b.width, x1); ++x) n += gray_at(b, x, y) < 160;
  return n;
}

}  // namespace onpdf::test::poppler

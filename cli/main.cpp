// onpdf_cli — 렌더·검증용 명령줄 도구.
//   onpdf_cli info   <in.pdf>
//   onpdf_cli render <in.pdf> <out.png> [--page N] [--scale S] [--rotate 0|90|180|270]

#include "onpdf/core/engine/compress.h"
#include "onpdf/core/engine/new_document.h"
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/engine/structure.h"
#include "onpdf/core/image/png_io.h"
#include "onpdf/core/page_ranges.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/core/view/page_layout.h"
#include "onpdf/core/view/tile.h"
#include "onpdf/core/view/tile_cache.h"
#include "onpdf/core/view/tile_scheduler.h"
#include "onpdf/core/view/tile_source.h"
#include "onpdf/edit/new_document.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using onpdf::engine::PdfiumDocument;
using onpdf::engine::RenderOptions;

int usage() {
  std::fputs(
      "usage:\n"
      "  onpdf_cli info   <in.pdf> [--password PW]\n"
      "  onpdf_cli render <in.pdf> <out.png> [--page N] [--scale S] [--rotate R] [--print] "
      "[--password PW]\n"
      "  onpdf_cli tiles  <in.pdf> <out-dir> [--page N] [--scale S] [--password PW]\n"
      "  onpdf_cli text   <in.pdf> [--page N] [--password PW]   (chars/lines/links + extracted "
      "text)\n"
      "                   (writes 512px tile PNGs, stitched.png and full.png)\n"
      "  onpdf_cli search <in.pdf> <query> [--case] [--word] [--password PW]\n"
      "  onpdf_cli outline <in.pdf> [--password PW]\n"
      "  onpdf_cli merge  <out.pdf> <in.pdf>... [--password PW]      (첫 파일의 목차·폼 유지)\n"
      "  onpdf_cli split  <in.pdf> <out-dir> (--every N | --ranges \"1-3,5\" | --each) [--pattern "
      "NAME-%d.pdf] [--password PW]\n"
      "  onpdf_cli check  <in.pdf> [--password PW]                   (qpdf 구조 검사, 경고는 "
      "출력하고 0)\n"
      "  onpdf_cli repair <in.pdf> <out.pdf> [--password PW]         (qpdf 복구 재작성으로 깨끗한 "
      "사본 — 원본 불변 #281)\n"
      "  onpdf_cli compress <in.pdf> <out.pdf> [--level lossless|balanced|small] [--password PW]\n"
      "                   (용량 줄인 사본 — 원본 불변 #473. 균형 225→150dpi·최소 144→96dpi JPEG)\n"
      "  onpdf_cli new    <out.pdf> [--pages N] [--size a4|letter|legal|a5|a3] [--landscape]\n"
      "                   (빈 쪽으로 된 새 PDF #351)\n"
      "  onpdf_cli protect <in.pdf> <out.pdf> [--user U] [--owner O] [--print full|low|none]\n"
      "                   [--no-copy] [--no-modify] [--no-annotate] [--no-forms] [--no-assemble]\n"
      "                   [--password PW]   (AES-256 암호·권한. 입력 암호는 권한 암호)\n"
      "  onpdf_cli unprotect <in.pdf> <out.pdf> --password PW        (권한 암호로 암호 해제)\n"
      "  onpdf_cli redact <in.pdf> <out.pdf> --rect PAGE:X,Y,W,H [--rect ...] [--cover RRGGBB]\n"
      "                   [--keep-images] [--password PW]   (PAGE 는 1부터, 쪽 포인트 왼쪽 위 "
      "기준; "
      "글리프·이미지를\n"
      "                   파일에서 지우고 덮개를 그린다 #207)\n"
      "  onpdf_cli bench  <in.pdf> [--page N] [--scale S] [--viewport WxH] [--no-page-cache]\n"
      "                   [--no-save] [--password PW]   (열기·첫 화면·스크롤·저장 시간 ms #374)\n"
      "  merge·split·repair·compress 결과 보안 (#195): --keep-security (첫/원본 파일의 암호화 그대로) "
      "또는\n"
      "                   protect 와 같은 --user/--owner/--print/--no-* (없으면 평문)\n"
      "  암호는 UTF-8 바이트 그대로 쓴다(qpdf 와 같다). 앱은 규격의 SASLprep(전각 → ASCII 등)을\n"
      "  거친다 (#204)\n",
      stderr);
  return 2;
}

int fail(const onpdf::Error& e) {
  std::fprintf(stderr, "error: %s: %s\n", onpdf::to_string(e.code), e.message.c_str());
  return 1;
}

template <class T>
bool parse_number(std::string_view text, T& out) {
  const char* begin = text.data();
  const char* end = begin + text.size();
  auto [ptr, ec] = std::from_chars(begin, end, out);
  return ec == std::errc{} && ptr == end;
}

struct Args {
  std::string command;
  std::vector<std::string> positional;
  int page = 0;
  float scale = 1.0f;
  int rotate = 0;
  std::string password;
  bool match_case = false;
  bool whole_word = false;
  bool printing = false;
  int every = 0;
  int new_pages = 1;         // new: 쪽 수
  std::string paper = "a4";  // new: a4|letter|legal|a5|a3
  onpdf::engine::CompressLevel compress_level = onpdf::engine::CompressLevel::kBalanced;
  bool landscape = false;    // new
  std::string ranges;
  bool each = false;
  std::string pattern;
  // protect (#181)
  std::string user_password;
  std::string owner_password;
  onpdf::engine::SecurityPermissions permissions;
  bool keep_security = false;  // merge·split (#195)
  // redact (#207)
  std::vector<onpdf::engine::RedactionMark> rects;
  onpdf::engine::RedactionOptions redaction;
  // bench (#374)
  int viewport_w = 1600;
  int viewport_h = 900;
  bool page_cache = true;
  bool bench_save = true;
};

// "PAGE:X,Y,W,H" (쪽은 1부터)
bool parse_rect(std::string_view v, onpdf::engine::RedactionMark& mark) {
  const auto colon = v.find(':');
  if (colon == std::string_view::npos) return false;
  int page = 0;
  if (!parse_number(v.substr(0, colon), page) || page < 1) return false;
  double nums[4];
  std::string_view rest = v.substr(colon + 1);
  for (int k = 0; k < 4; ++k) {
    const auto comma = rest.find(',');
    const std::string_view part = k < 3 ? rest.substr(0, comma) : rest;
    if (k < 3 && comma == std::string_view::npos) return false;
    try {
      nums[k] = std::stod(std::string(part));
    } catch (...) {
      return false;
    }
    if (!std::isfinite(nums[k])) return false;
    if (k < 3) rest = rest.substr(comma + 1);
  }
  mark.page = page - 1;
  mark.rect = {nums[0], nums[1], nums[2], nums[3]};
  return mark.rect.w > 0 && mark.rect.h > 0;
}

bool parse_color(std::string_view v, onpdf::engine::Color& color) {
  if (v.size() != 6) return false;
  unsigned value = 0;
  const auto r = std::from_chars(v.data(), v.data() + v.size(), value, 16);
  if (r.ec != std::errc{} || r.ptr != v.data() + v.size()) return false;
  color = {static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>((value >> 8) & 0xFF),
           static_cast<std::uint8_t>(value & 0xFF), 255};
  return true;
}

bool parse_args(int argc, char** argv, Args& args) {
  if (argc < 2) return false;
  args.command = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string_view a = argv[i];
    auto next = [&](std::string_view& value) {
      if (i + 1 >= argc) return false;
      value = argv[++i];
      return true;
    };
    std::string_view v;
    if (a == "--page") {
      if (!next(v) || !parse_number(v, args.page)) return false;
    } else if (a == "--scale") {
      if (!next(v)) return false;
      try {
        args.scale = std::stof(std::string(v));
      } catch (...) {
        return false;
      }
    } else if (a == "--rotate") {
      if (!next(v) || !parse_number(v, args.rotate)) return false;
    } else if (a == "--case") {
      args.match_case = true;
    } else if (a == "--word") {
      args.whole_word = true;
    } else if (a == "--print" && args.command == "render") {
      // 렌더 전용(FPDF_PRINTING). 조건 없이 받으면 아래 보안용 --print full|low|none 분기가
      // 영영 실행되지 않는다 (#283)
      args.printing = true;
    } else if (a == "--password") {
      if (!next(v)) return false;
      args.password = std::string(v);
    } else if (a == "--every") {
      if (!next(v) || !parse_number(v, args.every)) return false;
    } else if (a == "--ranges") {
      if (!next(v)) return false;
      args.ranges = std::string(v);
    } else if (a == "--pages") {
      if (!next(v) || !parse_number(v, args.new_pages)) return false;
    } else if (a == "--size") {
      if (!next(v)) return false;
      args.paper = std::string(v);
    } else if (a == "--level") {
      if (!next(v)) return false;
      const auto level = onpdf::engine::parse_compress_level(v);
      if (!level) return false;
      args.compress_level = *level;
    } else if (a == "--landscape") {
      args.landscape = true;
    } else if (a == "--each") {
      args.each = true;
    } else if (a == "--pattern") {
      if (!next(v)) return false;
      args.pattern = std::string(v);
    } else if (a == "--user") {
      if (!next(v)) return false;
      args.user_password = std::string(v);
    } else if (a == "--owner") {
      if (!next(v)) return false;
      args.owner_password = std::string(v);
    } else if (a == "--keep-security") {
      args.keep_security = true;
    } else if (a == "--rect") {
      onpdf::engine::RedactionMark mark;
      if (!next(v) || !parse_rect(v, mark)) return false;
      args.rects.push_back(mark);
    } else if (a == "--cover") {
      if (!next(v) || !parse_color(v, args.redaction.cover)) return false;
    } else if (a == "--keep-images") {
      args.redaction.remove_images = false;
    } else if (a == "--print" && (args.command == "protect" || args.command == "merge" ||
                                  args.command == "split" || args.command == "repair" ||
                                  args.command == "compress")) {
      if (!next(v)) return false;
      using onpdf::engine::PrintPermission;
      if (v == "full") {
        args.permissions.print = PrintPermission::kFull;
      } else if (v == "low") {
        args.permissions.print = PrintPermission::kLowResolution;
      } else if (v == "none") {
        args.permissions.print = PrintPermission::kNone;
      } else {
        return false;
      }
    } else if (a == "--viewport") {
      if (!next(v)) return false;
      const auto x = v.find('x');
      if (x == std::string_view::npos || !parse_number(v.substr(0, x), args.viewport_w) ||
          !parse_number(v.substr(x + 1), args.viewport_h) || args.viewport_w <= 0 ||
          args.viewport_h <= 0)
        return false;
    } else if (a == "--no-page-cache") {
      args.page_cache = false;
    } else if (a == "--no-save") {
      args.bench_save = false;
    } else if (a == "--no-copy") {
      args.permissions.copy = false;
    } else if (a == "--no-modify") {
      args.permissions.modify = false;
    } else if (a == "--no-annotate") {
      args.permissions.annotate = false;
    } else if (a == "--no-forms") {
      args.permissions.fill_forms = false;
    } else if (a == "--no-assemble") {
      args.permissions.assemble = false;
    } else if (a.starts_with("--")) {
      return false;
    } else {
      args.positional.emplace_back(a);
    }
  }
  return true;
}

int cmd_info(const Args& args) {
  if (args.positional.size() != 1) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  const int count = doc->page_count();
  std::printf("file: %s\npages: %d\n", args.positional[0].c_str(), count);
  for (int i = 0; i < count; ++i) {
    auto size = doc->page_size(i);
    if (!size) return fail(size.error());
    std::printf("  page %d: %.2f x %.2f pt\n", i, size->width, size->height);
  }
  for (const auto& hazard : doc->render_hazards()) {  // 렌더 위험 (#121). detail 에 1 기준 쪽 번호
    std::printf("hazard: %s (%s)\n", hazard.detail.c_str(), to_string(hazard.kind));
  }
  auto print = doc->print_preferences();
  if (!print) return fail(print.error());
  std::string ranges;
  for (const auto& [first, last] : print->page_ranges) {
    if (!ranges.empty()) ranges += ",";
    ranges += std::to_string(first + 1) + "-" + std::to_string(last + 1);
  }
  const char* duplex = "-";
  switch (print->duplex) {
    case onpdf::view::Duplex::kSimplex:
      duplex = "simplex";
      break;
    case onpdf::view::Duplex::kFlipShortEdge:
      duplex = "short-edge";
      break;
    case onpdf::view::Duplex::kFlipLongEdge:
      duplex = "long-edge";
      break;
    case onpdf::view::Duplex::kUndefined:
      break;
  }
  std::printf("print: %s · scaling %s · copies %d · ranges %s · duplex %s\n",
              !print->allowed ? "denied" : (print->high_quality ? "allowed" : "low-res only"),
              print->no_scaling ? "none" : "default", print->copies,
              ranges.empty() ? "all" : ranges.c_str(), duplex);
  return 0;
}

int cmd_render(const Args& args) {
  if (args.positional.size() != 2) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());

  RenderOptions options;
  options.scale = args.scale;
  options.rotation = args.rotate;
  options.printing = args.printing;
  auto bitmap = doc->render_page(args.page, options);
  if (!bitmap) return fail(bitmap.error());

  auto written = onpdf::image::write_png(*bitmap, onpdf::path_from_utf8(args.positional[1]));
  if (!written) return fail(written.error());
  std::printf("rendered page %d -> %s (%d x %d)\n", args.page, args.positional[1].c_str(),
              bitmap->width, bitmap->height);
  return 0;
}

int cmd_tiles(const Args& args) {
  if (args.positional.size() != 2) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  auto size = doc->page_size(args.page);
  if (!size) return fail(size.error());

  const std::filesystem::path out_dir = onpdf::path_from_utf8(args.positional[1]);
  std::error_code ec;
  std::filesystem::create_directories(out_dir, ec);
  if (ec) {
    std::fprintf(stderr, "error: cannot create %s\n", args.positional[1].c_str());
    return 1;
  }
  const int scale_q = onpdf::view::quantize_scale(args.scale);
  const onpdf::Size px = onpdf::view::page_pixel_size(*size, scale_q);
  onpdf::Bitmap stitched;
  stitched.width = static_cast<int>(px.w);
  stitched.height = static_cast<int>(px.h);
  stitched.stride = stitched.width * 4;
  stitched.pixels.assign(
      static_cast<std::size_t>(stitched.stride) * static_cast<std::size_t>(stitched.height), 255);

  onpdf::view::SyncTileSource source(*doc);
  int count = 0;
  int failed = 0;
  for (int ty = 0; ty < onpdf::view::tiles_across(px.h); ++ty) {
    for (int tx = 0; tx < onpdf::view::tiles_across(px.w); ++tx) {
      const onpdf::view::TileKey key{args.page, scale_q, tx, ty};
      source.request({key, *size}, onpdf::engine::Priority::kHigh,
                     [&](const onpdf::view::TileKey&, onpdf::Result<onpdf::Bitmap> r) {
                       if (!r) {
                         ++failed;
                         return;
                       }
                       const onpdf::Rect rect = onpdf::view::tile_rect_px(key, *size);
                       for (int y = 0; y < r->height; ++y) {
                         std::memcpy(stitched.pixels.data() +
                                         static_cast<std::size_t>(static_cast<int>(rect.y) + y) *
                                             static_cast<std::size_t>(stitched.stride) +
                                         static_cast<std::size_t>(rect.x) * 4,
                                     r->row(y), static_cast<std::size_t>(r->width) * 4);
                       }
                       const auto name =
                           "tile-" + std::to_string(tx) + "-" + std::to_string(ty) + ".png";
                       if (!onpdf::image::write_png(*r, out_dir / name)) ++failed;
                       ++count;
                     });
    }
  }
  auto written = onpdf::image::write_png(stitched, out_dir / "stitched.png");
  if (!written) return fail(written.error());
  // 비교용: 쪽 전체를 한 영역으로 렌더
  onpdf::engine::RenderOptions full_opts;
  full_opts.scale = static_cast<float>(onpdf::view::dequantize_scale(scale_q));
  auto full = doc->render_region(args.page, full_opts, onpdf::Rect{0, 0, px.w, px.h});
  if (full) (void)onpdf::image::write_png(*full, out_dir / "full.png");
  std::printf("page %d @%.3f: %d tiles (%d failed) -> %s\n", args.page,
              onpdf::view::dequantize_scale(scale_q), count, failed, args.positional[1].c_str());
  return failed == 0 ? 0 : 1;
}

int cmd_text(const Args& args) {
  if (args.positional.size() != 1) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  auto index = doc->load_text(args.page);
  if (!index) return fail(index.error());
  std::printf("page %d: chars=%d lines=%zu links=%zu\n", args.page, index->char_count(),
              index->lines.size(), index->links.size());
  auto printable = [](const std::string& raw) {  // 터미널 이스케이프 주입 방지
    std::string out;
    for (char ch : raw) {
      const auto c = static_cast<unsigned char>(ch);
      if (c < 0x20 || c == 0x7F) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\x%02X", c);
        out += buf;
      } else {
        out += static_cast<char>(c);
      }
    }
    return out;
  };
  for (const auto& link : index->links) {
    if (link.kind == onpdf::view::LinkKind::kUri) {
      std::printf("  link uri %s%s\n", printable(link.uri).c_str(),
                  onpdf::view::is_safe_uri(link.uri) ? "" : " (blocked)");
    } else {
      std::printf("  link page %d%s\n", link.page, link.location ? " (with location)" : "");
    }
  }
  const std::string text = index->all_text();
  std::fwrite(text.data(), 1, text.size(), stdout);
  if (!text.empty() && text.back() != '\n') std::printf("\n");
  return 0;
}

int cmd_search(const Args& args) {
  if (args.positional.size() != 2) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  onpdf::view::SearchOptions options;
  options.match_case = args.match_case;
  options.whole_word = args.whole_word;
  const std::string query = onpdf::view::normalize_query(args.positional[1]);
  if (query.empty()) {
    std::fprintf(stderr, "error: empty query\n");
    return 2;
  }
  std::size_t total = 0;
  for (int page = 0; page < doc->page_count(); ++page) {
    auto r = doc->search_page(page, query, options);
    if (!r) return fail(r.error());
    if (r->ranges.empty()) continue;
    std::printf("page %d: %zu hit(s)\n", page + 1, r->ranges.size());
    auto index = doc->load_text(page);  // 문맥 출력용
    if (!index) return fail(index.error());
    for (const auto& range : r->ranges) {
      const int from = std::max(0, range.start - 20);
      const int to = std::min(index->char_count(), range.end + 20);
      std::string context = index->text({from, to});
      for (char& c : context) {
        if (c == '\n') c = ' ';
      }
      std::printf("  ...%s...\n", context.c_str());
    }
    total += r->ranges.size();
  }
  std::printf("%zu hit(s) for \"%s\"\n", total, query.c_str());
  return 0;
}

int cmd_outline(const Args& args) {
  if (args.positional.size() != 1) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  auto outline = doc->load_outline();
  if (!outline) return fail(outline.error());
  for (const auto& item : outline->items) {
    std::string target = "-";
    if (item.target) {
      target = item.target->kind == onpdf::view::LinkKind::kPage
                   ? "p." + std::to_string(item.target->page + 1)
                   : "uri";
    }
    std::printf("%*s%s%s [%s]\n", item.depth * 2, "", item.open ? "" : "+ ",
                item.title.empty() ? "(untitled)" : item.title.c_str(), target.c_str());
  }
  std::printf("%d item(s)%s%s\n", outline->size(), outline->truncated ? " (truncated)" : "",
              outline->cycle_detected ? " (cycle detected)" : "");
  return 0;
}

}  // namespace

void print_warnings(const onpdf::engine::JobReport& report) {
  for (const auto& w : report.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
}

// 병합: 첫 파일이 주 입력. 임시 → 검사·쪽 수 → 교체
// 병합·분할 결과 보안 (#195): --keep-security 는 source 의 암호화를 그대로, 암호를 주면 새 보안
onpdf::engine::OutputSecurity output_security(const Args& args,
                                              const onpdf::engine::StructureInput& source) {
  using onpdf::engine::OutputSecurity;
  if (args.keep_security) return OutputSecurity::copy(source.path, source.password);
  if (!args.user_password.empty() || !args.owner_password.empty()) {
    onpdf::engine::DocumentSecurity security;
    security.user_password = args.user_password;
    security.owner_password = args.owner_password;
    security.permissions = args.permissions;
    return OutputSecurity::set(std::move(security));
  }
  return OutputSecurity::plain();
}

int cmd_merge(const Args& args) {
  if (args.positional.size() < 2) return usage();
  const auto out = onpdf::path_from_utf8(args.positional[0]);
  std::vector<onpdf::engine::StructureInput> inputs;
  for (std::size_t i = 1; i < args.positional.size(); ++i)
    inputs.push_back({onpdf::path_from_utf8(args.positional[i]), args.password});
  std::vector<std::string> warnings;
  auto saved = onpdf::engine::merge_files_safely(inputs, out, output_security(args, inputs.front()),
                                                 {}, &warnings);
  if (!saved) return fail(saved.error());
  for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
  auto pages = onpdf::engine::QpdfTools::page_count(
      out, output_security(args, inputs.front()).reopen_password());
  std::printf("merged %zu files, %d pages -> %s\n", inputs.size(), pages ? *pages : -1,
              onpdf::path_to_utf8(out).c_str());
  return 0;
}

// 분할: 범위마다 파일 하나. 전부 검증한 뒤 한 번에 교체
int cmd_split(const Args& args) {
  if (args.positional.size() != 2) return usage();
  using onpdf::engine::QpdfTools;
  const onpdf::engine::StructureInput in{onpdf::path_from_utf8(args.positional[0]), args.password};
  const auto dir = onpdf::path_from_utf8(args.positional[1]);
  auto count = QpdfTools::page_count(in.path, in.password);
  if (!count) return fail(count.error());
  std::vector<onpdf::PageRange> ranges;
  if (args.every > 0) {
    ranges = onpdf::ranges_every(args.every, *count);
  } else if (!args.ranges.empty()) {
    auto parsed = onpdf::parse_page_ranges(args.ranges, *count);
    if (!parsed) return fail(parsed.error());
    ranges = std::move(*parsed);
  } else if (args.each) {
    ranges = onpdf::ranges_each(*count);
  } else {
    return usage();
  }
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string stem = onpdf::path_to_utf8(in.path.stem());
  const std::string pattern = args.pattern.empty() ? stem + "-%d.pdf" : args.pattern;
  std::vector<std::filesystem::path> outs;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    outs.push_back(dir / onpdf::path_from_utf8(onpdf::output_name(pattern, static_cast<int>(i) + 1,
                                                                  static_cast<int>(ranges.size()),
                                                                  ranges[i], *count)));
  }
  std::vector<std::string> warnings;
  auto saved =
      onpdf::engine::split_file_safely(in, ranges, outs, output_security(args, in), {}, &warnings);
  if (!saved) return fail(saved.error());
  for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
  for (std::size_t i = 0; i < outs.size(); ++i) {
    std::printf("%s  pages %s\n", onpdf::path_to_utf8(outs[i]).c_str(),
                onpdf::range_text(ranges[i]).c_str());
  }
  std::printf("%zu files\n", outs.size());
  return 0;
}

int cmd_check(const Args& args) {
  if (args.positional.size() != 1) return usage();
  auto report =
      onpdf::engine::QpdfTools::check(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!report) return fail(report.error());
  print_warnings(*report);
  std::printf("ok (%zu warnings)\n", report->warnings.size());
  return 0;
}

// 복구 저장 (#281): 손상 입력을 qpdf 복구 재작성으로 깨끗한 사본으로. 원본·입력 불변.
// 결과 보안은 merge·split 과 같은 플래그 (기본 평문, --keep-security = 입력 암호화 유지)
int cmd_repair(const Args& args) {
  if (args.positional.size() != 2) return usage();
  const onpdf::engine::StructureInput in{onpdf::path_from_utf8(args.positional[0]), args.password};
  const auto out = onpdf::path_from_utf8(args.positional[1]);
  const auto security = output_security(args, in);
  std::vector<std::string> warnings;
  auto saved = onpdf::engine::repair_file_safely(in, out, security, {}, &warnings);
  if (!saved) return fail(saved.error());
  for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
  auto pages = onpdf::engine::QpdfTools::page_count(out, security.reopen_password());
  std::printf("repaired (%zu warnings), %d pages -> %s\n", warnings.size(), pages ? *pages : -1,
              onpdf::path_to_utf8(out).c_str());
  return 0;
}

// 용량 줄인 사본 (#473): 앱의 "용량 줄인 사본 저장" 과 같은 함수. 줄지 않으면 파일을 쓰지 않고
// 종료 코드 0 (대상 불변). 결과 보안은 repair 와 같은 플래그
int cmd_compress(const Args& args) {
  if (args.positional.size() != 2) return usage();
  const onpdf::engine::StructureInput in{onpdf::path_from_utf8(args.positional[0]), args.password};
  const auto out = onpdf::path_from_utf8(args.positional[1]);
  const auto security = output_security(args, in);
  onpdf::engine::CompressOptions options;
  options.level = args.compress_level;
  auto result = onpdf::engine::compress_file_safely(in, out, options, security);
  if (!result) return fail(result.error());
  const auto& r = result->report;
  for (const auto& w : r.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
  std::printf("images %d, recompressed %d (downsampled %d)\n", r.images, r.recompressed,
              r.downsampled);
  for (const auto& [reason, n] : r.skipped) std::printf("  kept %d: %s\n", n, reason.c_str());
  if (r.walk_over_budget) std::printf("  image placement not counted: too many operators\n");
  if (!result->saved) {
    std::printf("not smaller at this level (%ju bytes); no file written\n", r.input_bytes);
    return 0;
  }
  std::printf("%ju -> %ju bytes (%.1f%%) -> %s\n", r.input_bytes, r.output_bytes,
              r.input_bytes ? 100.0 * static_cast<double>(r.output_bytes) /
                                  static_cast<double>(r.input_bytes)
                            : 0.0,
              onpdf::path_to_utf8(out).c_str());
  return 0;
}

// 빈 쪽 PDF 만들기 (#351). 앱의 "새 PDF" 와 같은 함수
int cmd_new(const Args& args) {
  if (args.positional.size() != 1) return usage();
  using onpdf::edit::Paper;
  Paper paper = Paper::kA4;
  if (args.paper == "letter") {
    paper = Paper::kLetter;
  } else if (args.paper == "legal") {
    paper = Paper::kLegal;
  } else if (args.paper == "a5") {
    paper = Paper::kA5;
  } else if (args.paper == "a3") {
    paper = Paper::kA3;
  } else if (args.paper != "a4") {
    return usage();
  }
  const auto out = onpdf::path_from_utf8(args.positional[0]);
  auto saved = onpdf::engine::create_document_safely(
      out, onpdf::edit::blank_pages(paper, args.landscape, args.new_pages));
  if (!saved) return fail(saved.error());
  std::printf("created %d blank page(s) -> %s (%ju bytes)\n", args.new_pages,
              onpdf::path_to_utf8(saved->path).c_str(), static_cast<std::uintmax_t>(saved->bytes));
  return 0;
}

// 보안을 걸거나(protect) 풀어(unprotect) 저장한다 (#181). 입력은 권한(소유자) 암호로 연다
int cmd_security(const Args& args, bool protect) {
  if (args.positional.size() != 2) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  onpdf::engine::SaveOptions options;
  onpdf::engine::DocumentSecurity security;
  if (protect) {
    security.user_password = args.user_password;
    security.owner_password = args.owner_password;
    security.permissions = args.permissions;
    if (!security.encrypted()) {
      std::fputs("error: protect needs --user and/or --owner\n", stderr);
      return 2;
    }
  }
  options.security = security;
  auto saved =
      onpdf::engine::save_document_safely(*doc, onpdf::path_from_utf8(args.positional[1]), options);
  if (!saved) return fail(saved.error());
  std::printf("%s  %s (%ju bytes)\n", onpdf::path_to_utf8(saved->path).c_str(),
              protect ? "protected (AES-256)" : "unprotected",
              static_cast<std::uintmax_t>(saved->bytes));
  return 0;
}

int cmd_redact(const Args& args) {
  if (args.positional.size() != 2 || args.rects.empty()) return usage();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  for (const auto& m : args.rects) {
    if (m.page >= doc->page_count()) {
      std::fprintf(stderr, "error: page %d out of range\n", m.page + 1);
      return 2;
    }
  }
  auto preview = doc->preview_redaction(args.rects, args.redaction);
  if (!preview) return fail(preview.error());
  bool skipped = false;
  for (const auto& m : preview->marks) {
    if (m.skip == onpdf::engine::RedactionSkip::kNone) continue;
    skipped = true;
    std::fprintf(stderr, "error: mark %d (page %d) cannot be redacted: %s\n", m.mark + 1,
                 args.rects[static_cast<std::size_t>(m.mark)].page + 1,
                 onpdf::engine::redaction_skip_name(m.skip));
  }
  if (skipped) return 1;
  auto result = doc->redact(args.rects, args.redaction);
  if (!result) return fail(result.error());
  auto saved =
      onpdf::engine::save_document_safely(*doc, onpdf::path_from_utf8(args.positional[1]), {});
  if (!saved) return fail(saved.error());
  int shared = 0;
  for (const auto& p : result->pages) shared += p.shared_images;
  std::printf("%s  redacted %d glyph(s), %d image(s)%s (%ju bytes)\n",
              onpdf::path_to_utf8(saved->path).c_str(), result->glyphs(), result->images(),
              shared > 0 ? " — shared image XObjects kept in the file" : "",
              static_cast<std::uintmax_t>(saved->bytes));
  return 0;
}

// 성능 측정 (#374): 앱과 같은 배치·스케줄러·타일로 첫 화면과 스크롤 시간을, 쪽 하나를 고친 뒤 저장
// 시간을 잰다. 렌더 자식처럼 쪽 핸들을 보관한다(--no-page-cache 면 끔). Qt 그리기와 프로세스 사이
// 전달은 들어가지 않는다
int cmd_bench(const Args& args) {
  if (args.positional.size() != 1) return usage();
  using Clock = std::chrono::steady_clock;
  const auto ms_since = [](Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
  };
  auto start = Clock::now();
  auto doc = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!doc) return fail(doc.error());
  std::printf("open            %8.1f ms\n", ms_since(start));
  start = Clock::now();
  (void)doc->render_hazards();  // 첫 렌더 전에 한 번 하는 qpdf 스캔 (#121)
  std::printf("scan            %8.1f ms\n", ms_since(start));

  std::vector<onpdf::engine::PageSize> sizes;
  for (int i = 0; i < doc->page_count(); ++i) {
    auto size = doc->page_size(i);
    if (!size) return fail(size.error());
    sizes.push_back(*size);
  }
  if (args.page < 0 || args.page >= doc->page_count()) {
    std::fprintf(stderr, "error: page %d out of range\n", args.page);
    return 2;
  }
  if (args.page_cache) doc->set_render_page_cache(4);
  onpdf::view::PageLayout layout(std::move(sizes));
  layout.set_scale_q(onpdf::view::quantize_scale(args.scale));
  onpdf::view::SyncTileSource source(*doc);
  onpdf::view::TileCache cache;
  onpdf::view::SchedulerOptions scheduling;
  scheduling.prefetch_pages = 0;  // 보이는 것만 잰다
  onpdf::view::TileScheduler scheduler(source, cache, scheduling);
  scheduler.set_layout(&layout);
  double first_ms = -1.0;
  double covered_ms = -1.0;  // 흐리게라도 쪽 전체가 보일 때까지
  scheduler.set_on_tile([&](const onpdf::view::TileKey& key) {
    if (first_ms < 0) first_ms = ms_since(start);
    if (covered_ms < 0 && key.scale_q != layout.scale_q()) covered_ms = ms_since(start);
  });
  const auto show = [&](const char* name, const onpdf::Rect& viewport) {
    first_ms = covered_ms = -1.0;
    const int before = scheduler.stats().requested;
    start = Clock::now();
    scheduler.update(viewport);
    const double all_ms = ms_since(start);
    std::printf("%-15s %8.1f ms  (%d tiles", name, all_ms, scheduler.stats().requested - before);
    if (first_ms >= 0) std::printf(", first %.1f ms", first_ms);
    if (covered_ms >= 0) std::printf(", preview %.1f ms", covered_ms);
    std::printf(")\n");
  };
  const onpdf::Rect page = layout.page_rect(args.page);
  onpdf::Rect viewport{page.x + std::max(0.0, (page.w - args.viewport_w) / 2), page.y,
                       static_cast<double>(args.viewport_w), static_cast<double>(args.viewport_h)};
  show("first view", viewport);
  viewport.y += args.viewport_h;
  show("scroll 1 screen", viewport);
  if (scheduler.stats().failed > 0) {
    std::fprintf(stderr, "error: %d tile(s) failed\n", scheduler.stats().failed);
    return 1;
  }
  if (!args.bench_save) return 0;

  // 저장은 새로 연 문서로: 보관한 핸들은 편집을 모른다
  auto editable = PdfiumDocument::open(onpdf::path_from_utf8(args.positional[0]), args.password);
  if (!editable) return fail(editable.error());
  onpdf::engine::AnnotationSpec note;
  note.kind = onpdf::engine::AnnotationKind::kSquare;
  note.rect = {20, 20, 80, 40};
  note.border_width = 1.0;
  if (auto added = editable->add_annotation(args.page, note); !added) return fail(added.error());
  std::random_device random;
  std::error_code ec;
  const std::filesystem::path out = std::filesystem::temp_directory_path(ec) /
                                    ("onpdf-bench-" + std::to_string(random()) + ".pdf");
  onpdf::engine::SaveOptions options;
  options.incremental = editable->signature_count() > 0;
  int status = 0;
  for (const char* name : {"save (first)", "save (again)"}) {
    start = Clock::now();
    auto saved = onpdf::engine::save_document_safely(*editable, out, options);
    if (!saved) {
      status = fail(saved.error());
      break;
    }
    std::printf("%-15s %8.1f ms  (%ju bytes)\n", name, ms_since(start),
                static_cast<std::uintmax_t>(saved->bytes));
  }
  std::filesystem::remove(out, ec);
  return status;
}

int run(int argc, char** argv) {
  Args args;
  if (!parse_args(argc, argv, args)) return usage();

  onpdf::engine::PdfiumLibrary library;
  if (args.command == "info") return cmd_info(args);
  if (args.command == "render") return cmd_render(args);
  if (args.command == "tiles") return cmd_tiles(args);
  if (args.command == "text") return cmd_text(args);
  if (args.command == "search") return cmd_search(args);
  if (args.command == "outline") return cmd_outline(args);
  if (args.command == "merge") return cmd_merge(args);
  if (args.command == "split") return cmd_split(args);
  if (args.command == "check") return cmd_check(args);
  if (args.command == "repair") return cmd_repair(args);
  if (args.command == "compress") return cmd_compress(args);
  if (args.command == "new") return cmd_new(args);
  if (args.command == "protect") return cmd_security(args, true);
  if (args.command == "unprotect") return cmd_security(args, false);
  if (args.command == "redact") return cmd_redact(args);
  if (args.command == "bench") return cmd_bench(args);
  return usage();
}

#ifdef _WIN32
// Windows 콘솔 인자는 코드 페이지 인코딩이므로 wmain 으로 받아 UTF-8 로 바꾼다.
int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> utf8;
  std::vector<char*> ptrs;
  for (int i = 0; i < argc; ++i)
    utf8.push_back(onpdf::path_to_utf8(std::filesystem::path(argv[i])));
  for (auto& s : utf8) ptrs.push_back(s.data());
  return run(argc, ptrs.data());
}
#else
int main(int argc, char** argv) {
  return run(argc, argv);
}
#endif

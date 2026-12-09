// Spike (#260): 쪽 꾸밈 — (A) 1,000쪽에 쪽 번호·머리말·워터마크를 지금 텍스트 경로로 넣는 시간·크기
// (B) 텍스트 채움 알파와 /Artifact 마크를 PDFium 이 저장본에 어떻게 쓰는가 (PDFium 직접).
// 제품 코드 아님.
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/text_box_commands.h"

#include <fpdf_edit.h>
#include <fpdf_save.h>
#include <fpdfview.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

using namespace onpdf;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

struct Writer : FPDF_FILEWRITE {
  std::string out;
};
int write_block(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
  static_cast<Writer*>(self)->out.append(static_cast<const char*>(data), size);
  return 1;
}

std::vector<unsigned short> utf16(const char* ascii) {
  std::vector<unsigned short> v;
  for (const char* p = ascii; *p; ++p) v.push_back(static_cast<unsigned char>(*p));
  v.push_back(0);
  return v;
}

// (B) 1쪽 문서: 본문 "BODYTEXT", 알파 64 의 "WATERMARK", Artifact 마크의 "HEADERTEXT"
int part_b(const char* out_path) {
  FPDF_DOCUMENT doc = FPDF_CreateNewDocument();
  FPDF_PAGE page = FPDFPage_New(doc, 0, 612, 792);
  FPDF_FONT font = FPDFText_LoadStandardFont(doc, "Helvetica");
  auto add = [&](const char* text, double x, double y, double size, unsigned a, bool artifact,
                 bool rotate) {
    FPDF_PAGEOBJECT obj = FPDFPageObj_CreateTextObj(doc, font, static_cast<float>(size));
    auto w = utf16(text);
    FPDFText_SetText(obj, w.data());
    FPDFPageObj_SetFillColor(obj, 255, 0, 0, a);
    if (rotate) FPDFPageObj_Transform(obj, 0.7071, 0.7071, -0.7071, 0.7071, 0, 0);
    FPDFPageObj_Transform(obj, 1, 0, 0, 1, x, y);
    if (artifact) {
      FPDF_PAGEOBJECTMARK m = FPDFPageObj_AddMark(obj, "Artifact");
      FPDFPageObjMark_SetStringParam(doc, obj, m, "Type", "Pagination");
    }
    FPDF_PAGEOBJECTMARK onpdf = FPDFPageObj_AddMark(obj, "OnPdf");
    FPDFPageObjMark_SetStringParam(doc, obj, onpdf, "kind", "deco");
    FPDFPage_InsertObject(page, obj);
  };
  add("BODYTEXT", 72, 600, 24, 255, false, false);
  add("WATERMARK", 150, 250, 72, 64, false, true);
  add("HEADERTEXT", 72, 750, 12, 255, true, false);
  FPDFPage_GenerateContent(page);
  Writer w;
  w.version = 1;
  w.WriteBlock = write_block;
  FPDF_SaveAsCopy(doc, &w, 0);
  std::ofstream(out_path, std::ios::binary) << w.out;
  FPDF_ClosePage(page);
  FPDF_CloseDocument(doc);
  std::printf("part B written: %s (%zu bytes)\n", out_path, w.out.size());
  return 0;
}

// (A2) 공유 서브셋: 모든 쪽에 쓸 글자를 한 번에 서브셋하고 쪽마다 cid 만 만든다
int part_a2(const std::shared_ptr<const edit::FontFace>& face, const char* large) {
  auto doc = engine::PdfiumDocument::open(path_from_utf8(large));
  if (!doc) return 3;
  const int n = doc->page_count();
  auto before = doc->save_to_memory();
  const auto t0 = Clock::now();
  const std::string header = "회사 내부 문서 — 초안";
  const std::string mark = "대외비";
  std::vector<std::uint32_t> gids;
  std::vector<std::pair<std::uint32_t, std::u32string>> unicode;  // old gid → 글자
  for (const std::string& s : {std::string("0123456789 -/"), header, mark}) {
    for (const auto& g : face->shape(s, 10).glyphs) {
      gids.push_back(g.gid);
      unicode.emplace_back(g.gid, g.text);
    }
  }
  auto subset = face->subset(gids);
  if (!subset) return 6;
  std::vector<std::pair<std::uint32_t, std::u32string>> cid_unicode;
  for (const auto& [gid, text] : unicode)
    cid_unicode.emplace_back(subset->old_to_new.at(gid), text);
  engine::EmbeddedFontSpec font;
  font.key = subset->key;
  font.ttf = subset->ttf;
  font.to_unicode_cmap = edit::make_to_unicode_cmap(cid_unicode);
  font.cid_to_gid = subset->cid_to_gid;
  const double subset_ms = ms_since(t0);
  for (int p = 0; p < n; ++p) {
    engine::TextObjectsSpec spec;
    spec.font = font;
    const std::string texts[3] = {"- " + std::to_string(p + 1) + " -", header, mark};
    const Point origins[3] = {{290, 760}, {36, 20}, {200, 400}};
    const double sizes[3] = {10, 10, 72};
    for (int k = 0; k < 3; ++k) {
      engine::TextLineSpec line;
      for (const auto& g : face->shape(texts[k], sizes[k]).glyphs)
        line.cids.push_back(subset->old_to_new.at(g.gid));
      line.origin = origins[k];
      line.font_size = sizes[k];
      line.text = texts[k];
      spec.lines.push_back(line);
    }
    if (auto r = doc->add_text_objects(p, spec); !r) {
      std::printf("A2 add failed: %s\n", r.error().message.c_str());
      return 7;
    }
  }
  const double add_ms = ms_since(t0);
  auto after = doc->save_to_memory();
  std::printf(
      "part A2 (shared subset, 1 call/page): subset %.0f ms, total %.0f ms (%.2f ms/page), +%.2f "
      "KB/page\n",
      subset_ms, add_ms, add_ms / n,
      static_cast<double>(after->size() - before->size()) / 1024.0 / n);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s <font.ttf> <large.pdf> <out-dir>\n", argv[0]);
    return 1;
  }
  engine::PdfiumLibrary::Options lib;
  lib.use_system_fonts = false;
  engine::PdfiumLibrary library(lib);
  const std::string out_dir = argv[3];
  part_b((out_dir + "/alpha-artifact.pdf").c_str());

  auto face = edit::FontFace::load(path_from_utf8(argv[1]));
  if (!face) return 2;
  if (int rc = part_a2(*face, argv[2]); rc != 0) return rc;
  auto doc = engine::PdfiumDocument::open(path_from_utf8(argv[2]));
  if (!doc) return 3;
  const int n = doc->page_count();
  auto before = doc->save_to_memory();
  const auto t0 = Clock::now();
  int calls = 0;
  for (int p = 0; p < n; ++p) {
    const std::string texts[3] = {"- " + std::to_string(p + 1) + " -", "회사 내부 문서 — 초안",
                                  "대외비"};
    const Point origins[3] = {{290, 760}, {36, 20}, {200, 400}};
    const double sizes[3] = {10, 10, 72};
    for (int k = 0; k < 3; ++k) {
      edit::TextBoxSpec spec;
      spec.page = p;
      spec.origin = origins[k];
      spec.size = sizes[k];
      spec.utf8 = texts[k];
      spec.face = *face;
      auto built = edit::build_text_objects_spec(spec, {}, {});
      if (!built) return 4;
      if (!doc->add_text_objects(p, *built)) return 5;
      ++calls;
    }
  }
  const double add_ms = ms_since(t0);
  const auto t1 = Clock::now();
  auto after = doc->save_to_memory();
  const double save_ms = ms_since(t1);
  std::printf("part A: %d pages, %d add calls, add %.0f ms (%.2f ms/page), save %.0f ms\n", n,
              calls, add_ms, add_ms / n, save_ms);
  std::printf("size: before %zu, after %zu (+%.1f KB/page)\n", before->size(), after->size(),
              static_cast<double>(after->size() - before->size()) / 1024.0 / n);
  std::ofstream(out_dir + "/large-deco.pdf", std::ios::binary)
      .write(reinterpret_cast<const char*>(after->data()),
             static_cast<std::streamsize>(after->size()));
  return 0;
}

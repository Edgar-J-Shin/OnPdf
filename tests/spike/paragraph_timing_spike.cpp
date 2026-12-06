// Spike #252: text_lines(문단 판정 포함) 쪽당 비용 측정 — 문단 분석 캐시가 필요한지
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/platform/path.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace onpdf;
using namespace onpdf::engine;

int main(int argc, char** argv) {
  PdfiumLibrary::Options lib;
  lib.use_system_fonts = true;
  PdfiumLibrary library(lib);
  std::vector<double> all;
  for (int i = 1; i < argc; ++i) {
    auto doc = PdfiumDocument::open(path_from_utf8(argv[i]));
    if (!doc) continue;
    const int pages = std::min(doc->page_count(), 20);
    for (int p = 0; p < pages; ++p) {
      const auto t0 = std::chrono::steady_clock::now();
      auto lines = doc->text_lines(p);
      const double ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (!lines) continue;
      int in_para = 0;
      std::set<std::string> ids;
      for (const auto& l : *lines)
        if (l.paragraph) {
          ++in_para;
          ids.insert(l.paragraph->id);
        }
      const int paras = static_cast<int>(ids.size());
      all.push_back(ms);
      if (std::getenv("ONPDF_SPIKE_DUMP") != nullptr) {
        for (const auto& l : *lines) {
          std::printf("L %s|%s|%d|%s|%d|%.3f|%.3f", l.id.c_str(), l.text.c_str(), l.editable,
                      l.reason.c_str(), l.runs_consistent, l.text_width, l.letter_spacing);
          for (const auto& r : l.runs)
            std::printf("|R %s/%s/%.3f/%d/%.3f/%.3f", r.text.c_str(), r.font_name.c_str(),
                        r.font_size, r.gap_is_space, r.gap_after, r.letter_spacing);
          if (l.paragraph)
            std::printf("|P %s/%s/%.3f/%.3f/%.3f/%d", l.paragraph->id.c_str(),
                        l.paragraph->text.c_str(), l.paragraph->width, l.paragraph->leading,
                        l.paragraph->first_indent, static_cast<int>(l.paragraph->alignment));
          std::printf("\n");
        }
        continue;
      }
      std::printf("%8.2f ms  lines %4zu  paras %3d (%4d lines)  %s p%d\n", ms, lines->size(), paras,
                  in_para, std::filesystem::path(argv[i]).filename().string().c_str(), p);
    }
  }
  std::sort(all.begin(), all.end());
  if (!all.empty())
    std::printf("pages %zu  median %.2f  p95 %.2f  max %.2f ms\n", all.size(), all[all.size() / 2],
                all[all.size() * 95 / 100], all.back());
}

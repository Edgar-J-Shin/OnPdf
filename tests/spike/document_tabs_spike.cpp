// Spike (#481): 문서 탭 N개의 메모리·전환 시간.
//
// 탭 하나 = 워커 문서 하나(DocumentHandle) + 렌더 자식 하나(RenderProcess) + 화면 한 장 분량의
// 타일(1600×1000 px, 배율 2 — 레티나 100%)과 쪽 미리보기(1/8). 앱의 DocumentView·타일 캐시를
// 흉내 내려고 타일 비트맵을 탭마다 들고 있는다.
//
//   onpdf_spike_document_tabs <자식 실행 파일> <탭 수 N> <pdf>...
//
// 파일은 차례로 돌려 쓴다(같은 파일도 따로 연다 — 앱은 같은 파일을 한 탭으로 모으지만 메모리는
// 문서마다 같다). 출력:
//   ① 탭을 하나씩 열 때의 첫 화면 시간(자식 띄우기 + 자식 열기 + 렌더)과 그때까지의 메모리
//   ② 따뜻한 전환: 자식이 살아 있는 탭의 미리보기·화면 타일 다시 그리기
//   ③ 찬 전환: 자식을 닫았다 다시 띄운 탭의 미리보기까지
//   ④ 타일을 놓은 뒤의 메모리 (안 보는 탭은 미리보기만 둔다고 가정)
// 메모리는 부모 phys_footprint(활동 상태 보기의 "메모리") + 자식 RSS 합.

#include "onpdf/core/engine/document_handle.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/render_process.h"

#include <mach/mach.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace onpdf;
using namespace onpdf::engine;
using Clock = std::chrono::steady_clock;

namespace {

constexpr double kScale = 2.0;        // 레티나 100%
constexpr int kViewW = 1600, kViewH = 1000;
constexpr int kTile = 512;

double ms_since(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

double parent_mb() {
  task_vm_info_data_t info{};
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) !=
      KERN_SUCCESS)
    return -1;
  return static_cast<double>(info.phys_footprint) / (1024.0 * 1024.0);
}

// vmmap 의 "Physical footprint" (공유 라이브러리를 중복해 세지 않는 고유 메모리), MB
double footprint_mb(long pid) {
  const std::string cmd = "vmmap --summary " + std::to_string(pid) + " 2>/dev/null";
  FILE* p = popen(cmd.c_str(), "r");
  if (p == nullptr) return 0;
  char line[512];
  double mb = 0;
  while (std::fgets(line, sizeof line, p) != nullptr) {
    double v = 0;
    char unit = 0;
    if (std::sscanf(line, "Physical footprint: %lf%c", &v, &unit) == 2) {
      mb = unit == 'G' ? v * 1024 : unit == 'K' ? v / 1024 : v;
      break;
    }
  }
  pclose(p);
  return mb;
}

// 이 프로세스의 렌더 자식들: RSS 합과 고유 메모리 합, MB
double children_mb(int* count, double* footprint) {
  const std::string cmd = "ps -o pid= -o rss= -o ppid= -o comm= -ax";
  FILE* p = popen(cmd.c_str(), "r");
  if (p == nullptr) return -1;
  long total = 0;
  int n = 0;
  long pid = 0, rss = 0, ppid = 0;
  char comm[1024];
  std::vector<long> kids;
  while (std::fscanf(p, "%ld %ld %ld %1023[^\n]", &pid, &rss, &ppid, comm) == 4) {
    if (ppid == static_cast<long>(getpid()) && std::string(comm).find("onpdf_app") !=
                                                   std::string::npos) {
      total += rss;
      ++n;
      kids.push_back(pid);
    }
  }
  pclose(p);
  if (count != nullptr) *count = n;
  if (footprint != nullptr) {
    *footprint = 0;
    for (long k : kids) *footprint += footprint_mb(k);
  }
  return static_cast<double>(total) / 1024.0;
}

struct Tab {
  std::filesystem::path path;
  DocumentHandle handle;
  std::shared_ptr<RenderProcess> render;
  std::vector<Bitmap> tiles;  // 화면 타일 (앱의 TileCache 흉내)
  Bitmap preview;
};

std::shared_ptr<RenderProcess> make_child(const std::filesystem::path& exe) {
  RenderProcess::Options o;
  o.exe = exe;
  return std::make_shared<RenderProcess>(o);
}

// 미리보기 + 화면 타일. 돌려주는 값: {미리보기까지 ms, 화면까지 ms}
std::pair<double, double> draw_screen(Tab& tab, bool keep) {
  const auto t0 = Clock::now();
  RenderOptions preview;
  preview.scale = static_cast<float>(kScale / 8.0);
  auto pv = tab.handle.render_page(0, preview, Priority::kHigh).get();
  const double t_preview = ms_since(t0);
  if (!pv) std::fprintf(stderr, "  preview failed: %s\n", pv.error().message.c_str());
  const PageSize size = tab.handle.info().page_sizes.front();
  const int pw = static_cast<int>(std::ceil(size.width * kScale));
  const int ph = static_cast<int>(std::ceil(size.height * kScale));
  const int w = std::min(pw, kViewW), h = std::min(ph, kViewH);
  RenderOptions o;
  o.scale = static_cast<float>(kScale);
  std::vector<std::future<Result<Bitmap>>> pending;
  for (int y = 0; y < h; y += kTile)
    for (int x = 0; x < w; x += kTile) {
      const Rect r{static_cast<double>(x), static_cast<double>(y),
                   static_cast<double>(std::min(kTile, pw - x)),
                   static_cast<double>(std::min(kTile, ph - y))};
      pending.push_back(tab.handle.render_region(0, o, r, Priority::kHigh));
    }
  std::vector<Bitmap> tiles;
  for (auto& f : pending) {
    auto b = f.get();
    if (b) tiles.push_back(std::move(*b));
  }
  const double t_screen = ms_since(t0);
  if (keep) {
    tab.tiles = std::move(tiles);
    if (pv) tab.preview = std::move(*pv);
  }
  return {t_preview, t_screen};
}

void report_memory(const char* label, int tabs) {
  int kids = 0;
  double child_fp = 0;
  const double child = children_mb(&kids, &child_fp);
  const double parent = parent_mb();
  std::printf("%-20s tabs=%2d  parent=%6.1f MB  children(%2d) rss=%7.1f fp=%7.1f MB"
              "  total(fp)=%7.1f MB\n",
              label, tabs, parent, kids, child, child_fp, parent + child_fp);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: %s <child-exe> <N> <pdf>...\n", argv[0]);
    return 2;
  }
  const std::filesystem::path exe = argv[1];
  const int n = std::atoi(argv[2]);
  std::vector<std::filesystem::path> files;
  for (int i = 3; i < argc; ++i) files.emplace_back(argv[i]);

  PdfiumWorker worker;
  std::vector<std::unique_ptr<Tab>> tabs;
  report_memory("start", 0);

  std::printf("\n① open tabs (cold first screen = spawn + child open + render)\n");
  for (int i = 0; i < n; ++i) {
    auto tab = std::make_unique<Tab>();
    tab->path = files[static_cast<std::size_t>(i) % files.size()];
    const auto t0 = Clock::now();
    auto opened = DocumentHandle::open(worker, tab->path).get();
    if (!opened) {
      std::fprintf(stderr, "open failed %s: %s\n", tab->path.string().c_str(),
                   opened.error().message.c_str());
      return 1;
    }
    tab->handle = std::move(*opened);
    const double t_open = ms_since(t0);
    tab->render = make_child(exe);
    tab->handle.attach_render_process(tab->render, tab->path, {});
    const auto [t_preview, t_screen] = draw_screen(*tab, true);
    std::printf("  tab %2d %-34s worker open %6.1f ms  preview %6.1f ms  screen %6.1f ms"
                "  (%zu tiles, %d pages)\n",
                i + 1, tab->path.filename().string().c_str(), t_open, t_preview, t_screen,
                tab->tiles.size(), tab->handle.info().page_count);
    tabs.push_back(std::move(tab));
    const int count = i + 1;
    if (count == 1 || count == 5 || count == 10 || count == 20 || count == n)
      report_memory("after open", count);
  }

  std::printf("\n② warm switch (child alive, tiles re-rendered)\n");
  double worst_preview = 0, worst_screen = 0, sum_screen = 0;
  for (auto& tab : tabs) {
    const auto [p, s] = draw_screen(*tab, false);
    worst_preview = std::max(worst_preview, p);
    worst_screen = std::max(worst_screen, s);
    sum_screen += s;
  }
  std::printf("  preview worst %.1f ms  screen worst %.1f ms  screen mean %.1f ms\n",
              worst_preview, worst_screen, sum_screen / static_cast<double>(tabs.size()));

  std::printf("\n④ drop tiles of all but the last tab (keep previews)\n");
  for (std::size_t i = 0; i + 1 < tabs.size(); ++i) {
    tabs[i]->tiles.clear();
    tabs[i]->tiles.shrink_to_fit();
  }
  report_memory("tiles dropped", n);

  std::printf("\n③ cold switch (child closed, then respawned)\n");
  const std::size_t keep_children = 3;
  for (std::size_t i = 0; i + keep_children < tabs.size(); ++i) tabs[i]->render.reset();
  // 핸들이 자식 shared_ptr 을 쥐고 있으므로 다시 열어 자식 없는 핸들로 바꾼다(앱에는 분리 API 를
  // 더한다). 워커 열기 시간은 따로 잰다
  double worst_cold = 0, sum_cold = 0, sum_reopen = 0;
  int cold = 0;
  for (std::size_t i = 0; i + keep_children < tabs.size(); ++i) {
    auto& tab = *tabs[i];
    const auto tr = Clock::now();
    auto reopened = DocumentHandle::open(worker, tab.path).get();
    const double t_reopen = ms_since(tr);
    tab.handle = std::move(*reopened);  // 옛 핸들 닫힘 → 옛 자식 종료
    sum_reopen += t_reopen;
  }
  report_memory("children released", n);
  for (std::size_t i = 0; i + keep_children < tabs.size(); ++i) {
    auto& tab = *tabs[i];
    const auto t0 = Clock::now();
    tab.render = make_child(exe);
    tab.handle.attach_render_process(tab.render, tab.path, {});
    const auto [p, s] = draw_screen(tab, false);
    (void)s;
    const double t = ms_since(t0);
    (void)p;
    worst_cold = std::max(worst_cold, t);
    sum_cold += t;
    ++cold;
    tab.render.reset();
    auto again = DocumentHandle::open(worker, tab.path).get();  // 다시 자식 없이
    tab.handle = std::move(*again);
  }
  if (cold > 0)
    std::printf("  respawn + child open + preview + screen: worst %.1f ms  mean %.1f ms"
                "  (worker reopen mean %.1f ms, not part of a real switch)\n",
                worst_cold, sum_cold / cold, sum_reopen / cold);
  report_memory("end", n);
  return 0;
}

// Spike (#256): 목차 편집 — PDFium load_outline 과 qpdf 전위 순회의 순번·제목 일치 측정.
// 입력: 표준 입력 줄마다 "경로\t암호". 출력: 파일별 일치/불일치 요약.
// 제품 코드 아님. qpdf 헤더를 직접 쓴다.
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/platform/path.h"

#include <cstdio>
#include <functional>
#include <iostream>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFWriter.hh>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace onpdf;
using namespace onpdf::engine;

namespace {

struct QItem {
  std::string title;
  int depth;
  int parent;
};

// PDFium CPDF_Bookmark::GetTitle 처럼 ' ' 이하 코드 포인트를 공백으로
std::string pdfium_like(const std::string& utf8) {
  std::string out;
  for (unsigned char c : utf8) out.push_back(c < 0x80 && c <= ' ' ? ' ' : static_cast<char>(c));
  return out;
}

// PDFium GetDictFor 처럼: 참조를 풀고 사전(또는 스트림의 사전)이면 돌려준다
QPDFObjectHandle dict_for(QPDFObjectHandle d, const std::string& key) {
  if (!d.isDictionary() && !d.isStream()) return QPDFObjectHandle::newNull();
  QPDFObjectHandle dict = d.isStream() ? d.getDict() : d;
  QPDFObjectHandle v = dict.getKey(key);
  if (v.isStream()) return v;  // PDFium 은 스트림의 사전을 돌려준다
  if (v.isDictionary()) return v;
  return QPDFObjectHandle::newNull();
}

std::vector<QItem> qpdf_outline(QPDF& q, bool& truncated, bool& cycle) {
  std::vector<QItem> items;
  QPDFObjectHandle root = q.getRoot();
  QPDFObjectHandle outlines = dict_for(root, "/Outlines");
  struct Frame {
    QPDFObjectHandle next;
    int parent;
    int depth;
  };
  std::vector<Frame> stack;
  std::set<std::tuple<int, int, const void*>> visited;
  stack.push_back({dict_for(outlines, "/First"), -1, 0});
  while (!stack.empty()) {
    const std::size_t top = stack.size() - 1;
    QPDFObjectHandle node = stack[top].next;
    if (node.isNull()) {
      stack.pop_back();
      continue;
    }
    auto og = node.getObjGen();
    // 직접 객체는 식별자가 없다 — 주소 대신 0 으로 두고 같은 키는 순환으로 보지 않는다
    std::tuple<int, int, const void*> key{
        og.getObj(), og.getGen(), og.getObj() == 0 ? static_cast<const void*>(&items) : nullptr};
    if (og.getObj() != 0 && !visited.insert(key).second) {
      cycle = true;
      stack.pop_back();
      continue;
    }
    if (items.size() >= 100000) {
      truncated = true;
      break;
    }
    const int parent = stack[top].parent;
    const int depth = stack[top].depth;
    QPDFObjectHandle next = dict_for(node, "/Next");
    if (next.isIndirect() && next.getObjGen() == og) next = QPDFObjectHandle::newNull();
    stack[top].next = next;
    QPDFObjectHandle dict = node.isStream() ? node.getDict() : node;
    std::string title;
    if (QPDFObjectHandle t = dict.getKey("/Title"); t.isString()) title = t.getUTF8Value();
    const int index = static_cast<int>(items.size());
    items.push_back({pdfium_like(title), depth, parent});
    QPDFObjectHandle child = dict_for(node, "/First");
    if (!child.isNull()) {
      if (depth + 1 >= 32)
        truncated = true;
      else
        stack.push_back({child, index, depth + 1});
    }
  }
  return items;
}

// ---- 재작성 실험: 제품에서 할 일과 같은 모양 — 대상 트리를 주면 원본 사전은 키를 보존하고 링크만
// 다시 엮는다. 새 항목은 /Title /Dest 만 ----
struct Node {
  QPDFObjectHandle source;
  bool fresh = false;  // 새 항목
  std::string title;   // 비면 원본 제목 유지(원본), 새 항목은 빈 제목
  bool retitle = false;
  int dest_page = -1;  // 새 대상(쪽 index), -1 = 유지
  double dest_top = 0;
  bool open = false;
  std::vector<Node> kids;
};

QPDFObjectHandle text_string(const std::string& utf8) {
  return QPDFObjectHandle::newUnicodeString(utf8);  // ASCII 면 PDFDoc, 아니면 UTF-16BE BOM
}

// 열린 자손 수 (보이는 항목 수)
int visible(const Node& n) {
  int c = 0;
  for (const auto& k : n.kids) c += 1 + (k.open ? visible(k) : 0);
  return c;
}

void link_children(QPDF& q, QPDFObjectHandle parent, std::vector<Node>& kids,
                   const std::vector<QPDFObjectHandle>& pages) {
  std::vector<QPDFObjectHandle> made;
  for (auto& k : kids) {
    QPDFObjectHandle d;
    if (k.fresh) {
      d = q.makeIndirectObject(QPDFObjectHandle::newDictionary());
    } else {
      d = k.source;
      if (!d.isIndirect()) d = q.makeIndirectObject(d.shallowCopy());
    }
    if (k.retitle || k.fresh) d.replaceKey("/Title", text_string(k.title));
    if (k.dest_page >= 0) {
      auto dest = QPDFObjectHandle::newArray();
      dest.appendItem(pages.at(static_cast<std::size_t>(k.dest_page)));
      dest.appendItem(QPDFObjectHandle::newName("/XYZ"));
      dest.appendItem(QPDFObjectHandle::newInteger(0));
      dest.appendItem(QPDFObjectHandle::newReal(k.dest_top, 2));
      dest.appendItem(QPDFObjectHandle::newNull());
      d.replaceKey("/Dest", dest);
      d.removeKey("/A");
    }
    d.replaceKey("/Parent", parent);
    for (const char* key : {"/First", "/Last", "/Next", "/Prev", "/Count"}) d.removeKey(key);
    made.push_back(d);
  }
  for (std::size_t i = 0; i < made.size(); ++i) {
    if (i > 0) made[i].replaceKey("/Prev", made[i - 1]);
    if (i + 1 < made.size()) made[i].replaceKey("/Next", made[i + 1]);
    link_children(q, made[i], kids[i].kids, pages);
    const int v = visible(kids[i]);
    if (!kids[i].kids.empty())
      made[i].replaceKey("/Count", QPDFObjectHandle::newInteger(kids[i].open ? v : -v));
  }
  if (made.empty()) {
    parent.removeKey("/First");
    parent.removeKey("/Last");
  } else {
    parent.replaceKey("/First", made.front());
    parent.replaceKey("/Last", made.back());
  }
}

int rewrite_mode(const char* in, const char* out) {
  QPDF q;
  q.processFile(in);
  QPDFObjectHandle root = q.getRoot();
  QPDFObjectHandle outlines = dict_for(root, "/Outlines");
  // 원본 트리 읽기 (위 규칙과 같은 순회 — 여기서는 단순 재귀)
  std::function<std::vector<Node>(QPDFObjectHandle, int)> read = [&](QPDFObjectHandle first,
                                                                     int depth) {
    std::vector<Node> v;
    std::set<QPDFObjGen> seen;
    for (QPDFObjectHandle n = first; !n.isNull() && seen.insert(n.getObjGen()).second;
         n = dict_for(n, "/Next")) {
      Node node;
      node.source = n;
      QPDFObjectHandle c = n.getKey("/Count");
      node.open = c.isInteger() && c.getIntValue() > 0;
      if (depth < 31) node.kids = read(dict_for(n, "/First"), depth + 1);
      v.push_back(std::move(node));
    }
    return v;
  };
  std::vector<Node> tree =
      outlines.isNull() ? std::vector<Node>{} : read(dict_for(outlines, "/First"), 0);
  auto pages = q.getAllPages();
  // 편집: 첫 항목 이름 → 한글, 그 아래 새 항목(2쪽 또는 1쪽), 마지막 최상위를 맨 앞으로, 새 최상위
  // 항목
  if (!tree.empty()) {
    tree[0].retitle = true;
    tree[0].title = "바뀐 제목 — 첫 장";
    Node add;
    add.fresh = true;
    add.title = "새 책갈피 (하위)";
    add.dest_page = static_cast<int>(pages.size() > 1 ? 1 : 0);
    add.dest_top = 100;
    tree[0].kids.push_back(add);
    tree[0].open = true;
    if (tree.size() > 1) {
      Node last = tree.back();
      tree.pop_back();
      tree.insert(tree.begin(), last);
    }
  }
  Node top;
  top.fresh = true;
  top.title = "Added root";
  top.dest_page = 0;
  top.dest_top = 50;
  tree.push_back(top);
  if (outlines.isNull()) {
    outlines = q.makeIndirectObject(QPDFObjectHandle::parse("<< /Type /Outlines >>"));
    root.replaceKey("/Outlines", outlines);
  }
  link_children(q, outlines, tree, pages);
  int total = 0;
  for (auto& n : tree) total += 1 + (n.open ? visible(n) : 0);
  outlines.replaceKey("/Count", QPDFObjectHandle::newInteger(total));
  QPDFWriter w(q, out);
  w.write();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::string(argv[1]) == "--rewrite") return rewrite_mode(argv[2], argv[3]);
  PdfiumLibrary::Options lib;
  lib.use_system_fonts = false;
  PdfiumLibrary library(lib);
  std::string line;
  int files = 0, with_outline = 0, same = 0, diff = 0, skipped = 0, total_items = 0;
  while (std::getline(std::cin, line)) {
    const auto tab = line.find('\t');
    const std::string path = line.substr(0, tab);
    const std::string pw = tab == std::string::npos ? std::string() : line.substr(tab + 1);
    ++files;
    auto doc = PdfiumDocument::open(path_from_utf8(path), pw);
    if (!doc) {
      ++skipped;
      continue;
    }
    auto outline = doc->load_outline();
    if (!outline) {
      ++skipped;
      continue;
    }
    // 메모리 저장본(PDFium 이 쓴 바이트)을 qpdf 로: 저장 후처리가 보는 것과 같다
    auto bytes = doc->save_to_memory();
    if (!bytes) {
      std::printf("SAVEFAIL %s\n", path.c_str());
      ++skipped;
      continue;
    }
    for (int pass = 0; pass < 2; ++pass) {
      bool truncated = false, cycle = false;
      std::vector<QItem> q_items;
      try {
        QPDF q;
        q.setSuppressWarnings(true);
        if (pass == 0)
          q.processFile(path.c_str(), pw.empty() ? nullptr : pw.c_str());
        else
          q.processMemoryFile("saved", reinterpret_cast<const char*>(bytes->data()), bytes->size(),
                              pw.empty() ? nullptr : pw.c_str());
        q_items = qpdf_outline(q, truncated, cycle);
      } catch (const std::exception& e) {
        std::printf("QPDFFAIL[%d] %s: %s\n", pass, path.c_str(), e.what());
        continue;
      }
      if (pass == 0 && !outline->empty()) ++with_outline;
      bool ok = q_items.size() == outline->items.size() && truncated == outline->truncated &&
                cycle == outline->cycle_detected;
      int first_bad = -1;
      for (std::size_t i = 0; ok && i < q_items.size(); ++i) {
        const auto& p = outline->items[i];
        if (q_items[i].title != p.title || q_items[i].depth != p.depth ||
            q_items[i].parent != p.parent) {
          ok = false;
          first_bad = static_cast<int>(i);
        }
      }
      if (pass == 0) total_items += static_cast<int>(outline->items.size());
      if (ok) {
        if (pass == 1) ++same;
      } else {
        ++diff;
        std::printf("DIFF[%s] %s: pdfium=%zu(tr%d cy%d) qpdf=%zu(tr%d cy%d)",
                    pass ? "saved" : "orig", path.c_str(), outline->items.size(),
                    outline->truncated, outline->cycle_detected, q_items.size(), truncated, cycle);
        if (first_bad >= 0)
          std::printf(" at %d: '%s'/%d/%d vs '%s'/%d/%d", first_bad,
                      outline->items[first_bad].title.c_str(), outline->items[first_bad].depth,
                      outline->items[first_bad].parent, q_items[first_bad].title.c_str(),
                      q_items[first_bad].depth, q_items[first_bad].parent);
        std::printf("\n");
      }
    }
  }
  std::printf("files=%d with_outline=%d items=%d same(both)=%d diff=%d skipped=%d\n", files,
              with_outline, total_items, same, diff, skipped);
  return 0;
}

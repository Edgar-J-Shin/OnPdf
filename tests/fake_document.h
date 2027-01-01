#pragma once

// edit/ Command 단위 테스트용 가짜 EditableDocument. PDFium 없이 쪽 크기·회전·순서(label)·스냅샷을
// 흉내 낸다. label 은 쪽의 정체성이다: 삭제·이동·삽입 뒤 순서를 라벨 열로 확인한다

#include "onpdf/core/engine/editable_document.h"
#include "onpdf/core/platform/path.h"

#include "outline_overlay.h"  // core/src/engine (#256) — 목차는 실제 오버레이로 흉내 낸다
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace onpdf::test {

struct FakePage {
  engine::PageSize base{612, 792};
  int rotation = 0;
  int label = 0;
};

struct FakeFile {
  std::vector<FakePage> pages;
  std::string password;
  bool extract = true;
};

class FakeDocument final : public engine::EditableDocument {
 public:
  explicit FakeDocument(std::vector<engine::PageSize> sizes) {
    for (std::size_t i = 0; i < sizes.size(); ++i)
      pages_.push_back({sizes[i], 0, static_cast<int>(i)});
  }

  // ---- 테스트 보조 ----
  [[nodiscard]] std::vector<int> labels() const {
    std::vector<int> out;
    for (const auto& p : pages_) out.push_back(p.label);
    return out;
  }
  [[nodiscard]] std::vector<int> rotations() const {
    std::vector<int> out;
    for (const auto& p : pages_) out.push_back(p.rotation);
    return out;
  }
  void add_file(const std::filesystem::path& path, FakeFile file) {
    files_[path_to_utf8(path)] = std::move(file);
  }
  [[nodiscard]] int snapshot_count() const noexcept { return static_cast<int>(snapshots_.size()); }
  int move_calls = 0;  // move_pages 호출 수 (apply_order 효율 확인용)
  // ---- 주석 (가짜: 쪽 포인트 == 사용자 좌표로 둔다) ----
  struct FakeAnnot {
    engine::AnnotationSnapshot snap;
    onpdf::Rect rect;     // 쪽 포인트
    bool has_ap = false;  // 렌더로 생긴 AP (색 변경·스냅샷이 지운다)
    // 텍스트 상자 (#390): 스타일은 snap.freetext, 우리 AP 본문(상자 로컬 좌표)은 snap.appearance
    bool has_callout = false, has_rich_text = false;  // 다른 프로그램 상자 흉내 (테스트가 켠다)
    // 선 (#391): 기하·스타일은 snap.line(여기서는 쪽 포인트 == 사용자 좌표), 색·굵기는 snap.color·
    // snap.border_width, 우리 AP 본문은 snap.appearance. ours 는 엔진 표의 ours 에 해당
    bool line_ours = false;
    // 도장 (#392): 각도·회전 전 크기·불투명도·텍스트 스타일은 snap.stamp(ours 포함), 이미지 소스는
    // snap.stamp_image, 텍스트 도장의 우리 AP 본문은 snap.appearance
  };
  int fail_add_on_page = -1;  // 이 쪽에 add_annotation 을 하면 실패 (보상 삭제 테스트)
  bool refuse_state_tokens = false;  // 서명 문서 흉내: remove_annotation_keeping_state 거절
  int fail_restores = 0;      // 다음 n 번의 restore_annotation 이 실패 (재생성 보상 테스트)
  // ---- 텍스트 객체 (가짜: 줄 스펙과 폰트 key 를 그대로 보관) ----
  struct FakeTextObject {
    std::string id;
    std::string box;
    std::string box_text;                                          // 첫 줄에만
    double width = 0.0;                                            // 첫 줄에만
    engine::ParagraphAlign align = engine::ParagraphAlign::kLeft;  // 첫 줄에만 (#331)
    double first_offset = 0.0;
    engine::TextLineSpec line;
    std::string font_key;
    std::string deco, role, config;  // 쪽 꾸밈 (#260)
  };
  int fail_add_text_on_page = -1;
  int fail_next_add_text = 0;  // 다음 n 번의 add_text_objects 가 실패 (수정 보상 테스트)
  [[nodiscard]] const std::vector<FakeTextObject>& text_objects_on(int page) const {
    static const std::vector<FakeTextObject> kEmpty;
    const auto it = texts_.find(page);
    return it == texts_.end() ? kEmpty : it->second;
  }
  [[nodiscard]] int font_count() const noexcept { return static_cast<int>(font_keys_.size()); }
  [[nodiscard]] Result<engine::TextObjectsResult> add_text_objects(
      int page, const engine::TextObjectsSpec& spec) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (page == fail_add_text_on_page)
      return make_error(ErrorCode::kInvalidState, "injected failure");
    if (fail_next_add_text > 0) {
      --fail_next_add_text;
      return make_error(ErrorCode::kInvalidState, "injected add failure");
    }
    const engine::EmbeddedFontSpec& font = spec.shared_font ? *spec.shared_font : spec.font;
    if (spec.lines.empty() || font.key.empty())
      return make_error(ErrorCode::kInvalidArgument, "spec");
    if (!spec.ids.empty() && spec.ids.size() != spec.lines.size())
      return make_error(ErrorCode::kInvalidArgument, "ids");
    font_keys_[font.key] = font.ttf.size();
    engine::TextObjectsResult result;
    result.box = spec.box.empty() ? "fake-box-" + std::to_string(next_text_++) : spec.box;
    for (std::size_t i = 0; i < spec.lines.size(); ++i) {
      FakeTextObject t;
      t.id = spec.ids.empty() ? "fake-text-" + std::to_string(next_text_++) : spec.ids[i];
      t.box = spec.write_box ? result.box : t.id;
      t.line = spec.lines[i];
      if (spec.write_box && i == 0) t.box_text = spec.box_text;
      if (spec.write_box && i == 0) t.width = spec.width;
      if (spec.write_box && i == 0) t.align = spec.align;
      if (spec.write_box && i == 0) t.first_offset = spec.first_offset;
      if (!spec.write_box) t.line.text.clear();
      t.font_key = font.key;
      if (spec.decoration) {  // 쪽 꾸밈 (#260)
        t.deco = spec.decoration->set;
        t.role = i < spec.decoration->roles.size() ? spec.decoration->roles[i] : "";
        if (i == 0) t.config = spec.decoration->config;
      }
      texts_[page].push_back(std::move(t));
      result.ids.push_back(texts_[page].back().id);
    }
    return result;
  }
  [[nodiscard]] Result<void> move_page_objects(int page, const std::vector<std::string>& ids,
                                               onpdf::Point delta) override {
    auto& list = texts_[page];
    auto& images = images_[page];
    for (const auto& id : ids) {
      const bool text = std::any_of(list.begin(), list.end(),
                                    [&](const FakeTextObject& t) { return t.id == id; });
      const bool image =
          std::any_of(images.begin(), images.end(), [&](const FakeImage& i) { return i.id == id; });
      if (!text && !image)
        return make_error(ErrorCode::kInvalidArgument, "page object not found: " + id);
    }
    for (auto& t : list) {
      if (std::find(ids.begin(), ids.end(), t.id) != ids.end()) {
        t.line.origin.x += delta.x;
        t.line.origin.y += delta.y;
      }
    }
    for (auto& i : images) {
      if (std::find(ids.begin(), ids.end(), i.id) != ids.end()) {
        i.rect.x += delta.x;
        i.rect.y += delta.y;
      }
    }
    return {};
  }
  // ---- 이미지·쪽 객체 일반 (#49, 가짜: 이미지 목록 + 보관소) ----
  struct FakeImage {
    std::string id;
    bool marked = true;
    onpdf::Rect rect;
    int pixel_width = 0, pixel_height = 0;
    std::string filter;
    int turns = 0;  // 시계 방향 90° 횟수 (#331)
  };
  int fail_add_image = 0;
  int fail_add_image_after = -1;  // n 번 성공한 뒤 한 번 실패 (#349 보상 시험), -1 = 끔
  int fail_next_reattach = 0;     // 다음 n 번의 reattach_objects 가 실패 (취소 보상 테스트)
  [[nodiscard]] const std::vector<FakeImage>& images_on(int page) const {
    static const std::vector<FakeImage> kEmpty;
    const auto it = images_.find(page);
    return it == images_.end() ? kEmpty : it->second;
  }
  [[nodiscard]] int detached_count() const noexcept { return static_cast<int>(detached_.size()); }
  // 테스트용: 다른 프로그램이 넣은 (마크 없는) 이미지
  void add_foreign_image(int page, onpdf::Rect rect) {
    FakeImage image;
    image.marked = false;
    image.rect = rect;
    image.pixel_width = 10;
    image.pixel_height = 10;
    image.filter = "FlateDecode";
    images_[page].push_back(image);
    renumber_foreign(page);
  }
  [[nodiscard]] Result<std::string> add_image_object(int page,
                                                     const engine::ImageSpec& spec) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (fail_add_image > 0) {
      --fail_add_image;
      return make_error(ErrorCode::kInvalidState, "injected image failure");
    }
    if (fail_add_image_after == 0) {
      fail_add_image_after = -1;
      return make_error(ErrorCode::kInvalidState, "injected image failure");
    }
    if (fail_add_image_after > 0) --fail_add_image_after;
    if (!(spec.rect.w > 0) || !(spec.rect.h > 0))
      return make_error(ErrorCode::kInvalidArgument, "rect");
    FakeImage image;
    image.id = spec.id.empty() ? "fake-image-" + std::to_string(next_text_++) : spec.id;
    image.rect = spec.rect;
    if (const auto* p = std::get_if<engine::ImagePixels>(&spec.source)) {
      image.pixel_width = p->width;
      image.pixel_height = p->height;
      image.filter = "FlateDecode";
    } else {
      const auto& j = std::get<engine::JpegBytes>(spec.source);
      image.pixel_width = j.width;
      image.pixel_height = j.height;
      image.filter = "DCTDecode";
    }
    images_[page].push_back(image);
    return image.id;
  }
  [[nodiscard]] Result<std::vector<engine::PageObjectInfo>> page_objects(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    std::vector<engine::PageObjectInfo> out;
    auto texts = text_objects(page);
    int index = 0;
    for (auto& t : *texts) {
      engine::PageObjectInfo info;
      info.kind = engine::ObjectKind::kText;
      info.id = t.id;
      info.marked = true;
      info.index = index++;
      info.bbox = t.bbox;
      info.text = t;
      out.push_back(std::move(info));
    }
    for (const auto& i : images_on(page)) {
      engine::PageObjectInfo info;
      info.kind = engine::ObjectKind::kImage;
      info.id = i.id;
      info.marked = i.marked;
      info.index = index++;
      info.bbox = i.rect;
      info.pixel_width = i.pixel_width;
      info.pixel_height = i.pixel_height;
      info.filter = i.filter;
      out.push_back(std::move(info));
    }
    return out;
  }
  bool original_image_clipped = false;  // place_original_image 가 클립 때문에 거절한다 (#463)
  [[nodiscard]] Result<engine::DocumentStateId> place_original_image(int page, std::string_view id,
                                                                     onpdf::Rect rect) override {
    if (original_image_clipped)
      return make_error(ErrorCode::kUnsupported, std::string(engine::kImageClipped));
    for (auto& i : images_[page]) {
      if (i.id != id || i.marked) continue;
      const engine::DocumentStateId before = next_state_++;
      states_[before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
      i.rect = rect;
      return before;
    }
    return make_error(ErrorCode::kInvalidArgument, "image not found");
  }
  [[nodiscard]] Result<engine::DocumentStateId> remove_original_image(
      int page, std::string_view id) override {
    auto& images = images_[page];
    const auto it = std::find_if(images.begin(), images.end(),
                                 [&](const FakeImage& i) { return i.id == id && !i.marked; });
    if (it == images.end()) return make_error(ErrorCode::kInvalidArgument, "image not found");
    const engine::DocumentStateId before = next_state_++;
    states_[before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    images.erase(it);
    renumber_foreign(page);
    return before;
  }
  [[nodiscard]] Result<void> set_object_rect(int page, std::string_view id,
                                             onpdf::Rect rect) override {
    if (!(rect.w > 0) || !(rect.h > 0)) return make_error(ErrorCode::kInvalidArgument, "rect");
    for (auto& i : images_[page]) {
      if (i.id == id) {
        i.rect = rect;
        return {};
      }
    }
    return make_error(ErrorCode::kInvalidArgument, "image not found");
  }
  // 이미지 회전·교체·순서 (#331). turns 는 FakeImage 에 센다, 순서는 목록의 앞·뒤
  bool reorder_hides = false;  // reorder_object 가 hidden 을 돌려준다
  [[nodiscard]] Result<void> rotate_object(int page, std::string_view id, int quarter_turns,
                                           onpdf::Point delta) override {
    for (auto& i : images_[page]) {
      if (i.id != id) continue;
      i.turns = ((i.turns + quarter_turns) % 4 + 4) % 4;
      if (quarter_turns % 2 != 0)
        i.rect = {i.rect.x + (i.rect.w - i.rect.h) / 2, i.rect.y + (i.rect.h - i.rect.w) / 2,
                  i.rect.h, i.rect.w};
      i.rect.x += delta.x;
      i.rect.y += delta.y;
      return {};
    }
    return make_error(ErrorCode::kInvalidArgument, "image not found");
  }
  [[nodiscard]] Result<engine::DocumentStateId> replace_image_object(
      int page, std::string_view id, const engine::ImageSource& source) override {
    for (auto& i : images_[page]) {
      if (i.id != id) continue;
      const engine::DocumentStateId before = next_state_++;
      states_[before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
      const auto* jpeg = std::get_if<engine::JpegBytes>(&source);
      i.filter = jpeg != nullptr ? "DCTDecode" : "FlateDecode";
      i.pixel_width = jpeg != nullptr ? jpeg->width : std::get<engine::ImagePixels>(source).width;
      i.pixel_height =
          jpeg != nullptr ? jpeg->height : std::get<engine::ImagePixels>(source).height;
      return before;
    }
    return make_error(ErrorCode::kInvalidArgument, "image not found");
  }
  [[nodiscard]] Result<engine::ReorderResult> reorder_object(int page, std::string_view id,
                                                             engine::ObjectOrder order) override {
    auto& images = images_[page];
    const auto it =
        std::find_if(images.begin(), images.end(), [&](const FakeImage& i) { return i.id == id; });
    if (it == images.end()) return make_error(ErrorCode::kInvalidArgument, "image not found");
    const bool front = order == engine::ObjectOrder::kToFront;
    if (it == (front ? images.end() - 1 : images.begin()))
      return make_error(ErrorCode::kUnsupported, std::string(engine::kOrderUnchanged));
    engine::ReorderResult result;
    result.before = next_state_++;
    result.hidden = !front && reorder_hides;
    states_[result.before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    if (front)
      std::rotate(it, it + 1, images.end());
    else
      std::rotate(images.begin(), it, it + 1);
    return result;
  }
  [[nodiscard]] Result<engine::DetachedId> detach_objects(
      int page, const std::vector<std::string>& ids) override {
    FakeDetached d;
    d.page = page;
    auto& texts = texts_[page];
    auto& images = images_[page];
    for (const auto& id : ids) {
      const bool found =
          std::any_of(texts.begin(), texts.end(),
                      [&](const FakeTextObject& t) { return t.id == id; }) ||
          std::any_of(images.begin(), images.end(), [&](const FakeImage& i) { return i.id == id; });
      if (!found) return make_error(ErrorCode::kInvalidArgument, "page object not found: " + id);
    }
    for (std::size_t k = 0; k < texts.size();) {
      if (std::find(ids.begin(), ids.end(), texts[k].id) != ids.end()) {
        d.texts.emplace_back(k + d.texts.size(), texts[k]);
        texts.erase(texts.begin() + static_cast<std::ptrdiff_t>(k));
      } else {
        ++k;
      }
    }
    for (std::size_t k = 0; k < images.size();) {
      if (std::find(ids.begin(), ids.end(), images[k].id) != ids.end()) {
        d.images.emplace_back(k + d.images.size(), images[k]);
        images.erase(images.begin() + static_cast<std::ptrdiff_t>(k));
      } else {
        ++k;
      }
    }
    const engine::DetachedId token = next_detached_++;
    detached_[token] = std::move(d);
    return token;
  }
  [[nodiscard]] Result<void> reattach_objects(engine::DetachedId id) override {
    if (fail_next_reattach > 0) {
      --fail_next_reattach;
      return make_error(ErrorCode::kInvalidState, "injected reattach failure");
    }
    auto it = detached_.find(id);
    if (it == detached_.end()) return make_error(ErrorCode::kInvalidArgument, "unknown detached");
    auto& texts = texts_[it->second.page];
    auto& images = images_[it->second.page];
    for (auto& [index, t] : it->second.texts)
      texts.insert(texts.begin() + static_cast<std::ptrdiff_t>(std::min(index, texts.size())), t);
    for (auto& [index, i] : it->second.images)
      images.insert(images.begin() + static_cast<std::ptrdiff_t>(std::min(index, images.size())),
                    i);
    detached_.erase(it);
    return {};
  }
  void drop_detached(engine::DetachedId id) noexcept override { detached_.erase(id); }
  [[nodiscard]] Result<void> remove_text_objects(int page,
                                                 const std::vector<std::string>& ids) override {
    auto& list = texts_[page];
    for (const auto& id : ids) {
      if (std::none_of(list.begin(), list.end(),
                       [&](const FakeTextObject& t) { return t.id == id; })) {
        return make_error(ErrorCode::kInvalidArgument, "text object not found: " + id);
      }
    }
    for (const auto& id : ids) {
      list.erase(std::remove_if(list.begin(), list.end(),
                                [&](const FakeTextObject& t) { return t.id == id; }),
                 list.end());
    }
    return {};
  }
  [[nodiscard]] Result<std::vector<engine::TextObjectInfo>> text_objects(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    std::vector<engine::TextObjectInfo> out;
    for (const auto& t : text_objects_on(page)) {
      if (!t.deco.empty()) continue;  // 쪽 꾸밈(#260)은 상자가 아니다
      engine::TextObjectInfo info;
      info.id = t.id;
      info.box = t.box;
      info.text = t.line.text;
      info.box_text = t.box_text;
      info.width = t.width;
      info.align = t.align;
      info.first_offset = t.first_offset;
      info.font_size = t.line.font_size;
      info.color = t.line.color;
      info.baseline_origin = t.line.origin;
      info.bbox = {t.line.origin.x, t.line.origin.y - t.line.font_size, 100.0,
                   t.line.font_size * 1.2};
      out.push_back(std::move(info));
    }
    return out;
  }
  // ---- 기존 텍스트 줄 (#65): 가짜 줄 목록 + 상태 토큰(전체 가짜 상태 복사) ----
  struct FakeLine {
    std::string id;
    std::string text;
    bool editable = true;
    bool covers = true;  // 원본 글꼴이 새 글자를 그릴 수 있다
    double size = 12.0;
    std::vector<engine::TextRunInfo> runs{};  // 비면 줄 전체가 한 구간 (#239)
    std::vector<bool> run_covers{};           // 구간별 covers (비면 covers)
  };
  // 구간이 있는 줄 (#239). runs 의 글을 gap_is_space 에 따라 이은 것이 줄 글
  void add_run_line(int page, std::string id, std::vector<engine::TextRunInfo> runs,
                    std::vector<bool> run_covers) {
    std::string text;
    for (const auto& r : runs) text += r.text + (r.gap_is_space ? " " : "");
    FakeLine line{std::move(id), text, true, true, runs.empty() ? 12.0 : runs.front().font_size};
    line.runs = std::move(runs);
    line.run_covers = std::move(run_covers);
    lines_[page].push_back(std::move(line));
  }
  // 문단 (#248): 테스트가 넣는다. 글자 폭은 모두 6pt
  std::map<int, std::vector<engine::TextParagraphInfo>> paragraphs_;
  void add_paragraph(int page, engine::TextParagraphInfo info) {
    paragraphs_[page].push_back(std::move(info));
  }
  std::vector<engine::ParagraphReplacement> paragraph_edits;  // replace_paragraph 호출 기록
  bool refuse_overlap =
      false;  // true 면 allow_overlap·push_below 없는 문단 교체를 "paragraph-overlaps" 로
  [[nodiscard]] Result<engine::TextParagraphInfo> text_paragraph(
      int page, std::string_view id) const override {
    if (auto it = paragraphs_.find(page); it != paragraphs_.end())
      for (const auto& p : it->second)
        if (p.id == id) return p;
    return make_error(ErrorCode::kInvalidArgument, "paragraph not found");
  }
  [[nodiscard]] Result<std::vector<double>> measure_run_glyphs(
      int, std::string_view, int, std::string_view utf8) const override {
    std::vector<double> out;
    for (const char c : utf8)
      if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) out.push_back(6.0);
    return out;
  }
  [[nodiscard]] Result<engine::LineEditResult> replace_paragraph(
      int page, std::string_view id, const engine::ParagraphReplacement& r) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (refuse_overlap && !r.allow_overlap && !r.push_below)
      return make_error(ErrorCode::kInvalidState, "paragraph-overlaps");
    auto found = text_paragraph(page, id);
    if (!found) return std::unexpected(found.error());
    engine::LineEditResult result;
    result.before = next_state_++;
    states_[result.before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    paragraph_edits.push_back(r);
    result.box = "fake-box-" + std::to_string(next_text_++);
    for (const auto& piece : r.pieces) {
      FakeTextObject t;
      t.id = "fake-text-" + std::to_string(next_text_++);
      t.box = result.box;
      t.line.text = piece.utf8;
      t.font_key = piece.fallback_line >= 0 ? "fallback" : "original";
      if (piece.fallback_line >= 0) result.used_fallback = true;
      result.ids.push_back(t.id);
      texts_[page].push_back(std::move(t));
    }
    return result;
  }
  mutable std::vector<std::string> run_cover_queries;  // "run:text" (호출 기록)
  [[nodiscard]] Result<std::vector<engine::TextRunInfo>> line_runs(
      int page, std::string_view line_id) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (line_id.starts_with("onpdf-box-") || line_id.rfind("fake-box-", 0) == 0) {
      std::vector<engine::TextRunInfo> out;
      for (const auto& t : text_objects_on(page)) {
        if (t.box != line_id) continue;
        engine::TextRunInfo r;
        r.text = t.line.text;
        r.font_size = t.line.font_size;
        r.color = t.line.color;
        r.original_font = t.font_key == "original";
        r.font_name = "Fake";
        out.push_back(std::move(r));
      }
      if (out.empty()) return make_error(ErrorCode::kInvalidArgument, "line not found");
      return out;
    }
    for (const auto& l : lines_on(page)) {
      if (l.id != line_id) continue;
      if (!l.runs.empty()) return l.runs;
      engine::TextRunInfo r;
      r.text = l.text;
      r.font_size = l.size;
      r.font_name = "Fake";
      r.font_embedded = true;
      return std::vector<engine::TextRunInfo>{r};
    }
    return make_error(ErrorCode::kInvalidArgument, "line not found");
  }
  [[nodiscard]] Result<bool> run_font_covers(int page, std::string_view line_id, int run,
                                             std::string_view utf8) const override {
    run_cover_queries.push_back(std::to_string(run) + ":" + std::string(utf8));
    if (auto it = paragraphs_.find(page); it != paragraphs_.end())
      for (const auto& p : it->second)
        if (p.id == line_id) return true;  // 문단 (#248): 원본 글꼴로
    for (const auto& l : lines_on(page)) {
      if (l.id != line_id) continue;
      if (run >= 0 && run < static_cast<int>(l.run_covers.size()))
        return static_cast<bool>(l.run_covers[static_cast<std::size_t>(run)]);
      return l.covers;
    }
    return line_font_covers(page, line_id, utf8);
  }
  void add_line(int page, std::string id, std::string text, bool covers = true,
                bool editable = true) {
    lines_[page].push_back(FakeLine{std::move(id), std::move(text), editable, covers, 12.0});
  }
  [[nodiscard]] const std::vector<FakeLine>& lines_on(int page) const {
    static const std::vector<FakeLine> kEmpty;
    const auto it = lines_.find(page);
    return it == lines_.end() ? kEmpty : it->second;
  }
  [[nodiscard]] int document_state_count() const noexcept {
    return static_cast<int>(states_.size());
  }
  bool fail_next_line_edit = false;
  [[nodiscard]] Result<std::vector<engine::TextLineInfo>> text_lines(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    std::vector<engine::TextLineInfo> out;
    double y = 100.0;
    for (const auto& l : lines_on(page)) {
      engine::TextLineInfo info;
      info.id = l.id;
      info.text = l.text;
      info.bbox = {72.0, y, 200.0, l.size * 1.2};
      info.font_size = l.size;
      info.font_name = "Fake";
      info.font_embedded = true;
      info.editable = l.editable;
      if (!l.editable) info.reason = "fake";
      out.push_back(std::move(info));
      y += l.size * 1.5;
    }
    return out;
  }
  [[nodiscard]] Result<bool> line_font_covers(int page, std::string_view line_id,
                                              std::string_view) const override {
    if (line_id.starts_with("onpdf-box-") || line_id.rfind("fake-box-", 0) == 0) {
      for (const auto& t : text_objects_on(page))
        if (t.box == line_id) return t.font_key == "original";
      return make_error(ErrorCode::kInvalidArgument, "line not found");
    }
    for (const auto& l : lines_on(page))
      if (l.id == line_id) return l.covers;
    return make_error(ErrorCode::kInvalidArgument, "line not found");
  }
  std::map<std::string, onpdf::Point> moved_text;  // move_original_text 누적 (상태 토큰에 든다)
  std::string refuse_text_move;                    // 비어 있지 않으면 이 사유로 거절
  [[nodiscard]] Result<engine::DocumentStateId> move_original_text(int page, std::string_view id,
                                                                   onpdf::Point delta) override {
    if (!refuse_text_move.empty())
      return make_error(ErrorCode::kUnsupported,
                        std::string(engine::kOriginalTextRefused) + refuse_text_move);
    const auto& lines = lines_on(page);
    if (std::none_of(lines.begin(), lines.end(), [&](const FakeLine& l) { return l.id == id; }))
      return make_error(ErrorCode::kInvalidArgument, "text not found");
    const engine::DocumentStateId before = next_state_++;
    states_[before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    states_[before].moved_text = moved_text;
    onpdf::Point& at = moved_text[std::string(id)];
    at = {at.x + delta.x, at.y + delta.y};
    return before;
  }
  [[nodiscard]] Result<engine::LineEditResult> remove_text_line(int page,
                                                                std::string_view line_id) override {
    return edit_fake_line(page, line_id, nullptr);
  }
  [[nodiscard]] Result<engine::LineEditResult> replace_text_line(
      int page, std::string_view line_id, const engine::LineReplacement& r) override {
    return edit_fake_line(page, line_id, &r);
  }
  [[nodiscard]] Result<void> restore_document_state(engine::DocumentStateId id) override {
    auto it = states_.find(id);
    if (it == states_.end()) return make_error(ErrorCode::kInvalidState, "undo history evicted");
    texts_ = it->second.texts;
    lines_ = it->second.lines;
    images_ = it->second.images;
    redactions_ = it->second.redactions;
    if (it->second.annots) annots_ = *it->second.annots;
    if (it->second.moved_text) moved_text = *it->second.moved_text;
    return {};
  }
  void drop_document_state(engine::DocumentStateId id) noexcept override { states_.erase(id); }
  [[nodiscard]] Result<engine::DocumentStateId> capture_document_state() override {
    const engine::DocumentStateId id = next_state_++;
    states_[id] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    return id;
  }

  // ---- 리댁션 (#207): 표시와 겹치는 가짜 줄(bbox 는 text_lines 와 같은 규칙)·이미지를 지운다 ----
  bool fail_next_redact = false;
  bool redact_unsupported = false;  // 모든 표시를 kUnsupported 로 거절 (미리보기는 kGlyphMismatch)
  [[nodiscard]] Result<engine::RedactionPreview> preview_redaction(
      const std::vector<engine::RedactionMark>& marks,
      const engine::RedactionOptions& options) const override {
    engine::RedactionPreview preview;
    for (std::size_t i = 0; i < marks.size(); ++i) {
      engine::MarkPreview mp;
      mp.mark = static_cast<int>(i);
      if (!valid(marks[i].page)) return make_error(ErrorCode::kPageNotFound, "page");
      if (redact_unsupported) {
        mp.skip = engine::RedactionSkip::kGlyphMismatch;
      } else {
        for (const auto& l : fake_line_boxes(marks[i].page))
          if (l.second.intersects(marks[i].rect)) mp.glyphs += static_cast<int>(l.first.size());
        if (options.remove_images)
          for (const auto& im : images_on(marks[i].page))
            if (im.rect.intersects(marks[i].rect)) ++mp.images;
      }
      preview.marks.push_back(mp);
    }
    return preview;
  }
  [[nodiscard]] Result<engine::RedactionResult> redact(
      const std::vector<engine::RedactionMark>& marks,
      const engine::RedactionOptions& options) override {
    if (marks.empty()) return make_error(ErrorCode::kInvalidArgument, "no marks");
    for (const auto& m : marks)
      if (!valid(m.page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (fail_next_redact) {
      fail_next_redact = false;
      return make_error(ErrorCode::kSaveVerifyFailed, "injected");
    }
    if (redact_unsupported) return make_error(ErrorCode::kUnsupported, "fake");
    engine::RedactionResult result;
    result.before = next_state_++;
    states_[result.before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
    std::map<int, engine::PageRedactionReport> reports;
    for (const auto& m : marks) {
      auto& rep = reports[m.page];
      rep.page = m.page;
      auto boxes = fake_line_boxes(m.page);
      auto& lines = lines_[m.page];
      for (std::size_t k = 0; k < boxes.size(); ++k) {
        if (!boxes[k].second.intersects(m.rect)) continue;
        rep.glyphs += static_cast<int>(boxes[k].first.size());
        lines.erase(std::find_if(lines.begin(), lines.end(),
                                 [&](const FakeLine& l) { return l.text == boxes[k].first; }));
        boxes[k].second = {};
      }
      if (options.remove_images) {
        auto& images = images_[m.page];
        for (auto it = images.begin(); it != images.end();) {
          if (it->rect.intersects(m.rect)) {
            ++rep.images;
            it = images.erase(it);
          } else {
            ++it;
          }
        }
      }
      redactions_[m.page].push_back(m.rect);
    }
    for (auto& [page, rep] : reports) result.pages.push_back(rep);
    return result;
  }
  [[nodiscard]] bool has_redactions() const noexcept override { return !redactions_.empty(); }
  [[nodiscard]] const std::map<int, std::vector<onpdf::Rect>>& redacted_regions() const noexcept {
    return redactions_;
  }

  // ---- 폼 (#51): 쪽별 위젯. 같은 이름의 위젯은 값을 공유한다 ----
  void add_widget(int page, engine::FormWidgetInfo info) {
    widgets_[page].push_back(std::move(info));
  }
  bool fail_form = false;
  [[nodiscard]] const engine::FormWidgetInfo* widget(int page, const engine::FieldRef& ref) const {
    const auto it = widgets_.find(page);
    if (it == widgets_.end()) return nullptr;
    for (const auto& w : it->second)
      if (w.ref == ref) return &w;
    return nullptr;
  }
  [[nodiscard]] Result<std::vector<engine::FormWidgetInfo>> form_widgets(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    const auto it = widgets_.find(page);
    return it == widgets_.end() ? std::vector<engine::FormWidgetInfo>{} : it->second;
  }
  [[nodiscard]] Result<std::vector<int>> set_form_text(int page, const engine::FieldRef& ref,
                                                       std::string_view utf8) override {
    auto target = mutable_widget(page, ref);
    if (!target) return std::unexpected(target.error());
    if ((*target)->type != engine::FieldType::kText && !(*target)->editable_combo)
      return make_error(ErrorCode::kInvalidArgument, "not text");
    std::string value(utf8);
    if ((*target)->max_len > 0 && value.size() > static_cast<std::size_t>((*target)->max_len))
      value.resize(static_cast<std::size_t>((*target)->max_len));
    return for_field(ref.name, [&](engine::FormWidgetInfo& w) {
      w.value = value;
      w.selected.clear();
      for (std::size_t i = 0; i < w.options.size(); ++i)
        if (w.options[i] == value) w.selected.push_back(static_cast<int>(i));
    });
  }
  [[nodiscard]] Result<std::vector<int>> set_form_checked(int page, const engine::FieldRef& ref,
                                                          bool checked) override {
    auto target = mutable_widget(page, ref);
    if (!target) return std::unexpected(target.error());
    const engine::FieldType type = (*target)->type;
    if (type == engine::FieldType::kRadio && !checked && (*target)->checked)
      return make_error(ErrorCode::kUnsupported, "radio clear");
    const std::string on = (*target)->export_value;
    return for_field(ref.name, [&](engine::FormWidgetInfo& w) {
      if (type == engine::FieldType::kRadio) {
        w.checked = checked && w.ref == ref ? true : (checked ? false : w.checked);
      } else {
        w.checked = checked;
      }
      w.value = checked ? on : (type == engine::FieldType::kRadio ? w.value : "Off");
    });
  }
  [[nodiscard]] Result<std::vector<int>> set_form_selection(
      int page, const engine::FieldRef& ref, const std::vector<int>& indices) override {
    auto target = mutable_widget(page, ref);
    if (!target) return std::unexpected(target.error());
    for (int i : indices)
      if (i < 0 || i >= static_cast<int>((*target)->options.size()))
        return make_error(ErrorCode::kInvalidArgument, "index");
    return for_field(ref.name, [&](engine::FormWidgetInfo& w) {
      w.selected = indices;
      w.value =
          indices.empty() ? std::string() : w.options[static_cast<std::size_t>(indices.front())];
    });
  }

  [[nodiscard]] int annotation_count(int page) const {
    const auto it = annots_.find(page);
    return it == annots_.end() ? 0 : static_cast<int>(it->second.size());
  }
  [[nodiscard]] const FakeAnnot* annotation(int page, std::string_view id) const {
    const auto it = annots_.find(page);
    if (it == annots_.end()) return nullptr;
    for (const auto& a : it->second)
      if (a.snap.id == id) return &a;
    return nullptr;
  }

  // ---- EditableDocument ----
  [[nodiscard]] int page_count() const noexcept override { return static_cast<int>(pages_.size()); }
  [[nodiscard]] Result<engine::PageSize> page_size(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    const FakePage& p = pages_[static_cast<std::size_t>(page)];
    return p.rotation % 2 ? engine::PageSize{p.base.height, p.base.width} : p.base;
  }
  [[nodiscard]] Result<int> page_rotation(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    return pages_[static_cast<std::size_t>(page)].rotation;
  }
  [[nodiscard]] Result<void> set_page_rotation(int page, int q) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    pages_[static_cast<std::size_t>(page)].rotation = q;
    return {};
  }
  [[nodiscard]] Result<void> delete_pages(const std::vector<int>& pages) override {
    if (auto ok = check_list(pages, page_count()); !ok) return ok;
    if (static_cast<int>(pages.size()) >= page_count())
      return make_error(ErrorCode::kInvalidArgument, "all");
    for (auto it = pages.rbegin(); it != pages.rend(); ++it) pages_.erase(pages_.begin() + *it);
    return {};
  }
  [[nodiscard]] Result<void> move_pages(const std::vector<int>& pages, int dest) override {
    const int count = page_count();
    std::vector<int> sorted = pages;
    std::sort(sorted.begin(), sorted.end());
    if (auto ok = check_list(sorted, count); !ok) return ok;
    if (dest < 0 || dest > count - static_cast<int>(pages.size()))
      return make_error(ErrorCode::kInvalidArgument, "dest");
    ++move_calls;
    std::vector<FakePage> block;
    for (int p : pages) block.push_back(pages_[static_cast<std::size_t>(p)]);
    std::vector<FakePage> remaining;
    for (int i = 0; i < count; ++i) {
      if (std::find(pages.begin(), pages.end(), i) == pages.end())
        remaining.push_back(pages_[static_cast<std::size_t>(i)]);
    }
    remaining.insert(remaining.begin() + dest, block.begin(), block.end());
    pages_ = std::move(remaining);
    return {};
  }
  [[nodiscard]] Result<engine::SnapshotId> copy_pages_to_snapshot(
      const std::vector<int>& pages) override {
    if (auto ok = check_list(pages, page_count()); !ok) return std::unexpected(ok.error());
    FakeFile snap;
    for (int p : pages) snap.pages.push_back(pages_[static_cast<std::size_t>(p)]);
    snapshots_[next_] = std::move(snap);
    return next_++;
  }
  [[nodiscard]] Result<engine::SnapshotId> open_snapshot(const std::filesystem::path& file,
                                                         std::string_view password) override {
    const auto it = files_.find(path_to_utf8(file));
    if (it == files_.end()) return make_error(ErrorCode::kFileNotFound, "no such fake file");
    if (it->second.password != password)
      return make_error(ErrorCode::kPasswordRequired, "password");
    snapshots_[next_] = it->second;
    return next_++;
  }
  [[nodiscard]] Result<engine::SnapshotInfo> snapshot_info(engine::SnapshotId id) const override {
    const auto it = snapshots_.find(id);
    if (it == snapshots_.end()) return make_error(ErrorCode::kInvalidArgument, "snapshot");
    engine::SnapshotInfo info;
    info.page_count = static_cast<int>(it->second.pages.size());
    info.permissions.extract = it->second.extract;
    return info;
  }
  [[nodiscard]] Result<void> insert_from_snapshot(engine::SnapshotId id,
                                                  const std::vector<int>& src_pages,
                                                  int at) override {
    const auto it = snapshots_.find(id);
    if (it == snapshots_.end()) return make_error(ErrorCode::kInvalidArgument, "snapshot");
    if (at < 0 || at > page_count()) return make_error(ErrorCode::kInvalidArgument, "at");
    std::vector<FakePage> block;
    if (src_pages.empty()) {
      block = it->second.pages;
    } else {
      for (int p : src_pages) {
        if (p < 0 || p >= static_cast<int>(it->second.pages.size()))
          return make_error(ErrorCode::kInvalidArgument, "src");
        block.push_back(it->second.pages[static_cast<std::size_t>(p)]);
      }
    }
    pages_.insert(pages_.begin() + at, block.begin(), block.end());
    return {};
  }
  void drop_snapshot(engine::SnapshotId id) noexcept override { snapshots_.erase(id); }
  // 빈 쪽은 label −1 (#336)
  [[nodiscard]] Result<void> insert_blank_pages(int at, engine::PageSize size, int count) override {
    if (at < 0 || at > page_count()) return make_error(ErrorCode::kInvalidArgument, "at");
    if (count < 1 || count > 100) return make_error(ErrorCode::kInvalidArgument, "count");
    if (!(size.width >= 1 && size.width <= 14400 && size.height >= 1 && size.height <= 14400))
      return make_error(ErrorCode::kInvalidArgument, "size");
    pages_.insert(pages_.begin() + at, static_cast<std::size_t>(count), FakePage{size, 0, -1});
    return {};
  }

  [[nodiscard]] Result<std::vector<engine::AnnotationInfo>> annotations(int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    std::vector<engine::AnnotationInfo> out;
    const auto it = annots_.find(page);
    if (it == annots_.end()) return out;
    for (std::size_t i = 0; i < it->second.size(); ++i) {
      const FakeAnnot& a = it->second[i];
      engine::AnnotationInfo info;
      info.id = a.snap.id.empty() ? "#" + std::to_string(i) : a.snap.id;
      info.kind = a.snap.kind;
      info.rect = a.rect;
      info.color = a.snap.color;
      info.has_color = !a.has_ap;
      info.contents = a.snap.contents;
      info.author = a.snap.author;
      info.flags = a.snap.flags;
      info.in_reply_to = a.snap.in_reply_to;  // (#389)
      if (!info.in_reply_to.empty()) info.reply_type = engine::ReplyType::kReply;
      info.state = a.snap.state;
      info.state_model = a.snap.state_model;
      info.creation_date = a.snap.creation_date;
      info.editable = a.snap.kind != engine::AnnotationKind::kLink &&
                      a.snap.kind != engine::AnnotationKind::kOther && info.in_reply_to.empty();
      info.border_width = a.snap.border_width;
      info.has_border = a.snap.has_border;
      info.opacity = a.snap.color.a / 255.0f;
      info.has_bs = a.snap.has_bs;
      info.has_appearance = a.has_ap || !a.snap.appearance.empty();
      if (a.snap.line) {  // (#391)
        info.line = a.snap.line;
        info.has_color = true;
        info.has_border = true;
        info.editable = info.in_reply_to.empty();
      }
      if (a.snap.kind == engine::AnnotationKind::kFreeText) {  // (#390)
        info.freetext = freetext_info_of(a);
        info.color = info.freetext->text_color;
        info.has_color = true;
        info.border_width = static_cast<float>(info.freetext->border_width);
        info.has_border = true;
        info.opacity = info.freetext->opacity / 255.0f;
      }
      if (a.snap.kind == engine::AnnotationKind::kInk) info.ink = a.snap.ink;  // (#395)
      if (a.snap.kind == engine::AnnotationKind::kStamp && a.snap.stamp) {  // (#392)
        info.stamp = a.snap.stamp;
        info.opacity = info.stamp->opacity / 255.0f;
        info.has_appearance = info.stamp->has_appearance;
        info.editable = info.stamp->has_appearance && info.in_reply_to.empty();
        if (info.stamp->text) {
          info.color = info.stamp->text->color;
          info.has_color = true;
        }
      }
      out.push_back(std::move(info));
    }
    return out;
  }
  [[nodiscard]] static engine::FreeTextInfo freetext_info_of(const FakeAnnot& a) {
    engine::FreeTextInfo info;
    static_cast<engine::FreeTextStyle&>(info) = a.snap.freetext.value_or(engine::FreeTextStyle{});
    info.has_bs = a.snap.has_bs;
    info.has_callout = a.has_callout;
    info.has_rich_text = a.has_rich_text;
    return info;
  }
  // ---- 텍스트 상자 (#390) ----
  [[nodiscard]] Result<engine::FreeTextState> freetext_info(int page,
                                                            std::string_view id) const override {
    const FakeAnnot* a = annotation(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind != engine::AnnotationKind::kFreeText)
      return make_error(ErrorCode::kInvalidArgument, "not a text box");
    engine::FreeTextState state;
    state.rect = a->rect;
    state.text = a->snap.contents;
    state.info = freetext_info_of(*a);
    return state;
  }
  [[nodiscard]] Result<std::string> set_freetext(int page, std::string_view id,
                                                 const engine::FreeTextUpdate& update) override {
    if (update.appearance.empty())
      return make_error(ErrorCode::kInvalidArgument, "freetext needs an appearance");
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind != engine::AnnotationKind::kFreeText)
      return make_error(ErrorCode::kInvalidArgument, "not a text box");
    if (a->has_callout) return make_error(ErrorCode::kUnsupported, "callout");
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    const engine::FreeTextStyle before = a->snap.freetext.value_or(engine::FreeTextStyle{});
    if (update.style) a->snap.freetext = *update.style;
    if (update.text) a->snap.contents = *update.text;
    if (update.rect) {
      a->rect = *update.rect;
      a->snap.rect = {a->rect.x, a->rect.y, a->rect.right(), a->rect.bottom()};
    }
    a->snap.appearance = update.appearance;
    a->has_ap = true;
    // 채움을 끄거나 /RC 가 있으면 엔진은 같은 NM 으로 다시 만든다 (/Annots 끝으로) — 흉내 낸다
    const std::string nm = a->snap.id;
    const bool recreate =
        (before.fill.has_value() && !a->snap.freetext->fill.has_value()) || a->has_rich_text;
    if (recreate) {
      FakeAnnot moved = *a;
      moved.has_rich_text = false;
      auto& list = annots_[page];
      list.erase(list.begin() + (a - list.data()));
      list.push_back(std::move(moved));
    }
    return nm;
  }
  // ---- 도장 (#392) — 엔진 set_stamp 와 같은 거절 규칙 ----
  [[nodiscard]] Result<engine::StampState> stamp_info(int page,
                                                      std::string_view id) const override {
    const FakeAnnot* a = annotation(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind != engine::AnnotationKind::kStamp || !a->snap.stamp)
      return make_error(ErrorCode::kInvalidArgument, "not a stamp");
    engine::StampState state;
    state.rect = a->rect;
    state.info = *a->snap.stamp;
    if (!state.info.ours) {  // 엔진처럼 다른 프로그램 도장의 크기는 늘 지금 /Rect
      state.info.base_width = a->rect.w;
      state.info.base_height = a->rect.h;
    }
    return state;
  }
  [[nodiscard]] Result<std::string> set_stamp(int page, std::string_view id,
                                              const engine::StampUpdate& update) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind != engine::AnnotationKind::kStamp || !a->snap.stamp)
      return make_error(ErrorCode::kInvalidArgument, "not a stamp");
    engine::StampInfo& info = *a->snap.stamp;
    if (!info.has_appearance) return make_error(ErrorCode::kUnsupported, "stamp-no-appearance");
    const bool restyle = update.angle || update.opacity || update.color;
    if (restyle && !info.ours) return make_error(ErrorCode::kUnsupported, "foreign-stamp");
    if (update.color && info.kind != engine::StampKind::kText)
      return make_error(ErrorCode::kInvalidArgument, "color is for text stamps");
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    engine::StampInfo next = info;
    if (!next.ours) {
      next.base_width = a->rect.w;
      next.base_height = a->rect.h;
    }
    if (update.angle) next.angle = *update.angle;
    if (update.opacity) next.opacity = *update.opacity;
    if (update.color && next.text) {
      next.text->color = *update.color;
      next.text->color.a = 255;
    }
    onpdf::Rect rect = a->rect;
    const auto [bw, bh] =
        engine::stamp_rotated_size(next.base_width, next.base_height, next.angle);
    if (update.rect) {
      const double k = update.rect->w / bw;
      if (std::abs(update.rect->h / (bh * k) - 1.0) > 0.01)
        return make_error(ErrorCode::kInvalidArgument, "stamp-aspect");
      next.base_width *= k;
      next.base_height *= k;
      rect = *update.rect;
    } else if (update.angle) {
      const double cx = a->rect.x + a->rect.w / 2.0, cy = a->rect.y + a->rect.h / 2.0;
      rect = {cx - bw / 2.0, cy - bh / 2.0, bw, bh};
    }
    if (restyle) {
      if (next.kind == engine::StampKind::kText) {
        if (update.appearance.empty())
          return make_error(ErrorCode::kInvalidArgument, "stamp needs an appearance");
        a->snap.appearance = update.appearance;
      } else if (!a->snap.stamp_image) {
        return make_error(ErrorCode::kUnsupported, "stamp-source");
      }
    }
    a->rect = rect;
    a->snap.rect = {rect.x, rect.y, rect.right(), rect.bottom()};
    info = next;
    a->has_ap = true;
    return a->snap.id;
  }
  [[nodiscard]] Result<engine::DocumentStateId> remove_annotation_keeping_state(
      int page, std::string_view id) override {
    if (annotation(page, id) == nullptr)
      return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (refuse_state_tokens) return make_error(ErrorCode::kUnsupported, "signed document");
    const engine::DocumentStateId before = next_state_++;
    states_[before] = FakeState{texts_, lines_, images_, redactions_, annots_};
    if (auto removed = remove_annotation(page, id); !removed) {
      states_.erase(before);
      return std::unexpected(removed.error());
    }
    return before;
  }
  // 테스트용: 다른 프로그램 도장을 흉내 낸다 (AP 유무 선택, 소스 없음)
  std::string add_foreign_stamp(int page, onpdf::Rect rect, std::string name, bool has_ap = true,
                                std::uint8_t opacity = 255) {
    FakeAnnot a;
    a.snap.kind = engine::AnnotationKind::kStamp;
    a.snap.id = "foreign-" + std::to_string(next_nm_++);
    a.snap.stamp = engine::StampInfo{};
    a.snap.stamp->kind = engine::StampKind::kImage;
    a.snap.stamp->name = std::move(name);
    a.snap.stamp->base_width = rect.w;
    a.snap.stamp->base_height = rect.h;
    a.snap.stamp->opacity = opacity;
    a.snap.stamp->ours = false;
    a.snap.stamp->has_source = false;
    a.snap.stamp->has_appearance = has_ap;
    a.snap.flags = engine::kAnnotFlagPrint;
    a.rect = rect;
    a.snap.rect = {rect.x, rect.y, rect.right(), rect.bottom()};
    a.has_ap = has_ap;
    annots_[page].push_back(std::move(a));
    return annots_[page].back().snap.id;
  }
  // ---- 선·화살표 (#391) ----
  [[nodiscard]] Result<engine::LineState> line_info(int page, std::string_view id) const override {
    const FakeAnnot* a = annotation(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (!a->snap.line) return make_error(ErrorCode::kInvalidArgument, "not a line");
    engine::LineState state;
    state.info = *a->snap.line;
    state.color = a->snap.color;
    // 엔진처럼 /BS /W·/Border 의 값을 그대로(0 포함) 돌려준다 — 정규화는 Command 몫
    state.border_width = a->snap.has_border ? a->snap.border_width : 1.0;
    return state;
  }
  [[nodiscard]] Result<std::string> set_line(int page, std::string_view id,
                                             const engine::LineUpdate& update) override {
    if (update.appearance.empty())
      return make_error(ErrorCode::kInvalidArgument, "line needs an appearance");
    if (update.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs rect");
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (!a->snap.line) return make_error(ErrorCode::kInvalidArgument, "not a line");
    if (a->snap.line->has_leader) return make_error(ErrorCode::kUnsupported, "leader");
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    if (update.points) a->snap.line->points = *update.points;
    if (update.style) static_cast<engine::LineStyle&>(*a->snap.line) = *update.style;
    if (update.color) a->snap.color = *update.color;
    // 엔진과 같다: 유효 폭(새 값 또는 지금 값)이 양수여야 한다 — 폭 0 인 다른 프로그램 선에
    // 폭 없이 set_line 하면 거절된다(리뷰 W2 — Command 가 1 로 정규화해 넘겨야 한다)
    const double width = update.border_width.value_or(a->snap.border_width);
    if (!(width > 0)) return make_error(ErrorCode::kInvalidArgument, "width");
    if (update.border_width) {
      a->snap.border_width = static_cast<float>(*update.border_width);
      a->snap.has_border = true;
    }
    a->rect = update.rect;
    a->snap.rect = {a->rect.x, a->rect.y, a->rect.right(), a->rect.bottom()};
    a->snap.appearance = update.appearance;
    a->has_ap = true;
    a->line_ours = true;
    return a->snap.id;
  }
  // 테스트용: 다른 프로그램 선을 흉내 낸다 (AP 는 있지만 우리 것이 아니다, 점은 쪽 포인트)
  std::string add_foreign_line(int page, std::vector<Point> points, engine::LineStyle style,
                               engine::Color color, double width, bool has_leader = false) {
    FakeAnnot a;
    a.snap.kind = points.size() > 2 ? engine::AnnotationKind::kPolyLine
                                    : engine::AnnotationKind::kLine;
    a.snap.id = "foreign-" + std::to_string(next_nm_++);
    a.snap.line = engine::LineInfo{};
    static_cast<engine::LineStyle&>(*a.snap.line) = std::move(style);
    a.snap.line->polyline = points.size() > 2;
    a.snap.line->has_leader = has_leader;
    a.snap.line->points = std::move(points);
    a.snap.color = color;
    a.snap.has_color = true;
    a.snap.border_width = static_cast<float>(width);
    a.snap.has_border = true;
    a.snap.flags = engine::kAnnotFlagPrint;
    double x0 = a.snap.line->points[0].x, y0 = a.snap.line->points[0].y, x1 = x0, y1 = y0;
    for (const Point& p : a.snap.line->points) {
      x0 = std::min(x0, p.x), y0 = std::min(y0, p.y);
      x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    }
    a.rect = {x0 - width, y0 - width, (x1 - x0) + 2 * width, (y1 - y0) + 2 * width};
    a.snap.rect = {a.rect.x, a.rect.y, a.rect.right(), a.rect.bottom()};
    a.has_ap = true;
    annots_[page].push_back(std::move(a));
    return annots_[page].back().snap.id;
  }
  [[nodiscard]] Result<std::string> add_annotation(int page,
                                                   const engine::AnnotationSpec& spec) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (page == fail_add_on_page) return make_error(ErrorCode::kInvalidState, "injected failure");
    FakeAnnot a;
    if (!spec.in_reply_to.empty()) {  // 답글 (#389): 부모 자리, 빈 AP, 부모 NM 확보
      if (spec.kind != engine::AnnotationKind::kText)
        return make_error(ErrorCode::kInvalidArgument, "reply must be a text annotation");
      FakeAnnot* parent = find_mutable(page, spec.in_reply_to);
      if (parent == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
      if (parent->snap.id.empty()) parent->snap.id = "fake-" + std::to_string(next_nm_++);
      a.snap.in_reply_to = parent->snap.id;
      a.snap.state = spec.state;
      a.snap.state_model = spec.state.empty()         ? std::string{}
                           : spec.state_model.empty() ? std::string(engine::kStateModelReview)
                                                      : spec.state_model;
      a.snap.creation_date = "D:20260101000000Z";
      a.snap.kind = spec.kind;
      a.snap.id = spec.id.empty() ? "fake-" + std::to_string(next_nm_++) : spec.id;
      a.snap.flags = spec.flags;
      a.snap.contents = spec.contents;
      a.snap.author = spec.author;
      a.snap.rect = parent->snap.rect;
      a.rect = parent->rect;
      a.has_ap = true;
      annots_[page].push_back(std::move(a));
      return annots_[page].back().snap.id;
    }
    if (spec.kind == engine::AnnotationKind::kFreeText) {  // (#390) 스타일·AP 필수
      if (!spec.freetext) return make_error(ErrorCode::kInvalidArgument, "freetext needs a style");
      if (spec.appearance.empty())
        return make_error(ErrorCode::kInvalidArgument, "freetext needs an appearance");
      if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "freetext needs rect");
      a.snap.freetext = spec.freetext;
      a.snap.appearance = spec.appearance;
      a.has_ap = true;
    }
    if (spec.kind == engine::AnnotationKind::kStamp) {  // (#392) rect + (텍스트·AP | 이미지)
      if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "stamp needs rect");
      const bool text = spec.stamp_text.has_value();
      if (text && spec.appearance.empty())
        return make_error(ErrorCode::kInvalidArgument, "stamp needs an appearance");
      if (!text && !spec.stamp_image)
        return make_error(ErrorCode::kInvalidArgument, "stamp needs text or an image");
      engine::StampInfo info;
      info.kind = text ? engine::StampKind::kText : engine::StampKind::kImage;
      info.angle = spec.stamp_angle;
      info.base_width = spec.stamp_base_width > 0.0 ? spec.stamp_base_width : spec.rect.w;
      info.base_height = spec.stamp_base_height > 0.0 ? spec.stamp_base_height : spec.rect.h;
      info.opacity = spec.color.a;
      info.ours = true;
      info.has_appearance = true;
      info.has_source = !text;
      if (text) {
        info.text = *spec.stamp_text;
        info.text->color.a = 255;
        info.name = spec.stamp_text->name;
        a.snap.appearance = spec.appearance;
      } else {
        info.image_width_px = spec.stamp_image_px[0];
        info.image_height_px = spec.stamp_image_px[1];
        a.snap.stamp_image = spec.stamp_image;
      }
      a.snap.stamp = std::move(info);
      a.has_ap = true;
    }
    if (engine::is_line_kind(spec.kind)) {  // (#391) 점 ≥ 2·AP·rect 필수
      const bool polyline = spec.kind == engine::AnnotationKind::kPolyLine;
      if (spec.line_points.size() < 2 || (!polyline && spec.line_points.size() != 2))
        return make_error(ErrorCode::kInvalidArgument, "line needs two points");
      if (spec.appearance.empty())
        return make_error(ErrorCode::kInvalidArgument, "line needs an appearance");
      if (spec.rect.empty()) return make_error(ErrorCode::kInvalidArgument, "line needs rect");
      a.snap.line = engine::LineInfo{};
      static_cast<engine::LineStyle&>(*a.snap.line) = spec.line_style.value_or(engine::LineStyle{});
      a.snap.line->points = spec.line_points;
      a.snap.line->polyline = polyline;
      a.snap.appearance = spec.appearance;
      a.has_ap = true;
      a.line_ours = true;
    }
    a.snap.kind = spec.kind;
    a.snap.id = spec.id.empty() ? "fake-" + std::to_string(next_nm_++) : spec.id;
    a.snap.color = spec.color;
    a.snap.has_color = true;
    a.snap.flags = spec.flags;
    a.snap.contents = spec.contents;
    a.snap.author = spec.author;
    a.snap.has_border = spec.border_width > 0;
    a.snap.border_width = static_cast<float>(spec.border_width);
    if (spec.interior) {
      a.snap.interior = *spec.interior;
      a.snap.has_interior = true;
    }
    a.rect = spec.rect;
    a.snap.ink = spec.ink;  // 가짜 문서는 쪽 포인트 = 사용자 좌표 (#395)
    for (const auto& q : spec.quads) {
      if (a.rect.empty()) {
        a.rect = q;
        continue;
      }
      const double x0 = std::min(a.rect.x, q.x), y0 = std::min(a.rect.y, q.y);
      const double x1 = std::max(a.rect.right(), q.right()),
                   y1 = std::max(a.rect.bottom(), q.bottom());
      a.rect = {x0, y0, x1 - x0, y1 - y0};
    }
    a.snap.rect = {a.rect.x, a.rect.y, a.rect.right(), a.rect.bottom()};
    annots_[page].push_back(std::move(a));
    return annots_[page].back().snap.id;
  }
  [[nodiscard]] Result<engine::AnnotationSnapshot> snapshot_annotation(
      int page, std::string_view id) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    // 실제 엔진처럼 AP 를 지우고 읽는다 — 답글의 빈 AP 는 겉모양이라 남긴다 (#389). 텍스트
    // 상자의 AP 는 우리가 쓴 것이라 지우지 않고 보관한다 (#390)
    if (a->snap.in_reply_to.empty() && a->snap.kind != engine::AnnotationKind::kFreeText &&
        !a->snap.line && a->snap.kind != engine::AnnotationKind::kStamp)  // 도장도 남긴다 (#392)
      a->has_ap = false;
    engine::AnnotationSnapshot snap = a->snap;
    snap.replies.clear();
    if (snap.line) snap.appearance.clear();  // (#391) 엔진처럼 비운다 — Command 가 빌더로 채운다
    for (const std::string& d : descendants(page, snap.id)) {  // 후손 전위 순서 (#389)
      const FakeAnnot* child = annotation(page, d);
      if (child == nullptr) continue;
      engine::AnnotationSnapshot r = child->snap;
      r.replies.clear();
      snap.replies.push_back(std::move(r));
    }
    return snap;
  }
  [[nodiscard]] Result<void> remove_annotation(int page, std::string_view id) override {
    auto& list = annots_[page];
    for (auto it = list.begin(); it != list.end(); ++it) {
      if (matches(*it, static_cast<int>(it - list.begin()), id)) {
        const std::vector<std::string> gone = descendants(page, it->snap.id);  // 연쇄 (#389)
        list.erase(it);
        for (const std::string& d : gone) {
          for (auto k = list.begin(); k != list.end(); ++k) {
            if (k->snap.id == d) {
              list.erase(k);
              break;
            }
          }
        }
        return {};
      }
    }
    return make_error(ErrorCode::kInvalidArgument, "annotation not found");
  }
  [[nodiscard]] Result<void> restore_annotation(int page,
                                                const engine::AnnotationSnapshot& snap) override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (fail_restores > 0) {
      --fail_restores;
      return make_error(ErrorCode::kInvalidState, "injected restore failure");
    }
    if (engine::is_line_kind(snap.kind) && (snap.appearance.empty() || !snap.line))  // (#391)
      return make_error(ErrorCode::kInvalidState, "line snapshot needs an appearance");
    if (snap.kind == engine::AnnotationKind::kStamp) {  // (#392) 우리 것만 스냅샷으로 되살아난다
      if (!snap.stamp || !snap.stamp->ours)
        return make_error(ErrorCode::kUnsupported, "foreign stamp needs a state token");
      if (snap.stamp->kind == engine::StampKind::kText ? snap.appearance.empty()
                                                       : !snap.stamp_image)
        return make_error(ErrorCode::kInvalidState, "stamp snapshot needs its source");
    }
    const auto push = [&](const engine::AnnotationSnapshot& s) {
      FakeAnnot a;
      a.snap = s;
      a.snap.replies.clear();
      a.rect = {s.rect[0], s.rect[1], s.rect[2] - s.rect[0], s.rect[3] - s.rect[1]};
      if (s.line && !s.line_rect.empty()) {  // (#391) 본문의 기준 상자
        a.rect = s.line_rect;
        a.snap.rect = {a.rect.x, a.rect.y, a.rect.right(), a.rect.bottom()};
        a.line_ours = true;
      }
      a.has_ap = (!s.in_reply_to.empty() && s.kind == engine::AnnotationKind::kText) ||  // 빈 AP
                 (s.kind == engine::AnnotationKind::kFreeText && !s.appearance.empty()) ||  // (#390)
                 (s.line.has_value() && !s.appearance.empty()) ||                          // (#391)
                 (s.kind == engine::AnnotationKind::kStamp);                               // (#392)
      annots_[page].push_back(std::move(a));
    };
    push(snap);
    for (const auto& r : snap.replies) push(r);  // 후손 (#389)
    return {};
  }
  // 이 주석에 달린 답글(후손) id — 전위 순서 (#389)
  [[nodiscard]] std::vector<std::string> descendants(int page, std::string_view id) const {
    std::vector<std::string> out;
    const auto it = annots_.find(page);
    if (it == annots_.end()) return out;
    for (const FakeAnnot& a : it->second) {
      if (a.snap.in_reply_to != id || a.snap.id.empty()) continue;
      out.push_back(a.snap.id);
      for (std::string& d : descendants(page, a.snap.id)) out.push_back(std::move(d));
    }
    return out;
  }
  // 답글 NM → 부모 NM (#389, 엔진 연결표에 해당)
  [[nodiscard]] std::map<std::string, std::string> reply_links() const {
    std::map<std::string, std::string> links;
    for (const auto& [page, list] : annots_)
      for (const FakeAnnot& a : list)
        if (!a.snap.in_reply_to.empty()) links[a.snap.id] = a.snap.in_reply_to;
    return links;
  }
  [[nodiscard]] Result<void> set_annotation_color(int page, std::string_view id,
                                                  engine::Color color) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind == engine::AnnotationKind::kFreeText)
      return make_error(ErrorCode::kUnsupported, "use set_freetext");
    if (a->snap.line) return make_error(ErrorCode::kUnsupported, "use set_line");  // (#391)
    if (a->snap.kind == engine::AnnotationKind::kStamp)
      return make_error(ErrorCode::kUnsupported, "use set_stamp");  // (#392)
    a->has_ap = false;
    a->snap.color = color;
    return {};
  }
  [[nodiscard]] Result<void> set_annotation_contents(int page, std::string_view id,
                                                     std::string_view utf8) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind == engine::AnnotationKind::kFreeText)
      return make_error(ErrorCode::kUnsupported, "use set_freetext");
    a->snap.contents = std::string(utf8);
    return {};
  }
  [[nodiscard]] Result<void> set_annotation_border_width(int page, std::string_view id,
                                                         double width) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind == engine::AnnotationKind::kFreeText)
      return make_error(ErrorCode::kUnsupported, "use set_freetext");
    if (a->snap.line) return make_error(ErrorCode::kUnsupported, "use set_line");  // (#391)
    if (a->snap.kind == engine::AnnotationKind::kStamp)
      return make_error(ErrorCode::kUnsupported, "use set_stamp");  // (#392)
    if (a->snap.has_bs)
      return make_error(ErrorCode::kInvalidArgument, "border width is fixed by /BS");
    if (!(width > 0)) return make_error(ErrorCode::kInvalidArgument, "width");
    a->has_ap = false;
    a->snap.border_width = static_cast<float>(width);
    a->snap.has_border = true;
    return {};
  }
  [[nodiscard]] Result<std::string> set_ink_strokes(
      int page, std::string_view id,
      const std::vector<std::vector<Point>>& strokes) override {  // (#395)
    if (strokes.empty()) return make_error(ErrorCode::kInvalidArgument, "ink-strokes");
    for (const auto& s : strokes)
      if (s.size() < 2) return make_error(ErrorCode::kInvalidArgument, "ink-strokes");
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (a->snap.kind != engine::AnnotationKind::kInk)
      return make_error(ErrorCode::kUnsupported, "set_ink_strokes");
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    a->snap.ink = strokes;
    double x0 = strokes[0][0].x, y0 = strokes[0][0].y, x1 = x0, y1 = y0;
    for (const auto& s : strokes)
      for (const Point& p : s) {
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
      }
    const double half = a->snap.border_width / 2.0;  // 실제 엔진의 다음 렌더가 굵기/2 를 더한다
    a->rect = {x0 - half, y0 - half, x1 - x0 + 2 * half, y1 - y0 + 2 * half};
    a->snap.rect = {a->rect.x, a->rect.y, a->rect.right(), a->rect.bottom()};
    a->has_ap = false;
    return a->snap.id;
  }
  [[nodiscard]] Result<std::string> move_annotation(int page, std::string_view id, Point delta,
                                                    std::string_view appearance = {}) override {
    FakeAnnot* a = find_mutable(page, id);
    if (a == nullptr) return make_error(ErrorCode::kInvalidArgument, "annotation not found");
    if (!engine::annotation_movable(a->snap.kind))
      return make_error(ErrorCode::kUnsupported, "annotation kind cannot be moved");
    if (a->snap.line) return make_error(ErrorCode::kUnsupported, "use set_line");  // (#391)
    if (a->snap.kind == engine::AnnotationKind::kStamp && a->snap.stamp &&
        !a->snap.stamp->has_appearance)
      return make_error(ErrorCode::kUnsupported, "stamp-no-appearance");  // (#392)
    if (a->snap.id.empty()) a->snap.id = "fake-" + std::to_string(next_nm_++);
    if (a->snap.kind == engine::AnnotationKind::kFreeText && !a->has_callout) {  // (#390)
      if (appearance.empty())
        return make_error(ErrorCode::kInvalidArgument, "freetext move needs an appearance");
      a->snap.appearance = std::string(appearance);
      a->has_ap = true;
    } else if (a->snap.kind != engine::AnnotationKind::kStamp) {  // 도장은 /Rect 만 (#392)
      a->has_ap = false;
    }
    a->rect.x += delta.x;  // 가짜 문서는 쪽 포인트만 쓴다 (회전 없음)
    a->rect.y += delta.y;
    a->snap.rect = {a->rect.x, a->rect.y, a->rect.right(), a->rect.bottom()};
    for (auto& stroke : a->snap.ink)
      for (Point& p : stroke) {
        p.x += delta.x;
        p.y += delta.y;
      }
    return a->snap.id;
  }
  // 테스트용: 다른 프로그램이 /BS /W 로 만든 주석을 흉내 낸다 (/Border 는 없음)
  void set_bs(int page, std::string_view id) {
    if (FakeAnnot* a = find_mutable(page, id)) {
      a->snap.has_bs = true;
      a->snap.has_border = false;
      a->snap.border_width = 0;
    }
  }
  // 테스트용: 렌더를 흉내 내 AP 를 만든다 (색 변경이 AP 를 지우는지 확인)
  void fake_render(int page) {
    for (auto& a : annots_[page]) a.has_ap = true;
  }

  // ---- 쪽 꾸밈 (#260) ----
  std::set<int> refused_pages;  // render_refused 가 참인 쪽
  [[nodiscard]] Result<std::vector<engine::DecorationObjectInfo>> page_decorations(
      int page) const override {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    std::vector<engine::DecorationObjectInfo> out;
    for (const auto& t : text_objects_on(page))
      if (!t.deco.empty()) out.push_back({t.id, t.deco, t.role, t.config});
    return out;
  }
  // 이미지 워터마크 (#268): 자리마다 role "image" 객체 하나 (글은 "<image>")
  int image_xobjects = 0;  // add_decoration_images 호출 수 (공유 XObject 하나씩)
  [[nodiscard]] Result<std::vector<std::string>> add_decoration_images(
      const engine::DecorationImageSpec& image,
      const std::vector<engine::DecorationImagePlacement>& placements,
      const engine::DecorationMark& mark) override {
    (void)image;
    ++image_xobjects;
    std::vector<std::string> ids;
    for (const auto& p : placements) {
      if (!valid(p.page)) return make_error(ErrorCode::kPageNotFound, "page");
      FakeTextObject t;
      t.id = "fake-image-" + std::to_string(next_text_++);
      t.deco = mark.set;
      t.role = "image";
      t.config = mark.config;
      t.line.text = "<image>";
      texts_[p.page].push_back(t);
      ids.push_back(t.id);
    }
    return ids;
  }
  [[nodiscard]] bool render_refused(int page) const override {
    return refused_pages.count(page) > 0;
  }
  // "role:글" 목록 (쪽의 꾸밈 객체 순서)
  [[nodiscard]] std::vector<std::string> decoration_dump(int page) const {
    std::vector<std::string> out;
    for (const auto& t : text_objects_on(page))
      if (!t.deco.empty()) out.push_back(t.role + ":" + t.line.text);
    return out;
  }

  // ---- 목차 (#256): 실제 오버레이에 쪽 label + 1 을 쪽 id 로 쓴다 ----
  void seed_outline(const view::Outline& base) {
    outline_ = std::make_unique<engine::detail::OutlineOverlay>(base);
  }
  // "깊이|제목|쪽(1부터, 대상 없음 -, 원래 대상 o)" 전위 순서
  [[nodiscard]] std::vector<std::string> outline_dump() const {
    std::vector<std::string> out;
    if (!outline_) return out;
    outline_->for_each([&](int n, int depth) {
      const auto& node = outline_->node(n);
      std::string page = "o";
      if (node.target) {
        const int index = page_of_label(static_cast<int>(node.target->page_id) - 1);
        page = index < 0 ? "-" : std::to_string(index + 1);
      }
      const std::string title =
          node.title ? *node.title
                     : outline_->source_titles()[static_cast<std::size_t>(node.source)];
      out.push_back(std::to_string(depth) + "|" + title + "|" + page);
    });
    return out;
  }
  [[nodiscard]] Result<std::string> add_outline_item(const engine::OutlineInsert& spec) override {
    ensure_outline();
    if (spec.target.page < 0 || spec.target.page >= page_count())
      return make_error(ErrorCode::kPageNotFound, "page");
    std::string id = spec.id.empty() ? engine::make_outline_item_id() : spec.id;
    engine::detail::OverlayTarget target{
        static_cast<std::uint64_t>(pages_[static_cast<std::size_t>(spec.target.page)].label) + 1,
        0.0, spec.target.at_pt.y};
    auto added = outline_->add(spec.parent_id, spec.index, id,
                               engine::sanitize_outline_title(spec.title), target);
    if (!added) return std::unexpected(added.error());
    return id;
  }
  [[nodiscard]] Result<std::vector<engine::OutlinePosition>> detach_outline_items(
      const std::vector<std::string>& ids) override {
    ensure_outline();
    return outline_->detach(ids);
  }
  [[nodiscard]] Result<void> reattach_outline_items(
      const std::vector<engine::OutlinePosition>& positions) override {
    ensure_outline();
    return outline_->reattach(positions);
  }
  [[nodiscard]] Result<engine::OutlinePosition> move_outline_item(std::string_view id,
                                                                  std::string_view parent_id,
                                                                  int index) override {
    ensure_outline();
    return outline_->move(id, parent_id, index);
  }
  [[nodiscard]] Result<void> set_outline_title(std::string_view id, std::string title) override {
    ensure_outline();
    return outline_->set_title(id, engine::sanitize_outline_title(title));
  }
  [[nodiscard]] Result<void> restore_outline_title(std::string_view id) override {
    ensure_outline();
    return outline_->restore_title(id);
  }
  [[nodiscard]] Result<engine::OutlineTargetToken> set_outline_target(
      std::string_view id, std::optional<engine::OutlineTarget> target) override {
    ensure_outline();
    std::optional<engine::detail::OverlayTarget> next;
    if (target)
      next = engine::detail::OverlayTarget{
          static_cast<std::uint64_t>(pages_.at(static_cast<std::size_t>(target->page)).label) + 1,
          0.0, target->at_pt.y};
    auto previous = outline_->set_target(id, next);
    if (!previous) return std::unexpected(previous.error());
    engine::OutlineTargetToken token;
    if (*previous) token = {true, (*previous)->page_id, (*previous)->user_x, (*previous)->user_y};
    return token;
  }
  [[nodiscard]] Result<void> restore_outline_target(
      std::string_view id, const engine::OutlineTargetToken& previous) override {
    ensure_outline();
    std::optional<engine::detail::OverlayTarget> value;
    if (previous.overridden)
      value = engine::detail::OverlayTarget{previous.page_id, previous.user_x, previous.user_y};
    auto restored = outline_->set_target(id, value);
    if (!restored) return std::unexpected(restored.error());
    return {};
  }
  [[nodiscard]] Result<engine::OutlineItemState> outline_item(std::string_view id) const override {
    if (!outline_) return make_error(ErrorCode::kInvalidArgument, "no outline");
    const int index = outline_->find(id);
    if (index < 0 || !outline_->attached(index))
      return make_error(ErrorCode::kInvalidArgument, "unknown outline item");
    const auto& node = outline_->node(index);
    engine::OutlineItemState state;
    state.position = outline_->position(index);
    state.title_overridden = node.title.has_value();
    state.title =
        node.title ? *node.title : outline_->source_titles()[static_cast<std::size_t>(node.source)];
    return state;
  }

 private:
  void ensure_outline() {
    if (!outline_) outline_ = std::make_unique<engine::detail::OutlineOverlay>(view::Outline{});
  }
  [[nodiscard]] int page_of_label(int label) const {
    for (std::size_t i = 0; i < pages_.size(); ++i)
      if (pages_[i].label == label) return static_cast<int>(i);
    return -1;
  }
  std::unique_ptr<engine::detail::OutlineOverlay> outline_;

  Result<engine::FormWidgetInfo*> mutable_widget(int page, const engine::FieldRef& ref) {
    if (fail_form) return make_error(ErrorCode::kInvalidState, "form failure");
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    for (auto& w : widgets_[page]) {
      if (w.ref != ref) continue;
      if (w.read_only) return make_error(ErrorCode::kPermissionDenied, "read-only");
      return &w;
    }
    return make_error(ErrorCode::kInvalidArgument, "field not found: " + ref.name);
  }
  template <class F>
  std::vector<int> for_field(const std::string& name, F&& apply) {
    std::vector<int> pages;
    for (auto& [p, list] : widgets_) {
      for (auto& w : list) {
        if (w.ref.name != name) continue;
        apply(w);
        if (pages.empty() || pages.back() != p) pages.push_back(p);
      }
    }
    return pages;
  }
  [[nodiscard]] bool valid(int page) const { return page >= 0 && page < page_count(); }
  static bool matches(const FakeAnnot& a, int index, std::string_view id) {
    if (!id.empty() && id.front() == '#') return std::to_string(index) == id.substr(1);
    return a.snap.id == id;
  }
  FakeAnnot* find_mutable(int page, std::string_view id) {
    auto it = annots_.find(page);
    if (it == annots_.end()) return nullptr;
    for (std::size_t i = 0; i < it->second.size(); ++i)
      if (matches(it->second[i], static_cast<int>(i), id)) return &it->second[i];
    return nullptr;
  }
  static Result<void> check_list(const std::vector<int>& pages, int count) {
    if (pages.empty()) return make_error(ErrorCode::kInvalidArgument, "empty");
    for (std::size_t i = 0; i < pages.size(); ++i) {
      if (pages[i] < 0 || pages[i] >= count)
        return make_error(ErrorCode::kInvalidArgument, "range");
      if (i > 0 && pages[i] <= pages[i - 1])
        return make_error(ErrorCode::kInvalidArgument, "order");
    }
    return {};
  }
  std::vector<FakePage> pages_;
  std::map<engine::SnapshotId, FakeFile> snapshots_;
  std::map<std::string, FakeFile> files_;
  engine::SnapshotId next_ = 1;
  std::map<int, std::vector<FakeAnnot>> annots_;
  int next_nm_ = 1;
  std::map<int, std::vector<FakeTextObject>> texts_;
  std::map<int, std::vector<FakeImage>> images_;
  std::map<int, std::vector<engine::FormWidgetInfo>> widgets_;
  struct FakeDetached {
    int page = 0;
    std::vector<std::pair<std::size_t, FakeTextObject>> texts;
    std::vector<std::pair<std::size_t, FakeImage>> images;
  };
  std::map<engine::DetachedId, FakeDetached> detached_;
  engine::DetachedId next_detached_ = 1;
  // 마크 없는 이미지의 id 는 "#obj<index>" (엔진과 같은 규칙)
  void renumber_foreign(int page) {
    auto& images = images_[page];
    const int base = static_cast<int>(texts_[page].size());
    for (std::size_t k = 0; k < images.size(); ++k) {
      if (!images[k].marked) images[k].id = "#obj" + std::to_string(base + static_cast<int>(k));
    }
  }
  std::map<int, std::vector<FakeLine>> lines_;
  struct FakeState {
    std::map<int, std::vector<FakeTextObject>> texts;
    std::map<int, std::vector<FakeLine>> lines;
    std::map<int, std::vector<FakeImage>> images;
    std::map<int, std::vector<onpdf::Rect>> redactions;
    std::optional<std::map<int, std::vector<FakeAnnot>>> annots;  // 도장 토큰만 (#392)
    std::optional<std::map<std::string, onpdf::Point>> moved_text{};  // 글 이동 토큰만 (#465)
  };
  std::map<int, std::vector<onpdf::Rect>> redactions_;
  // text_lines 와 같은 규칙의 줄 bbox (원문, 상자)
  [[nodiscard]] std::vector<std::pair<std::string, onpdf::Rect>> fake_line_boxes(int page) const {
    std::vector<std::pair<std::string, onpdf::Rect>> out;
    double y = 100.0;
    for (const auto& l : lines_on(page)) {
      out.emplace_back(l.text, onpdf::Rect{72.0, y, 200.0, l.size * 1.2});
      y += l.size * 1.5;
    }
    return out;
  }
  std::map<engine::DocumentStateId, FakeState> states_;
  engine::DocumentStateId next_state_ = 1;
  Result<engine::LineEditResult> edit_fake_line(int page, std::string_view line_id,
                                                const engine::LineReplacement* r) {
    if (!valid(page)) return make_error(ErrorCode::kPageNotFound, "page");
    if (fail_next_line_edit) {
      fail_next_line_edit = false;
      return make_error(ErrorCode::kJobFailed, "injected");
    }
    engine::LineEditResult result;
    const bool onpdf_box = line_id.starts_with("onpdf-box-") || line_id.rfind("fake-box-", 0) == 0;
    auto covers = line_font_covers(page, line_id, r ? r->utf8 : "");
    if (!covers) return std::unexpected(covers.error());
    if (!onpdf_box) {
      auto& lines = lines_[page];
      auto it = std::find_if(lines.begin(), lines.end(),
                             [&](const FakeLine& l) { return l.id == line_id; });
      if (it == lines.end()) return make_error(ErrorCode::kInvalidArgument, "line not found");
      if (!it->editable) return make_error(ErrorCode::kUnsupported, "fake");
      if (r != nullptr && r->runs.empty() && !*covers && !r->fallback)
        return make_error(ErrorCode::kInvalidArgument, "original font cannot draw the text");
      result.before = next_state_++;
      states_[result.before] = FakeState{texts_, lines_, images_, redactions_, std::nullopt};
      lines.erase(it);
    } else {
      auto& texts = texts_[page];
      const bool any = std::any_of(texts.begin(), texts.end(),
                                   [&](const FakeTextObject& t) { return t.box == line_id; });
      if (!any) return make_error(ErrorCode::kInvalidArgument, "text box not found");
      texts.erase(std::remove_if(texts.begin(), texts.end(),
                                 [&](const FakeTextObject& t) { return t.box == line_id; }),
                  texts.end());
    }
    if (r != nullptr && !r->runs.empty()) {  // 구간 수정 (#239): 구간마다 객체 하나
      const std::string box =
          onpdf_box ? std::string(line_id) : "fake-box-" + std::to_string(next_text_++);
      for (const auto& run : r->runs) {
        FakeTextObject t;
        t.id = "fake-text-" + std::to_string(next_text_++);
        t.box = box;
        t.line.text = run.utf8;
        t.line.font_size = r->size.value_or(12.0);
        if (r->color) t.line.color = *r->color;
        if (run.fallback) {
          t.font_key = run.fallback->font.key;
          font_keys_[t.font_key] = run.fallback->font.ttf.size();
          result.used_fallback = true;
          result.fallback_runs.push_back(run.source);
        } else {
          t.font_key = "original";
        }
        result.ids.push_back(t.id);
        texts_[page].push_back(std::move(t));
      }
      result.box = box;
    } else if (r != nullptr) {
      FakeTextObject t;
      t.id = "fake-text-" + std::to_string(next_text_++);
      t.box = onpdf_box ? std::string(line_id) : "fake-box-" + std::to_string(next_text_++);
      t.line.text = r->utf8;
      t.line.font_size = r->size.value_or(12.0);
      if (r->color) t.line.color = *r->color;
      t.box_text = r->utf8;
      if (*covers && !r->force_fallback) {
        t.font_key = "original";
      } else {
        t.font_key = r->fallback ? r->fallback->font.key : "";
        font_keys_[t.font_key] = r->fallback ? r->fallback->font.ttf.size() : 0;
        result.used_fallback = true;
      }
      result.box = t.box;
      result.ids = {t.id};
      texts_[page].push_back(std::move(t));
    }
    return result;
  }
  std::map<std::string, std::size_t> font_keys_;  // key → ttf 크기
  int next_text_ = 1;
};

}  // namespace onpdf::test

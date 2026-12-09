#pragma once

// 쪽 꾸밈 (#260): 쪽 번호·머리말·꼬리말·워터마크. 설정·직렬화·쪽 선택·자리표시 전개·배치는 순수
// 함수(Qt·PDFium 없음)이고, plan_decorations 가 모든 쪽의 글로 서브셋 하나를 만들어 쪽마다 엔진
// 스펙을 돌려준다. 좌표는 쪽 포인트(보이는 쪽 — /Rotate·CropBox 반영)

#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/engine/text_object.h"
#include "onpdf/core/error.h"
#include "onpdf/edit/font_face.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::edit {

// 위·아래 × 왼쪽·가운데·오른쪽 (머리말 3칸 + 꼬리말 3칸)
enum class DecoAnchor { kTopLeft, kTopCenter, kTopRight, kBottomLeft, kBottomCenter, kBottomRight };
inline constexpr int kDecoAnchorCount = 6;
enum class PageSubset { kAll, kOdd, kEven };

struct PageDecorationSpec {
  // 쪽: ranges 가 비면 전체 ("1-3,5" — 1부터), subset 은 문서 쪽 번호의 홀짝
  std::string ranges;
  PageSubset subset = PageSubset::kAll;
  // 쪽 번호: {page} {pages}
  bool number = false;
  std::string number_format = "{page}";
  int start = 1;  // 대상 쪽 가운데 첫 쪽의 번호
  DecoAnchor number_anchor = DecoAnchor::kBottomCenter;
  // 머리말·꼬리말 6칸 (DecoAnchor 순서). 자리표시 {page} {pages} {date} {file}
  std::array<std::string, kDecoAnchorCount> texts{};
  double size = 10.0;  // pt
  engine::Color color{0, 0, 0, 255};
  double margin = 36.0;  // pt (쪽 가장자리 → 글)
  // 워터마크 (빈 글 = 없음, 여러 줄 '\n'). 크기 0 = 자동, 각도 반시계 °, color.a = 불투명도
  std::string watermark;
  double watermark_size = 0.0;
  double watermark_angle = 45.0;
  engine::Color watermark_color{128, 128, 128, 64};

  [[nodiscard]] bool empty() const;  // 넣을 것이 없다
  friend bool operator==(const PageDecorationSpec&, const PageDecorationSpec&) = default;
};

// 앱이 정하는 자리표시 값 ({date} 는 적용하는 날의 짧은 날짜, {file} 은 파일 이름)
struct DecorationContext {
  std::string date;
  std::string file;
};

// 설정 원문 ("key=value" 줄, v=1). 꾸밈 객체의 config 블롭에 넣는다
[[nodiscard]] std::string serialize_decorations(const PageDecorationSpec& spec);
[[nodiscard]] Result<PageDecorationSpec> parse_decorations(std::string_view text);

// 대상 쪽 (0부터, 오름차순). 범위 오류는 kInvalidArgument, 대상이 없으면 빈 목록
[[nodiscard]] Result<std::vector<int>> select_decoration_pages(const PageDecorationSpec& spec,
                                                               int page_count);

// {page} {pages} {date} {file} 를 바꾼다 (모르는 {…} 는 그대로)
[[nodiscard]] std::string expand_placeholders(std::string_view text, int page_number,
                                              int last_number, const DecorationContext& context);

// 한 쪽에 놓을 줄 (쪽 포인트 기준선 원점)
struct DecoratedLine {
  std::string role;  // "number" | "header" | "footer" | "watermark"
  std::string text;
  ShapedText shaped;
  Point origin;
  double size = 0.0;
  engine::Color color;
  double angle = 0.0;
};

// 한 쪽의 꾸밈 줄 (번호는 그 쪽의 번호, last_number 는 마지막 대상 쪽 번호)
[[nodiscard]] std::vector<DecoratedLine> layout_page_decorations(const PageDecorationSpec& spec,
                                                                 engine::PageSize page,
                                                                 int page_number, int last_number,
                                                                 const DecorationContext& context,
                                                                 const FontFace& face);

struct DecorationPlan {
  std::string set;  // 꾸밈 묶음 id
  std::shared_ptr<const engine::EmbeddedFontSpec> font;
  std::vector<std::pair<int, engine::TextObjectsSpec>> pages;  // 쪽(0부터) → 스펙
  int skipped = 0;                                             // 그리지 않는 쪽(#121)이라 건너뜀
};

// 모든 대상 쪽의 줄을 만들고 글리프 합집합으로 서브셋 하나. page_size(쪽) 와 refused(쪽) 는
// 문서에서 읽는다. 글꼴에 없는 글자는 kInvalidArgument("missing: …")
[[nodiscard]] Result<DecorationPlan> plan_decorations(
    const PageDecorationSpec& spec, int page_count,
    const std::function<Result<engine::PageSize>(int)>& page_size,
    const std::function<bool(int)>& refused, const FontFace& face,
    const DecorationContext& context);

}  // namespace onpdf::edit

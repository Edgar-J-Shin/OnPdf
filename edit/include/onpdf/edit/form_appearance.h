#pragma once

// 폼 값 외형 본문 생성 (#163): 저장 후처리(qpdf)가 모은 위젯 요청을 받아 번들 글꼴 서브셋 하나와
// 위젯별 `/Tx BMC … EMC` 본문을 만든다. 배치 규칙은 PDFium(chromium/8179) 의 텍스트 칸 AP 와
// 같다: 본문 영역 = BBox − 테두리 폭, 한 줄은 세로 가운데·가로 /Q, 여러 줄은 위에서부터 폭 기준
// 줄넘김, 자동 크기는 PDFium 크기 단계표, 콤은 칸 가운데. 글자는 기본 전진폭(/W)으로 놓는다 —
// 서브셋이 GPOS 를 버리고 뷰어는 /W 로 놓기 때문

#include "onpdf/core/engine/form_appearance.h"
#include "onpdf/edit/font_face.h"

#include <memory>
#include <span>
#include <vector>

namespace onpdf::edit {

class FontFormAppearanceBuilder final : public engine::FormAppearanceBuilder {
 public:
  explicit FontFormAppearanceBuilder(std::shared_ptr<const FontFace> face);
  // CFF 글꼴은 kUnsupported (FontFile2 만 만든다). 글리프가 없는 글자가 든 요청은 빠진다
  [[nodiscard]] Result<engine::FormAppearancePlan> build(
      std::span<const engine::FormAppearanceRequest> requests) const override;

 private:
  std::shared_ptr<const FontFace> face_;
};

namespace detail {

struct BodyGlyph {
  std::uint32_t gid = 0;  // 원본 글꼴 GID
  std::u32string text;    // ToUnicode
  double x = 0.0;         // 기준선 왼쪽 (AP 공간)
};
struct BodyLine {
  std::vector<BodyGlyph> glyphs;
  double y = 0.0;  // 기준선
};
struct BodyLayout {
  double size = 0.0;
  double clip_x = 0.0, clip_y = 0.0, clip_w = 0.0, clip_h = 0.0;  // 본문 영역
  std::vector<BodyLine> lines;
};

// 요청 하나의 배치 (테스트용으로 공개)
[[nodiscard]] BodyLayout layout_body(const FontFace& face,
                                     const engine::FormAppearanceRequest& request);
// PDF 숫자 (소수 셋째 자리, 끝 0 제거, 로캘 무관)
[[nodiscard]] std::string pdf_number(double value);

}  // namespace detail

}  // namespace onpdf::edit

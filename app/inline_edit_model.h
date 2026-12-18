#pragma once

// 문서 위 편집기의 줄 나누기 모델 (#342). 위젯 없음 — 단위 시험 가능.
//
// 확정 결과와 같은 줄바꿈을 보이려고 확정 명령과 같은 함수로 나눈다:
//  - 문단: edit::style_paragraph_text → layout_paragraph (글자 폭 = 원본 글꼴 폭 표 또는 대체 글꼴,
//    ReplaceParagraphCommand 2단계와 같은 규칙) → paragraph_line_starts
//  - 폭 있는 OnPdf 상자: layout_text → text_line_starts
//  - 한 줄: 나누지 않는다
// 좌표는 편집 대상 왼쪽 위(쪽 포인트)에서의 쪽 포인트. 배율은 편집기가 곱한다

#include "onpdf/core/engine/text_line.h"
#include "onpdf/edit/font_face.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace onpdf::app {

class InlineEditModel {
 public:
  enum class Mode { kSingle, kParagraph, kBox };
  using GlyphTable = std::vector<std::optional<double>>;  // 글자마다 원본 글꼴 폭 (없으면 nullopt)

  struct Line {
    int start = 0;          // 코드 포인트
    double x = 0.0;         // 줄 왼쪽 (들여쓰기 포함)
    double baseline = 0.0;  // 위에서 기준선까지
  };

  // 한 줄: 기준선만
  static InlineEditModel single(double baseline);
  // 문단: 기하 + 구간마다 대체 글꼴 (nullptr 이면 default_face)
  static InlineEditModel paragraph(const engine::TextParagraphInfo& info, onpdf::Rect target,
                                   std::vector<std::shared_ptr<const edit::FontFace>> run_faces,
                                   std::shared_ptr<const edit::FontFace> default_face);
  // OnPdf 상자: 글꼴 하나
  static InlineEditModel box(std::shared_ptr<const edit::FontFace> face, double size,
                             double line_spacing, double width, engine::ParagraphAlign align);

  [[nodiscard]] Mode mode() const noexcept { return mode_; }
  [[nodiscard]] double width() const noexcept { return width_; }  // 0 = 제한 없음
  [[nodiscard]] engine::ParagraphAlign align() const noexcept { return align_; }
  [[nodiscard]] double leading() const noexcept { return leading_; }
  [[nodiscard]] double first_indent() const noexcept { return indent_; }
  [[nodiscard]] double first_baseline() const noexcept { return first_baseline_; }
  [[nodiscard]] const std::vector<engine::TextRunInfo>& runs() const noexcept { return runs_; }

  // 줄 시작 (첫 줄은 0). 나눌 수 없으면(모델 규칙과 글이 맞지 않음) 줄 하나
  [[nodiscard]] std::vector<Line> lay_out(std::u32string_view text);

  // 구간 대체 글꼴 바꾸기 (글이 바뀌면 고르는 글꼴도 바뀐다)
  void set_run_faces(std::vector<std::shared_ptr<const edit::FontFace>> faces);
  // 워커가 준 원본 글꼴 폭 표. chars[i] = 구간 i 에 물어본 글자들 (tables[i] 와 같은 길이)
  void merge_tables(const std::vector<GlyphTable>& tables,
                    const std::vector<std::u32string>& chars);
  // 마지막 lay_out 에서 표에 없던 글자 (구간별). 꺼내면 비운다 — 다시 묻지 않게 물어본 것으로 둔다
  [[nodiscard]] std::map<int, std::u32string> take_unknown();
  // 처음 물어볼 글자: 구간마다 원래 글 + 인쇄 가능한 ASCII (물어본 것으로 기록한다)
  [[nodiscard]] std::map<int, std::u32string> initial_query();

 private:
  InlineEditModel() = default;
  [[nodiscard]] double advance(int source, char32_t c, bool original) const;
  [[nodiscard]] const edit::FontFace* face_for(int source) const;

  Mode mode_ = Mode::kSingle;
  double width_ = 0.0;
  double indent_ = 0.0;
  double leading_ = 0.0;
  double first_baseline_ = 0.0;
  double size_ = 0.0;  // 상자
  double line_spacing_ = 1.2;
  engine::ParagraphAlign align_ = engine::ParagraphAlign::kLeft;
  std::vector<engine::TextRunInfo> runs_;
  std::vector<std::shared_ptr<const edit::FontFace>> run_faces_;
  std::shared_ptr<const edit::FontFace> default_face_;
  // 구간 → 글자 → 원본 폭 (nullopt = 원본 글꼴에 없음)
  std::map<int, std::map<char32_t, std::optional<double>>> tables_;
  std::map<int, std::u32string> asked_;  // 물어본(답을 기다리는) 글자
  std::map<int, std::u32string> unknown_;
  mutable std::map<std::pair<const edit::FontFace*, char32_t>, double> shaped_;  // 대체 폭 (1pt)
};

}  // namespace onpdf::app

#pragma once

// 문서 위 텍스트 편집 대상 (#342). 기존 줄·문단·OnPdf 텍스트 상자 수정이 모두 이것 하나로
// MainWindow::begin_text_edit → (문서 위 편집기 또는 회전 쪽 모달) → commit_text_edit 를 지난다

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/text_line.h"

#include "document_view.h"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace onpdf::app {

struct TextEditTarget {
  enum class Kind {
    kLine,       // 다른 프로그램이 만든 줄 (#65)
    kParagraph,  // 문단 (#248) — 다른 프로그램의 문단 또는 문단으로 고친 OnPdf 상자
    kBox,        // OnPdf 텍스트 상자 (#47)
    kFreeText,   // 텍스트 상자 주석 (#390) — id 가 비면 새로 만든다 (bbox 가 상자)
  };
  Kind kind = Kind::kLine;
  int page = -1;
  std::string id;    // 줄 id / 문단 id / 상자 id
  std::string text;  // 처음 글 (UTF-8)
  std::vector<engine::TextRunInfo> runs;
  std::string font_name;
  onpdf::Rect bbox;  // 쪽 포인트
  bool upright = true;
  // 종류별 원본 (사본 — 편집 중 뷰의 캐시가 바뀌어도 안전)
  std::optional<engine::TextLineInfo> line;
  // 다른 프로그램의 문단은 처음부터, 문단으로 고친 상자는 열 때 워커에서 받는다
  std::shared_ptr<const engine::TextParagraphInfo> paragraph;
  std::optional<DocumentView::SelectedObject> box;
  // 텍스트 상자 주석 (#390): 스타일(새 상자는 기본값), 타자기(한 줄, 확정 때 글 폭으로 상자)
  std::optional<engine::FreeTextStyle> freetext;
  bool typewriter = false;

  // Enter 가 줄바꿈인가 (아니면 확정)
  [[nodiscard]] bool multiline() const {
    if (kind == Kind::kParagraph) return true;
    if (kind == Kind::kFreeText) return !typewriter;
    // 새로 넣은 상자는 여러 줄 글이다 (모달 입력 창도 여러 줄이었다). 원본 글꼴·구간을 지켜 고친
    // 줄은 한 줄
    if (kind == Kind::kBox && box) return box->runs.size() <= 1 && !box->original_font;
    return false;
  }
};

}  // namespace onpdf::app

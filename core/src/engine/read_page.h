#pragma once

// 읽은 쪽 하나 (#471, engine 내부): 쪽 핸들과 그 글 쪽·줄 분석. 도면처럼 객체가 많은 쪽은 해석과
// 분석이 비싸므로 한 번 한 것을 나눠 쓴다. 쪽 객체를 바꿨으면 forget_analysis() 를 부른다

#include "onpdf/core/engine/pdfium_handles.h"

#include "text_lines.h"
#include <optional>

namespace onpdf::engine::detail {

class ReadPage {
 public:
  explicit ReadPage(ScopedPage page) : page_(std::move(page)) {}

  [[nodiscard]] FPDF_PAGE get() const noexcept { return page_.get(); }
  // 처음 부를 때 만든다. 글 쪽을 만들 수 없으면 nullptr
  [[nodiscard]] FPDF_TEXTPAGE text() {
    if (!text_) text_.reset(FPDFText_LoadPage(page_.get()));
    return text_.get();
  }
  [[nodiscard]] const PageAnalysis* analysis() {
    if (!analysis_) {
      if (text() == nullptr) return nullptr;
      analysis_ = analyze_page(page_.get(), text_.get());
    }
    return &*analysis_;
  }
  void forget_analysis() {
    analysis_.reset();
    text_.reset();
  }
  void close() {
    forget_analysis();
    page_.reset();
  }

 private:
  ScopedPage page_;
  ScopedTextPage text_;  // 쪽보다 먼저 닫힌다
  std::optional<PageAnalysis> analysis_;
};

}  // namespace onpdf::engine::detail

#pragma once

// 문서 정보 사전(/Info)과 PDF 판 (#334). 속성 패널의 "문서 정보" 가 보인다. PDFium 없음

#include <string>

namespace onpdf::engine {

struct DocumentMetadata {
  std::string title, author, subject, creator, producer;  // UTF-8, 없으면 빈 문자열
  int pdf_version = 0;                                    // 17 = PDF 1.7. 모르면 0
};

}  // namespace onpdf::engine

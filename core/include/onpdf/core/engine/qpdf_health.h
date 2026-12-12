#pragma once

// 열 때의 qpdf 건강 상태 (#281): 열고 경고가 없으면 kOk, 손상을 복구하며 열었으면 kWarned, 열기
// 자체가 실패하면 kUnreadable(복구 저장도 실패할 수 있다). 복구 저장 안내의 입력.
// PDFium·qpdf 헤더 없음 — DocumentInfo(app)와 qpdf_tools 가 함께 쓴다

namespace onpdf::engine {

enum class QpdfHealth { kOk, kWarned, kUnreadable };

}  // namespace onpdf::engine

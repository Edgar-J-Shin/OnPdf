#pragma once

// PDFium 에 의존하지 않는 렌더링 관련 값 타입. app 은 이 헤더만 보고 pdfium_document.h 는 보지
// 않는다.

#include <cstdint>
#include <optional>

namespace onpdf::engine {

// 페이지 크기 (PDF 포인트, 1/72 inch)
struct PageSize {
  double width = 0.0;
  double height = 0.0;
};

// 어두운 종이 (#479): 렌더 뒤 휘도를 뒤집어 흰색 → background, 검정 → text 로 옮긴다(색상은
// 남는다). 그림 객체가 차지한 사각형은 원래 색. 색은 ARGB 8888 (알파는 무시)
struct DarkPaper {
  std::uint32_t background = 0xFF1E1E1Cu;
  std::uint32_t text = 0xFFECEBE6u;
  friend bool operator==(const DarkPaper&, const DarkPaper&) = default;
};

struct RenderOptions {
  // 포인트당 픽셀 수. 1.0 = 72 DPI, 96 DPI 화면은 96/72.
  float scale = 1.0f;
  // 0, 90, 180, 270 (시계 방향)
  int rotation = 0;
  // 주석(annotation) 렌더링 여부
  bool render_annotations = true;
  // LCD 서브픽셀 텍스트
  bool lcd_text = false;
  // 인쇄용 렌더 (FPDF_PRINTING): 주석의 /F Print 플래그 규칙을 따른다 (화면 전용 주석 제외, 인쇄
  // 전용 주석 포함)
  bool printing = false;
  // 회색조 렌더 (FPDF_GRAYSCALE)
  bool grayscale = false;
  // 답글을 그리지 않는다 (#417): Text 주석이면서 /IRT 가 있고 /RT 가 Group 이 아닌 것(검토 상태
  // 포함). Acrobat 은 답글을 쪽에 그리지 않지만 PDFium·CoreGraphics 는 다른 프로그램이 붙인 아이콘
  // AP 를 그린다. 앱(DocumentHandle)은 늘 켜고, CLI·렌더 기준 이미지는 끔(기본). 화면·인쇄 모두
  // 숨긴다
  bool hide_replies = false;
  // 어두운 종이 (#479). 화면 타일만 켠다(DocumentTileSource) — 인쇄·썸네일·스냅숏·내보내기는
  // 원래 색. 회전 렌더(rotation ≠ 0)와 함께 쓰면 거절한다
  std::optional<DarkPaper> dark_paper;
};

}  // namespace onpdf::engine

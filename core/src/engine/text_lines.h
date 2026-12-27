#pragma once

// 기존 텍스트 줄 분석 (#65, engine 내부): 쪽의 텍스트 객체(직속 + Form XObject 1단계)를
// 기준선·방향·간격으로 줄로 묶고 FPDFText 추출 줄로 검증한다. PDFium 핸들을 다루므로 engine
// 안에서만 쓴다. 스파이크 #55 의 분석기를 제품화한 것

#include "onpdf/core/engine/text_line.h"

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include <array>
#include <string>
#include <vector>

namespace onpdf::engine::detail {

// 분석한 텍스트 객체 하나 (쪽 사용자 좌표)
struct AnalyzedObject {
  FPDF_PAGEOBJECT handle = nullptr;
  FPDF_PAGEOBJECT parent_form = nullptr;  // 쪽 직속이면 nullptr
  int container = -1;                     // -1 = 쪽 직속, n = 쪽의 n 번째 Form Do (이미지 제외)
  int index = -1;                         // 컨테이너 안 객체 index
  int ordinal = -1;  // 컨테이너 안 "비어 있지 않은 텍스트 객체" 순번 (qpdf 표시 연산자 순번과 같다)
  int depth = 0;     // Form 중첩 깊이 (0 = 쪽 직속)
  std::array<double, 6> container_matrix{1, 0, 0, 1, 0, 0};  // 컨테이너 → 쪽 사용자 좌표
  std::array<double, 6> matrix{1, 0, 0, 1, 0, 0};            // 텍스트 행렬 (쪽 사용자 좌표)
  double left = 0, bottom = 0, right = 0, top = 0;           // 경계 (쪽 사용자 좌표)
  bool has_bounds = false;
  FPDF_FONT font = nullptr;
  float size = 0;
  double eff_size = 0;  // 쪽 좌표에서의 글자 높이
  double dir_x = 1, dir_y = 0;
  // 마크 콘텐츠 속성에 /ActualText·/Alt 가 있다: PDFium 추출은 그 문자열을 객체 사각형에 고르게
  // 펼친 가짜 글자로 돌려주므로 글리프 단위 대응이 없다 — 리댁션은 객체 통째로 (#207 리뷰 F1)
  bool actual_text = false;
  std::u32string text;
  unsigned r = 0, g = 0, b = 0, a = 255;
  int render_mode = 0;
  bool onpdf = false;  // OnPdf 마크 객체 (상자 경로가 다루므로 줄로 묶지 않는다; 순번에는 들어간다)
  std::vector<int> extract_lines;  // 이 객체의 글자가 속한 추출 줄 번호들
};

// 줄 안의 서식 구간 (#239): members[begin, end) — 이웃 객체의 글꼴·크기·RGB 가 같다
struct AnalyzedRun {
  int begin = 0, end = 0;
  std::u32string text;     // 구간 글 (추출 순서, 줄 앞뒤 공백 제외)
  bool gap_space = false;  // 다음 구간과의 사이에 추출이 공백을 끼운다(객체 밖 위치 간격)
  double gap = 0.0;        // 다음 구간 첫 객체까지 진행 방향 거리 (쪽 사용자 단위, 경계 상자)
  double ink_left = 1e18, ink_right = -1e18;  // 구간 비공백 글자 상자의 가로 범위 (자간, #242)
  int ink_chars = 0;
};

struct AnalyzedLine {
  std::vector<int> members;       // objects 의 index (진행 방향 순)
  std::vector<AnalyzedRun> runs;  // 서식 구간 (≥ 1)
  double baseline =
      0.0;            // 첫 객체 원점의 직각 좌표 (쪽 사용자 좌표, 위가 큼 — 가로 줄이면 y) (#248)
  double size = 0.0;  // 첫 객체 유효 크기 (#248)
  bool runs_consistent = true;  // 구간 글을 이으면 text 와 같다 (추출 순서가 구간 순서와 맞다)
  double dir_x = 1, dir_y = 0;
  double eff_size = 0;
  double left = 0, bottom = 0, right = 0, top = 0;  // 쪽 사용자 좌표 bbox
  std::u32string text;                              // 추출 순서로 이어 붙인 원문 (trim)
  int container = -1;
  bool mixed_fonts = false;
  bool multi_line_object = false;  // 어떤 멤버 객체가 두 추출 줄에 걸친다
  bool merged_lines = false;       // 서로 다른 추출 줄을 하나로 묶었다
  bool invisible = false;  // 첫 객체의 렌더 모드가 3/7 (보이지 않는 OCR 글) — 고치면 보이게 된다
  double ink_left = 1e18,
         ink_right = -1e18;  // 비공백 글자 상자의 가로 범위 (쪽 사용자 좌표) — 앞뒤 공백 제외 (#77)
  int ink_chars = 0;         // 비공백 글자 수
};

// 이미지 객체 (리댁션 #207): 쪽 직속 + Form 1단계. image_ordinal 은 컨테이너 안 이미지 순서 — qpdf
// 의 "이미지 Do + 인라인 이미지" 순번과 같다
struct AnalyzedImage {
  FPDF_PAGEOBJECT handle = nullptr;
  int container = -1;
  int index = -1;
  int image_ordinal = -1;
  double left = 0, bottom = 0, right = 0, top = 0;  // 경계 (쪽 사용자 좌표)
  bool has_bounds = false;
  bool nested = false;  // 2단계 이상 Form 안 (수술 범위 밖 — 순번 없음, container = -2)
  // OnPdf 쪽 꾸밈 Form(이미지 워터마크, #268) 안 — 리댁션이 지우지 않는다: 사용자가 넣은 워터마크라
  // 가릴 내용이 아니고, 모든 쪽이 공유하는 Form 이라 지우려면 거절("shared-form")밖에 없다
  bool decoration = false;
};

// 문단 (#248): 같은 컨테이너의 가로 줄 2개 이상 — 왼쪽 정렬선(첫 줄 들여쓰기 허용)·일정한 행간·
// 비슷한 크기. 왼쪽 문단에 들지 않은 줄은 오른쪽 끝선 또는 가운데선으로도 묶는다(#252, 들여쓰기
// 없음). 좌표는 쪽 사용자 좌표 (진행 방향 = x)
enum class AnalyzedAlign { kLeft, kCenter, kRight };
struct AnalyzedParagraph {
  AnalyzedAlign align = AnalyzedAlign::kLeft;
  std::vector<int> lines;   // PageAnalysis::lines index (위 → 아래)
  double left = 0.0;        // 둘째 줄부터의 왼쪽 (잉크)
  double first_left = 0.0;  // 첫 줄 왼쪽 (잉크)
  double right = 0.0;       // 가장 긴 줄의 잉크 끝
  double leading = 0.0;     // 평균 기준선 간격
};

struct PageAnalysis {
  std::vector<AnalyzedObject> objects;
  std::vector<AnalyzedLine> lines;
  int page_text_objects = 0;           // 쪽 직속 비어 있지 않은 텍스트 객체 수
  std::vector<int> form_text_objects;  // Form Do 순번별 (1단계)
  bool has_deep_forms = false;         // 2단계 이상 Form 안에 텍스트가 있다
  std::vector<AnalyzedImage> images;   // 리댁션용 (#207)
  int page_image_objects = 0;
  std::vector<int> form_image_objects;
};

// 줄이 숫자(쪽 번호)로 끝나는가 — 끝 공백·점·가운뎃점을 빼고 마지막 낱말이 숫자 (#264: 목차의 "제목
// …… 273" 두 줄을 오른쪽 맞춤 문단으로 잡았다)
[[nodiscard]] bool ends_with_number(const std::u32string& text);

// 문단 찾기 (#248). eligible[i] 가 false 인 줄은 문단이 되지 않고 사이에 끼면 문단을 끊는다
std::vector<AnalyzedParagraph> find_paragraphs(const PageAnalysis& analysis,
                                               const std::vector<bool>& eligible);

// 객체 글의 옛 방식(FPDFTextObj_GetText — 호출마다 쪽 전체 글자를 훑는다). 분석은 한 번 훑기
// (ObjectTexts, #252)를 쓰고, 이것은 둘이 같은지 보는 검사에만 쓴다
std::u32string object_text_reference(FPDF_PAGEOBJECT obj, FPDF_TEXTPAGE text_page);
// 쪽의 모든 텍스트 객체(Form 안 포함)에서 한 번 훑기 글 ≠ 옛 방식 글인 객체 수 (테스트용)
int count_object_text_mismatches(FPDF_PAGE page, FPDF_TEXTPAGE text_page);

// 쪽 전체 분석. text_page 는 호출자가 연 FPDFText 페이지
PageAnalysis analyze_page(FPDF_PAGE page, FPDF_TEXTPAGE text_page);

// 리댁션용 글리프 (#207): 추출 글자를 텍스트 객체의 코드 순서로 묶은 것. 생성
// 글자(FPDFText_IsGenerated) 는 빼고, 한 코드가 여러 유니코드로 풀린 조각 글자(원점·상자가 직전과
// 같다)는 하나로 합친다. object 가 -1 이면 분석 객체에 없는 글자(2단계 이상 Form) — 상자만 믿는다
struct GlyphInfo {
  int object = -1;                                  // PageAnalysis::objects index
  int index = -1;                                   // 객체 안 코드 순번
  double left = 0, bottom = 0, right = 0, top = 0;  // 글자 상자 (쪽 사용자 좌표). 공백은 전진 폭
  bool has_box = false;
  bool space = false;  // 유니코드 U+0020 — PDFium 추출은 연속 공백을 하나로 접는다 (CloseTempLine)
  int char_index = -1;  // 첫 글자의 추출 순번 (FPDFText 글자 index)
  int char_count = 1;   // 이 글리프가 풀린 유니코드 글자 수 (합자 등은 2 이상)
  double origin_x = 0, origin_y = 0;  // 글자 원점 (쪽 사용자 좌표)
  // PDFium m_CharPos 와 같은 값: 객체 첫 글리프 원점에서 텍스트 x 축을 따라 잰 거리(Th 없는 Tfs
  // 배율 텍스트 공간). TJ 보정 수치 = −Δpos × 1000 / Tfs
  double pos = 0;
};
std::vector<GlyphInfo> collect_glyphs(FPDF_TEXTPAGE text_page, const PageAnalysis& analysis);
// 객체의 글리프 수 (collect_glyphs 결과에서)
int glyph_count_of(const std::vector<GlyphInfo>& glyphs, int object);

// 줄 글자(AnalyzedLine::text 와 같은 순서·길이)가 나온 글리프 (#394). glyph 는 collect_glyphs
// 결과의 index, 객체 사이에 끼운 공백처럼 글리프가 없으면 -1
struct LineChar {
  char32_t c = 0;
  int glyph = -1;
};
std::vector<LineChar> line_chars(FPDF_TEXTPAGE text_page, const PageAnalysis& analysis,
                                 const AnalyzedLine& line, const std::vector<GlyphInfo>& glyphs);

// 줄 id ("<p|fN>/<첫 객체 index>/<fnv1a(text)>")
std::string line_id_of(const PageAnalysis& analysis, const AnalyzedLine& line);

// 글꼴이 글자들을 그릴 수 있는가 (.notdef 글리프 서명 비교). 공백은 건너뛴다
bool font_covers(FPDF_FONT font, const std::u32string& chars);

std::string utf32_to_utf8(const std::u32string& s);
std::u32string utf8_to_utf32(std::string_view s);

}  // namespace onpdf::engine::detail

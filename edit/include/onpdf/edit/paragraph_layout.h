#pragma once

// 문단 줄바꿈·배치 (#248). PDFium·Qt 없음 — 글자 전진 폭은 호출자가 주입한다(원본 글꼴은 엔진,
// 대체 글꼴은 HarfBuzz). 결과는 문단 왼쪽(첫 줄 들여쓰기 제외)·첫 줄 기준선에서의 (줄, x) 조각
//
// 규칙:
//  - 낱말 = 공백이 아닌 글자들 + 뒤따르는 공백. '\n' 은 강제 줄바꿈
//  - 탐욕 채움: 낱말(끝 공백 제외)이 남은 폭을 넘으면 다음 줄. 한 낱말이 줄 폭보다 길면 글자 단위로
//    자른다 (#49 layout_text 와 같은 규칙). 줄 끝 공백은 조각에 남기되(추출 공백) 폭에서 뺀다
//  - 양쪽 맞춤: 마지막 줄·강제 줄바꿈 앞 줄을 뺀 줄의 남는 폭을 공백 자리에 나눈다 — 낱말마다
//  조각을
//    나눠 위치로 벌린다(글꼴 종류와 무관, 세 엔진 모두 공백 하나로 추출 — 02-design 스파이크).
//    공백이 없는 줄은 글자 사이(Tc)를 늘리되 0.1em 까지(PDFKit 이 그 위에서 글자마다 띄어
//    추출한다), 넘으면 그 줄은 왼쪽 맞춤
//  - 왼쪽 맞춤 줄은 같은 구간의 이어진 낱말을 한 조각으로 합친다
//  - 가운데·오른쪽 맞춤(#252): 줄마다 자연 폭(끝 공백 제외)을 재서 남는 폭의 절반·전부만큼 조각을
//    옮긴다 (호출자는 first_indent 0)

#include "onpdf/core/engine/text_line.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace onpdf::edit {

struct ParagraphStyleRun {
  int source = 0;  // 구간 (TextParagraphInfo::runs index)
  std::u32string text;
};

struct LaidPiece {
  int line = 0;
  int source = 0;
  std::string utf8;
  double x = 0.0;  // 문단 왼쪽에서 (첫 줄은 들여쓰기 뒤에서) 진행 방향 pt
  bool forced_break = false;
};

struct LaidParagraph {
  std::vector<LaidPiece> pieces;
  int lines = 0;
  std::vector<double> line_tc;  // 줄마다 더한 자간 (pt, 공백 없는 양쪽 맞춤 줄만 ≠ 0)
};

// advance(source, c) = 그 구간 서식으로 c 를 놓았을 때의 전진 폭 (자간 포함, pt).
// em(source) = 그 구간 글자 크기 (pt) — Tc 상한
[[nodiscard]] LaidParagraph layout_paragraph(
    const std::vector<ParagraphStyleRun>& runs,
    const std::function<double(int source, char32_t c)>& advance,
    const std::function<double(int source)>& em, double width, double first_indent,
    engine::ParagraphAlign align);

// 문단 구간에 새 글을 나눠 담은 구간 글 (#342 — ReplaceParagraphCommand 1단계를 꺼냈다: 제자리
// 편집기가 같은 함수로 미리 나눈다). utf8 이 없으면 글 그대로(서식만 바꿀 때). 구간 사이 간격이
// 추출상 공백이면 앞 구간 끝에 공백 글자를 붙인다 — 줄이 다시 나뉘므로 위치 간격은 의미가 없다
[[nodiscard]] std::vector<ParagraphStyleRun> style_paragraph_text(
    const std::vector<engine::TextRunInfo>& runs, const std::optional<std::string>& utf8);

// 줄마다 시작 글자(코드 포인트) 위치 — 조각 글을 순서대로 text 에 맞춘다 (#342). 조각 사이 공백·
// 끼워 넣은 간격 공백은 건너뛴다. 맞출 수 없으면 빈 벡터 (호출자는 줄을 나누지 않는다)
[[nodiscard]] std::vector<int> paragraph_line_starts(std::u32string_view text,
                                                     const LaidParagraph& laid);

}  // namespace onpdf::edit

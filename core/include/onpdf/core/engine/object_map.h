#pragma once

// 순번 ↔ 객체 위치 대조 (#393). 콘텐츠 수술(줄·문단 수정, 자간, 내리기, 리댁션)은 PDFium 이 센 객체
// 순번으로 qpdf 가 읽은 연산자를 고른다. 개수가 같아도 두 해석이 다른 곳에서 갈리면(한쪽만 세는
// 연산자가 하나씩 섞인 콘텐츠) 순번이 밀려 엉뚱한 글자를 지운다 → 고칠 연산자마다 위치를 따로
// 계산해 PDFium 이 준 위치와 맞는지 수술 전에 본다. PDFium·qpdf 헤더 없음

#include <array>
#include <map>
#include <string>
#include <vector>

namespace onpdf::engine {

// 표시 연산자가 글을 시작하는 자리 (컨테이너 콘텐츠 좌표 — Form 은 /Matrix 를 적용한 뒤)
struct TextPlace {
  double x = 0, y = 0;
  double dir_x = 1, dir_y = 0;  // 글 진행 방향 (단위 벡터)
  // 거짓이면 앞 표시 연산자에 이어진 글이다: 글자 폭을 모르므로 진행 방향 자리는 알 수 없고
  // 기준선만 맞는다
  bool exact = true;
};
using PlaceBox = std::array<double, 4>;  // left, bottom, right, top

// qpdf 로 읽은 콘텐츠의 위치 (vector index = 종류별 순번, ContentShift 와 같은 규칙)
struct ContentPlaces {
  std::vector<TextPlace> text;
  std::vector<PlaceBox> images;  // CTM 이 옮긴 단위 정사각형
  std::vector<PlaceBox> forms;  // CTM 이 옮긴 단위 정사각형 (Form 내용의 경계가 아니다)
  std::vector<PlaceBox> paths;  // 경로 점들의 경계 (선 폭은 뺀다)
};

// PDFium 이 준 위치 — 수술이 고칠 순번만 담는다
struct ExpectedText {
  double x = 0, y = 0;
  double em = 0;  // 유효 글자 크기 (허용 오차용)
};
struct ExpectedPlaces {
  std::map<int, ExpectedText> text;
  std::map<int, PlaceBox> images;
  std::map<int, PlaceBox> forms;
  std::map<int, PlaceBox> paths;
};

// 어긋난 거리 (진행 방향을 모르는 글은 기준선까지의 거리)
[[nodiscard]] double place_distance(const TextPlace& actual, const ExpectedText& expected);
[[nodiscard]] double place_distance(const PlaceBox& actual, const PlaceBox& expected);
// 허용 오차 (pt)
[[nodiscard]] double place_tolerance(const ExpectedText& expected);
[[nodiscard]] double place_tolerance(const PlaceBox& expected);

// 기대한 순번이 전부 제자리면 빈 문자열, 아니면 처음 어긋난 것 ("text 3: 24.0pt")
[[nodiscard]] std::string find_place_mismatch(const ContentPlaces& actual,
                                              const ExpectedPlaces& expected);

}  // namespace onpdf::engine

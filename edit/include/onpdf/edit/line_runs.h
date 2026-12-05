#pragma once

// 줄 수정의 글 대응 (#239). 옛 줄의 서식 구간과 새 글을 맞춰, 새 글의 글자마다 어느 구간의 서식을
// 따를지 정한다(워드프로세서 규칙). PDFium·Qt 없음 — 순수 함수라 앱(글꼴 고르기 전)과 Command(실행)
// 가 같은 결과를 얻는다
//
// 규칙:
//  - 옛 글자열 = 구간 글을 순서대로 이은 것. 구간 사이 간격이 공백(gap_is_space)이면 그 자리에
//  "간격
//    공백" 하나를 둔다 (글리프가 아니라 위치 간격)
//  - 코드 포인트 단위 공통 앞부분·뒷부분은 원래 구간, 가운데 새 글자는 바로 앞 글자의 구간(앞이
//  간격
//    공백이면 그 앞 구간, 맨 앞이면 첫 구간). 새로 넣은 공백은 진짜 공백 글자
//  - 살아남은 간격 공백은 원래 간격 그대로. 간격 양쪽이 같은 구간이 되면(사이 구간을 지움) 공백
//    글자로 바꿔 한 구간으로 합친다
//  - 공통 부분이 하나도 없으면(줄 전체를 바꿈) 첫 구간 하나

#include "onpdf/core/engine/text_line.h"

#include <string>
#include <string_view>
#include <vector>

namespace onpdf::edit {

struct MappedRun {
  int source = 0;           // 옛 구간 index
  std::string utf8;         // 이 구간에 넣을 글 (비어 있지 않다)
  double gap_before = 0.0;  // 앞 구간과의 진행 방향 간격 (pt). 첫 구간은 0
  bool gap_is_space = false;
};

[[nodiscard]] std::vector<MappedRun> map_line_runs(const std::vector<engine::TextRunInfo>& runs,
                                                   std::string_view new_utf8);

// 글은 그대로 두고 구간만 다시 넣을 때(크기·색 변경)의 구간 목록. 빈 구간은 건너뛴다
[[nodiscard]] std::vector<MappedRun> unchanged_runs(const std::vector<engine::TextRunInfo>& runs);

}  // namespace onpdf::edit

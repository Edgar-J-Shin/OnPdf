#pragma once

// 여러 편집 단계의 결과를 하나로 (#347 이력 점프): 워커에서 n 단계를 연달아 실행한 뒤 메인이
// 문서 정보·화면을 한 번만 갱신하도록 단계별 ChangeSet 을 차례대로 합친다.
//  - 어느 단계든 쪽 구조가 바뀌었으면 결과도 구조 변경: 마지막 구조 단계의 all_sizes 에 그 뒤
//    단계의 new_sizes(회전)를 덧입히고, focus_page·selected_pages 는 마지막 구조 단계의 것, pages
//    는 비운다(구조 변경 계약)
//  - 아니면 pages 합집합(오름차순, 중복 없음), new_sizes 는 쪽마다 마지막 값
//  - spacing_lost·outline_changed 는 하나라도 참이면 참

#include "onpdf/core/engine/editable_document.h"

#include <vector>

namespace onpdf::edit {

[[nodiscard]] engine::ChangeSet merge_changes(const std::vector<engine::ChangeSet>& steps);

}  // namespace onpdf::edit

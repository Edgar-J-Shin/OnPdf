#pragma once

// PDFium 헤더 없이 문서를 바꾸는 인터페이스. edit/ 의 Command 는 이것으로만 문서를 바꾼다.
// 구현(PdfiumDocument)은 워커 스레드에서만 쓴다.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/form.h"
#include "onpdf/core/engine/outline_edit.h"
#include "onpdf/core/engine/page_object.h"
#include "onpdf/core/engine/redaction.h"
#include "onpdf/core/engine/render_types.h"
#include "onpdf/core/engine/text_line.h"
#include "onpdf/core/engine/text_object.h"
#include "onpdf/core/error.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::engine {

// 편집 결과. 앱은 이것으로 문서 정보·화면·썸네일을 갱신한다
struct ChangeSet {
  std::vector<int> pages;                           // 내용·회전이 바뀐 쪽 (구조 변경이면 비움)
  std::vector<std::pair<int, PageSize>> new_sizes;  // 크기가 바뀐 쪽 (회전 포함, /Rotate 반영 크기)
  bool structural = false;  // 쪽 수·순서가 바뀌었다. all_sizes 가 새 문서 전체의 쪽 크기
  std::vector<PageSize> all_sizes;
  int focus_page =
      -1;  // 구조 변경 뒤 보여 줄 쪽 (옮긴 블록·삽입 자리·지운 자리). -1 = 현재 쪽 유지
  std::vector<int>
      selected_pages;  // 구조 변경 뒤 썸네일에서 선택할 쪽 (옮긴·넣은·되살린 쪽). 비면 선택 없음
  bool spacing_lost = false;     // 자간 재적용 실패(#87): 편집은 됐고 고친 줄이 자연 폭으로 남았다
  bool outline_changed = false;  // 목차만 바뀌었다 (#256): 쪽·그림은 그대로 — 목차만 다시 읽는다
};

// settle_letter_spacing 결과 (#87)
struct SpacingSettleResult {
  int pages_reapplied = 0;  // 자간을 다시 넣은 쪽 수
  bool lost = false;        // 어느 쪽에서 다시 넣지 못했다 (문서는 편집 결과 그대로, 자연 폭)
};

struct EditPermissions {
  bool modify_contents = true;  // 비트 4: 아래 셋이 다루지 않는 내용 수정
  bool annotate = true;         // 비트 6: 주석 추가·수정, 폼 채우기
  bool fill_forms = true;       // 비트 9(R≥3) 또는 비트 6: 폼 채우기·서명
  bool assemble = true;         // 쪽 삽입·회전·삭제, 목차: R≥3 은 비트 11, R2 는 비트 4
  bool extract = true;  // 비트 5: 복사·추출 — 다른 문서로 쪽을 가져가는 삽입 소스가 될 수 있는지
};

// 문서가 소유하는 보조 PDFium 문서(쪽 사본 또는 다른 파일)의 토큰. 0 은 없음.
// Command 는 이 값만 보관한다: 스냅샷 자체는 워커 스레드의 문서가 소유해 메인 스레드에서 소멸하지
// 않는다
using SnapshotId = int;

struct SnapshotInfo {
  int page_count = 0;
  EditPermissions permissions;
};

class EditableDocument {
 public:
  EditableDocument() = default;
  EditableDocument(const EditableDocument&) = default;
  EditableDocument(EditableDocument&&) noexcept = default;
  EditableDocument& operator=(const EditableDocument&) = default;
  EditableDocument& operator=(EditableDocument&&) noexcept = default;
  virtual ~EditableDocument() = default;

  [[nodiscard]] virtual int page_count() const noexcept = 0;
  [[nodiscard]] virtual Result<PageSize> page_size(int page_index) const = 0;

  // ---- 쪽 회전 ----
  [[nodiscard]] virtual Result<int> page_rotation(int page_index) const = 0;
  [[nodiscard]] virtual Result<void> set_page_rotation(int page_index, int quarter_turns) = 0;

  // ---- 구조 편집 ----
  // pages: 오름차순·중복 없는 쪽 번호. 전부 지우면 kInvalidArgument (문서에는 한 쪽 이상 남아야
  // 한다). 성공하면 쪽 수는 이전 − n. 실패(인자)하면 문서는 그대로다
  [[nodiscard]] virtual Result<void> delete_pages(const std::vector<int>& pages) = 0;
  // pages(중복 없음, 범위 안)를 한 블록으로 dest 위치(0 ≤ dest ≤ count − n: 블록을 뺀 뒤의 삽입
  // 자리)로 옮긴다. 호출 전에 인자를 검증하므로 kInvalidArgument 면 문서는 그대로다. 그 뒤의 실패는
  // kInvalidState
  [[nodiscard]] virtual Result<void> move_pages(const std::vector<int>& pages, int dest) = 0;
  // pages 의 사본을 담은 스냅샷을 만든다 (이 문서는 바뀌지 않는다). 삭제 취소용
  [[nodiscard]] virtual Result<SnapshotId> copy_pages_to_snapshot(
      const std::vector<int>& pages) = 0;
  // 다른 PDF 파일을 스냅샷으로 연다. 암호가 필요하면 kPasswordRequired
  [[nodiscard]] virtual Result<SnapshotId> open_snapshot(const std::filesystem::path& file,
                                                         std::string_view password) = 0;
  [[nodiscard]] virtual Result<SnapshotInfo> snapshot_info(SnapshotId id) const = 0;
  // 스냅샷의 src_pages(비어 있으면 전체)를 at(0 ≤ at ≤ count) 자리에 삽입한다. 성공하면 쪽 수는
  // 이전 + n
  [[nodiscard]] virtual Result<void> insert_from_snapshot(SnapshotId id,
                                                          const std::vector<int>& src_pages,
                                                          int at) = 0;
  // 스냅샷을 해제한다 (없는 id 는 무시)
  virtual void drop_snapshot(SnapshotId id) noexcept = 0;
  // at(0 ≤ at ≤ count) 자리에 size(쪽 포인트, 각 변 1~14400)의 빈 쪽 count(1~100)개를 넣는다
  // (#336). 인자가 틀리면 kInvalidArgument 이고 문서는 그대로다. 성공하면 쪽 수는 이전 + count
  [[nodiscard]] virtual Result<void> insert_blank_pages(int at, PageSize size, int count) = 0;

  // ---- 주석 (id = /NM. NM 이 없는 기존 주석은 "#<index>" 로 가리키고, 편집하면 NM 이 부여된다)
  // ----
  [[nodiscard]] virtual Result<std::vector<AnnotationInfo>> annotations(int page_index) const = 0;
  // 새 주석을 만든다 (AP 없음 — PDFium 이 렌더 때 만든다). 돌려주는 값은 /NM
  [[nodiscard]] virtual Result<std::string> add_annotation(int page_index,
                                                           const AnnotationSpec& spec) = 0;
  // 되살리기용 원시값. NM 이 없으면 부여한다 (돌려준 snapshot.id 가 그 뒤의 id).
  // 주석의 AP 를 지운다 (색을 읽기 위해) — 삭제·색 변경 직전에만 부르고, 지워진 AP 는 다음 렌더가
  // 다시 만든다
  [[nodiscard]] virtual Result<AnnotationSnapshot> snapshot_annotation(int page_index,
                                                                       std::string_view id) = 0;
  [[nodiscard]] virtual Result<void> remove_annotation(int page_index, std::string_view id) = 0;
  // 같은 NM 으로 다시 만든다 (모양은 PDFium 이 다시 그린다). /Annots 끝에 붙는다
  [[nodiscard]] virtual Result<void> restore_annotation(int page_index,
                                                        const AnnotationSnapshot& snapshot) = 0;
  // AP 를 지우고 /C(+/CA) 를 쓴다. 다음 렌더가 새 AP 를 만든다
  [[nodiscard]] virtual Result<void> set_annotation_color(int page_index, std::string_view id,
                                                          Color color) = 0;
  [[nodiscard]] virtual Result<void> set_annotation_contents(int page_index, std::string_view id,
                                                             std::string_view utf8) = 0;
  // AP 를 지우고 /Border 폭을 쓴다 (Ink·Square·Circle). /BS 가 있는 주석은 거절한다 — PDFium 은 /BS
  // /W 를 우선하고 /BS 를 지울 API 가 없다 (Command 가 삭제·재생성으로 우회)
  [[nodiscard]] virtual Result<void> set_annotation_border_width(int page_index,
                                                                 std::string_view id,
                                                                 double width) = 0;
  // 주석을 쪽 포인트 delta 만큼 옮긴다 (#217, annotation_movable 종류만 — 그 밖은 kUnsupported).
  // /Rect·InkList 를 같은 사용자 좌표 Δ 만큼 옮기고(회전 쪽에서도 화면 방향) AP 는 지운다 — PDFium
  // 이 다시 그린다. NM 이 없으면 부여한다: 돌려주는 값이 그 뒤의 id.
  // 텍스트 상자(kFreeText, #390)는 appearance(상자 로컬 좌표 AP 본문)가 필수다 — PDFium 이 다시
  // 그리지 못하므로 Command 가 edit 에서 만들어 넘긴다. 비어 있으면 kInvalidArgument. 말풍선(/CL)
  // 상자는 kUnsupported "callout" (/CL 좌표를 옮길 API 가 없다 — annotation_movable(info) 가 거른다)
  [[nodiscard]] virtual Result<std::string> move_annotation(int page_index, std::string_view id,
                                                            Point delta_pt,
                                                            std::string_view appearance = {}) = 0;

  // ---- 텍스트 상자 (FreeText, #390) ----
  // 현재 상자·글·스타일 (Command 가 새 AP 계획을 만들 때 읽는다). kFreeText 가 아니면
  // kInvalidArgument
  [[nodiscard]] virtual Result<FreeTextState> freetext_info(int page_index,
                                                            std::string_view id) const {
    (void)page_index;
    (void)id;
    return std::unexpected(Error{ErrorCode::kUnsupported, "freetext_info"});
  }
  // 글·스타일·상자를 바꾸고 AP 를 update.appearance 로 다시 쓴다. 말풍선(/CL) 상자는 kUnsupported.
  // 채움을 끄거나 /RC 가 있으면 같은 NM 으로 다시 만든다(/Annots 끝으로 간다). 돌려주는 값 = 그
  // 상자의 /NM ("#index" 였으면 여기서 붙는다 — Command 가 이후 이 id 를 쓴다)
  [[nodiscard]] virtual Result<std::string> set_freetext(int page_index, std::string_view id,
                                                         const FreeTextUpdate& update) {
    (void)page_index;
    (void)id;
    (void)update;
    return std::unexpected(Error{ErrorCode::kUnsupported, "set_freetext"});
  }

  // ---- 선·화살표 (Line·PolyLine, #391) ----
  // 메모리 문서에서 우리 선은 /Square 운반체 + 우리 AP 이고 엔진 표가 기하·스타일의 진실이다(저장
  // 재작성이 /Subtype /Line·/L·/LE·/BS·/IC 를 쓴다 — 증분 저장은 kUnsupported). 현재 값 (Command 가
  // 이전 값으로 보관). kLine·kPolyLine 이 아니면 kInvalidArgument
  [[nodiscard]] virtual Result<LineState> line_info(int page_index, std::string_view id) const {
    (void)page_index;
    (void)id;
    return std::unexpected(Error{ErrorCode::kUnsupported, "line_info"});
  }
  // 점·스타일·색·굵기를 바꾸고 /Rect 를 update.rect 로, AP 를 update.appearance 로 다시 쓴다.
  // 지시선·캡션(/LL·/Cap) 선은 kUnsupported "leader". 다른 프로그램 선도 같은 호출로 우리 AP 로
  // 바뀐다(원래 AP 효과는 잃는다). 돌려주는 값 = /NM ("#index" 였으면 여기서 붙는다)
  [[nodiscard]] virtual Result<std::string> set_line(int page_index, std::string_view id,
                                                     const LineUpdate& update) {
    (void)page_index;
    (void)id;
    (void)update;
    return std::unexpected(Error{ErrorCode::kUnsupported, "set_line"});
  }

  // ---- 도장 (Stamp, #392) ----
  // /Subtype /Stamp + 우리 AP(운반체 없음). 엔진 표가 각도·회전 전 크기·불투명도·소스의 진실이고 다시
  // 연 문서는 AP 의 "/OnPdf" 마크에서 되읽는다. 현재 값 (Command 가 이전 값으로 보관). kStamp 가
  // 아니면 kInvalidArgument
  [[nodiscard]] virtual Result<StampState> stamp_info(int page_index, std::string_view id) const {
    (void)page_index;
    (void)id;
    return std::unexpected(Error{ErrorCode::kUnsupported, "stamp_info"});
  }
  // rect 만 있으면 /Rect 만 바꾼다(비율 고정 — 1% 넘게 어긋나면 kInvalidArgument "stamp-aspect").
  // angle·opacity·color 가 있으면 AP 를 다시 쓴다: 텍스트 도장은 update.appearance(새 회전 경계
  // 상자의 로컬 본문) 필수, 이미지 도장은 소스(표 또는 JPEG 되읽기)로 같은 NM·같은 자리에 다시
  // 만든다(없으면 kUnsupported "stamp-source"). 다른 프로그램 도장(ours=false)의 angle·opacity·
  // color 는 kUnsupported "foreign-stamp", AP 없는(이름만) 도장은 모두 kUnsupported. 돌려주는 값 =
  // /NM ("#index" 였으면 여기서 붙는다)
  [[nodiscard]] virtual Result<std::string> set_stamp(int page_index, std::string_view id,
                                                      const StampUpdate& update) {
    (void)page_index;
    (void)id;
    (void)update;
    return std::unexpected(Error{ErrorCode::kUnsupported, "set_stamp"});
  }
  // ---- 펜 획 (#395 지우개) ----
  // 펜 주석의 InkList 를 통째로 바꾼다 (쪽 포인트). 같은 사전(NM·/T·/Contents·색·굵기)을 유지하고
  // AP 는 지운 뒤 #236 규칙(/Rect = 획 경계)으로 다시 만든다. 빈 목록·점 1개 획·비유한 좌표는
  // kInvalidArgument "ink-strokes", 펜이 아니면 kUnsupported. 돌려주는 값 = /NM ("#index" 였으면
  // 여기서 붙는다)
  [[nodiscard]] virtual Result<std::string> set_ink_strokes(
      int page_index, std::string_view id, const std::vector<std::vector<Point>>& strokes) {
    (void)page_index;
    (void)id;
    (void)strokes;
    return std::unexpected(Error{ErrorCode::kUnsupported, "set_ink_strokes"});
  }
  // 주석을 지우되 지우기 전 문서 상태를 토큰으로 남긴다 — 스냅샷으로 되살릴 수 없는 주석(다른
  // 프로그램 도장: GetAP→SetAP 는 /Resources 를 잃는다, 소스 없는 이미지 도장) 의 삭제 취소용.
  // 취소 = restore_document_state(token), 호출자가 drop. 서명 문서는 kUnsupported(상태 토큰 거절)
  [[nodiscard]] virtual Result<DocumentStateId> remove_annotation_keeping_state(
      int page_index, std::string_view id) {
    (void)page_index;
    (void)id;
    return std::unexpected(Error{ErrorCode::kUnsupported, "remove_annotation_keeping_state"});
  }

  // ---- 텍스트 객체 (쪽 콘텐츠, #45). 정체성은 마크 콘텐츠 "OnPdf" 의 id 파라미터 ----
  // 줄마다 텍스트 객체를 만들고 쪽 콘텐츠를 다시 생성한다. 폰트는 spec.font.key 로 문서가 캐시해
  // 재사용한다. 돌려주는 값 = 줄별 객체 id (spec.ids 가 있으면 그대로). 중간 실패 시 만든 객체를
  // 지우고 오류 (문서 원상)
  [[nodiscard]] virtual Result<TextObjectsResult> add_text_objects(int page_index,
                                                                   const TextObjectsSpec& spec) = 0;
  // id 들을 전부 찾은 뒤에만 지운다 (하나라도 없으면 kInvalidArgument, 아무것도 지우지 않음)
  [[nodiscard]] virtual Result<void> remove_text_objects(int page_index,
                                                         const std::vector<std::string>& ids) = 0;
  // OnPdf 가 만든 텍스트 객체 목록 (저장 검증·선택용)
  [[nodiscard]] virtual Result<std::vector<TextObjectInfo>> text_objects(int page_index) const = 0;
  // 마크 객체(텍스트·이미지)들을 쪽 포인트 delta 만큼 옮긴다 (행렬 e,f 만 변경, 회전 쪽에서도 화면
  // 방향). 전부 찾은 뒤에만 바꾼다 (#47·#49)
  [[nodiscard]] virtual Result<void> move_page_objects(int page_index,
                                                       const std::vector<std::string>& ids,
                                                       Point delta_pt) = 0;

  // ---- 이미지·쪽 객체 일반 (#49) ----
  // 이미지 객체를 만든다 (픽셀 → SetBitmap(+SMask), JPEG → 원본 그대로). 돌려주는 값 = 객체 id
  [[nodiscard]] virtual Result<std::string> add_image_object(int page_index,
                                                             const ImageSpec& spec) = 0;
  // 텍스트(마크 있는 것)·이미지(쪽 직속 전부) 목록, 쪽 객체 순서대로
  [[nodiscard]] virtual Result<std::vector<PageObjectInfo>> page_objects(int page_index) const = 0;
  // 문서에 원래 있던 이미지("#obj<n>")를 쪽 포인트 사각형으로 옮기고 크기를 바꾼다 / 지운다 (#463).
  // PDFium 재생성 대신 그 연산자만 고치는 qpdf 수술 → 다시 열기 → 검증 — 다른 내용의 바이트는
  // 그대로다 (#57). 돌려주는 값 = 수술 전 상태 토큰 (호출자가 drop). 자리를 바꿔도 id 는 그대로,
  // 지우면 뒤 객체의 "#obj<n>" 이 하나씩 당겨진다. 못 고치면 kUnsupported 이고 문서는 그대로
  // (클립에 잘리면 kImageClipped)
  [[nodiscard]] virtual Result<DocumentStateId> place_original_image(int page_index,
                                                                     std::string_view id,
                                                                     Rect rect_pt) = 0;
  [[nodiscard]] virtual Result<DocumentStateId> remove_original_image(int page_index,
                                                                      std::string_view id) = 0;
  // 이미지를 쪽 포인트 사각형에 맞춘다 (행렬 교체, 회전 쪽 기저 반영)
  [[nodiscard]] virtual Result<void> set_object_rect(int page_index, std::string_view id,
                                                     Rect rect_pt) = 0;
  // OnPdf 이미지를 가운데 기준 시계 방향으로 90° × quarter_turns 돌리고 delta_pt 만큼 옮긴다 (#331)
  [[nodiscard]] virtual Result<void> rotate_object(int page_index, std::string_view id,
                                                   int quarter_turns, Point delta_pt) = 0;
  // OnPdf 이미지의 그림을 바꾼다 (#331): 옛 틀 안에 비율을 지켜 가운데로, 회전·순서·id 유지.
  // 돌려주는 값 = 바꾸기 전 상태 토큰 (호출자가 drop). 서명 문서는 kUnsupported
  [[nodiscard]] virtual Result<DocumentStateId> replace_image_object(int page_index,
                                                                     std::string_view id,
                                                                     const ImageSource& source) = 0;
  // OnPdf 이미지를 쪽의 모든 내용 뒤로/위로 (#331, qpdf 수술 → 다시 열기 → 검증). 이미 그 자리면
  // kUnsupported kOrderUnchanged
  [[nodiscard]] virtual Result<ReorderResult> reorder_object(int page_index, std::string_view id,
                                                             ObjectOrder order) = 0;
  // 객체들을 쪽에서 떼어 문서가 보관한다 (삭제·추가 취소). 전부 찾은 뒤에만 뗀다
  [[nodiscard]] virtual Result<DetachedId> detach_objects(int page_index,
                                                          const std::vector<std::string>& ids) = 0;
  // 보관한 객체를 원래 쪽·원래 순서 자리에 다시 넣는다. 성공하면 보관 토큰은 사라진다
  [[nodiscard]] virtual Result<void> reattach_objects(DetachedId id) = 0;
  // 보관한 객체를 버린다 (밀려난 Command 의 discard). 없는 토큰은 무시
  virtual void drop_detached(DetachedId id) noexcept = 0;

  // ---- 기존 텍스트 줄 수정 (#65) ----
  // 쪽의 텍스트 객체(직속 + Form XObject 1단계)를 줄로 묶은 목록. id 는 현재 문서 바이트에서만 유효
  [[nodiscard]] virtual Result<std::vector<TextLineInfo>> text_lines(int page_index) const = 0;
  // 그 줄의 원본 글꼴이 utf8 의 모든 글자를 그릴 수 있는가 (Type3·비임베딩이면 false)
  [[nodiscard]] virtual Result<bool> line_font_covers(int page_index, std::string_view line_id,
                                                      std::string_view utf8) const = 0;
  // 줄(또는 OnPdf 상자)의 서식 구간 (#239). 상자는 마크 run 으로 묶고, 없으면 상자 전체가 한 구간
  [[nodiscard]] virtual Result<std::vector<TextRunInfo>> line_runs(
      int page_index, std::string_view line_id) const = 0;
  // 그 구간의 원본 글꼴이 utf8 을 그릴 수 있는가 (#239)
  [[nodiscard]] virtual Result<bool> run_font_covers(int page_index, std::string_view line_id,
                                                     int run, std::string_view utf8) const = 0;
  // ---- 문단 리플로우 (#248) ----
  // 문단 id("q:…") 또는 문단으로 고친 OnPdf 상자 id 의 문단
  [[nodiscard]] virtual Result<TextParagraphInfo> text_paragraph(int page_index,
                                                                 std::string_view id) const = 0;
  // 그 구간 원본 글꼴로 놓았을 때 글자마다의 전진 폭 (쪽 포인트, 자간 제외, 구간 원래 크기).
  // 결과는 utf8 의 코드 포인트 순서 — 줄바꿈 계산이 글자별 표를 한 번에 받는다
  [[nodiscard]] virtual Result<std::vector<double>> measure_run_glyphs(
      int page_index, std::string_view id, int run, std::string_view utf8) const = 0;
  // 글자마다 그 구간 원본 글꼴의 전진 폭(measure_run_glyphs 와 같은 단위) 또는 원본 글꼴이 그릴 수
  // 없으면 nullopt (#342 — 제자리 편집기가 확정과 같은 줄바꿈을 미리 보인다). 결과는 utf8 의 코드
  // 포인트 순서. 기본 구현은 글자마다 run_font_covers + measure_run_glyphs (느리지만 정확)
  [[nodiscard]] virtual Result<std::vector<std::optional<double>>> run_glyph_table(
      int page_index, std::string_view id, int run, std::string_view utf8) const {
    std::vector<std::optional<double>> out;
    std::size_t i = 0;
    while (i < utf8.size()) {  // UTF-8 한 글자씩 (잘못된 바이트는 한 바이트를 한 글자로)
      const auto lead = static_cast<unsigned char>(utf8[i]);
      std::size_t n = lead < 0x80           ? 1
                      : (lead >> 5) == 0x6  ? 2
                      : (lead >> 4) == 0xE  ? 3
                      : (lead >> 3) == 0x1E ? 4
                                            : 1;
      if (i + n > utf8.size()) n = 1;
      const std::string_view one = utf8.substr(i, n);
      i += n;
      auto covers = run_font_covers(page_index, id, run, one);
      if (!covers) return std::unexpected(covers.error());
      if (!*covers) {
        out.emplace_back(std::nullopt);
        continue;
      }
      auto width = measure_run_glyphs(page_index, id, run, one);
      if (!width) return std::unexpected(width.error());
      out.emplace_back(width->empty() ? std::nullopt : std::optional<double>(width->front()));
    }
    return out;
  }
  // 문단 교체: 문단의 모든 줄을 수술로 지우고 조각을 넣는다. 결과 before 는 상태 토큰
  [[nodiscard]] virtual Result<LineEditResult> replace_paragraph(
      int page_index, std::string_view id, const ParagraphReplacement& replacement) = 0;
  // 줄 삭제: qpdf 수술 → 다시 열기. 결과 before 가 수술 전 상태 토큰 (호출자가 drop)
  // 문서에 원래 있던 글을 쪽 포인트 Δ 만큼 옮긴다 (#465). id = 줄 id 또는 문단 id("q:…").
  // 글꼴·글자· 자간은 그대로이고 자리만 바뀐다(표시 연산자 앞뒤의 TJ 수·Ts, 자기 클립이 있으면 q …
  // Q 블록째). 돌려주는 값 = 수술 전 상태 토큰. 못 옮기면 kUnsupported kOriginalTextRefused 머리말
  // + 사유
  // ("clip" 이면 다른 내용과 함께 쓰는 틀 밖이다, "form" 은 Form 안의 글)
  [[nodiscard]] virtual Result<DocumentStateId> move_original_text(int page_index,
                                                                   std::string_view id,
                                                                   Point delta_pt) = 0;
  [[nodiscard]] virtual Result<LineEditResult> remove_text_line(int page_index,
                                                                std::string_view line_id) = 0;
  // 줄 교체: 새 텍스트(원본 글꼴 재사용 또는 fallback)를 넣고 원래 줄을 수술로 지운다. line_id 가
  // OnPdf 상자 id 면 수술 없음
  [[nodiscard]] virtual Result<LineEditResult> replace_text_line(
      int page_index, std::string_view line_id, const LineReplacement& replacement) = 0;
  // ---- 리댁션 (#207) ----
  // 표시별로 적용할 수 있는지(없으면 이유)·지울 글리프·이미지 수. 문서를 바꾸지 않는다
  [[nodiscard]] virtual Result<RedactionPreview> preview_redaction(
      const std::vector<RedactionMark>& marks, const RedactionOptions& options) const = 0;
  // 표시 아래 글리프·이미지를 콘텐츠에서 지우고 덮개를 그린다 (qpdf 수술 → 다시 열기 → 검증). 여러
  // 쪽도 토큰 하나. 적용할 수 없는 표시가 섞여 있으면 kUnsupported (미리보기로 거른다)
  [[nodiscard]] virtual Result<RedactionResult> redact(const std::vector<RedactionMark>& marks,
                                                       const RedactionOptions& options) = 0;
  // 현재 바이트에 리댁션 영역이 있다 (취소해 되돌리면 거짓) — 저장이 증분을 거절할 근거
  [[nodiscard]] virtual bool has_redactions() const noexcept = 0;
  // 상태 토큰의 바이트로 문서를 되돌린다 (토큰은 유지 — 호출자가 drop)
  [[nodiscard]] virtual Result<void> restore_document_state(DocumentStateId id) = 0;
  virtual void drop_document_state(DocumentStateId id) noexcept = 0;
  // 지금 상태를 토큰으로 (여러 수술을 묶는 Command 용, #467). 서명 문서는 kUnsupported
  [[nodiscard]] virtual Result<DocumentStateId> capture_document_state() = 0;
  // 이 토큰은 메모리 상한을 넘어도 버리지 않는다 (묶음 실행 동안만). 0 이면 풀기
  virtual void pin_document_state(DocumentStateId id) noexcept { (void)id; }
  // box 오른쪽으로 아무것도 그려지지 않은 폭 (쪽 포인트, 주석 제외, #467). 바탕은 box 바로 오른쪽
  // 색
  [[nodiscard]] virtual Result<double> blank_right_of(int page_index, const Rect& box) const {
    (void)page_index;
    (void)box;
    return 1e9;
  }

  // ---- 폼 채우기 (#51). 위젯은 필드 이름 + 컨트롤 index 로 가리킨다. 결과는 값이 바뀐 쪽들 (같은
  // 필드의 다른 위젯 포함) ---- 쪽의 위젯 (폼이 없으면 빈 목록)
  [[nodiscard]] virtual Result<std::vector<FormWidgetInfo>> form_widgets(int page_index) const = 0;
  // 텍스트 필드·편집 가능 콤보의 값. 읽기 전용은 kPermissionDenied. MaxLen 을 넘으면 잘린 값이
  // 남는다
  [[nodiscard]] virtual Result<std::vector<int>> set_form_text(int page_index, const FieldRef& ref,
                                                               std::string_view utf8) = 0;
  // 체크박스 켜기·끄기, 라디오 위젯 선택. 라디오 해제는 kUnsupported (PDFium 공개 API 로 불가 — #51
  // 프로브)
  [[nodiscard]] virtual Result<std::vector<int>> set_form_checked(int page_index,
                                                                  const FieldRef& ref,
                                                                  bool checked) = 0;
  // 콤보·목록 선택 (선택지 index). 다중 선택이 아니면 하나만
  [[nodiscard]] virtual Result<std::vector<int>> set_form_selection(
      int page_index, const FieldRef& ref, const std::vector<int>& indices) = 0;

  // ---- 자간 재적용 (#87). 쪽 재생성(PDFium 은 Tc 를 쓰지 않는다)으로 잃은 OnPdf 객체의 자간을
  // 마크 ls 로 되살린다. Command 실행·취소 뒤 한 번 부른다 (편집 중 기록한 쪽만 본다). 실패는 편집
  // 실패가 아니다 ----
  [[nodiscard]] virtual SpacingSettleResult settle_letter_spacing() noexcept { return {}; }

  // ---- 쪽 꾸밈 (#260): 이 쪽의 꾸밈 객체(마크 deco). 기본은 없음 ----
  [[nodiscard]] virtual Result<std::vector<DecorationObjectInfo>> page_decorations(
      int page_index) const {
    (void)page_index;
    return std::vector<DecorationObjectInfo>{};
  }
  // 이미지 워터마크 (#268): 자리마다 같은 이미지를 참조하는 객체를 넣는다(마크 deco·role "image",
  // 첫 객체에 config). 돌려주는 id 는 placements 순서. 중간 실패면 넣은 것을 지운다
  [[nodiscard]] virtual Result<std::vector<std::string>> add_decoration_images(
      const DecorationImageSpec& image, const std::vector<DecorationImagePlacement>& placements,
      const DecorationMark& mark) {
    (void)image, (void)placements, (void)mark;
    return make_error(ErrorCode::kUnsupported, "decoration images");
  }
  // 렌더 위험(#121)으로 그리지 않는 쪽 — 꾸밈을 넣지 않는다
  [[nodiscard]] virtual bool render_refused(int page_index) const {
    (void)page_index;
    return false;
  }

  // ---- 목차(책갈피) 편집 (#256). 메모리 문서는 바꾸지 않고 오버레이에 쌓는다 — 비증분 저장이
  // /Outlines 를 다시 쓴다. 서명·손상·qpdf 불가 문서는 kUnsupported, 쪽 조립 권한이 없으면
  // kPermissionDenied. 기본 구현은 지원하지 않음 ----
  [[nodiscard]] virtual Result<std::string> add_outline_item(const OutlineInsert& spec) {
    (void)spec;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  // 조상이 함께 선택된 항목은 뺀다. 돌려준 순서 그대로 reattach_outline_items 에 넘긴다
  [[nodiscard]] virtual Result<std::vector<OutlinePosition>> detach_outline_items(
      const std::vector<std::string>& ids) {
    (void)ids;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  [[nodiscard]] virtual Result<void> reattach_outline_items(
      const std::vector<OutlinePosition>& positions) {
    (void)positions;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  // index = 옮긴 뒤 새 부모의 자식 목록(자신 제외)에서의 자리, -1 = 끝. 이전 자리를 돌려준다
  [[nodiscard]] virtual Result<OutlinePosition> move_outline_item(std::string_view id,
                                                                  std::string_view parent_id,
                                                                  int index) {
    (void)id, (void)parent_id, (void)index;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  [[nodiscard]] virtual Result<void> set_outline_title(std::string_view id, std::string title) {
    (void)id, (void)title;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  // 덮어쓴 제목을 지워 원본 제목으로 (원본 항목만)
  [[nodiscard]] virtual Result<void> restore_outline_title(std::string_view id) {
    (void)id;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  // nullopt = 원래 대상으로 (원본 항목만). 이전 값을 돌려준다
  [[nodiscard]] virtual Result<OutlineTargetToken> set_outline_target(
      std::string_view id, std::optional<OutlineTarget> target) {
    (void)id, (void)target;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  [[nodiscard]] virtual Result<void> restore_outline_target(std::string_view id,
                                                            const OutlineTargetToken& previous) {
    (void)id, (void)previous;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
  [[nodiscard]] virtual Result<OutlineItemState> outline_item(std::string_view id) const {
    (void)id;
    return make_error(ErrorCode::kUnsupported, "outline editing");
  }
};

}  // namespace onpdf::engine

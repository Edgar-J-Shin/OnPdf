#pragma once

// 주석 Command. 모두 비구조 변경(ChangeSet.pages 만). 문서 안 정체성은 /NM 이라 Command 는 id
// 와 값만 쥔다. 텍스트 상자(#390)의 AP 본문은 edit 가 글꼴(FontFace)로 만들어 엔진에 넘긴다

#include "onpdf/core/engine/annotation.h"
#include "onpdf/edit/command.h"
#include "onpdf/edit/font_face.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace onpdf::edit {

// 종류별 명령 id ("add_highlight" …). 앱이 tr() 라벨로 바꾼다
[[nodiscard]] std::string_view add_command_id(engine::AnnotationKind kind) noexcept;

// 주석 추가 (여러 쪽에 걸친 마크업도 한 단위). 실패하면 그때까지 만든 것을 지운다(보상).
// 텍스트 상자(kFreeText, #390)·텍스트 도장(kStamp + stamp_text, #392)은 face 가 있어야 한다 — 첫
// 실행에서 spec.appearance(AP 본문)를 글리프 외곽선으로 만든다 (워커 스레드에서, 메인은 글꼴을
// 만지지 않는다). 도장의 spec.rect 는 놓을 자리(가운데 기준, 비어 있으면 거절)이고 크기는
// stamp_base_width/height + stamp_angle 로 다시 계산한다(0 이면 rect 크기)
class AddAnnotationsCommand final : public Command {
 public:
  explicit AddAnnotationsCommand(std::vector<std::pair<int, engine::AnnotationSpec>> items,
                                 std::shared_ptr<const FontFace> face = nullptr);
  [[nodiscard]] std::string_view id() const noexcept override { return id_; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] const std::vector<std::pair<int, engine::AnnotationSpec>>& items() const noexcept {
    return items_;
  }

 private:
  std::vector<std::pair<int, engine::AnnotationSpec>>
      items_;  // spec.id 는 첫 실행 뒤 NM 으로 채워져 재실행에 쓰인다
  std::shared_ptr<const FontFace> face_;
  std::string_view id_;
  bool executed_ = false;
};

// 텍스트 상자 수정 (#390): 글·스타일(크기·글자색·채움·테두리·정렬·불투명도)을 한 Command 로. 첫
// 실행에서 이전 상태(FreeTextState) 전체를 보관하고 취소는 그 상태로 되돌린다(AP 도 다시 만든다).
// 같은 상자의 연타(크기 콤보·색 팔레트)는 merge_with 로 한 단계 — 이전 값은 처음 것을 유지한다.
// 말풍선(/CL) 상자는 엔진이 kUnsupported
class SetFreeTextCommand final : public Command {
 public:
  SetFreeTextCommand(int page, std::string id, engine::FreeTextUpdate update,
                     std::shared_ptr<const FontFace> face);
  [[nodiscard]] std::string_view id() const noexcept override { return "set_freetext"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  // 실행 뒤 이 상자를 가리키는 id ("#index" 는 첫 실행에서 NM 이 붙는다)
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] const engine::FreeTextUpdate& update() const noexcept { return update_; }

 private:
  int page_;
  std::string annotation_id_;
  engine::FreeTextUpdate update_;  // appearance 는 실행 때 채운다
  std::shared_ptr<const FontFace> face_;
  engine::FreeTextState before_;
  bool executed_ = false;
};

// 도장 수정 (#392): 회전·불투명도·색(텍스트만)·크기를 한 Command 로. 텍스트 도장은 실행 때 edit 가
// `build_text_stamp_appearance` 로 본문을 다시 만들어 넘기고(face 필수), 이미지 도장은 엔진이
// 보관한 소스로 다시 만든다. 첫 실행에서 이전 상태(StampState)를 보관하고 취소는 그 상태로. id 는
// 각도만 바꾸면 `rotate_stamp`(15° 연타는 merge_with 로 한 단계), 아니면 `set_stamp_style`. 다른
// 프로그램 도장(ours=false)의 회전·불투명도·색은 엔진이 kUnsupported "foreign-stamp"
class SetStampCommand final : public Command {
 public:
  SetStampCommand(int page, std::string id, engine::StampUpdate update,
                  std::shared_ptr<const FontFace> face = nullptr);
  [[nodiscard]] std::string_view id() const noexcept override;
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  // 실행 뒤 이 도장을 가리키는 id ("#index" 는 첫 실행에서 NM 이 붙는다)
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] const engine::StampUpdate& update() const noexcept { return update_; }
  [[nodiscard]] bool angle_only() const noexcept;

 private:
  int page_;
  std::string annotation_id_;
  engine::StampUpdate update_;  // appearance 는 실행 때 채운다
  std::shared_ptr<const FontFace> face_;
  engine::StampState before_;
  bool executed_ = false;
};

// 주석 크기 변경 (#390·#392): 쪽 포인트 사각형. 텍스트 상자(AP 를 face 로 다시 만든다)와 도장(/Rect
// 만, 비율 고정 — 엔진이 1% 넘게 어긋나면 거절) — 다른 종류는 kUnsupported. 취소 = 이전 사각형
class ResizeAnnotationCommand final : public Command {
 public:
  ResizeAnnotationCommand(int page, std::string id, Rect rect, std::shared_ptr<const FontFace> face);
  [[nodiscard]] std::string_view id() const noexcept override { return "resize_annotation"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] Rect rect() const noexcept { return rect_; }

 private:
  int page_;
  std::string annotation_id_;
  Rect rect_;
  Rect before_{};
  std::shared_ptr<const FontFace> face_;
  bool stamp_ = false;  // 첫 실행에서 도장으로 판정 — 취소도 set_stamp
  bool executed_ = false;
};

// 선·화살표 수정 (#391): 점·스타일(끝 모양·점선·내부색)·색·굵기를 한 Command 로. 운반체의 AP 는
// 엔진이 못 그리므로 실행 때 edit 가 `line_rect`·`build_line_appearance` 로 상자와 본문을 만들어
// 넘긴다. 첫 실행에서 이전 상태(LineState)를 보관하고 취소는 그 상태로(본문도 다시 만든다). id 는
// 점만 바꾸면 `set_line_endpoints`(끝점 끌기 연타는 merge_with 로 한 단계), 아니면 `set_line_style`.
// 지시선·캡션(/LL·/Cap)이 있는 다른 프로그램 선은 엔진이 kUnsupported
class SetLineCommand final : public Command {
 public:
  SetLineCommand(int page, std::string id, engine::LineUpdate update);
  [[nodiscard]] std::string_view id() const noexcept override;
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  // 실행 뒤 이 선을 가리키는 id ("#index" 는 첫 실행에서 NM 이 붙는다)
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] const engine::LineUpdate& update() const noexcept { return update_; }
  [[nodiscard]] bool endpoints_only() const noexcept;

 private:
  int page_;
  std::string annotation_id_;
  engine::LineUpdate update_;  // rect·appearance 는 실행 때 채운다
  engine::LineState before_;
  bool executed_ = false;
};

// 주석 삭제: 실행 전 원시값 스냅샷 → 취소 때 같은 NM 으로 재생성. 선(#391)은 스냅샷에 우리 빌더의
// 본문·상자를 채워 두어 다른 프로그램 선도 운반체 + 우리 AP 로 되살린다. 도장(#392) 가운데 다른
// 프로그램 것·소스 없는 이미지 도장은 스냅샷으로 되살릴 수 없어(/Resources 를 잃는다) **상태
// 토큰**(remove_annotation_keeping_state → restore_document_state)으로 — 서명 문서는 엔진이 거절
class RemoveAnnotationCommand final : public Command {
 public:
  RemoveAnnotationCommand(int page, std::string id);
  [[nodiscard]] std::string_view id() const noexcept override { return "remove_annotation"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] bool uses_state_token() const noexcept { return token_path_; }

 private:
  int page_;
  std::string annotation_id_;  // 실행 뒤에는 /NM
  engine::AnnotationSnapshot snapshot_;
  std::optional<engine::DocumentStateId> state_;  // 도장 토큰 경로 (#392)
  bool token_path_ = false;  // 토큰으로 지웠다 — discard 뒤의 undo 는 스냅샷으로 가지 않고 실패
  bool executed_ = false;
};

// 답글 (#389): 부모와 같은 자리의 Text 주석. /IRT·/RT /R 은 엔진 연결표에 두었다가 저장 재작성이
// 쓴다. 첫 실행에서 NM 없는 부모("#index")에 NM 이 붙으므로 parent_id() 는 그 뒤의 id — 앱이
// 재선택에 쓴다. 취소 = 답글 삭제, 다시 실행 = 같은 NM 으로 다시 추가
class AddReplyCommand final : public Command {
 public:
  AddReplyCommand(int page, std::string parent_id, std::string contents_utf8, std::string author);
  [[nodiscard]] std::string_view id() const noexcept override { return "add_reply"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] const std::string& parent_id() const noexcept { return parent_id_; }
  [[nodiscard]] const std::string& reply_id() const noexcept { return reply_id_; }  // 실행 뒤 NM

 private:
  int page_;
  std::string parent_id_;
  std::string contents_;
  std::string author_;
  std::string reply_id_;
  bool executed_ = false;
};

// 검토 상태 (#389): Acrobat 방식 — /StateModel /Review, /State 를 가진 답글(Text) 하나를 더한다.
// 내용은 "<State> set by <author>"(작성자가 비면 "<State>"). 최근 것이 현재 상태다. 취소 = 그
// 상태 주석 삭제
class SetReviewStateCommand final : public Command {
 public:
  SetReviewStateCommand(int page, std::string parent_id, engine::ReviewState state,
                        std::string author);
  [[nodiscard]] std::string_view id() const noexcept override { return "set_review_state"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] const std::string& parent_id() const noexcept { return parent_id_; }
  [[nodiscard]] const std::string& reply_id() const noexcept { return reply_id_; }
  [[nodiscard]] engine::ReviewState state() const noexcept { return state_; }

 private:
  int page_;
  std::string parent_id_;
  engine::ReviewState state_;
  std::string author_;
  std::string reply_id_;
  bool executed_ = false;
};

// 색 변경: 이전 색을 보관해 취소 때 되돌린다 (모양은 PDFium 이 다시 그린다)
class SetAnnotationColorCommand final : public Command {
 public:
  SetAnnotationColorCommand(int page, std::string id, engine::Color color);
  [[nodiscard]] std::string_view id() const noexcept override { return "set_annotation_color"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  int page_;
  std::string annotation_id_;
  engine::Color color_;
  engine::AnnotationSnapshot before_;
  bool executed_ = false;
};

class SetAnnotationContentsCommand final : public Command {
 public:
  SetAnnotationContentsCommand(int page, std::string id, std::string contents_utf8);
  [[nodiscard]] std::string_view id() const noexcept override { return "set_annotation_contents"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  int page_;
  std::string annotation_id_;
  std::string contents_;
  std::string before_;
  bool executed_ = false;
};

// 선 두께 변경 (Ink·Square·Circle). /BS 가 있는 주석은 PDFium 이 /Border 를 무시하므로 삭제 → 같은
// NM 으로 /BS 없이 재생성한다 (원래 /BS /W 값은 읽을 수 없어 취소 때 /Border 값 또는 기본 1pt 로
// 돌아간다 — 한계)
class SetAnnotationBorderWidthCommand final : public Command {
 public:
  SetAnnotationBorderWidthCommand(int page, std::string id, double width);
  [[nodiscard]] std::string_view id() const noexcept override {
    return "set_annotation_border_width";
  }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  [[nodiscard]] bool recreated() const noexcept {
    return recreated_;
  }  // /BS 주석이라 다시 만들었다
  // 실행 뒤 이 주석을 가리키는 id (NM 없는 주석은 첫 실행에서 NM 이 붙는다)
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }

 private:
  int page_;
  std::string annotation_id_;
  double width_;
  engine::AnnotationSnapshot before_;
  bool executed_ = false;
  bool recreated_ = false;
};

class SetStampCommand;

// 불투명도(/CA) 변경: PDFium 은 /CA 를 색의 알파로만 쓴다. 취소는 이전 색 전체(RGB+알파)로.
// 도장(#392)은 SetStampCommand 하나로 위임한다(텍스트 도장은 face 가 있어야 AP 를 다시 만든다)
class SetAnnotationOpacityCommand final : public Command {
 public:
  SetAnnotationOpacityCommand(int page, std::string id, std::uint8_t alpha,
                              std::shared_ptr<const FontFace> face = nullptr);
  ~SetAnnotationOpacityCommand() override;
  [[nodiscard]] std::string_view id() const noexcept override { return "set_annotation_opacity"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  int page_;
  std::string annotation_id_;
  std::uint8_t alpha_;
  std::shared_ptr<const FontFace> face_;
  engine::AnnotationSnapshot before_;
  std::unique_ptr<SetStampCommand> stamp_command_;  // 도장이면 이것 하나
  bool executed_ = false;
};

// 이동 (#217): 펜·사각형·원·메모·텍스트 상자·선 (engine::annotation_movable). 쪽 포인트 Δ, 취소는
// 반대 Δ. 첫 실행에서 NM 없는 주석("#index")에 NM 이 붙고 그 뒤로는 그 id 를 쓴다. 화살표
// 연타(keyboard)는 같은 주석이면 한 단계로 합친다 (MoveObjectsCommand 와 같은 규칙). 텍스트
// 상자(#390)는 face 로 AP 본문을 다시 만들어 넘긴다(말풍선 상자는 엔진이 거절 — 앱이 미리 거른다).
// 선(#391)은 엔진의 move_annotation 이 아니라 점 전체를 Δ 옮긴 set_line 으로(상자·본문을 다시 만든다)
class MoveAnnotationCommand final : public Command {
 public:
  MoveAnnotationCommand(int page, std::string id, Point delta, bool keyboard = false,
                        std::shared_ptr<const FontFace> face = nullptr);
  [[nodiscard]] std::string_view id() const noexcept override { return "move_annotation"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }
  [[nodiscard]] Point delta() const noexcept { return delta_; }

 private:
  int page_;
  std::string annotation_id_;
  Point delta_;
  bool keyboard_;
  std::shared_ptr<const FontFace> face_;
  bool executed_ = false;
};

// 펜 획 교체 (#395 지우개): 끌기 한 번 = Command 하나(merge 없음 — 연속 끌기도 각각 되돌린다).
// 이전 획은 첫 실행 때 annotations() 에서 읽는다(쪽 포인트). 새 목록이 비면 kInvalidArgument —
// 앱이 그 경우 RemoveAnnotationCommand 를 쓴다. 펜이 아니면 kUnsupported
class SetInkStrokesCommand final : public Command {
 public:
  SetInkStrokesCommand(int page, std::string id, std::vector<std::vector<Point>> strokes);
  [[nodiscard]] std::string_view id() const noexcept override { return "erase_ink"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  // 첫 실행 뒤 /NM ("#index" 펜이 받은 새 NM)
  [[nodiscard]] const std::string& annotation_id() const noexcept { return annotation_id_; }

 private:
  int page_;
  std::string annotation_id_;
  std::vector<std::vector<Point>> strokes_;
  std::optional<std::vector<std::vector<Point>>> before_;
};

// 서식 붙여넣기 (#319): 다른 주석에서 복사한 색·불투명도·선 두께를 한 단계로 입힌다. 색을 모르면
// (AP 가 있어 /C 를 못 읽은 원본) 불투명도만 입힌다. 두께 → 색(또는 불투명도) 순서로 하위 Command
// 를 돌리고(두께가 주석을 다시 만들 수 있어 그 뒤의 id 를 쓴다), 취소는 반대 순서. 어느 하나가
// 실패하면 앞의 것을 되돌린다. 둘 다 없으면 kInvalidArgument. 선(#391)은 SetLineCommand 하나로,
// 도장(#392)은 SetStampCommand 하나로(색은 텍스트 도장만, 두께는 무시)
class SetAnnotationStyleCommand final : public Command {
 public:
  SetAnnotationStyleCommand(int page, std::string id, std::optional<engine::Color> color,
                            std::optional<std::uint8_t> alpha, std::optional<double> border_width,
                            std::shared_ptr<const FontFace> face = nullptr);
  ~SetAnnotationStyleCommand() override;
  [[nodiscard]] std::string_view id() const noexcept override { return "set_annotation_style"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;

 private:
  int page_;
  std::string annotation_id_;
  std::optional<engine::Color> color_;
  std::optional<std::uint8_t> alpha_;
  std::optional<double> width_;
  std::unique_ptr<SetAnnotationBorderWidthCommand> width_command_;
  std::unique_ptr<SetAnnotationColorCommand> color_command_;
  std::unique_ptr<SetAnnotationOpacityCommand> opacity_command_;
  std::unique_ptr<SetLineCommand> line_command_;    // 선이면 이것 하나
  std::unique_ptr<SetStampCommand> stamp_command_;  // 도장이면 이것 하나
  std::shared_ptr<const FontFace> face_;
  bool executed_ = false;
};

}  // namespace onpdf::edit

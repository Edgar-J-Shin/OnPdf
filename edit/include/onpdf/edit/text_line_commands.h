#pragma once

// 기존 텍스트 줄 수정·삭제 Command (#65, M4). 엔진이 qpdf 콘텐츠 수술로 줄을 지우고 문서를 다시
// 열며, 수술 전 바이트를 상태 토큰으로 보관한다. Command 는 토큰만 쥔다(취소 = 토큰 복원, 다시 실행
// = 재수술). OnPdf 상자(원본 글꼴로 고친 줄)를 다시 고칠 때는 수술이 없으므로 취소는 이전 글로 다시
// 교체한다.

#include "onpdf/core/engine/editable_document.h"
#include "onpdf/core/engine/text_line.h"
#include "onpdf/edit/command.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/text_box_commands.h"  // TextRestyle

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace onpdf::edit {

class ReplaceTextLineCommand final : public Command {
 public:
  // utf8·size·color 가운데 바꿀 것만 (모두 비면 실패). size 는 쪽 포인트 유효 크기, color 는 RGB.
  // fallback_face: 원본 글꼴이 글자를 못 그릴 때 쓸 번들 글꼴 (nullptr 이면 원본 글꼴만)
  ReplaceTextLineCommand(int page, std::string line_id, std::optional<std::string> utf8,
                         std::optional<double> size, std::optional<engine::Color> color,
                         std::shared_ptr<const FontFace> fallback_face);
  // 서식 구간 보존 (#239): run_faces[i] 는 i 번째 구간(TextLineInfo::runs)의 원본 글꼴이 글자를 못
  // 그릴 때 쓸 대체 글꼴 (빈 포인터면 fallback_face). 실행 때 엔진의 구간 수와 다르면 실패
  // (kInvalidState — 줄이 바뀌었다). 구간이 하나면 기존 경로와 같다
  ReplaceTextLineCommand(int page, std::string line_id, std::optional<std::string> utf8,
                         std::optional<double> size, std::optional<engine::Color> color,
                         std::shared_ptr<const FontFace> fallback_face,
                         std::vector<std::shared_ptr<const FontFace>> run_faces);
  // 새 글꼴 (#331): 원본 글꼴이 그릴 수 있어도 모든 구간을 이 글꼴로. 실행 전에 부른다
  void set_new_face(std::shared_ptr<const FontFace> face) { new_face_ = std::move(face); }
  // 글이 바뀌면 "replace_line", 서식만이면 "format_line" (#69)
  [[nodiscard]] std::string_view id() const noexcept override {
    return utf8_ ? "replace_line" : "format_line";
  }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  // 같은 상자의 서식만 바꾸는 연타(크기 콤보·색 팔레트)는 실행 취소 한 단계로 (#79). 첫 토큰을
  // 유지하고 뒤 값으로 갱신
  bool merge_with(const Command& next) override;
  [[nodiscard]] bool used_fallback() const noexcept { return used_fallback_; }
  [[nodiscard]] std::string fallback_family() const;  // 안내용 (#73). 구간 수정은 쓴 글꼴들
  // 원래 글꼴에 없어 대체한 글자 (#334 글꼴 대체 카드, UTF-8). 글꼴을 골랐으면 쓰지 않는다
  [[nodiscard]] const std::string& missing_text() const noexcept { return missing_text_; }
  // 사용자가 고른 글꼴이다 — 대체가 아니다 (#331)
  [[nodiscard]] bool font_chosen() const noexcept { return new_face_ != nullptr; }
  [[nodiscard]] int run_count() const noexcept { return run_count_; }  // 넣은 구간 수 (#239)
  [[nodiscard]] const std::string& box() const noexcept { return box_; }
  [[nodiscard]] const std::vector<std::string>& ids() const noexcept { return ids_; }
  [[nodiscard]] int page() const noexcept { return page_; }

 private:
  Result<engine::LineReplacement> run_replacement(engine::EditableDocument& doc,
                                                  std::string_view target,
                                                  const std::vector<engine::TextRunInfo>& runs);
  int page_;
  std::string line_id_;
  std::optional<std::string> utf8_;
  std::optional<double> size_;
  std::optional<engine::Color> color_;
  std::shared_ptr<const FontFace> face_;
  std::vector<std::shared_ptr<const FontFace>> run_faces_;
  std::shared_ptr<const FontFace> new_face_;
  std::vector<int> fallback_runs_;  // 대체 글꼴로 넣은 구간 (#239)
  int run_count_ = 0;
  engine::DocumentStateId before_ = 0;
  bool executed_ = false;
  bool used_fallback_ = false;
  std::string missing_text_;  // (#334)
  std::string box_;
  std::vector<std::string> ids_;
  std::string previous_utf8_;  // OnPdf 상자 경로: 취소는 이전 글·크기·색으로 다시 교체
  double previous_size_ = 0.0;
  engine::Color previous_color_;
  bool onpdf_box_ = false;
};

// 문단 리플로우 (#248): 문단(id "q:…" 또는 문단으로 고친 OnPdf 상자)의 글·크기·색을 바꾸고 문단
// 폭 안에서 다시 줄바꿈한다. 서식 구간은 map_line_runs 로 지킨다. 취소는 상태 토큰.
// push_below(#252) 면 문단이 아래로 늘어난 만큼 같은 단의 아래 내용도 함께 내린다(같은 토큰)
class ReplaceParagraphCommand final : public Command {
 public:
  ReplaceParagraphCommand(int page, std::string paragraph_id, std::optional<std::string> utf8,
                          std::optional<double> size, std::optional<engine::Color> color,
                          std::shared_ptr<const FontFace> fallback_face,
                          std::vector<std::shared_ptr<const FontFace>> run_faces,
                          bool allow_overlap = false, bool push_below = false,
                          TextRestyle restyle = {});
  [[nodiscard]] std::string_view id() const noexcept override {
    return utf8_ ? "edit_paragraph" : "format_paragraph";
  }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] bool used_fallback() const noexcept { return used_fallback_; }
  [[nodiscard]] std::string fallback_family() const;
  [[nodiscard]] bool font_chosen() const noexcept { return restyle_.face != nullptr; }  // (#331)
  [[nodiscard]] const std::string& missing_text() const noexcept {
    return missing_text_;
  }  // (#334)
  [[nodiscard]] const std::string& box() const noexcept { return box_; }
  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] int line_count() const noexcept { return line_count_; }

 private:
  int page_;
  std::string id_;
  std::optional<std::string> utf8_;
  std::optional<double> size_;
  std::optional<engine::Color> color_;
  std::shared_ptr<const FontFace> face_;
  std::vector<std::shared_ptr<const FontFace>> run_faces_;
  TextRestyle restyle_;
  bool allow_overlap_ = false;
  bool push_below_ = false;
  engine::DocumentStateId before_ = 0;
  bool executed_ = false;
  bool used_fallback_ = false;
  std::string missing_text_;  // (#334)
  std::vector<int> fallback_runs_;
  std::string box_;
  int line_count_ = 0;
};

// 원본 글 옮기기 (#465): 줄 하나 또는 문단 하나(id "q:…"). 취소는 상태 토큰. keyboard 이동끼리는
// 같은 글이면 하나로 합친다 (이동해도 줄 id 는 그대로다)
class MoveOriginalTextCommand final : public Command {
 public:
  MoveOriginalTextCommand(int page, std::string text_id, Point delta, bool keyboard = false)
      : page_(page), text_id_(std::move(text_id)), delta_(delta), keyboard_(keyboard) {}
  [[nodiscard]] std::string_view id() const noexcept override { return "move_text"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;
  bool merge_with(const Command& next) override;
  [[nodiscard]] Point delta() const noexcept { return delta_; }

 private:
  int page_;
  std::string text_id_;
  Point delta_;
  bool keyboard_;
  engine::DocumentStateId before_ = 0;
};

class RemoveTextLineCommand final : public Command {
 public:
  RemoveTextLineCommand(int page, std::string line_id);
  [[nodiscard]] std::string_view id() const noexcept override { return "remove_line"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;

 private:
  int page_;
  std::string line_id_;
  engine::DocumentStateId before_ = 0;
  bool executed_ = false;
};

}  // namespace onpdf::edit

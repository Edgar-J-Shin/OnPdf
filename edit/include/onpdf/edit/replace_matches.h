#pragma once

// 찾아 바꾸기 (#467). 검색 결과(쪽·강조 사각형)를 고칠 수 있는 글 단위 — OnPdf 상자, 기존 줄, 문단
// — 로 옮겨 기존 편집(ReplaceTextBox·ReplaceTextLine·ReplaceParagraph)으로 바꾼다. 계획(plan)은
// 문서를 바꾸지 않으므로 미리보기에 쓰고, ReplaceMatchesCommand 가 그 계획을 실행 취소 한 단계로
// 실행한다.
//
// 문단 안의 줄은 바꾼 줄이 문단 폭 안에 들면 그 줄만 고치고(나머지 줄이 그대로 남는다), 넘치거나
// 정렬이 흐트러지면 문단을 다시 줄바꿈한다. 문단이 아닌 줄은 오른쪽 빈 자리까지만 길어진다 —
// 모자라면 바꾸지 않고 알린다. PDFium·Qt 없음

#include "onpdf/core/engine/editable_document.h"
#include "onpdf/core/font_style.h"
#include "onpdf/edit/command.h"
#include "onpdf/edit/font_face.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::edit {

struct MatchOptions {
  bool match_case = false;
  bool whole_word = false;
};
// text 안의 겹치지 않는 일치 [시작, 길이) — 코드 포인트 단위. 검색(PDFium)과 같은 규칙: 대소문자는
// 글자 하나씩 접고, 공백류는 같게 보며, 낱말 경계는 라틴 글자·숫자만 따진다
[[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>> find_matches(
    std::u32string_view text, std::u32string_view query, MatchOptions options);

// 원본 글꼴이 그리지 못할 때 쓸 글꼴. same_family 는 이름이 맞는 글꼴을 찾았다는 뜻 (대체 안내를
// 하지 않는다). 워커 스레드에서 부른다
struct FaceChoice {
  std::shared_ptr<const FontFace> face;
  bool same_family = false;
};
using FaceProvider = std::function<FaceChoice(const std::string& font_name, FontStyle style,
                                              const std::string& utf8)>;

struct ReplaceRequest {
  std::string query;
  std::string replacement;
  MatchOptions options;
  struct Page {
    int page = 0;
    std::vector<std::vector<Rect>> hits;  // 검색 결과 순서, 결과마다 줄 단위 사각형 (쪽 포인트)
  };
  std::vector<Page> pages;
  std::optional<std::size_t> only;  // 이 순번 하나만 (pages 는 그 쪽 하나)
};

enum class ReplaceSkip {
  kNotEditable,  // 묶음 안의 글·세로 방향·보이지 않는 글 등 줄 편집이 안 되는 글
  kMixedStyle,  // 서식을 지키며 고칠 수 없는 줄
  kNoRoom,      // 바꾼 글이 옆이나 아래 내용과 겹친다
  kNoGlyph,     // 쓸 글꼴 어디에도 없는 글자
  kNotFound,  // 검색 결과에 맞는 글을 찾지 못했다 (주석·폼 글, 줄을 넘는 일치 등)
  kFailed,  // 편집이 안전 확인에서 거절됐다
};

struct ReplaceItem {
  enum class Kind { kBox, kLine, kParagraph };
  Kind kind = Kind::kLine;
  int page = 0;
  std::string id;
  std::string before{};
  std::string after{};
  Rect bbox{};
  int count = 0;            // 이 글 안에서 바꾸는 일치 수
  bool check_room = false;  // 길어지면 오른쪽 빈 자리를 확인한다
  std::string substituted{};  // 원래 글꼴에 없어 다른 글꼴로 넣을 글자들 (비면 원래 글꼴 그대로)
  std::string substitute_family{};
};
struct ReplaceSkipped {
  int page = 0;
  int count = 0;
  ReplaceSkip reason = ReplaceSkip::kFailed;
  std::string text;  // 그 글 (모르면 비움)
};
struct ReplacePlan {
  std::vector<ReplaceItem> items;
  std::vector<ReplaceSkipped> skipped;
  [[nodiscard]] int match_count() const;
  [[nodiscard]] int skipped_count() const;
};

[[nodiscard]] Result<ReplacePlan> plan_replacements(const engine::EditableDocument& doc,
                                                    const ReplaceRequest& request,
                                                    const FaceProvider& faces);

// 계획을 실행한다. 실행할 때 바꾸지 못한 글은 건너뛰고 skipped 에 더한다. 하나도 못 바꾸면 문서는
// 그대로이고 kUnsupported kNothingReplaced. 취소는 한 번
inline constexpr std::string_view kNothingReplaced = "nothing replaced";
class ReplaceMatchesCommand final : public Command {
 public:
  ReplaceMatchesCommand(ReplacePlan plan, FaceProvider faces);
  // done/total 글 단위. 워커 스레드에서 부른다
  void set_progress(std::function<void(int done, int total)> progress) {
    progress_ = std::move(progress);
  }
  // true 가 되면 지금 글까지만 바꾸고 끝낸다 (바꾼 것은 남는다)
  void set_stop_flag(std::shared_ptr<const std::atomic_bool> stop) { stop_ = std::move(stop); }

  [[nodiscard]] std::string_view id() const noexcept override { return "replace_matches"; }
  Result<engine::ChangeSet> execute(engine::EditableDocument& doc) override;
  Result<engine::ChangeSet> undo(engine::EditableDocument& doc) override;
  void discard(engine::EditableDocument& doc) noexcept override;

  // 아래는 실행이 끝난 뒤 메인 스레드에서 읽는다
  [[nodiscard]] int replaced() const noexcept { return replaced_; }
  [[nodiscard]] const std::vector<ReplaceSkipped>& skipped() const noexcept { return skipped_; }
  [[nodiscard]] bool stopped() const noexcept { return stopped_; }

 private:
  Result<engine::ChangeSet> changes() const;
  [[nodiscard]] std::optional<ReplaceSkip> run_item(engine::EditableDocument& doc,
                                                    const ReplaceItem& item,
                                                    std::shared_ptr<Command>& done);

  ReplacePlan plan_;
  FaceProvider faces_;
  std::function<void(int, int)> progress_;
  std::shared_ptr<const std::atomic_bool> stop_;
  // 수술 없이 객체만 바꾸는 상자 편집은 자기 undo 로, 나머지는 상태 토큰 하나로 되돌린다 (상자를
  // 먼저 바꾸고 토큰을 만든다 — 떼어 둔 객체가 토큰 바이트에 남지 않게)
  std::vector<std::shared_ptr<Command>> boxes_;
  std::vector<const ReplaceItem*> surgery_;  // 첫 실행에서 성공한 것 (다시 실행은 이것만)
  std::vector<int> pages_;
  engine::DocumentStateId before_ = 0;
  bool executed_ = false;
  bool stopped_ = false;
  int replaced_ = 0;
  std::vector<ReplaceSkipped> skipped_;
};

}  // namespace onpdf::edit

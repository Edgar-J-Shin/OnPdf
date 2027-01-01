#pragma once

// 문서 위 텍스트 편집기 (#342). 줄·문단·OnPdf 상자를 고칠 때 모달 입력 창 대신 문서 뷰포트 위에
// 뜬다 (FormFieldEditor 와 같은 자리 규칙 — 뷰포트 자식, 스크롤·확대를 따라간다).
//
// 줄바꿈은 Qt 가 아니라 InlineEditModel 이 정한다 (확정 결과와 같은 줄바꿈 — 스파이크 #340: Qt
// 줄바꿈은 원본 글꼴 문단에서 최대 63% 만 같았다). 입력기 조합 글도 끼워서 나눈다.
// 글꼴에 없는 글자는 주황 물결 밑줄 (확정 막힘과 같은 규칙 — 판정은 MainWindow 가 한다).
// 원래 글꼴에 없어 대체 글꼴로 그릴 글자는 주황 점선 밑줄 + 편집기 아래 안내 칩 (#477).
//
// 키: Esc 취소, Ctrl/⌘+Enter·Tab 확정, Enter = 여러 줄이면 줄바꿈·아니면 확정, 포커스 잃음 확정
// (앱 전환·팝업 제외)

#include "onpdf/core/geometry.h"

#include "inline_edit_model.h"
#include <QFrame>
#include <QPointer>
#include <QTextCharFormat>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class QTextEdit;

namespace onpdf::app::design {
class StatusChip;
}

namespace onpdf::app {

class EditLayout;
class MissingHighlighter;

class InlineTextEditor : public QFrame {
  Q_OBJECT
 public:
  // 글자 모양: 구간마다 (UTF-16 길이, 서식). 서식의 글자 크기는 쪽 pt 로 kPointSizeProperty 에
  struct Span {
    int length = 0;
    QTextCharFormat format;
  };
  static constexpr int kPointSizeProperty = QTextFormat::UserProperty + 1;

  InlineTextEditor(int page, onpdf::Rect target, std::shared_ptr<InlineEditModel> model,
                   bool multiline, QWidget* parent);
  ~InlineTextEditor() override;

  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] onpdf::Rect target() const noexcept { return target_; }
  [[nodiscard]] bool multiline() const noexcept { return multiline_; }
  [[nodiscard]] QTextEdit* text_edit() const noexcept { return edit_; }
  [[nodiscard]] InlineEditModel& model() const noexcept { return *model_; }

  // 처음 글과 구간 서식 (spans 의 길이 합이 글 길이와 다르면 첫 서식 하나로)
  void set_content(const QString& text, const std::vector<Span>& spans);
  [[nodiscard]] QString text() const;
  void set_text(const QString& text);  // 시험·붙여넣기용 (서식은 첫 서식)
  void set_cursor_position(int utf16);
  // 쪽 pt → 그 자리의 글자 위치 (커서 놓기)
  [[nodiscard]] int position_at(onpdf::Point page_pt) const;

  // 편집 대상 왼쪽 위의 뷰포트 좌표와 배율. 크기는 내용에 맞춘다
  void place(QPointF top_left, double px_per_pt);
  void focus_editor();
  // 바탕색: 줄 뒤의 실제 색(표 머리의 흰 글처럼 종이와 같은 색 글이 보이도록). 기본은 종이
  void set_paper(const QColor& paper);
  [[nodiscard]] QColor paper() const;
  void relayout();  // 모델 표가 바뀌었다
  void set_missing(const std::u32string& chars);
  [[nodiscard]] const std::u32string& missing() const noexcept { return missing_; }
  // 원래 글꼴에 없어 다른 글꼴로 그릴 글자와 안내 한 줄 (빈 글이면 칩을 숨긴다) — #477
  void set_substituted(const std::u32string& chars, const QString& note);
  [[nodiscard]] const std::u32string& substituted() const noexcept { return substituted_; }
  [[nodiscard]] design::StatusChip* font_note() const noexcept;
  [[nodiscard]] int line_count() const;  // 지금 보이는 줄 수 (조합 글 포함)

  // 확정·취소 요청. 한 번만 (끝난 뒤에는 무시). 확정이 거절되면 reopen 으로 다시 받는다
  void request_commit();
  void cancel();
  void reopen() { finished_ = false; }
  [[nodiscard]] bool finished() const noexcept { return finished_; }

 signals:
  void commit_requested();
  void cancelled();
  void content_changed();  // 글이 바뀌었다 (조합 중 글자 제외)

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;

 private:
  void apply_scale();
  [[nodiscard]] double fit_tracking_px() const;
  void fit_size();

  int page_;
  onpdf::Rect target_;
  std::shared_ptr<InlineEditModel> model_;
  bool multiline_;
  QTextEdit* edit_ = nullptr;
  EditLayout* layout_ = nullptr;
  MissingHighlighter* highlighter_ = nullptr;
  QPointF top_left_;
  double px_per_pt_ = 1.0;
  bool finished_ = false;
  bool scaling_ = false;
  // 한 줄: 처음 글·서식 — 배율마다 원래 줄 폭에 맞춘 자간을 다시 잰다 (#353)
  QString fit_text_;
  std::vector<Span> fit_spans_;
  std::u32string missing_;
  std::u32string substituted_;
  QPointer<design::StatusChip> note_;  // 부모(뷰포트)의 자식 — 편집기 아래
};

}  // namespace onpdf::app

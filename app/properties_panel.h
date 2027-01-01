#pragma once

// 속성 패널 (UX 개선 계획 4단계 → #334 대상별). 편집 탭 오른쪽 자리에 지금 고른 대상의 속성을
// 보인다:
//   텍스트(줄·문단·상자)  글꼴 · 크기/줄 간격 · 색 · 문단 — 칸을 누르면 선택 막대와 같은 동작 메뉴
//   이미지                위치 x·y · 크기 w·h (+ 비율 잠금) · 해상도 · 형식
//   주석                  종류·쪽·작성자·수정 시각·내용 + 색·불투명도·굵기·메모 편집·삭제
//   선택 없음             문서 정보 (파일·쪽·판·제목·작성자·프로그램·보안·서명)
// 아래 두 칸은 모든 대상에 공통: 글꼴 대체 알림 카드(있을 때만), 최근 실행(최근 5개).
// 버튼·칸은 메인 창의 QAction 을 그대로 써서 메뉴·도구 막대와 같은 동작·켜짐 상태를 갖는다.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/document_metadata.h"
#include "onpdf/core/geometry.h"

#include "annotation_threads.h"
#include <QDateTime>
#include <QList>
#include <QString>
#include <QWidget>
#include <optional>
#include <string>

class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;

namespace onpdf::app {

// 텍스트 대상 칸의 글 (MainWindow 가 text_target() 에서 만든다)
struct TextFieldValues {
  QString font;   // "Noto Sans KR (Embedded, subset)"
  QString size;   // "11 pt · 170%"
  QString color;  // "#2B2B29" (섞였으면 "Mixed")
  engine::Color swatch;
  QString paragraph;  // "Left aligned · Reflow on"
};

struct ImageFieldValues {
  onpdf::Rect rect;  // 쪽 포인트
  onpdf::Size page;  // 쪽 크기 (칸 범위)
  int pixel_width = 0;
  int pixel_height = 0;
  std::string filter;
  bool locked = false;    // 읽기 전용
  QString locked_reason;  // 바꿀 수 없는 원본 이미지면 이유 (#57·#463)
};

struct DocumentFieldValues {
  QString file_name;
  int page_count = 0;
  int current_page = 0;   // 0부터
  onpdf::Size page_size;  // 현재 쪽 (pt)
  engine::DocumentMetadata metadata;
  QString security;  // "Password protected · printing not allowed" — 없으면 빈 값
  int signatures = 0;
};

// 글꼴 대체 알림 (#334): 줄·문단을 고칠 때 원래 글꼴에 없어 대체한 글자
struct FontNotice {
  int page = -1;
  std::string box;          // 고친 결과 상자 id — 이 상자를 고르고 있는 동안만 보인다
  QString missing;          // 없던 글자 (비면 "일부 글자")
  QString original_family;  // 원래 글꼴 이름 (비슷한 글꼴 찾기의 검색어)
  QString used_family;      // 대신 쓴 글꼴
};

// 실행 취소 이력 한 줄 (#347). 위치 = 이 줄을 고르면 돌아갈 스택 위치
struct HistoryRow {
  QString text;  // "Edit text line · p.7" (상태 접미사는 패널이 붙인다)
  int page = -1;
  int position = 0;
  bool redo = false;     // 다시 실행할 수 있는 줄 (흐리게)
  bool current = false;  // 지금 상태
  bool saved = false;    // 저장 지점
};

class PropertiesPanel : public QWidget {
  Q_OBJECT
 public:
  explicit PropertiesPanel(QWidget* parent = nullptr);

  // 주석 버튼으로 보일 동작 (색 ▾ · 불투명도 ▾ · 굵기 ▾ · 메모 편집 · 삭제)
  void set_actions(const QList<QAction*>& actions);
  // 텍스트 칸 단추가 여는 동작 (글꼴 ▾ · 크기 ▾ · 색 ▾ · 정렬 ▾). 동작의 메뉴를 연다
  void set_field_actions(QAction* font, QAction* size, QAction* color, QAction* align);

  void show_text(const TextFieldValues& values);
  void show_image(const ImageFieldValues& values);
  // thread 가 있으면 검토 상태 콤보·답글 수를 채운다 (#389; nullptr = 스레드를 아직 모름)
  void show_annotation(int page, const engine::AnnotationInfo& info,
                       const AnnotationThread* thread = nullptr);
  // 검토 상태 콤보를 켜고 끈다 (권한·서명·qpdf·바쁨). 이유는 툴팁
  void set_review_state_enabled(bool enabled, const QString& reason);
  [[nodiscard]] QComboBox* review_state_combo() const noexcept { return review_state_; }
  void set_document(const std::optional<DocumentFieldValues>& values);  // nullopt = 문서 없음
  void show_document();
  void clear() { show_document(); }

  void set_font_notice(const std::optional<FontNotice>& notice);
  // 이력 줄 (최신 위, 맨 아래 시작 줄). 비면 "아직 없음". can_jump 가 거짓이면 [이 시점으로] 를
  // 끄고 blocked_reason 을 툴팁으로
  void set_history(const QList<HistoryRow>& rows, bool can_jump, const QString& blocked_reason);
  void focus_history();  // 지금 줄을 고르고 목록에 포커스
  // [이 시점으로]·두 번 클릭을 켜고 끈다 (바쁨·저장·인쇄). 이유는 단추 툴팁
  void set_jump_allowed(bool allowed, const QString& blocked_reason);

  enum class Page { kText, kImage, kAnnotation, kDocument };
  [[nodiscard]] Page page() const noexcept { return page_; }
  [[nodiscard]] bool showing_annotation() const noexcept { return page_ == Page::kAnnotation; }
  [[nodiscard]] QString title() const;
  [[nodiscard]] bool aspect_locked() const;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 signals:
  void image_rect_edited(const onpdf::Rect& rect);             // 이미지 칸을 확정했다 (쪽 포인트)
  void review_state_edited(onpdf::engine::ReviewState state);  // 검토 상태 콤보를 골랐다 (#389)
  void find_similar_font();                                    // 글꼴 대체 카드 [비슷한 글꼴 찾기]
  void ignore_font_notice();                                   // 글꼴 대체 카드 [무시]
  void recent_activated(int page);                             // 이력 줄을 눌렀다
  void history_jump_requested(int position);                   // 두 번 클릭·Enter·[이 시점으로]

 private:
  void set_page(Page page);
  void image_value_edited(QDoubleSpinBox* edited);
  QToolButton* make_field(const char* object_name);
  void update_jump_button();
  void request_jump(QListWidgetItem* item);

  Page page_ = Page::kDocument;
  QLabel* title_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  // 텍스트
  QToolButton* font_ = nullptr;
  QToolButton* size_ = nullptr;
  QToolButton* color_ = nullptr;
  QToolButton* paragraph_ = nullptr;
  // 이미지
  QDoubleSpinBox* image_x_ = nullptr;
  QDoubleSpinBox* image_y_ = nullptr;
  QDoubleSpinBox* image_w_ = nullptr;
  QDoubleSpinBox* image_h_ = nullptr;
  QCheckBox* aspect_lock_ = nullptr;
  QLabel* resolution_ = nullptr;
  QLabel* format_ = nullptr;
  QLabel* image_locked_ = nullptr;
  ImageFieldValues image_;
  bool filling_image_ = false;
  // 주석
  QLabel* kind_ = nullptr;
  QLabel* annot_page_ = nullptr;
  QLabel* author_ = nullptr;
  QLabel* modified_ = nullptr;
  QLabel* contents_ = nullptr;
  QLabel* freetext_style_ = nullptr;  // 텍스트 상자 (#390): 크기·테두리·채움·불투명도
  QLabel* line_style_ = nullptr;      // 선 (#391): 굵기·시작 → 끝 모양·실선/점선
  QLabel* stamp_style_ = nullptr;     // 도장 (#392): 이름·각도·불투명도
  QFormLayout* annotation_form_ = nullptr;
  QComboBox* review_state_ = nullptr;  // (#389)
  QLabel* replies_ = nullptr;
  engine::ReviewState shown_state_ = engine::ReviewState::kNone;
  bool syncing_state_ = false;
  QVBoxLayout* buttons_ = nullptr;
  QList<QAction*> actions_;
  // 문서
  QWidget* document_ = nullptr;
  QFormLayout* document_form_ = nullptr;
  QLabel* no_document_ = nullptr;
  // 공통
  QWidget* notice_card_ = nullptr;
  QLabel* notice_text_ = nullptr;
  QListWidget* recent_ = nullptr;
  QPushButton* jump_ = nullptr;
  int current_position_ = 0;
  bool can_jump_ = false;
  QString blocked_reason_;
};

// PDF 날짜 "D:20261213093000+09'00'" → "2026-12-13 09:30". 읽을 수 없으면 원래 문자열
[[nodiscard]] QString format_pdf_date(const std::string& pdf_date);
// PDF 날짜를 시각으로 (시간대 반영). 읽을 수 없으면 nullopt
[[nodiscard]] std::optional<QDateTime> parse_pdf_date(const std::string& pdf_date);
// 주석 카드의 상대 시각: "Just now" · "5 min ago" · "3 hours ago" · "Yesterday" · "2026-12-01".
// 읽을 수 없으면 원래 문자열 (빈 값이면 빈 값)
[[nodiscard]] QString relative_time(const std::string& pdf_date, const QDateTime& now);

}  // namespace onpdf::app

#pragma once

#include "onpdf/core/engine/compress.h"
#include "onpdf/core/engine/document_security.h"
#include "onpdf/core/engine/form_appearance.h"
#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/view/search.h"
#include "onpdf/core/view/text_index.h"
#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/font_catalog.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/form_commands.h"
#include "onpdf/edit/image_pages.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/outline_commands.h"
#include "onpdf/edit/page_decoration_command.h"
#include "onpdf/edit/redaction_commands.h"
#include "onpdf/edit/replace_matches.h"
#include "onpdf/edit/text_box_commands.h"

#include "annotation_threads.h"
#include "document_session.h"
#include "document_view.h"
#include "edit_controller.h"
#include "file_access_service.h"
#include "font_catalog_loader.h"
#include "image_batch_import.h"
#include "inline_edit_model.h"
#include "inline_text_editor.h"
#include "new_document_dialog.h"
#include "outline_panel.h"
#include "page_image_job.h"
#include "print_job.h"
#include "properties_panel.h"
#include "recovery_store.h"
#include "settings.h"
#include "structure_job.h"
#include "text_edit_target.h"
#include "top_bar.h"
#include <QColor>
#include <QImage>
#include <QMainWindow>
#include <QMenu>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

class QCloseEvent;
class QLabel;
class QMessageBox;
class QPrinter;
class QToolBar;
class QActionGroup;
class QComboBox;
class QProgressDialog;
class QSpinBox;
class QSplitter;
class QStackedWidget;
class QTimer;
class QVBoxLayout;

namespace onpdf::app {

class CommandPalette;
class CompareDialog;
class DocumentView;
class FontPopup;
class OutlinePanel;
class SearchPanel;
class SidePanel;
class StatusStrip;
class StartPage;
class ThumbnailPanel;
class PageOrganizer;
class PageToolbar;
class AnnotationPanel;
class SelectionToolbar;
class PropertiesPanel;
class RightPanel;
class AnnotationCards;
class AnnotationIndex;
class UndoNotice;
class ToolStrip;
class ViewControlBar;

class MainWindow : public QMainWindow {
  Q_OBJECT
 public:
  MainWindow(engine::PdfiumWorker& worker, UiDispatcher& dispatcher, QWidget* parent = nullptr);
  ~MainWindow() override;

  // password: 알고 있는 열기 암호 (보안을 걸어 병합한 결과 — #195). 비면 필요할 때 묻는다
  void open_file(const QString& path, const QString& password = {});
  // 검색 바를 연다 (편집 > 찾기). 선택이 한 줄·100자 이하면 검색어로
  void open_find();
  // 명령 팔레트 (Ctrl+K / ⌘K): 메뉴·도구 막대 동작을 이름으로 찾아 실행. 띄운 창을 돌려준다
  CommandPalette* open_command_palette();
  // 테스트용 접근자
  [[nodiscard]] DocumentView* document_view() const noexcept { return view_; }
  [[nodiscard]] SearchPanel* search_panel() const noexcept { return search_panel_; }
  [[nodiscard]] QString save_state_text() const;
  [[nodiscard]] QString font_notice_text() const;
  [[nodiscard]] const view::SearchSession* search_session() const noexcept {
    return tab_->search.get();
  }
  [[nodiscard]] SidePanel* sidebar() const noexcept { return sidebar_; }
  [[nodiscard]] StatusStrip* status_strip() const noexcept { return status_strip_; }
  // 읽기 모드 (#326): 좌·우 패널과 도구를 숨긴 문서 전용 상태. 보기 탭으로 가고, 끄면 돌아온다
  void set_reading_mode(bool on);
  [[nodiscard]] bool reading_mode() const noexcept { return reading_mode_; }
  [[nodiscard]] QAction* reading_mode_action() const noexcept { return reading_mode_action_; }
  [[nodiscard]] QAction* one_page_action() const noexcept { return one_page_action_; }
  [[nodiscard]] QAction* zoom_in_action() const noexcept { return zoom_in_action_; }
  [[nodiscard]] QAction* zoom_out_action() const noexcept { return zoom_out_action_; }
  [[nodiscard]] QAction* copy_action() const noexcept { return copy_action_; }  // (#395)
  [[nodiscard]] OutlinePanel* outline_panel() const noexcept { return outline_panel_; }
  [[nodiscard]] ThumbnailPanel* thumbnail_panel() const noexcept { return thumbnail_panel_; }
  [[nodiscard]] AnnotationPanel* annotation_panel() const noexcept { return annotation_panel_; }
  [[nodiscard]] SelectionToolbar* selection_toolbar() const noexcept { return selection_toolbar_; }
  [[nodiscard]] PropertiesPanel* properties_panel() const noexcept;  // 오른쪽 자리의 편집 탭 내용
  [[nodiscard]] AnnotationCards* annotation_cards() const noexcept;  // 오른쪽 자리의 주석 탭 내용
  [[nodiscard]] RightPanel* right_panel() const noexcept { return right_panel_; }
  [[nodiscard]] AnnotationIndex* annotation_index() const noexcept { return annotation_index_; }
  [[nodiscard]] std::optional<FontNotice> font_notice() const { return tab_->font_notice; }
  [[nodiscard]] UndoNotice* undo_notice() const noexcept { return undo_notice_; }
  [[nodiscard]] QAction* properties_action() const noexcept { return properties_action_; }
  // 쪽 정리 화면 (UX 계획 5단계)
  [[nodiscard]] QAction* page_organizer_action() const noexcept { return page_organizer_action_; }
  [[nodiscard]] PageOrganizer* page_organizer() const noexcept { return page_organizer_; }
  [[nodiscard]] ThumbnailPanel* page_grid() const noexcept { return page_grid_; }
  [[nodiscard]] PageToolbar* page_toolbar() const;
  // 페이지 탭 (#336)
  [[nodiscard]] QAction* duplicate_pages_action() const noexcept { return duplicate_pages_action_; }
  [[nodiscard]] QAction* insert_blank_page_action() const noexcept {
    return insert_blank_page_action_;
  }
  [[nodiscard]] QAction* page_thumb_smaller_action() const noexcept {
    return thumb_smaller_action_;
  }
  [[nodiscard]] QAction* page_thumb_larger_action() const noexcept { return thumb_larger_action_; }
  // 고른 쪽마다 사본을 바로 뒤에 (#336). 실행했으면 true
  bool duplicate_pages(std::vector<int> pages);
  // at 자리에 앞 쪽(없으면 뒤 쪽)과 같은 보이는 크기의 빈 쪽 하나 (#336)
  bool insert_blank_page(int at);
  void set_page_organizer(bool on);
  [[nodiscard]] bool page_organizer_visible() const;
  // 문서 보기의 오른쪽 클릭 메뉴를 채운다: 지금 선택에 맞는 7개 이하 + "더 보기" (UX 계획 4단계,
  // 배치 표는 context_menus.h — #328). clicked = 누른 (쪽, 쪽 포인트), 없으면(메뉴 키·쪽 밖) 지점이
  // 필요한 항목을 뺀다
  void populate_view_menu(QMenu* menu,
                          std::optional<std::pair<int, onpdf::Point>> clicked = std::nullopt);
  // 썸네일·쪽 정리 격자의 오른쪽 클릭 메뉴 (고른 쪽들에 적용)
  void populate_thumbnail_menu(QMenu* menu, const std::vector<int>& pages);
  [[nodiscard]] QAction* cut_action() const noexcept { return cut_action_; }
  [[nodiscard]] QAction* sidebar_action() const noexcept { return sidebar_action_; }
  [[nodiscard]] QAction* fit_width_action() const noexcept { return fit_width_action_; }
  [[nodiscard]] QAction* fit_page_action() const noexcept { return fit_page_action_; }
  [[nodiscard]] QAction* full_screen_action() const noexcept { return full_screen_action_; }
  [[nodiscard]] QAction* two_page_action() const noexcept { return two_page_action_; }
  [[nodiscard]] QAction* dark_paper_action() const noexcept { return dark_paper_action_; }
  // 작업 탭 (#323): 상단 바의 보기·주석·편집·페이지. 화면 구성(도구 줄·쪽 정리)을 바꾼다.
  // 페이지 탭은 문서가 있을 때만. 상단 바·보기 메뉴 동작·쪽 정리 동작이 모두 이 함수로 온다
  void set_work_tab(WorkTab tab);
  [[nodiscard]] WorkTab work_tab() const noexcept { return work_tab_; }
  [[nodiscard]] QAction* work_tab_action(WorkTab tab) const noexcept {
    return work_tab_actions_[static_cast<int>(tab)];
  }
  [[nodiscard]] TopBar* top_bar() const noexcept { return top_bar_; }
  // 메뉴 막대를 숨기는 형태 (Windows): 메뉴는 상단 바 "⋯"·Alt 로 연다. 테스트는 어느
  // 플랫폼에서든 켜 본다 (macOS 앱은 전역 메뉴 막대를 그대로 쓴다)
  void set_compact_menu_for_testing(bool on) { set_compact_menu(on); }
  [[nodiscard]] bool compact_menu() const noexcept { return compact_menu_; }
  // "⋯"·Alt 가 띄우는 메뉴 (최상위 메뉴들을 하위 메뉴로). 떠 있는 동안만 유효
  [[nodiscard]] QMenu* more_menu() const noexcept { return more_menu_; }
  [[nodiscard]] ViewControlBar* view_control_bar() const noexcept { return view_bar_; }
  [[nodiscard]] StartPage* start_page() const noexcept { return start_page_; }
  [[nodiscard]] QAction* print_action() const noexcept { return print_action_; }
  [[nodiscard]] PrintJob* print_job() const noexcept { return tab_->print_job.get(); }
  [[nodiscard]] engine::TaskHandle outline_task() const { return tab_->outline_task; }  // 테스트용
  [[nodiscard]] EditController* edit_controller() const noexcept { return edit_; }
  [[nodiscard]] QAction* save_action() const noexcept { return save_action_; }
  [[nodiscard]] QAction* close_tab_action() const noexcept { return close_tab_action_; }
  [[nodiscard]] QAction* revert_action() const noexcept { return revert_action_; }
  // 원본으로 되돌리기 (#315): 처음 덮어써 저장하기 전 백업을 파일 자리에 되돌리고 다시 연다.
  // 묻지 않는다 (메뉴 동작이 먼저 확인한다). 백업이 없거나 저장 중이면 false
  bool revert_to_original();
  // 전후 비교 (#317): 원본(백업, 없으면 디스크 파일)과 지금 문서를 나란히 보여 주는 창을 연다.
  // 지금 문서는 임시 파일로 저장해 연다. 이미 열려 있으면 새로 고친다
  CompareDialog* compare_with_original();
  // 비교 원본의 쪽 번호로 지금 쪽 id 를 옮긴다 (#344). 대응할 수 없으면 nullopt
  [[nodiscard]] std::optional<std::vector<int>> compare_origin(
      const std::vector<std::uint64_t>& current_ids, bool before_is_backup) const {
    return compare_origin(*tab_, current_ids, before_is_backup);
  }
  [[nodiscard]] QAction* compare_action() const noexcept { return compare_action_; }
  [[nodiscard]] QAction* undo_action() const noexcept { return undo_action_; }
  [[nodiscard]] QAction* redo_action() const noexcept { return redo_action_; }
  [[nodiscard]] QAction* rotate_cw_action() const noexcept { return rotate_cw_action_; }
  [[nodiscard]] QAction* delete_pages_action() const noexcept { return delete_pages_action_; }
  [[nodiscard]] QAction* merge_action() const noexcept { return merge_action_; }
  [[nodiscard]] QAction* split_action() const noexcept { return split_action_; }
  [[nodiscard]] QAction* security_action() const noexcept { return security_action_; }
  [[nodiscard]] QAction* apply_redactions_action() const noexcept {  // (#207)
    return apply_redactions_action_;
  }
  [[nodiscard]] QAction* clear_redaction_marks_action() const noexcept {
    return clear_redaction_marks_action_;
  }
  [[nodiscard]] const DocumentSession& session() const noexcept { return *session_; }
  [[nodiscard]] StructureJob* structure_job() const noexcept { return structure_job_; }
  [[nodiscard]] QAction* export_pages_action() const noexcept { return export_pages_action_; }
  [[nodiscard]] PageImageJob* page_image_job() const noexcept { return tab_->page_image_job.get(); }
  // 쪽(0 기준)마다 paths 의 같은 자리에 이미지로 쓴다 (#385). 끝나면 결과를 알린다
  bool export_page_images(const std::vector<int>& pages, const PageImageOptions& options,
                          const QStringList& paths);
  [[nodiscard]] QAction* tool_action(AnnotationTool tool) const;
  [[nodiscard]] QAction* delete_annotation_action() const noexcept {
    return delete_annotation_action_;
  }
  // 답글·검토 상태 (#389). 테스트·카드·속성 패널·메뉴가 같은 길로 온다
  [[nodiscard]] QAction* reply_annotation_action() const noexcept {
    return reply_annotation_action_;
  }
  [[nodiscard]] QMenu* review_state_menu() const noexcept { return review_state_menu_; }
  bool add_reply(int page, const std::string& parent_id, const QString& text);
  bool set_review_state(int page, const std::string& parent_id, engine::ReviewState state);
  void edit_reply(int page, const std::string& reply_id);
  bool delete_reply(int page, const std::string& reply_id);
  [[nodiscard]] bool reply_allowed() const noexcept { return reply_allowed_; }
  // 텍스트 상자 (#390): 주석 권한 ∧ 번들 글꼴 ∧ idle. 새 상자의 기본 스타일과 채움 ▾ 메뉴
  [[nodiscard]] bool freetext_allowed() const noexcept { return freetext_allowed_; }
  [[nodiscard]] const engine::FreeTextStyle& freetext_style() const noexcept {
    return freetext_style_;
  }
  [[nodiscard]] QMenu* fill_menu() const noexcept { return fill_menu_; }
  // 선·화살표 (#391): 주석 권한 ∧ reply_block 없음(저장이 /Subtype 을 다시 쓴다). 새 화살표의 끝
  // 모양·점선 기본값과 끝 모양 ▸·선 모양 ▸ 메뉴
  [[nodiscard]] bool line_allowed() const noexcept { return line_allowed_; }
  [[nodiscard]] engine::LineEnding arrow_end() const noexcept { return arrow_end_; }
  [[nodiscard]] bool line_dashed() const noexcept { return line_dashed_; }
  [[nodiscard]] QMenu* line_ending_menu() const noexcept { return line_ending_menu_; }
  [[nodiscard]] QMenu* line_dash_menu() const noexcept { return line_dash_menu_; }
  // 도장 (#392): 주석 권한 ∧ idle (텍스트 프리셋은 번들 글꼴도). 도장 ▾ 메뉴(프리셋·이미지·최근·
  // 작성자 표시)와 회전 ▸ 메뉴, 새 도장의 불투명도 기본값. add_stamp_image_file 은 테스트·드롭
  // 진입점 — 파일 대화상자 없이 그 이미지를 도장으로 찍는다 (rect.w·h 0 이면 기본 크기)
  [[nodiscard]] bool stamp_allowed() const noexcept { return stamp_allowed_; }
  [[nodiscard]] QMenu* stamp_menu() const noexcept { return stamp_menu_; }
  [[nodiscard]] QMenu* stamp_rotate_menu() const noexcept { return stamp_rotate_menu_; }
  [[nodiscard]] std::uint8_t stamp_alpha() const noexcept { return stamp_alpha_; }
  [[nodiscard]] const std::string& stamp_preset_key() const noexcept {
    return pending_stamp_.preset_key;
  }
  bool add_stamp_image_file(const QString& path, int page, onpdf::Rect rect);
  [[nodiscard]] ToolStrip* tool_strip() const noexcept { return tool_strip_; }
  [[nodiscard]] engine::Color annotation_color() const noexcept { return annotation_color_; }
  [[nodiscard]] double shape_border_width() const noexcept {
    return shape_border_width_;
  }  // 새 도형·펜 두께
  [[nodiscard]] std::uint8_t shape_alpha() const noexcept {
    return shape_alpha_;
  }  // 새 도형·펜 불투명도
  [[nodiscard]] QAction* move_up_action() const noexcept { return move_up_action_; }
  [[nodiscard]] QAction* move_down_action() const noexcept { return move_down_action_; }
  [[nodiscard]] QAction* insert_pages_action() const noexcept { return insert_pages_action_; }
  [[nodiscard]] bool saving() const noexcept { return tab_->saving; }
  // 현재 쪽(썸네일에 선택이 있으면 선택 쪽들) 회전 (시계 방향 quarter_turns). 쪽 메뉴와 같은 경로
  void rotate_current_page(int quarter_turns);
  // ---- 쪽 구조 편집 (쪽 메뉴·썸네일과 같은 경로, 테스트용으로도 쓴다). 시작하면 true ----
  bool rotate_pages(std::vector<int> pages, int quarter_turns);
  bool delete_pages(std::vector<int> pages);
  // pages 를 썸네일 행 drop_row(0..쪽 수) 자리로. 자리가 그대로면 아무것도 하지 않고 false
  bool move_pages(std::vector<int> pages, int drop_row);
  // path 의 PDF 전체를 at 자리에 삽입. 암호가 필요하면 묻고 다시 시도한다(입력한 암호는 SASLprep
  // 결과 → 원문 순, #204)
  bool insert_pages_from(const QString& path, int at, const QString& password = {});
  // 이미지 파일마다 새 쪽 하나를 at 자리에 (#349). 디코딩은 전용 스레드에서 하고 끝나면 Command
  // 하나로 넣는다 (전부 아니면 없음). 시작했으면 true
  bool insert_image_pages(const QStringList& paths, int at);
  [[nodiscard]] bool image_import_active() const noexcept { return tab_->image_import->active(); }
  // ---- 새 PDF (#351) ----
  // 파일 > 새 PDF… / 시작 화면 [새 PDF]·이미지 드롭: 수정된 문서면 먼저 묻고 대화상자를 연다.
  // images 가 있으면 이미지 종류로 그 목록을 채운다
  void on_new_document(const QStringList& images = {});
  // 대화상자 뒤 (테스트 진입점): 이미지면 디코딩 → PDFium 워커에서 path 에 안전 쓰기 → 연다.
  // 열린 문서와 같은 파일이거나 이미 만드는 중이면 false
  bool create_new_document(const NewDocumentRequest& request, const QString& path);
  [[nodiscard]] bool new_document_active() const noexcept { return pending_new_.has_value(); }
  // 쪽 메뉴·단축키의 대상: 썸네일 목록에 포커스와 선택이 있으면 선택, 아니면 현재 쪽
  [[nodiscard]] std::vector<int> target_pages() const;
  // ---- 주석 (툴바·메뉴·뷰 신호와 같은 경로, 테스트용으로도 쓴다). 시작하면 true ----
  void set_annotation_color(
      engine::Color color);  // 새 주석 색. 주석이 선택돼 있으면 그 주석의 색을 바꾼다
  // 선택한 도형·펜의 두께 / 선택한 주석의 불투명도를 Command 로 바꾼다. 선택이 없으면 새 도형·펜의
  // 기본값만 바꾼다
  void set_annotation_border_width(double width);
  void set_annotation_opacity(std::uint8_t alpha);
  bool add_markup_from_selection(engine::AnnotationKind kind);
  bool delete_selected_annotation();
  bool delete_annotation(int page, const std::string& id);  // 실행 취소 안내까지 (지우개와 공용)
  // 서식 스포이트 (#319): 고른 주석의 색·불투명도·두께를 복사해 두었다가 다른 주석에 한 단계로
  // 입힌다
  bool copy_annotation_style();
  // ---- 고른 텍스트·이미지 (#331, main_window_objects.cpp) ----
  bool copy_style();   // 주석이면 주석 서식, 텍스트면 텍스트 스타일
  bool paste_style();  // 글꼴·크기·색·정렬을 실행 취소 한 단계로
  [[nodiscard]] bool has_copied_text_style() const noexcept {
    return copied_text_style_.has_value();
  }
  bool change_selected_font(const QString& family);  // 빈 문자열 = 번들 글꼴
  bool align_selected_text(engine::ParagraphAlign align);
  bool rotate_selected_image();
  bool reorder_selected_image(engine::ObjectOrder order);
  bool replace_selected_image(QString path = {});        // 비면 파일을 묻는다
  void export_selected_image(const QString& path = {});  // 비면 저장 위치를 묻는다
  [[nodiscard]] FontPopup* font_popup() const noexcept { return font_popup_; }
  bool paste_annotation_style();
  [[nodiscard]] bool has_copied_style() const noexcept { return copied_style_.has_value(); }
  [[nodiscard]] QAction* copy_style_action() const noexcept { return copy_style_action_; }
  [[nodiscard]] QAction* paste_style_action() const noexcept { return paste_style_action_; }
  // 메모 생성: contents 가 주어지면 대화상자 없이 만든다 (테스트용)
  bool add_note(int page, onpdf::Point pt, const QString& contents);
  // ---- 텍스트 추가 (#45). 번들 폰트가 없으면 도구 비활성 ----
  // 텍스트 상자 생성: 대화상자 없이 (테스트용·on_text_requested 가 부른다). 시작하면 true
  // width 는 줄을 바꿀 상자 폭 (pt), 0 이면 줄바꿈 없음
  bool add_text(int page, onpdf::Point pt, const QString& utf8, double width = 0.0);
  bool set_text_font(const QString& path);  // 번들 폰트 교체 (테스트: 저장소 서브셋 폰트)
  bool delete_selected_text_box();  // 선택한 쪽 객체(텍스트 상자·이미지) 삭제 (Delete 키·툴바와
                                    // 같은 경로). 시작하면 true
  // ---- 이미지 (#49) ----
  // 파일을 읽어 page 의 origin 에 놓는다 (center 면 가운데로). 대화상자 없이 (테스트·드롭·도구가
  // 부른다). 시작하면 true
  bool add_image_file(const QString& path, int page, onpdf::Point origin, bool center);
  bool add_image(const QImage& image, int page, onpdf::Point origin, bool center);
  // 클립보드의 이미지(또는 이미지 파일 URL), 없으면 글을 놓는다 (#328): at 이 있으면 그 자리,
  // 없으면 현재 쪽 가운데. 시작하면 true
  bool paste_clipboard(std::optional<std::pair<int, onpdf::Point>> at = std::nullopt);
  // 고른 OnPdf 텍스트 상자를 지우고 그 글을 클립보드로. 지우기가 거절되면 클립보드 불변
  bool cut_selected_text_box();
  // 그 자리의 글을 고치는 입력 창 (#328): 고른 OnPdf 상자 → 문단 → 줄. 선택 도구에서도 된다
  void edit_text_at(int page, onpdf::Point pt);
  // 폼 채우기 (#51). 선택지(콤보·목록)는 메뉴가 이 함수를 부른다 (테스트도)
  bool choose_form_option(int page, const engine::FieldRef& ref, std::vector<int> indices);
  // 열린 오버레이 편집기(폼 칸·문서 위 텍스트 편집기)를 확정하고 그 편집이 끝날 때까지 기다린다
  // (저장·닫기·인쇄 전). 텍스트 편집기가 글꼴에 없는 글자로 막혀 열린 채면 false — 호출자는 멈춘다
  bool settle_form_edits();
  // ---- 문서 위 텍스트 편집기 (#342) ----
  enum class InlineSettle {
    kNone,       // 편집기 없음, 또는 바꾼 것 없이 닫았다
    kCommitted,  // 확정 명령을 시작했다 (끝나기 전)
    kBlocked,    // 글꼴에 없는 글자·바쁨으로 열린 채
  };
  InlineSettle settle_inline_edit();
  [[nodiscard]] InlineTextEditor* inline_editor() const;
  [[nodiscard]] QAction* paste_action() const noexcept { return paste_action_; }
  [[nodiscard]] bool has_text_font() const noexcept { return text_font_ != nullptr; }
  // 시스템 글꼴 카탈로그 (#73). 로더가 끝나면 자동으로 들어오고, 테스트는 가짜 카탈로그를 주입한다
  void set_font_catalog(std::shared_ptr<const edit::FontCatalog> catalog);
  [[nodiscard]] bool has_font_catalog() const noexcept { return font_catalog_ != nullptr; }
  // 카탈로그가 없고 스캔도 안 했으면 스캔을 시작한다 (텍스트 도구 첫 사용·첫 대체 요청 때 — 시작
  // 때마다 글꼴 폴더를 훑지 않는다. Windows CI 에서 창마다 스캔하면 앱 테스트가 47s → 120s 초과).
  // 테스트는 카탈로그를 주입하므로 스캔하지 않는다
  void ensure_font_catalog();
  [[nodiscard]] double text_size() const noexcept { return text_size_; }
  void set_text_size(double size);
  [[nodiscard]] QComboBox* text_size_combo() const noexcept { return text_size_combo_; }
  // ---- 병합·분할 (대화상자 없이 같은 경로를 타는 진입점, 테스트용으로도 쓴다). 시작하면 true ----
  // security (#195): 결과 보안. kCopy 는 copy_from 을 비워 두면 첫 입력(병합)·현재 문서(분할)
  bool merge_files(std::vector<engine::StructureInput> inputs, const QString& output,
                   engine::OutputSecurity security = {});
  bool split_document(
      int every, const QString& directory,
      engine::OutputSecurity security = {});  // 현재 문서(디스크 파일)를 every 쪽마다
  // 복구 저장 (#281): 현재 문서(디스크 파일)를 qpdf 복구 재작성으로 깨끗한 사본에. 원본·현재 문서
  // 불변. kCopy 는 copy_from 을 비워 두면 현재 문서
  bool repair_document(const QString& output, engine::OutputSecurity security = {});
  // 용량 줄인 사본 (#473): 현재 문서(디스크 파일)를 level 로 다시 써 output 에. 원본·현재 문서
  // 불변. 줄지 않으면 파일을 쓰지 않는다(compress_nothing). kCopy 는 copy_from 을 비워 두면 현재 문서
  bool compress_document(const QString& output, engine::CompressLevel level,
                         engine::OutputSecurity security = {});
  [[nodiscard]] QAction* compress_action() const noexcept { return compress_action_; }
  // 테스트: 작업 스레드의 취소 확인을 바꾼다 (비우면 진행 창의 취소)
  void set_compress_cancel_for_testing(std::function<bool()> cancel) {
    compress_cancel_for_testing_ = std::move(cancel);
  }
  // 쪽 추출 (#313): 현재 문서(디스크 파일)의 pages(0 기준)를 차례로 output 하나로. 원본 불변.
  // 결과 보안은 원본 그대로 (평문이면 평문)
  bool extract_pages(const std::vector<int>& pages, const QString& output);
  [[nodiscard]] QAction* extract_pages_action() const noexcept { return extract_pages_action_; }
  void session_open_for_test(const QString& path, const QString& password) {
    session_->open(path, password);
  }  // 암호 대화상자 우회
  // 이 경로로 저장한다 (대화상자 없이 — 다른 이름으로 저장의 뒷부분, 테스트용). 시작하면 true
  bool save_to(const QString& path);
  // 대화상자 없이 이 프린터 설정으로 인쇄를 시작한다 (파일 > 인쇄 의 뒷부분, 테스트용). 시작하면
  // true
  bool print_with(QPrinter& printer);  // 프린터 설정으로 요청을 만들어 인쇄 (테스트용 진입점)
  bool print_with(QPrinter& printer, PrintJob::Request request);
  // 첫 쪽이 그려지면 창을 PNG 로 저장하고 앱을 종료한다 (QA·CI 스크린샷용, --screenshot 옵션).
  void screenshot_after_render(const QString& png_path);
  // 워커 멈춤 감시 (#121): 렌더 작업이 threshold 를 넘으면 "응답 없음" 경고. 테스트는 짧게 주입하고
  // 강제 종료(std::_Exit)를 훅으로 가로챈다
  void set_stall_threshold(std::chrono::milliseconds threshold) { stall_threshold_ = threshold; }
  void set_force_exit_hook(std::function<void(int code)> hook) { force_exit_ = std::move(hook); }
  [[nodiscard]] bool worker_stalled() const;
  [[nodiscard]] std::chrono::milliseconds stall_threshold() const noexcept {
    return stall_threshold_;
  }
  // 사용자 설정 (#129). 창이 소유하고 툴바 기본값·창 상태·최근 파일을 여기에 쓴다
  [[nodiscard]] Settings& settings() noexcept { return *settings_; }
  void open_preferences();  // 설정 대화상자 (모달)
  // 충돌 보고 (#131): 지난 실행의 세션 표식이 남아 있으면 안내 창(crash_notice). main 이 show()
  // 전에 부른다. 돌려주는 값 = cli_file 을 열어도 되는가(안내에서 "열지 않기" 를 고른 같은 파일이면
  // false)
  // 저장하지 않은 편집이 남아 있으면 그것을 먼저 묻는다 (recovery_question·둘 이상이면
  // recovery_list, #379·#484) — 되살리면 충돌 안내는 띄우지 않고, cli_file 이 되살린 것이면 false.
  // 표식이 둘 이상이면 같은 crash_notice 상자에 목록 (#484)
  bool maybe_show_crash_notice(const QString& cli_file);
  void open_files(const QStringList& paths);  // 차례로 연다 (여는 대기열, #484)
  void set_recovery_delay(std::chrono::milliseconds delay) { recovery_delay_ = delay; }  // 테스트
  void open_report_folder();
  // 렌더 자식 프로세스 (#137). 다음 문서를 열 때 설정에 따라 만들거나 뗀다. 테스트·점검용 훅
  void set_render_child_exe(std::filesystem::path exe) { render_child_exe_ = std::move(exe); }
  void set_render_child_system_fonts(bool on) { render_child_system_fonts_ = on; }
  // 설정 하한(5초)보다 짧은 렌더 예산 — 멈춤 테스트가 10초 넘게 기다리지 않게 (#396). 다음 문서부터
  void set_render_timeout_for_testing(std::chrono::milliseconds timeout) {
    render_timeout_override_ = timeout;
  }
  // 테스트 진입점이 한 번 끈다 (워커도 내장 글꼴만 쓰므로 자식도 같게)
  static void set_default_render_child_system_fonts(bool on);
  // --self-test: 설정과 무관하게 자식 경로를 켜고 첫 쪽이 자식에서 왔는지 확인한다 (코드 4)
  void require_render_process_for_screenshot() {
    screenshot_requires_render_process_ = true;
    render_process_forced_ = true;
  }
  [[nodiscard]] std::shared_ptr<engine::RenderProcess> render_process() const {
    return session_->render_process();
  }
  // 안 보는 탭의 자원 (#485): 렌더 자식을 살려 두는 탭 수(기본 4)·한 창의 문서 탭 상한(기본 20)
  static constexpr int kLiveRenderProcesses = 4;
  static constexpr int kMaxDocumentTabs = 20;
  void set_render_process_limit_for_testing(int limit) { render_process_limit_ = limit; }
  void set_tab_limit_for_testing(int limit) { tab_limit_ = limit; }
  [[nodiscard]] int live_render_processes() const;  // 렌더 자식을 쥔 탭 수
  // 닫은 탭 다시 열기 (#486): 이번 실행에서 최근 닫은 것 kMaxClosedTabs 개
  static constexpr int kMaxClosedTabs = 10;
  [[nodiscard]] QAction* reopen_closed_tab_action() const noexcept {
    return reopen_closed_tab_action_;
  }
  [[nodiscard]] int closed_tab_count() const noexcept {
    return static_cast<int>(closed_tabs_.size());
  }
  [[nodiscard]] QMenu* recent_menu() const noexcept { return recent_menu_; }

 protected:
  void closeEvent(QCloseEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  void changeEvent(QEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  struct Tab;  // 문서마다의 상태 (#481) — 정의는 클래스 끝 (쓰는 중첩 타입들 뒤)
  using TabId = std::uint64_t;  // 창 안에서 유일, 1부터 (0 = 없음) — 늦은 결과가 그 탭을 찾는다
  void build_menus();
  void show_page_organizer(bool on);
  void step_page_thumb(int delta);  // 페이지 탭 썸네일 크기 (#336)  // 쪽 정리 격자 ↔ 문서 보기
                                    // (set_work_tab 이 부른다)
  void set_compact_menu(bool on);
  void attach_menu_actions(QMenu* menu);  // 숨긴 메뉴 막대의 단축키가 듣도록 동작을 창에 붙인다
  void show_more_menu(const QPoint& global_pos);
  void set_full_screen(bool on);  // F11 / ⌃⌘F (QKeySequence::FullScreen)
  void update_view_controls();    // 배율 표시·맞춤 체크·활성 상태
  void on_open_action();
  void on_opened(const QString& path, int page_count);
  void on_password_required(Tab& tab, const QString& path);  // 그 탭의 열기 (#483)
  void on_open_failed(Tab& tab, const QString& path, const QString& message);
  void on_first_view_rendered();
  void on_copy();
  void on_select_all();
  void on_link_activated(const onpdf::view::Link& link);
  void on_link_hovered(const QString& target);
  void reset_search();
  void on_search_query(const QString& query, onpdf::view::SearchOptions options);
  void on_find_next();
  void on_find_previous();
  // ---- 찾아 바꾸기 (#467, main_window_replace.cpp) ----
  void open_replace();
  void on_replace_requested();      // 지금 결과 하나
  void on_replace_all_requested();  // 미리보기를 거쳐 모두
  [[nodiscard]] bool replace_ready();
  void plan_replace(edit::ReplaceRequest request);
  void run_replace(edit::ReplacePlan plan, edit::FaceProvider faces,
                   const edit::ReplaceRequest& request);
  void stop_replace();
  bool announce_replace(bool failed);  // 알렸으면 true
  void select_after_replace();
  void update_replace_state();
  [[nodiscard]] edit::FaceProvider replace_faces() const;
  // 원래 글꼴이 못 그릴 때의 글꼴 고르기 (#73). 상태가 없어 워커에서도 쓴다 — load 가 글꼴을 읽는다
  [[nodiscard]] static std::shared_ptr<const edit::FontFace> choose_fallback_font(
      const edit::FontCatalog* catalog, const std::shared_ptr<const edit::FontFace>& bundled,
      bool allow_cff, const std::string& base_font_name, const std::string& utf8, FontStyle style,
      const std::function<std::shared_ptr<const edit::FontFace>(const edit::FontEntry&)>& load,
      bool* matched);
  void on_search_closed();
  void update_search_status();
  void refresh_search_results();  // 결과 목록을 세션에서 다시 읽는다 (스로틀 타이머·즉시)
  void build_tool_strip();
  void place_tool_strip();  // 탭별 도구 줄: 보일지·단계·자리 (#330)
  void place_view_bar();    // 보기 플로팅 바: 보일지·단계·자리 (#326)
  // 탭별 왼쪽 패널 기억 (#326)
  struct PanelState {
    bool visible = true;
    int panel = 0;
  };
  void load_panel_states();
  void store_panel_state();             // 지금 패널 상태를 현재 문서 탭의 기억으로 (+ 설정)
  void apply_panel_state(WorkTab tab);  // 그 탭의 기억대로 패널을 놓는다
  void show_sidebar(bool visible);      // 동작 체크 + 표시만 (기억하지 않는다)
  void update_page_selection_status();  // 페이지 탭 상태 바 "N쪽 · M쪽 선택됨"
  void on_current_page_changed(int page);
  void load_outline(bool switch_tab);  // switch_tab: 목차가 있으면 목차 탭으로 (문서를 열 때만)
  // ---- 쪽 꾸밈 (#260) ----
  void open_page_decorations();
  void show_page_decorations_dialog(const onpdf::Result<engine::PageDecorationsInfo>& info);
  [[nodiscard]] QString decoration_font_family();
  QAction* page_decorations_action_ = nullptr;
  QString decoration_font_family_;  // 미리보기용으로 등록한 번들 글꼴 (한 번)
  void warn_if_numbers_stale();
  // ---- 목차 편집 (#256) ----
  void update_outline_editing();
  [[nodiscard]] QString outline_block_text(const std::string& block) const;
  [[nodiscard]] QString reply_block_text(const std::string& block) const;  // (#389)
  // 고른 주석의 스레드 (AnnotationIndex 가 그 쪽을 읽었을 때만)
  [[nodiscard]] std::optional<AnnotationThread> selected_thread() const;
  void on_reply_action();
  void sync_review_state_menu();
  void add_bookmark(const QString& parent_id, int index);
  void remove_bookmarks(const QStringList& ids);
  void rename_bookmark(const QString& id, const QString& title);
  void move_bookmarks(const QStringList& ids, const QString& parent_id, int index);
  void retarget_bookmark(const QString& id);
  [[nodiscard]] std::optional<engine::OutlineTarget> bookmark_target() const;
  QAction* add_bookmark_action_ = nullptr;
  // 바쁠 때 확정한 이름 (#264): 버리지 않고 편집이 끝나면 차례로 (폼 칸 대기열과 같다)
  void flush_bookmark_renames();
  // ---- 편집·저장 ----
  void update_edit_actions();
  void update_title();
  void update_tool_state(AnnotationTool tool);
  void schedule_selection_toolbar();
  void update_selection_toolbar();
  void update_properties_panel();
  // 오른쪽 자리 (#334): 지금 탭의 기억대로 보이기·숨기기 (읽기 모드·문서 없음이면 숨김)
  void apply_right_panel();
  void update_history();  // 실행 취소 이력 목록 (#347)
  void update_history_gate();
  void jump_history(int position);
  void show_undo_history();  // 편집 탭 + 오른쪽 자리 + 이력 목록 포커스
  void update_document_info();
  void on_image_rect_edited(const onpdf::Rect& rect);
  void find_similar_font();
  void show_font_notice(const std::optional<FontNotice>& notice);  // 카드 + 상태 바 칩
  void show_undo_notice(const QString& text, std::shared_ptr<const edit::Command> command);
  // 상단 바의 문서 탭 목록 (#483): 문서가 있는 탭마다 이름·경로·수정 점. update_title 이 부른다
  void update_tab_bar();
  void update_save_state();  // 상단 바 칩 "저장됨 / 저장 안 된 변경 n개" (update_title 이 부른다)
  void on_document_changed(const onpdf::engine::ChangeSet& change);
  void on_save();
  void on_save_as();
  void on_revert_action();
  // 저장을 시작한다. 성공하면 then 을 부른다 (실패하면 안내만)
  bool start_save(const QString& path, std::function<void()> then);
  // 수정된 문서면 [저장][저장 안 함][취소] 를 묻는다. 계속해도 되면 then 을 (저장 성공 뒤에) 부른다
  void maybe_save(std::function<void()> then);
  // 열기 요청 (#483): 경로·암호·샌드박스 접근 권한(#360 — FileAccessService 의 권한)·복구 파일
  using ReadingPosition = std::optional<std::pair<int, onpdf::Point>>;  // 쪽 + 쪽 포인트
  struct OpenRequest {
    QString path;
    QString password;
    std::shared_ptr<void> access;
    std::optional<recovery::Entry> recovery;
    bool new_tab = false;      // 설정과 무관하게 새 탭 (#486 — 여러 파일·닫은 탭 다시 열기)
    ReadingPosition position{};  // 열면 이 자리로 (닫은 탭 다시 열기)
  };
  // 같은 파일이면 그 탭으로, 지금 탭이 비었으면 그 탭에서, 아니면 숨은 새 탭에서 연다 (묻지 않는다).
  // 대기열이 돌고 있으면 그 뒤에 붙인다 (#484)
  void open_request(OpenRequest request);
  void start_open(OpenRequest request);
  // 여는 대기열 (#484): 충돌 안내 [모두 다시 열기]·복구 여러 개는 하나씩 연다 — 한꺼번에 열면 마지막
  // 요청이 앞의 것을 버린다. 도는 동안의 다른 열기도 뒤에 붙는다
  void open_many(std::vector<OpenRequest> requests);
  void open_next_queued();
  void schedule_next_open();  // 여는 일이 끝난 곳마다: 대기열이 돌면 다음 턴에 다음 것
  [[nodiscard]] bool any_opening() const;
  // 그 탭에서 연다 (다시 열기·되돌리기도). recovery 가 있으면 그 복구 파일의 내용을 path 의
  // 문서로 연다 (#379)
  void continue_open(Tab& tab, OpenRequest request);
  // 복구 파일 (#379): 편집 뒤 잠시 모았다가 지금 문서를 앱 데이터 폴더에 쓴다. 암호 문서와 리댁션한
  // 문서는 쓰지 않는다. 저장·버리기·정상 종료면 지운다
  // 탭마다 (#483): 안 보는 탭의 편집·저장도 그 탭의 복구 파일을 고친다
  [[nodiscard]] bool recovery_allowed(Tab& tab);
  void schedule_recovery(Tab& tab);
  void write_recovery(Tab& tab);
  void update_recovery(Tab& tab);  // 저장된 상태로 돌아왔거나 쓰면 안 되게 바뀌었으면 지운다
  void discard_recovery(Tab& tab);
  // 지난 실행이 남긴 편집을 되살릴지 묻는다. 되살리려고 여는 원본 경로들 (#484 — 둘 이상이면 목록)
  QStringList offer_recovery();
  [[nodiscard]] QString recovery_note(const recovery::Entry& entry) const;
  void restore_recoveries(const std::vector<recovery::Entry>& entries);
  [[nodiscard]] QString command_label(std::string_view id) const;
  void on_edit_failed(onpdf::ErrorCode code, const QString& message);
  void build_annotation_ui();
  void on_markup_requested(onpdf::engine::AnnotationKind kind, const MarkupItems& items);
  void on_note_requested(int page, onpdf::Point pt);
  void on_text_requested(int page, onpdf::Point pt);
  void on_text_box_selected(bool has, const DocumentView::SelectedTextBox& box);
  void on_image_requested(int page, onpdf::Point pt);
  void on_object_resize_requested(int page, const QString& id, onpdf::Rect before,
                                  onpdf::Rect after);
  void on_text_width_requested(int page, const QString& box, double left_x, double width);
  void on_text_line_nudge_requested(int page, const QString& id, onpdf::Point delta);  // (#465)
  void run_text_line_move(int page, const std::string& id, onpdf::Point delta, bool keyboard);
  void on_object_nudge_requested(int page, const std::vector<std::string>& ids, onpdf::Point delta);
  // 펜·도형·메모 이동 (#217): 끌기는 바로, 화살표는 바쁘면 모았다가
  void on_annotation_move_requested(int page, const QString& id, onpdf::Point delta);
  void on_annotation_nudge_requested(int page, const QString& id, onpdf::Point delta);
  void run_annotation_move(int page, const std::string& id, onpdf::Point delta, bool keyboard);
  // 텍스트 상자 (#390)
  void on_freetext_requested(int page, onpdf::Rect rect, bool typewriter);
  void on_annotation_resize_requested(int page, const QString& id, onpdf::Rect rect);
  // 상자의 AP 를 그릴 글꼴: 우리 상자(onpdf- NM)는 번들 글꼴, 다른 프로그램 상자는 /DA 글꼴 이름의
  // 대체 글꼴(없으면 번들)
  [[nodiscard]] std::shared_ptr<const edit::FontFace> freetext_face_for(
      const engine::AnnotationInfo& info, const QString& text);
  [[nodiscard]] std::shared_ptr<const edit::FontFace> freetext_face_for(
      const std::string& id, const engine::FreeTextStyle& style, const QString& text);
  // 선택한 텍스트 상자의 스타일을 한 항목 바꾼다 (SetFreeTextCommand). 선택이 상자가 아니면 false
  bool set_selected_freetext_style(const std::function<void(engine::FreeTextStyle&)>& change,
                                   const QString& message);
  void set_annotation_fill(std::optional<engine::Color> fill);
  [[nodiscard]] bool freetext_tool_active() const noexcept;
  // 선·화살표 (#391)
  void on_line_requested(int page, onpdf::Point from, onpdf::Point to, bool arrow);
  void on_line_endpoints_requested(int page, const QString& id,
                                   const std::vector<onpdf::Point>& points);
  // 선택한 선의 상태(스타일·색·굵기)를 한 항목 바꾼다 (SetLineCommand). 선택이 선이 아니면 false
  bool set_selected_line_style(const std::function<void(engine::LineState&)>& change,
                               const QString& message);
  void set_line_ending(bool start, engine::LineEnding ending);
  void set_line_dashed(bool dashed);
  void sync_line_menus();  // 체크 표시 = 선택한 선(없으면 새 화살표 기본값)
  [[nodiscard]] bool line_tool_active() const noexcept;
  [[nodiscard]] QString line_block_text(const std::string& block) const;
  void explain_line_block();  // 선을 바꿀 수 없는 이유를 상태 표시줄에
  // 도장 (#392, app/main_window_stamps.cpp)
  void build_stamp_menus(QMenu* annotate_menu);  // 도장 ▾ 와 회전 ▸
  void refresh_stamp_menu();                     // 최근 이미지 항목을 설정에서 다시 채운다
  void choose_stamp_preset(const std::string& key);  // 프리셋을 고르고 도장 도구로
  void choose_stamp_image(const QString& path);      // 이미지를 고르고 도장 도구로 (빈 = 대화상자)
  void on_stamp_requested(int page, onpdf::Rect rect);
  // 스냅숏 (#395): 끌어 고른 영역(쪽 포인트)을 화면 배율 × 2(16M px 상한)로 렌더해 리댁션
  // 표시를 덧그린 뒤 클립보드에 이미지로 넣는다. 복사 권한(비트 5)이 없으면 안내만
  void on_snapshot_requested(int page, onpdf::Rect rect);
  void copy_region_image(int page, onpdf::Rect rect, bool may_retry);
  bool place_stamp(int page, onpdf::Rect rect);  // 지금 고른 프리셋·이미지를 찍는다 (성공이면 true)
  // 선택한 도장을 한 번 바꾼다 (SetStampCommand). 선택이 도장이 아니면 false, 도장이지만 지금은
  // 못 하면 안내 뒤 true
  bool set_selected_stamp(engine::StampUpdate update, const QString& message);
  void rotate_selected_stamp(double delta_deg, bool reset);
  [[nodiscard]] bool stamp_tool_active() const noexcept;
  [[nodiscard]] QString stamp_subtitle() const;  // "<작성자> · <날짜>" (설정에 따라)
  // 선택한 도장을 바꿀 수 없는 이유 (다른 프로그램 도장·소스 없는 이미지·서명 문서). 없으면 빈 글
  [[nodiscard]] QString stamp_change_block(const engine::AnnotationInfo& info) const;
  [[nodiscard]] bool stamp_delete_blocked(const engine::AnnotationInfo& info) const;
  [[nodiscard]] const engine::AnnotationInfo* annotation_info(int page, const std::string& id) const;
  void explain_locked_object();  // 원본 이미지 편집을 막은 이유 (#57)
  [[nodiscard]] QString locked_image_reason() const;
  void on_form_field_clicked(int page, const onpdf::engine::FormWidgetInfo& widget);
  void on_form_text_committed(int page, const onpdf::engine::FormWidgetInfo& widget,
                              const QString& text);
  void show_form_choice_menu(int page, const onpdf::engine::FormWidgetInfo& widget);
  void run_form_command(std::shared_ptr<edit::Command> command);
  void flush_form_commands();
  void flush_pending_nudge();
  bool run_add_image(int page, engine::ImageSpec spec);
  void on_text_move_requested(int page, const std::vector<std::string>& ids, onpdf::Point delta);
  void on_text_delete_requested(int page, const QString& box);
  void on_text_edit_requested(int page, const DocumentView::SelectedTextBox& box);
  // 기존 텍스트 줄 (#65)
  void on_text_line_selected(bool has, int page, const engine::TextLineInfo& info);
  void on_text_line_edit_requested(int page, const engine::TextLineInfo& info);
  void on_text_line_delete_requested(int page, const engine::TextLineInfo& info);
  bool run_line_replace(int page, const std::string& line_id, std::optional<QString> text,
                        std::optional<double> size, std::optional<engine::Color> color,
                        std::shared_ptr<const edit::FontFace> fallback_face,
                        std::vector<std::shared_ptr<const edit::FontFace>> run_faces = {},
                        std::shared_ptr<const edit::FontFace> new_face = nullptr);  // (#331)
  // 서식 구간 보존 (#239): 구간마다 대체 글꼴 후보(구간 글꼴 이름·굵기·기울임으로). missing 은 이
  // 컴퓨터에서 찾지 못해 서식(굵기 등)을 잃을 구간 글꼴 이름 — 다른 구간과 이름이 다를 때만
  struct RunFonts {
    std::vector<std::shared_ptr<const edit::FontFace>> faces;
    QStringList missing;
  };
  [[nodiscard]] RunFonts run_fonts_for(const std::vector<engine::TextRunInfo>& runs,
                                       const QString& text);
  // 찾지 못한 구간 글꼴이 있으면 묻는다 (#239). true = 진행
  bool confirm_run_fonts(const QStringList& missing);
  // 구간 수정을 할 수 있는 줄인가 (구간 ≥ 2, 추출 순서와 구간이 맞다)
  [[nodiscard]] static bool preserves_runs(const engine::TextLineInfo& info) {
    return info.runs.size() > 1 && info.runs_consistent;
  }
  // 고른 텍스트 하나 (줄·문단·OnPdf 상자). 고칠 수 없으면 nullopt
  struct TextTarget {
    int page = -1;
    std::string key;  // 줄·문단·상자 id
    bool existing_line = false;
    bool paragraph = false;
    bool single_line = false;  // 줄을 고친 상자 (재수정도 줄 경로)
    bool mixed = false;        // 글꼴·크기·색이 섞였다
    bool can_align = false;
    engine::ParagraphAlign align = engine::ParagraphAlign::kLeft;
    std::string font_name;
    FontStyle style;
    double size = 0.0;
    engine::Color color;
    QString text;
    std::vector<engine::TextRunInfo> runs;
    // 속성 패널 (#334): 글꼴 임베딩·서브셋, 줄 간격(크기 대비 비율, 0 = 한 줄이라 없음)
    bool embedded = true;
    bool subset = true;
    double line_spacing = 0.0;
  };
  [[nodiscard]] std::optional<TextTarget> text_target() const;
  [[nodiscard]] TextFieldValues text_field_values(const TextTarget& target) const;  // (#334)
  [[nodiscard]] QString font_button_text(const TextTarget& target) const;
  void build_object_menus(QMenu* edit);
  void update_object_actions();
  void refresh_font_popup();
  void show_font_popup();
  [[nodiscard]] bool is_bundled_font(const std::string& base_font_name) const;
  bool fonts_ready(const std::string& base_font_name);  // 아직 찾는 중이면 알리고 false
  [[nodiscard]] QString font_family_of(const std::string& base_font_name) const;
  [[nodiscard]] std::shared_ptr<const edit::FontFace> face_in_family(const QString& family,
                                                                     FontStyle style);
  bool face_covers(const edit::FontFace& face, const QString& text);  // 없는 글자를 알리고 false
  bool format_selected_text(edit::TextRestyle restyle, std::optional<double> size,
                            std::optional<engine::Color> color);
  [[nodiscard]] std::optional<std::pair<int, std::string>> editable_image() const;
  bool run_replace_image(int page, const std::string& id, const QString& path, bool force_pixels);
  void announce_object_edit();
  bool object_edit_failed(onpdf::ErrorCode code, const QString& message);  // 알렸으면 true
  void save_exported_image(const engine::ImageSource& image, QString path);
  void announce_line_edit();  // 줄 수정 Command 가 끝나면 새 상자를 고르고 대체 글꼴 안내
  // 문단 리플로우 (#248)
  void on_text_paragraph_edit_requested(int page, const engine::TextLineInfo& line);
  bool run_paragraph_replace(int page, const std::string& id, std::optional<QString> text,
                             std::optional<double> size, std::optional<engine::Color> color,
                             const std::vector<engine::TextRunInfo>& runs, const QString& probe,
                             bool allow_overlap = false, bool push_below = false,
                             edit::TextRestyle restyle = {});
  [[nodiscard]] static QString push_refusal_text(std::string_view reason);
  struct PendingParagraph {  // 겹침으로 거절된 문단 수정을 확인 뒤 다시 실행 (#248)
    int page = -1;
    std::string id;
    std::optional<QString> text;
    std::optional<double> size;
    std::optional<engine::Color> color;
    std::vector<engine::TextRunInfo> runs;
    QString probe;
    edit::TextRestyle restyle;
  };
  QAction* select_paragraph_action_ = nullptr;
  // 서식 구간을 지킬 수 없는 섞인 줄(#239 구간 판정 실패)은 줄 전체가 첫 부분 서식이 된다 — 수정
  // 전에 묻는다 (#238). true = 진행
  bool confirm_mixed_line(const engine::TextLineInfo& info);
  [[nodiscard]] QString line_reason_text(const engine::TextLineInfo& info) const;
  bool replace_selected_text(
      std::optional<QString> utf8, std::optional<double> size, std::optional<engine::Color> color,
      std::shared_ptr<const edit::FontFace> face = nullptr,  // 없으면 지금 글꼴 (#73)
      edit::TextRestyle restyle = {});
  // replace_selected_text 의 몸통 — 고른 상자가 아니라 주어진 상자 (#342: 편집기 확정 때 선택이
  // 이미 바뀌었을 수 있다)
  bool replace_text_box(const DocumentView::SelectedObject& box, std::optional<QString> utf8,
                        std::optional<double> size, std::optional<engine::Color> color,
                        std::shared_ptr<const edit::FontFace> face = nullptr,
                        edit::TextRestyle restyle = {});
  // ---- 문서 위 텍스트 편집기 (#342, main_window_inline_edit.cpp) ----
  struct TextCommit {
    // kDeclined: 사용자가 확인 창(서식 바뀜·서명 경고·겹침)을 거절했다 — 편집기는 열어 둔다
    enum class Status { kUnchanged, kStarted, kMissing, kBusy, kDeclined };
    Status status = Status::kUnchanged;
    std::u32string missing;  // kMissing: 글꼴에 없는 글자
  };
  struct InlineEditSession {
    TextEditTarget target;
    std::shared_ptr<InlineEditModel> model;
    QPointer<InlineTextEditor> editor;
    int serial = 0;
    std::uint64_t document_generation = 0;
    std::uint64_t edit_generation = 0;
    QTimer* refresh = nullptr;  // 편집기가 소유
    // 구간마다 원래 글꼴이 그 글자를 그리는지 (load_glyph_tables 결과)와 이미 물어본 글자 (#477)
    std::map<int, std::map<char32_t, bool>> coverage;
    std::map<int, std::u32string> asked;
  };
  // 줄·문단·상자 수정의 입구: 회전 쪽은 모달 입력 창, 나머지는 문서 위 편집기
  void begin_text_edit(TextEditTarget target);
  // 확정 한 곳 (편집기·모달 공용): 정규화·대체 글꼴·없는 글자 판정·확인·Command 실행
  TextCommit commit_text_edit(const TextEditTarget& target, const QString& raw);
  // 확정과 같은 규칙의 글꼴에 없는 글자 (입력 중 밑줄)
  [[nodiscard]] std::u32string missing_chars(const TextEditTarget& target, const QString& text);
  // 입력 중: 원래 글꼴에 없어 대체 글꼴로 그릴 글자 밑줄 + 안내 (#477). 모르는 글자는 묻는다
  void update_font_substitution(const QString& text, const std::u32string& missing);
  void edit_text_modal(const TextEditTarget& target);
  void apply_inline_commit();  // 편집기의 확정 요청
  void end_inline_edit();
  void refresh_inline_edit();  // 입력 뒤 100ms: 밑줄·구간 글꼴·새 글자 폭 요청
  void request_glyph_tables(const std::map<int, std::u32string>& chars);
  void request_inline_paragraph();  // 문단으로 고친 상자의 기하 (워커)
  [[nodiscard]] std::vector<InlineTextEditor::Span> editor_spans(const TextEditTarget& target);
  [[nodiscard]] QString editor_font_family(const std::shared_ptr<const edit::FontFace>& face);
  void wait_for_edit(int timeout_ms);
  int inline_edit_serial_ = 0;
  void load_bundled_text_font();
  // 대체 글꼴 (#73): 카탈로그에서 base_font_name 과 같은 이름 → 한글이면 기본 Sans → 번들. 후보마다
  // 글자가 다 있는지 본다. 서명 문서는 CFF 후보를 제외한다(증분 저장은 후처리를 못 한다)
  [[nodiscard]] std::shared_ptr<const edit::FontFace> fallback_font_for(
      const std::string& base_font_name, const QString& text);
  // 스타일을 아는 대체 글꼴 (#239). matched 가 있으면 이름(별칭 포함)으로 찾았는지 알린다
  [[nodiscard]] std::shared_ptr<const edit::FontFace> fallback_font_for(
      const std::string& base_font_name, const QString& text, FontStyle style, bool* matched);
  [[nodiscard]] std::shared_ptr<const edit::FontFace> load_catalog_font(
      const edit::FontEntry& entry);
  void on_ink_requested(int page, const std::vector<onpdf::Point>& points, onpdf::Rect bbox);
  // 지우개 끌기 (#395): 펜 획을 지우개 경로(반지름 radius_pt)로 자른다 — 닿지 않으면 끝,
  // 전부 지워지면 주석 삭제, 아니면 SetInkStrokesCommand
  void on_ink_erase_requested(int page, const QString& id, const std::vector<onpdf::Point>& path,
                              double radius_pt);
  void on_shape_requested(int page, onpdf::engine::AnnotationKind kind, onpdf::Rect rect);
  void update_property_buttons();
  void on_annotation_selected(bool has, const onpdf::engine::AnnotationInfo& info);
  void on_annotation_listed(int page, const QString& id, const onpdf::Rect& rect);
  void on_annotation_edit_requested(int page, const onpdf::engine::AnnotationInfo& info);
  [[nodiscard]] std::string annotation_author() const;
  void update_color_icon();
  void on_insert_pages_action();
  void on_merge_action();
  void on_split_action();
  void prompt_split();
  void on_extract_pages_action(std::vector<int> pages);
  void prompt_extract(const std::vector<int>& pages);
  // 복구 저장 (#281): maybe_save → 서명 경고 → 보안 선택 → 저장 위치 → repair_document
  void on_repair_action();
  void prompt_repair();
  // 용량 줄인 사본 (#473): maybe_save → 서명 경고 → 단계·보안 → 저장 위치 → compress_document
  void on_compress_action();
  void prompt_compress();
  // 복구·용량 사본 완료 상자의 [사본 열기]: 사본을 그 결과 보안의 암호로 연다
  void open_structure_copy(const std::filesystem::path& copy,
                           const engine::OutputSecurity& security);
  // 완료 상자: compress_done([사본 열기] compress_open) 또는 줄지 않음 compress_nothing
  void show_compress_result(const std::shared_ptr<engine::CompressResult>& result,
                            const std::vector<std::filesystem::path>& outputs);
  void on_structure_finished(bool cancelled);
  void show_structure_progress(const QString& title);
  void move_selection(int delta);  // 위로(-1)·아래로(+1) 이동
  bool warn_signature_once();      // 서명 문서의 첫 구조 편집: 계속하면 true
  void on_thumbnail_context_menu(const QPoint& global_pos, const std::vector<int>& pages);
  void on_view_context_menu(const QPoint& global_pos, int page, onpdf::Point pt);
  // 메모를 놓을 자리: 글자 선택이 있으면 선택 끝 줄의 오른쪽 위, 없으면 누른 자리
  [[nodiscard]] std::optional<std::pair<int, onpdf::Point>> note_anchor(
      std::optional<std::pair<int, onpdf::Point>> clicked) const;
  bool paste_text(const QString& clipboard_text, int page,
                  std::optional<std::pair<int, onpdf::Point>> at);
  void on_print();
  // 인쇄 금지 문서의 권한(소유자) 암호 해제 (#23): 안내 → maybe_save → 암호 → 같은 파일을 다시 연다
  void offer_print_unlock();
  // 문서 보안 (#181): 파일 > 문서 보안… 서명 문서는 안내, 소유자 권한이 없으면 권한 암호로 다시 연
  // 뒤 대화상자. 결과는 다음 저장에 적용(output_security_)
  void on_security_action();
  void show_security_dialog();
  // 병합·분할 옵션의 결과 보안 → OutputSecurity (#195). keep 은 source 의 암호화
  static engine::OutputSecurity output_security_for(const class StructureOptionsDialog& options,
                                                    const engine::StructureInput& source);
  // 저장하지 않은 변경: 편집(실행 취소 스택) 또는 보안 설정
  [[nodiscard]] bool document_modified() const;
  [[nodiscard]] bool tab_modified(const Tab& tab) const;  // 편집 ∨ 보안 보류 (#483)
  // 리댁션 (#207): 도구(제한 문서면 권한 암호 해제 뒤) → 표시 → Annotate > Apply Redactions… 가
  // 워커 미리보기(preview_redaction) → 확인 창(RedactionDialog) → ApplyRedactionsCommand. 표시는
  // 세션 상태라 닫기·열기·분할 전에 confirm_discard_redaction_marks 가 묻는다
  void on_redact_tool_triggered();
  void on_apply_redactions();
  void on_redaction_preview(std::uint64_t generation, std::vector<engine::RedactionMark> marks,
                            engine::RedactionOptions options,
                            onpdf::Result<engine::RedactionPreview> preview);
  void on_clear_redaction_marks();
  void on_redaction_marks_changed(int count);
  // 적용하지 않은 표시가 있으면 묻는다 (버리기로 하면 true, 취소면 false). 지우지는 않는다 —
  // 호출자가 뒤따르는 흐름(저장 질문 등)이 끝까지 간 뒤에 지운다
  [[nodiscard]] bool confirm_discard_redaction_marks();

 public:
  // 테스트용: 권한 암호 해제 뒤 인쇄 대화상자를 자동으로 열지 않는다 (macOS offscreen 의 네이티브
  // QPrintDialog 는 닫을 수 없다)
  void set_auto_print_after_unlock(bool on) noexcept { auto_print_after_unlock_ = on; }

 private:
  // 권한 암호로 같은 파일을 다시 여는 목적: 인쇄 해제(#23) / 문서 보안 변경(#181) / 리댁션
  // 도구(#207)
  enum class UnlockKind { kPrint, kSecurity, kRedaction };
  void prompt_print_unlock_password(const QString& note, UnlockKind kind = UnlockKind::kPrint);
  void on_print_finished(Tab& tab, PrintJob::Outcome outcome);
  void cancel_print();
  // 인쇄 중 새 문서를 열려 할 때 확인. "인쇄 취소하고 열기" 면 인쇄를 취소하고 true
  // closing 이면 "인쇄 취소하고 닫기" (탭을 닫을 때, #483)
  bool confirm_cancel_print_for(const QString& path, bool closing = false);
  void
  discard_print_job();  // 진행 중이던 인쇄를 조용히 버리고 진행 창을 닫는다 (새 문서가 열렸을 때)
  // 인쇄하거나 이미지로 내보내는 중: 쪽 번호·크기가 바뀌지 않게 편집을 막는다
  [[nodiscard]] bool document_in_use() const noexcept;
  // 쪽을 이미지로 내보내기 (#385, main_window_page_images.cpp)
  [[nodiscard]] bool exporting_page_images() const noexcept;
  void on_export_page_images();
  bool confirm_page_image_overwrite(const QStringList& paths);
  bool confirm_cancel_page_images_for(const QString& path, bool closing = false);
  void on_page_images_finished(TabId id);
  void show_page_images_report(const PageImageJob::Report& report, int total);
  void close_page_image_progress();
  void discard_page_image_job();
  void update_print_action();
  void on_outline_item(const onpdf::view::Link& target);
  // 쪽 대상으로 이동: location(링크)이면 바로, user_location(목차)이면 워커에서 변환 후, 둘 다
  // 없으면 쪽 맨 위
  void navigate_to(const onpdf::view::Link& target);
  void update_outline_highlight();
  void on_zoom_changed(double zoom);
  void refresh_status();
  void check_worker_stall();  // 1초마다: 렌더 작업이 오래 돌면 경고 (#121)
  void show_stall_warning();  // 창 모달 "응답 없음" 상자 (objectName worker_stalled)
  void on_page_refused(int page, const QString& reason);
  void on_tool_blocked(int page);
  void show_hazard_notice();  // 열 때 위험 쪽 목록 안내 (objectName render_hazards_notice)
  // 열 때 qpdf 건강 상태가 kOk 가 아니면 복구 저장 안내 (#281, objectName repair_notice, 비모달)
  void show_repair_notice();
  // 설정 (#129)
  void apply_settings();  // 편집 기본값·툴바·캐시·멈춤 초 (Settings::changed)
  // 문서를 열 때 시작 배율. set_document 가 zoom_changed 를 내 "마지막 값" 을 덮어쓰므로 값은 그
  // 전에 읽어 넘긴다
  void apply_start_zoom(StartZoom start, ZoomKind last_kind, double last_zoom);
  void restore_window_state();  // 생성자 끝: 창 크기·분할·사이드바
  void save_window_state();     // closeEvent 가 accept 하기 직전
  void rebuild_recent_menu();
  // 시작 화면 최근 문서 (#338): 설정 + 썸네일 캐시로 다시 채운다
  void refresh_start_page();
  // 열기·저장 성공: 쪽 수·암호 여부 기록 + 첫 쪽 썸네일 (암호 문서는 남기지 않는다)
  void record_recent(Tab& tab, const QString& path, bool locked);
  // 최근 문서·고정·충돌 다시 열기 (#360): 북마크로 접근을 얻어 연다. 못 열면 안내
  void open_remembered(const QString& path);
  [[nodiscard]] std::optional<OpenRequest> remembered_request(const QString& path);
  void open_dropped_path(
      const QString& path);  // 다음 이벤트 턴에 연다 (#27)        // 파일 > 최근 파일 (aboutToShow)
  void sync_text_size_combo();       // text_size_ 를 콤보에 비춘다
  void show_text_size(double size);  // 목록에 없으면 입력칸에 정확한 값 (#141)
  [[nodiscard]] static std::optional<double> parse_text_size(QString text);
  static constexpr double kMinTextSize = 1.0;
  static constexpr double kMaxTextSize = 500.0;
  void set_action(const QString& action);  // 세션 표식 last_action + 핸들러 버퍼 (#131)
  void ensure_render_process(Tab& tab);    // 열기 직전: 설정대로 자식 준비/해제 (#137)
  // 설정대로 자식을 쓸 때의 제한 시간 (끄면 nullopt) · 새 자식 (#485 — 열기와 다시 붙이기가 같이)
  [[nodiscard]] std::optional<std::chrono::milliseconds> render_process_timeout() const;
  [[nodiscard]] std::shared_ptr<engine::RenderProcess> make_render_process(
      std::chrono::milliseconds timeout) const;
  // 탭을 켤 때: 문서가 있는데 자식을 떼어 두었으면 다시 붙인다 (설정이 꺼졌으면 워커 렌더)
  void ensure_tab_render_process(Tab& tab);
  // 가장 오래 안 본 탭부터 자식을 떼 render_process_limit_ 개만 남긴다 (인쇄·내보내기 중인 탭 제외)
  void keep_recent_render_processes();
  [[nodiscard]] static bool tab_in_use(const Tab& tab) noexcept;  // 인쇄·쪽 이미지 내보내기 중
  [[nodiscard]] int document_tab_count() const;                    // 문서가 있는 탭 수
  void show_tab_limit_notice(int refused);  // tab_limit_notice — 열지 않은 파일 수
  void release_render_processes(Tab& tab);  // 그 탭의 자식을 떼어 리퍼로 (#485)
  void on_render_process_restarted(Tab& tab, int page, const QString& reason);
  void on_render_process_unavailable(const QString& reason);
  [[nodiscard]] QString start_dir(DirKind kind, const QString& preferred = {}) const;
  void remember_dir(DirKind kind, const QString& file_or_dir);
  void set_document_status(const QString& text);  // 문서 정보 (지속)
  void show_transient(const QString& text);       // 진행·오류 안내 (몇 초 뒤 사라짐)
  void fail_screenshot(const QString& reason);    // --screenshot 모드에서 실패 시 종료

  std::unique_ptr<Settings> settings_;  // 가장 먼저 — 다른 멤버 초기값이 읽는다 (#129)
  // 기억한 파일 다시 열기 (#360 샌드박스 북마크). 열린 문서의 접근 권한은 그 탭(Tab::document_access)
  std::unique_ptr<FileAccessService> file_access_;
  UiDispatcher& dispatcher_;
  engine::PdfiumWorker& worker_;  // 멈춤 감시용 (#121). main.cpp 의 스택 객체 — 창보다 오래 산다
  // 지금 탭(tab_)의 것을 가리키는 별칭 (#481) — activate 만 고친다. 탭은 늘 하나 이상이라 null 이
  // 아니다
  DocumentSession* session_ = nullptr;
  DocumentView* view_ = nullptr;
  EditController* edit_ = nullptr;
  AnnotationIndex* annotation_index_ = nullptr;  // 주석 트리·카드 공용 데이터 (#334)
  QSpinBox* page_spin_ = nullptr;
  QLabel* page_total_label_ = nullptr;
  QLabel* status_label_ = nullptr;
  QLabel* link_label_ = nullptr;
  // 셸 (#323): 상단 바 + 도구 줄 + (사이드바 | 문서 | 속성 패널). 저장 상태는 상단 바 칩
  QWidget* shell_root_ = nullptr;
  QVBoxLayout* shell_column_ = nullptr;
  TopBar* top_bar_ = nullptr;
  WorkTab work_tab_ = WorkTab::kView;
  WorkTab last_document_tab_ = WorkTab::kView;  // 페이지 탭을 나가면 돌아갈 탭
  QAction* work_tab_actions_[kWorkTabCount] = {};
  bool syncing_work_tab_ = false;
  bool compact_menu_ = false;
  bool alt_pending_ = false;  // Alt 만 눌렸다 (다른 키·마우스 없이 떼면 메뉴)
  QPointer<QMenu> more_menu_;
  RightPanel* right_panel_ = nullptr;  // 오른쪽 자리 (#334): 주석 카드 / 대상별 속성
  // 탭별 오른쪽 자리 기억 — WorkTab 값으로 바로 꺼내므로 탭마다 한 칸 (보기·페이지는 늘 거짓)
  bool right_visible_[4] = {false, true, true, false};
  QAction* properties_action_ = nullptr;
  QAction* page_organizer_action_ = nullptr;
  PageOrganizer* page_organizer_ = nullptr;  // 페이지 탭 화면 (#336)
  ThumbnailPanel* page_grid_ = nullptr;
  QAction* duplicate_pages_action_ = nullptr;
  QAction* insert_blank_page_action_ = nullptr;
  QAction* thumb_smaller_action_ = nullptr;
  QAction* thumb_larger_action_ = nullptr;
  QAction* edit_note_action_ = nullptr;
  QAction* reply_annotation_action_ = nullptr;  // "답글…" (#389)
  QMenu* review_state_menu_ = nullptr;          // 검토 상태 ▸ (배타 체크 5개)
  QAction* review_state_actions_[5] = {};
  bool reply_allowed_ = false;  // annotation_edits_allowed_ ∧ reply_block 없음
  struct ReplyReselect {        // 답글·상태를 단 뒤 부모가 NM 을 새로 받으면 다시 고른다
    int page = 0;
    std::function<std::string()> parent_id;  // 실행 뒤의 부모 id (Command 가 안다)
  };
  bool freetext_allowed_ = false;                   // annotation_edits_allowed_ ∧ 번들 글꼴
  engine::FreeTextStyle freetext_style_;            // 새 상자의 기본값 (설정 edit/freetext_*)
  QMenu* fill_menu_ = nullptr;                      // 채움 ▾ (없음·팔레트·다른 색…)
  // 선·화살표 (#391)
  bool line_allowed_ = false;                   // annotation_edits_allowed_ ∧ reply_block 없음
  engine::LineEnding arrow_end_ = engine::LineEnding::kOpenArrow;  // 새 화살표의 끝 (설정)
  bool line_dashed_ = false;                                       // 새 선의 점선 (설정)
  QMenu* line_ending_menu_ = nullptr;  // 끝 모양 ▸ (시작 ▸ · 끝 ▸)
  QMenu* line_start_menu_ = nullptr;
  QMenu* line_end_menu_ = nullptr;
  static constexpr int kLineEndingChoices = 5;  // 없음·열린 화살표·닫힌 화살표·원·사각
  QAction* line_start_actions_[kLineEndingChoices] = {};
  QAction* line_end_actions_[kLineEndingChoices] = {};
  QMenu* line_dash_menu_ = nullptr;  // 선 모양 ▸ (실선·점선)
  QAction* line_dash_actions_[2] = {};
  // 도장 (#392)
  struct PendingStamp {  // 도장 도구가 다음 끌기에 찍을 것: 프리셋(key) 또는 이미지 파일
    std::string preset_key = "approved";
    QString image_path;  // 비어 있지 않으면 이미지 도장
  };
  PendingStamp pending_stamp_;
  bool stamp_allowed_ = false;                   // annotation_edits_allowed_
  std::uint8_t stamp_alpha_ = 255;               // 새 도장의 불투명도 (설정 edit/stamp_opacity)
  bool stamp_with_author_ = true;                // 텍스트 도장 부제에 작성자·날짜 (설정)
  QMenu* stamp_menu_ = nullptr;                  // 도장 ▾: 프리셋 5 · 이미지… · 최근 · 작성자 표시
  QAction* stamp_preset_actions_[5] = {};
  QAction* stamp_image_pick_action_ = nullptr;
  QAction* stamp_with_author_action_ = nullptr;
  QAction* stamp_recent_separator_ = nullptr;
  std::vector<QAction*> stamp_recent_actions_;  // stamp_recent_<n>, 설정의 최근 이미지
  QMenu* stamp_rotate_menu_ = nullptr;          // 회전 ▸: ↺15° · ↻15° · ↺90° · ↻90° · 되돌리기
  QAction* stamp_rotate_actions_[5] = {};
  UndoNotice* undo_notice_ = nullptr;  // 지운 뒤 5초 "실행 취소" 안내 (UX 5단계)
  SelectionToolbar* selection_toolbar_ = nullptr;           // 선택 옆 도구 막대 (UX 4단계)
  QAction* selection_color_action_ = nullptr;               // 그 막대의 색 ▾ (주석 메뉴의 색 목록)
  QAction* selection_size_action_ = nullptr;                // 그 막대의 글자 크기 ▾
  bool context_menu_open_ = false;
  QTimer* selection_toolbar_timer_ = nullptr;
  QLabel* tool_label_ = nullptr;  // 선택 외 도구를 쓰는 중이면 그 이름 (UX 개선 계획 3단계)
  QLabel* font_notice_label_ = nullptr;
  QAction* copy_action_ = nullptr;
  QAction* select_all_action_ = nullptr;
  QAction* find_next_action_ = nullptr;
  QAction* find_previous_action_ = nullptr;
  SearchPanel* search_panel_ = nullptr;
  StatusStrip* status_strip_ = nullptr;
  QTimer* search_results_timer_ = nullptr;
  PanelState panel_state_[3];
  // Ctrl/⌘+F 가 검색 탭으로 바꾸기 전 모습 — Esc 로 돌아간다 (기억에는 넣지 않는다)
  std::optional<PanelState> search_restore_;
  bool applying_panel_state_ = false;
  bool reading_mode_ = false;
  bool syncing_reading_ = false;
  WorkTab reading_return_tab_ = WorkTab::kView;
  QAction* reading_mode_action_ = nullptr;
  QAction* one_page_action_ = nullptr;
  QSplitter* splitter_ = nullptr;
  SidePanel* sidebar_ = nullptr;
  ThumbnailPanel* thumbnail_panel_ = nullptr;
  AnnotationPanel* annotation_panel_ = nullptr;
  OutlinePanel* outline_panel_ = nullptr;
  QAction* sidebar_action_ = nullptr;
  // 보기 조절 막대 (UX 계획 2단계): 메뉴와 상태 막대 버튼이 같은 동작을 쓴다
  QAction* zoom_in_action_ = nullptr;
  QAction* zoom_out_action_ = nullptr;
  QAction* fit_width_action_ = nullptr;
  QAction* fit_page_action_ = nullptr;
  QAction* full_screen_action_ = nullptr;
  QAction* two_page_action_ = nullptr;
  QAction* dark_paper_action_ = nullptr;
  ViewControlBar* view_bar_ = nullptr;
  StartPage* start_page_ = nullptr;
  bool maximized_before_full_screen_ = false;
  QMenu* recent_menu_ = nullptr;  // 최근 파일 (#129)
  QAction* preferences_action_ = nullptr;
  QAction* command_palette_action_ = nullptr;
  bool settings_write_warned_ = false;  // "설정을 저장할 수 없습니다" 는 한 번만
  AppearanceChoice applied_appearance_ = AppearanceChoice::kSystem;  // 처음엔 Qt 기본(시스템)
  QString last_action_;                                              // (#131)
  QString last_action_path_;  // last_action_ 을 적은 표식 칸 (#484 — 탭마다)
  std::filesystem::path render_child_exe_;  // 비어 있으면 applicationFilePath (#137)
  bool render_child_system_fonts_ = default_render_child_system_fonts();  // 테스트는 false
  static bool default_render_child_system_fonts();
  bool screenshot_requires_render_process_ = false;  // --self-test: 자식이 그렸는지 확인 (코드 4)
  bool render_process_forced_ = false;               // 설정이 꺼져 있어도 자식 사용 (점검 모드)
  std::optional<std::chrono::milliseconds> render_timeout_override_;  // 테스트 (#396)
  QAction* print_action_ = nullptr;
  QAction* save_action_ = nullptr;
  QAction* save_as_action_ = nullptr;
  QAction* revert_action_ = nullptr;
  QAction* compare_action_ = nullptr;
  QAction* copy_style_action_ = nullptr;
  QAction* paste_style_action_ = nullptr;
  struct CopiedStyle {
    std::optional<engine::Color> color;  // /C 를 읽을 수 있었을 때만
    std::uint8_t alpha = 255;
    std::optional<double> border_width;  // 펜·사각형·원
  };
  std::optional<CopiedStyle> copied_style_;
  struct CopiedTextStyle {  // (#331) 이 실행 동안만
    std::string font_name;
    FontStyle style;
    double size = 0.0;
    engine::Color color;
    std::optional<engine::ParagraphAlign> align;
  };
  std::optional<CopiedTextStyle> copied_text_style_;
  struct PendingReplace {  // JPEG 을 PDFium 이 거절하면 픽셀로 다시 넣는다
    int page = -1;
    std::string id;
    QString path;
    bool jpeg = false;
  };
  FontPopup* font_popup_ = nullptr;
  QMenu* align_menu_ = nullptr;
  QAction* text_font_action_ = nullptr;
  QAction* selection_font_action_ = nullptr;
  QAction* align_actions_[4] = {};  // 왼쪽·가운데·오른쪽·양쪽
  QAction* replace_image_action_ = nullptr;
  QAction* rotate_image_action_ = nullptr;
  QAction* image_front_action_ = nullptr;
  QAction* image_back_action_ = nullptr;
  QAction* export_image_action_ = nullptr;
  // 복구 파일 (#379)
  std::chrono::milliseconds recovery_delay_{3000};  // 편집에서 쓰기까지
  QAction* undo_action_ = nullptr;
  QAction* undo_history_action_ = nullptr;  // (#347)
  QAction* redo_action_ = nullptr;
  QAction* rotate_cw_action_ = nullptr;
  QAction* rotate_ccw_action_ = nullptr;
  QAction* delete_pages_action_ = nullptr;
  QAction* move_up_action_ = nullptr;
  QAction* move_down_action_ = nullptr;
  QAction* insert_pages_action_ = nullptr;
  QAction* merge_action_ = nullptr;
  QAction* split_action_ = nullptr;
  QAction* export_pages_action_ = nullptr;  // (#385)
  QAction* extract_pages_action_ = nullptr;
  QAction* repair_action_ = nullptr;        // 복구 저장 (#281)
  QAction* compress_action_ = nullptr;      // 용량 줄인 사본 (#473)
  QAction* new_document_action_ = nullptr;  // 새 PDF (#351)
  QAction* security_action_ = nullptr;      // (#181)
  StructureJob* structure_job_ = nullptr;
  QProgressDialog* structure_progress_ = nullptr;
  std::vector<std::filesystem::path>
      structure_outputs_;  // 진행 중 작업의 출력 (취소·실패 시 정리, 성공 시 열기)
  enum class StructureKind {
    kNone,
    kMerge,
    kSplit,
    kRepair,
    kExtract,
    kCompress
  } structure_kind_ = StructureKind::kNone;
  QString structure_folder_;
  // 쪽 추출 결과를 여는 암호 = 원본 암호 (#313). 끝날 때 다른 탭을 보고 있을 수 있다 (#483)
  QString structure_source_password_;
  // 복구 저장 (#281): 작업 스레드가 채우는 경고 (finished 신호가 happens-before 를 보장) + 사본을
  // 여는 암호
  std::shared_ptr<std::vector<std::string>> repair_warnings_;
  engine::OutputSecurity pending_copy_security_;  // 복구·용량 사본을 여는 암호
  // 용량 줄인 사본 (#473): 작업 스레드가 채우는 결과 (repair_warnings_ 와 같은 happens-before)
  std::shared_ptr<engine::CompressResult> compress_result_;
  engine::CompressLevel pending_compress_level_ = engine::CompressLevel::kBalanced;
  std::function<bool()> compress_cancel_for_testing_;
  std::vector<engine::StructureInput> pending_merge_inputs_;  // 암호를 물어 다시 시도할 병합
  QString pending_merge_output_;
  engine::OutputSecurity pending_merge_security_;  // (#195) 재시도도 같은 결과 보안
  int merge_password_attempts_ = 0;
  std::map<std::string, QStringList>
      merge_password_alternates_;    // 입력 경로(UTF-8) → 암호가 틀리면 시도할 다음 후보 (#204)
  ToolStrip* tool_strip_ = nullptr;  // 탭별 떠 있는 도구 줄 (#330)
  QActionGroup* tool_group_ = nullptr;
  QAction* tool_actions_[kAnnotationToolCount] = {};  // AnnotationTool 순서
  QMenu* view_menu_ = nullptr;  // 보기 메뉴 — 스냅숏 도구(#395)를 뒤에서 끼운다
  QMenu* color_menu_ = nullptr;
  QMenu* width_menu_ = nullptr;
  QMenu* opacity_menu_ = nullptr;
  bool selection_status_shown_ =
      false;  // 상태 표시줄이 선택 정보를 보이는 중 — 해제 때 그것만 지운다 (안내 문구는 남긴다)
  double shape_border_width_ = 2.0;
  std::uint8_t shape_alpha_ = 255;
  std::shared_ptr<const edit::FontFace> text_font_;  // 새 텍스트 글꼴 (불변, Command 와 공유)
  // 저장 때 폼 한글 값 AP 를 번들 글꼴 서브셋으로 다시 그린다 (#163). 글꼴이 없으면 null
  std::shared_ptr<const engine::FormAppearanceBuilder> form_appearance_builder_;
  FontCatalogLoader* catalog_loader_ = nullptr;  // 시스템 글꼴 스캔 (#73)
  std::shared_ptr<const edit::FontCatalog> font_catalog_;
  bool font_scan_started_ = false;
  std::vector<std::pair<std::string, std::shared_ptr<const edit::FontFace>>>
      fallback_cache_;                              // "경로#면" → 글꼴, 최근 8개
  QString text_font_path_;
  QComboBox* text_size_combo_ = nullptr;
  double text_size_ = 24.0;
  bool syncing_text_size_ =
      false;  // 선택한 상자의 크기를 콤보에 비출 때 기본값·Command 를 건드리지 않는다
  QAction* delete_annotation_action_ = nullptr;
  QAction* markup_selection_actions_[3] = {};  // 하이라이트·밑줄·취소선 (선택 영역)
  // 리댁션 (#207)
  QAction* apply_redactions_action_ = nullptr;
  QAction* clear_redaction_marks_action_ = nullptr;
  engine::Color annotation_color_{255, 255, 0, 255};
  bool annotation_edits_allowed_ =
      false;  // idle && 권한. 도구 선택은 권한만 보고, 실제 편집 요청은 이것으로 막는다
  bool text_edits_allowed_ = false;  // idle && 내용 수정 권한(비트 4) && 번들 글꼴 (리뷰 W2)
  bool content_edits_allowed_ =
      false;  // idle && 내용 수정 권한(비트 4) — 이미지·객체 이동·크기·삭제 (#49, 글꼴 불필요)
  // 마지막 이미지 추가: 완료되면 새 이미지를 고르고, PDFium 이 JPEG 를 못 넣으면 픽셀로 다시
  // 시도한다
  struct PendingImage {
    QString path;  // 비면 메모리 이미지 (재시도 없음)
    int page = 0;
    onpdf::Point origin;
    bool center = false;
    bool jpeg = false;
  };
  // 이미지 쪽 삽입 (#349): 디코딩 → Command. JPEG 을 PDFium 이 못 넣으면 JPEG 만 픽셀로 한 번 더
  struct PendingImagePages {
    QStringList paths;
    int at = 0;
    std::uint64_t document = 0;  // 시작 때의 Tab::document_generation
    bool retried = false;    // 픽셀 재시도를 했다
    std::vector<bool> jpeg;  // 파일별: 원본 JPEG 바이트로 넣는다 (재시도 대상)
    std::optional<std::vector<engine::ImageSource>> images;  // 디코딩이 끝났으면
  };
  void start_image_import(PendingImagePages pending, std::vector<bool> force_pixels);
  // 새 PDF (#351): 디코딩(이미지면) → 워커 create_document_safely → open. JPEG 을 PDFium 이 못
  // 넣으면 JPEG 만 픽셀로 한 번 더 (#349 와 같다)
  struct PendingNewDocument {
    NewDocumentRequest request;
    QString path;
    int generation = 0;  // new_doc_generation_ — 다른 문서를 열기 시작하면 버린다
    bool retried = false;                       // 픽셀 재시도를 했다
    std::vector<bool> jpeg;                     // 이미지별: 원본 JPEG 바이트로 넣었다
  };
  ImageBatchImport* new_doc_import_ = nullptr;
  std::optional<PendingNewDocument> pending_new_;
  int new_doc_generation_ = 0;
  void show_new_document_dialog(const QStringList& images);
  bool start_new_document_job(const NewDocumentRequest& request, const QString& path);
  void start_new_document(std::vector<bool> force_pixels);
  void on_new_doc_import_finished();
  void write_new_document(std::vector<engine::NewPageSpec> pages);
  void on_new_document_written(int generation, const QString& path,
                               onpdf::Result<engine::SaveResult> result);
  void fail_new_document(const QString& reason);
  void cancel_new_document();
  void on_image_import_finished();
  void run_image_pages();  // 디코딩이 끝났고 편집할 수 있을 때
  void cancel_image_import();
  // 화살표 연타: 편집 중(busy)이면 모았다가 끝나면 한 번에 보낸다 (스택에서는 키보드 이동끼리
  // 합쳐진다)
  struct PendingNudge {
    int page = 0;
    std::vector<std::string> ids;
    onpdf::Point delta;
    bool annotation = false;  // 주석 이동 (#217) — ids 는 주석 id 하나
    bool original_text = false;  // 원본 글 (#465) — ids 는 줄 또는 문단 id 하나
  };
  // "#index" 주석은 첫 이동에서 NM 이 붙어 뷰가 선택을 푼다 → 끝나면 새 id 로 다시 고른다 (#217)
  struct AnnotationMoveReselect {
    int page = 0;
    std::shared_ptr<edit::MoveAnnotationCommand> command;
  };
  bool form_edits_allowed_ = false;
  QAction* paste_action_ = nullptr;
  QAction* cut_action_ = nullptr;  // (#328)
  engine::Color text_color_{0, 0, 0,
                            255};  // 새 텍스트 색 (기본 검정; 색 팔레트가 주석 색과 함께 바꾼다)
  bool updating_actions_ = false;  // update_edit_actions 재진입 차단
  struct PendingInsert {
    QString path;
    int at = 0;
    QStringList alternates;  // 암호가 틀리면 묻기 전에 시도할 다음 후보 (#204)
  };
  // candidates 의 첫 암호로 삽입하고 나머지는 pending_insert_ 에 둔다
  bool insert_pages_with(const QString& path, int at, QStringList candidates);
  bool allow_close_ = false;  // 저장 확인을 거쳐 닫기로 했다
  struct PendingPrintUnlock {
    int page = 0;                          // 다시 연 뒤 되살릴 현재 쪽
    UnlockKind kind = UnlockKind::kPrint;  // 다시 연 뒤 이어 갈 동작
  };
  bool auto_print_after_unlock_ = true;
  QTimer* outline_highlight_timer_ = nullptr;
  QTimer* status_timer_ = nullptr;
  // 워커 멈춤 감시 (#121)
  QTimer* stall_timer_ = nullptr;
  std::chrono::milliseconds stall_threshold_{60000};
  int applied_stall_seconds_ =
      -1;  // apply_settings 가 마지막으로 반영한 설정값 (테스트 훅을 덮지 않게)
  std::function<void(int code)> force_exit_;
  QPointer<QMessageBox> stall_box_;
  std::optional<std::chrono::steady_clock::time_point> warned_since_;  // 경고한 작업의 시작 시각
  struct TextReplace {  // 실행 중인 바꾸기 (#467)
    std::shared_ptr<edit::ReplaceMatchesCommand> command;
    std::shared_ptr<std::atomic_bool> stop;
    bool all = false;
    QString substitute;  // 대체 글꼴 이름 (안내용)
  };
  struct ReplaceNext {  // 하나 바꾼 뒤 고를 다음 결과
    int page = 0;
    onpdf::Rect at;         // 바꾼 결과의 자리
    std::size_t inner = 0;  // 바꾼 글 안에 다시 나오는 수
  };
  QString screenshot_path_;
  // 선언 순서 중요: 탭의 print_job 이 printer_ 를 참조하므로 printer_ 가 tabs_ 보다 먼저 선언되어
  // 나중에 소멸한다
  std::unique_ptr<QPrinter> printer_;

  // ---- 문서 탭 (#481) ----
  // 문서마다의 상태. 탭은 늘 하나 이상 있고, 문서가 없는 탭이 시작 화면을 보인다(세션에 문서 없음).
  // 여기 없는 멤버는 창의 것(도구·메뉴·셸·설정·글꼴·멈춤 감시·구조 작업·새 PDF). 멤버 순서 = 소멸의
  // 역순: 작업(인쇄·이미지) → 검색 → 색인·편집 → 세션 → 접근 권한
  struct Tab {
    Tab(engine::PdfiumWorker& worker, UiDispatcher& dispatcher);
    ~Tab();
    Tab(const Tab&) = delete;
    Tab& operator=(const Tab&) = delete;

    // 열린 문서의 접근 권한 (#360): 저장·백업이 같은 파일에 쓴다. 세션보다 먼저 — 문서가 닫힌 뒤에
    // 놓는다
    std::shared_ptr<void> document_access;
    // 여는 중 (#483): 성공하면 document_access 로 옮기는 권한(비었으면 그대로 둔다 — 같은 파일 다시
    // 열기), 여는 복구 파일
    std::shared_ptr<void> pending_access;
    std::optional<recovery::Entry> opening_recovery;
    QString opening_path;  // 여는 중인 파일 (같은 파일을 두 번 열지 않는다). 끝나면 비운다
    // 바꿔 열기 (#486 — 설정 "새 탭으로 열기" 끔): 옛 문서의 표식 열쇠·읽던 자리. 열기가 성공하면
    // 옛 표식 칸·복구를 지우고 닫은 탭 목록에 넣는다, 실패하면 비우기만 한다
    QString replacing_path;
    ReadingPosition replacing_position;
    ReadingPosition opening_position;  // 열면 갈 자리 (OpenRequest::position)
    TabId id = 0;
    DocumentSession session;                          // 부모 없음 — 탭이 소유한다
    std::unique_ptr<EditController> edit;             // 실행 취소 스택
    std::unique_ptr<AnnotationIndex> annotation_index;  // 주석 트리·카드 공용 데이터 (#334)
    DocumentView* view = nullptr;                     // Qt 부모(중앙 열)가 소유
    std::unique_ptr<view::SearchSession> search;
    // 탭을 바꿀 때 공유 패널에서 남긴 것 (#483): 목차 스냅숏·트리 보기 상태·검색어
    std::shared_ptr<const view::Outline> outline;
    OutlineViewState outline_view;
    QString search_query;
    // 안 보는 동안 미룬 일 (run_for_tab): 볼 때 차례로. 편집 상태 갱신은 한 번만(마지막에)
    std::vector<std::function<void()>> deferred;
    int search_scroll_anchor = 0;  // 검색 시작 시 스크롤 위치. 사용자가 움직였으면 첫 결과로 끌고
                                   // 가지 않는다
    std::optional<TextReplace> text_replace;  // 실행 중인 바꾸기 (#467)
    std::optional<ReplaceNext> replace_next;  // 하나 바꾼 뒤 고를 다음 결과
    bool replace_planning = false;
    // 세대 번호: 늦게 온 결과를 버린다. 문서를 열 때(document)·문서가 바뀔 때(edit — 줄 id 를 쓰는
    // 비동기 요청용)·목차를 읽을 때(outline) 창의 generation_counter_ 에서 새 값을 받는다 — 창 안의
    // 모든 탭에서 유일하므로 다른 탭의 늦은 결과도 비교에서 떨어진다. 0 = 아직 없음
    std::uint64_t document_generation = 0;
    std::uint64_t edit_generation = 0;
    std::uint64_t outline_generation = 0;
    engine::TaskHandle outline_task;   // 진행 중인 목차 로드 (문서 교체 시 취소)
    engine::TaskHandle snapshot_task;  // 진행 중인 스냅숏 렌더 (#395) — 새 요청이 앞 것을 취소
    int snapshot_ticket = 0;           // 늦게 온 스냅숏 결과를 버린다
    // 문서 보안 (#181): 저장에 적용할 출력 보안. 문서를 연 동안 이후 저장에도 유지, 새로 열면
    // 지운다. 메모리 안 문서는 원래 암호화 그대로다(엔진이 저장 때 바꾼다)
    std::optional<engine::DocumentSecurity> output_security;
    bool security_pending = false;  // 아직 저장하지 않은 보안 변경 (수정 표시)
    bool saving = false;
    bool signature_warned = false;  // 서명 문서 구조 편집 경고는 문서마다 한 번
    // 전후 비교 (#344): 비모달 창, 이번에 연 뒤 원본을 백업한 경로(#315 — 한 번만), 쪽 대응 기준 —
    // 열 때 쪽 수(쪽 id 1..N = 그 순서), 이번 세션에 저장했으면 저장한 순간의 쪽 id 목록, 백업할 때의
    // disk_ids(없으면 연 순서 — 리뷰 W1)
    QPointer<CompareDialog> compare_dialog;
    QString backed_up_path;
    int opened_page_count = 0;
    std::optional<std::vector<std::uint64_t>> disk_ids;
    std::optional<std::vector<std::uint64_t>> backup_ids;
    // 복구 파일 (#379): 쓰기·지우기마다 ticket 증가(늦게 끝난 쓰기를 버린다), cost = 지난 쓰기에
    // 걸린 시간(무거우면 덜 쓴다), redacted = 리댁션을 적용했다(다시 열 때까지 쓰지 않는다)
    recovery::Slot recovery_slot;
    QTimer* recovery_timer = nullptr;  // 창이 소유 (add_tab 이 만든다)
    std::chrono::milliseconds recovery_cost{0};
    int recovery_ticket = 0;
    bool recovery_redacted = false;
    // 인쇄 (#23): 진행 창, 권한 암호로 다시 여는 중, 문서마다 처음 인쇄할 때 문서 인쇄 기본값을
    // 대화상자에 넣는다
    QProgressDialog* print_progress = nullptr;
    std::optional<PendingPrintUnlock> print_unlock;
    bool print_prefs_applied = false;
    QProgressDialog* page_image_progress = nullptr;  // 쪽을 이미지로 내보내기 진행 창 (#385)
    // 리댁션 (#207): 워커 미리보기를 기다리는 중(중복 요청 방지), 요청한 시점의 표시 목록 세대,
    // 실행 중인 적용(document_changed 에서 결과를 읽는다), 적용 뒤 남길(건너뛴) 표시
    bool redaction_preview_pending = false;
    int redaction_preview_generation = -1;
    std::shared_ptr<edit::ApplyRedactionsCommand> last_redaction_command;
    std::vector<engine::RedactionMark> redaction_remaining;
    // 쪽 꾸밈 (#260·#264·#268): 실행 중인 적용, 이 문서(세대)에 꾸밈이 없다고 확인했다(다음
    // 대화상자는 쪽을 훑지 않는다 — 편집하면 지운다), 이 문서(세대)에서 고른 워터마크 이미지 지문 →
    // 원본(원본 파일 경로는 남기지 않는다)
    std::shared_ptr<edit::ApplyPageDecorationsCommand> last_decoration_command;
    std::optional<std::uint64_t> decorations_absent_for;
    std::uint64_t decoration_images_generation = 0;  // 0 = 아직 없음
    std::map<std::string, std::shared_ptr<const edit::DecorationImageSource>> decoration_images;
    // 목차 편집 (#256·#264): 바쁠 때 확정한 이름(버리지 않고 편집이 끝나면 차례로), 마지막 추가
    std::deque<std::pair<QString, QString>> pending_bookmark_renames;
    std::shared_ptr<edit::AddOutlineItemCommand> last_bookmark_add;
    // 문서 위 편집기 (#342)·겹침으로 거절된 문단 수정 (#248)
    std::optional<InlineEditSession> inline_edit;
    bool committing_inline = false;
    std::optional<InlineSettle> inline_settle_result;
    std::optional<PendingParagraph> pending_paragraph;
    // 글꼴 대체 알림 (#334): 줄 수정 뒤 새 상자가 선택되면 카드·상태 바 칩으로. 그 상자를 고르고 있는
    // 동안만 보이고, [무시]한 상자는 다시 보이지 않는다. 실행 중인 줄 수정 Command(#65)와 그 원래
    // 글꼴 이름, 새 상자가 선택된 뒤 보여 줄 안내
    std::weak_ptr<edit::Command> pending_line_edit;
    std::optional<FontNotice> pending_font_notice;
    std::optional<FontNotice> font_notice;
    std::set<std::string> font_notice_ignored;
    QString pending_original_family;
    QString pending_line_notice;
    // 편집 뒤 다시 고르기: "#index" 주석이 NM 을 받거나 새 항목이 생기면 state_changed 에서
    // (#217·#389·#390·#391·#392), 지운 뒤 안내가 되돌릴 Command
    std::optional<AnnotationMoveReselect> annotation_move_reselect;
    std::optional<ReplyReselect> reply_reselect;
    std::optional<ReplyReselect> freetext_reselect;
    std::optional<ReplyReselect> line_reselect;
    std::optional<ReplyReselect> stamp_reselect;
    std::weak_ptr<const edit::Command> undo_notice_command;
    // 바쁜 동안 모아 두는 요청: 화살표 연타(#217·#465), 폼 Command 대기열(#51 — in_flight 는 대기열에서
    // 보낸 것이 워커에서 도는 중), 암호가 필요한 쪽 삽입(#204), JPEG 재시도(이미지 교체·추가),
    // 순서 바꾸기(#331)
    std::optional<PendingNudge> pending_nudge;
    std::deque<std::shared_ptr<edit::Command>> pending_form_commands;
    bool form_in_flight = false;
    std::optional<PendingInsert> pending_insert;
    std::optional<PendingReplace> pending_replace;
    std::weak_ptr<edit::ReorderObjectCommand> pending_reorder;
    std::optional<PendingImage> pending_image;
    std::shared_ptr<edit::AddImageCommand> last_image_command;
    // 이미지 쪽 삽입 (#349): 디코딩 → Command
    ImageBatchImport* image_import = nullptr;  // 창이 소유 (add_tab 이 만든다)
    std::optional<PendingImagePages> pending_image_pages;
    std::shared_ptr<edit::InsertImagePagesCommand> last_image_pages_command;
    QString jump_message;  // 상태 표시줄의 점프 진행 문구 (#347) — 편집이 끝나면 지운다
    // 렌더 자식 (#137): 이 문서의 자식에 적용한 제한 시간 — 바뀌면 다음 문서부터 새 자식
    std::chrono::milliseconds render_process_timeout_applied{-1};
    std::uint64_t last_active = 0;  // 마지막으로 본 순번 — 렌더 자식 LRU (#485)
    std::unique_ptr<PrintJob> print_job;
    std::unique_ptr<PageImageJob> page_image_job;  // (#385)
  };
  std::uint64_t generation_counter_ = 0;  // 모든 탭의 세대 번호 — 늘 ++ 해서 쓴다 (0 은 없음)
  // 빈 탭 (tabs_ 밖): 세션·편집·색인·타이머·가져오기. 뷰·신호는 make_tab 이
  std::unique_ptr<Tab> new_tab();
  // 뷰(document_stack_ 안, 신호 막음)·이벤트 필터·신호·창 보기 설정까지 갖춘 탭 (#483)
  std::unique_ptr<Tab> make_tab();
  void activate(Tab& tab);  // tab_ 과 별칭 포인터를 그 탭으로
  // 화면을 그 탭으로 (#483): 편집기 확정 → 공유 패널·떠 있는 막대·창 상태 → 미룬 일
  // force 면 옛 탭의 편집기를 확정하지 못해도 바꾼다 (사용자가 연 문서가 도착했다)
  void activate_tab(Tab& tab, bool force = false);
  void install_view_filters(DocumentView& view);
  // 창 전체 보기 값(도구·두 쪽·어두운 종이·캐시·두 번 클릭)을 그 탭의 뷰에
  void sync_view_settings(Tab& tab, AnnotationTool tool);
  [[nodiscard]] static QString empty_view_text();  // 문서 없는 뷰의 안내
  void connect_tab(Tab& tab);  // 뷰·편집·세션·색인·복구 타이머·이미지 가져오기의 신호를 창에
  void on_edit_state_changed();  // 지금 탭의 편집 상태가 바뀌었다 (안 보는 탭은 볼 때 한 번)
  // 지금 탭이면 바로, 아니면 그 탭을 볼 때 (뷰·공유 패널을 건드리는 일)
  void run_for_tab(Tab& tab, std::function<void()> fn);
  [[nodiscard]] Tab* find_tab(TabId id) const;  // 여는 중인 탭 포함, 닫혔으면 nullptr
  // 워커가 붙잡고 있는 작업의 문서를 연 탭 (#484). 문서 작업이 아니거나 못 찾으면 지금 탭
  [[nodiscard]] Tab* stalled_tab() const;
  // 여는 일이 끝났다(실패·취소): 그 탭이 같은 파일을 보던 중이면 표식을 보기로, 아니면 지운다
  void end_opening_marker(const Tab& tab, const QString& path);
  // 모달 대화상자가 떠 있으면 닫힌 뒤에 fn (리뷰 C1): 대화상자의 답은 물은 탭에 가야 하므로 그
  // 사이 탭을 바꾸지 않는다
  void after_modal(std::function<void()> fn);
  [[nodiscard]] std::optional<std::vector<int>> compare_origin(
      const Tab& tab, const std::vector<std::uint64_t>& current_ids, bool before_is_backup) const;
  [[nodiscard]] int tab_index(const Tab& tab) const;  // 막대의 자리 (문서 있는 탭만), 없으면 -1
  [[nodiscard]] Tab* listed_tab(int index) const;     // 막대의 index 번째 탭
  [[nodiscard]] Tab* find_tab(const QString& path) const;  // 같은 파일을 연 탭 (여는 중 포함)
  void switch_tab(int step);  // 막대에서 step 칸 (끝에서 돌아간다)
  void adopt_opening_tab();   // 숨은 탭의 열기가 성공했다: 지금 탭 오른쪽에 넣는다
  void discard_opening_tab();
  // 탭을 닫는다: 수정됐으면 묻고(저장 가능), 마지막 탭이면 문서만 닫고 시작 화면
  struct CloseOptions {
    bool ask_save = true;        // 거짓 = 모두 저장 안 함으로 이미 정했다 (#486)
    std::function<void()> then;  // 닫고 나서 (여러 탭 닫기의 다음 것). 취소·거절이면 부르지 않는다
  };
  void close_tab(Tab& tab);
  void close_tab(Tab& tab, CloseOptions options);
  void finish_close_tab(TabId id);
  // 여러 탭 닫기 (#486 — 탭 메뉴): 수정된 탭이 둘 이상이면 unsaved_documents 로 먼저 한 번
  void close_tabs(std::vector<TabId> ids);
  void close_next_tab(std::vector<TabId> ids, bool ask_save);
  void move_tab(int from, int to);  // 막대 순서 (#486): from < to 면 to 뒤에, 아니면 앞에
  void show_tab_menu(int index, const QPoint& global_pos);  // document_tab_menu (#486)
  // 설정 "새 탭으로 열기" 끔 (#486): 저장을 물은 뒤 지금 탭에서 바꿔 연다
  void replace_current(OpenRequest request);
  void reopen_closed_tab();
  void remember_closed(const QString& path, ReadingPosition position);
  void update_reopen_closed_action();
  // 수정된 탭을 차례로 보이며 묻는다. 모두 계속이면 then (창 닫기)
  void maybe_save_all(std::vector<TabId> ids, std::function<void()> then);
  // 종료 때 수정된 탭이 둘 이상이면 먼저 (#484, unsaved_documents): 하나씩 확인 / 모두 저장 안 함 /
  // 취소
  enum class UnsavedChoice { kReview, kDiscardAll, kCancel };
  [[nodiscard]] UnsavedChoice ask_unsaved_documents(const std::vector<TabId>& ids);
  // 뷰·QObject 를 떼고 다음 턴에 지운다 (그 탭의 신호 안에서 불릴 수 있다)
  void retire_tab(std::unique_ptr<Tab> tab);
  [[nodiscard]] std::unique_ptr<Tab> take_tab(Tab& tab);  // tabs_ 에서 꺼낸다
  QAction* close_tab_action_ = nullptr;
  QAction* reopen_closed_tab_action_ = nullptr;  // (#486)
  QAction* next_tab_action_ = nullptr;
  QAction* prev_tab_action_ = nullptr;
  QStackedWidget* document_stack_ = nullptr;  // 탭마다의 뷰 (objectName document_stack)
  TabId next_tab_id_ = 1;
  std::uint64_t activation_counter_ = 0;           // Tab::last_active (#485)
  int render_process_limit_ = kLiveRenderProcesses;
  int tab_limit_ = kMaxDocumentTabs;
  // 뗀 렌더 자식을 지우는 스레드 (#485) — 탭보다 먼저 선언해 탭보다 나중에 사라진다
  engine::RenderProcessReaper render_reaper_;
  std::unique_ptr<Tab> opening_tab_;                // 새 탭의 열기가 끝날 때까지 (막대 밖)
  std::deque<OpenRequest> open_queue_;              // 차례로 열 것 (#484)
  bool queue_active_ = false;                       // 대기열이 돌고 있다 (마지막 것이 끝날 때까지)
  std::vector<std::unique_ptr<Tab>> retired_tabs_;  // 닫은 탭 — 다음 턴에 지운다
  // 닫은 탭 다시 열기 (#486): 이번 실행에만, 앞 = 가장 최근. 암호·편집은 기억하지 않는다
  struct ClosedTab {
    QString path;
    ReadingPosition position;
  };
  std::deque<ClosedTab> closed_tabs_;
  std::vector<std::unique_ptr<Tab>> tabs_;  // 마지막 데이터 멤버 — 다른 멤버보다 먼저 사라진다
  Tab* tab_ = nullptr;                      // 지금 탭 (늘 유효)
};

}  // namespace onpdf::app

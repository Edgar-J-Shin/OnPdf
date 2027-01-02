#include "main_window.h"

#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/render_process.h"
#include "onpdf/core/engine/save.h"
#include "onpdf/core/engine/structure.h"
#include "onpdf/core/page_ranges.h"
#include "onpdf/core/platform/file_access.h"
#include "onpdf/core/platform/font_dirs.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/add_text_command.h"
#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/delete_pages.h"
#include "onpdf/edit/duplicate_pages.h"
#include "onpdf/edit/form_appearance.h"
#include "onpdf/edit/insert_blank_pages.h"
#include "onpdf/edit/ink_erase.h"
#include "onpdf/edit/insert_pages.h"
#include "onpdf/edit/move_pages.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/outline_commands.h"
#include "onpdf/edit/page_ops.h"
#include "onpdf/edit/redaction_commands.h"
#include "onpdf/edit/rotate_page.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_layout.h"
#include "onpdf/edit/text_line_commands.h"

#include "annotation_cards.h"
#include "annotation_dialog.h"
#include "annotation_index.h"
#include "annotation_panel.h"
#include "annotation_threads.h"
#include "backup_store.h"
#include "command_palette.h"
#include "compare_dialog.h"
#include "context_menus.h"
#include "crash_handler.h"
#include "crash_report.h"
#include "design/components.h"
#include "design/platform.h"
#include "design/theme.h"
#include "document_security_dialog.h"
#include "document_view.h"
#include "font_popup.h"
#include "form_field_editor.h"
#include "image_import.h"
#include "outline_panel.h"
#include "page_decorations_dialog.h"
#include "page_organizer.h"
#include "page_toolbar.h"
#include "palette.h"
#include "password_prep.h"
#include "print_preview_dialog.h"
#include "properties_panel.h"
#include "qt_image.h"
#include "recent_commands.h"
#include "recent_thumbs.h"
#include "redaction_dialog.h"
#include "right_panel.h"
#include "search_panel.h"
#include "selection_toolbar.h"
#include "settings_dialog.h"
#include "side_panel.h"
#include "start_page.h"
#include "document_tab_bar.h"
#include "status_strip.h"
#include "structure_options_dialog.h"
#include "thumbnail_panel.h"
#include "tool_strip.h"
#include "undo_notice.h"
#include "view_control_bar.h"
#include <QAbstractButton>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QColorDialog>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QListView>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPrintDialog>
#include <QPrinter>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStackedWidget>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>

namespace onpdf::app {

MainWindow::MainWindow(engine::PdfiumWorker& worker, UiDispatcher& dispatcher, QWidget* parent)
    : QMainWindow(parent),
      settings_(std::make_unique<Settings>()),
      file_access_(std::make_unique<FileAccessService>(*settings_)),
      dispatcher_(dispatcher),
      worker_(worker),
      force_exit_([](int code) { std::_Exit(code); }) {
  setWindowTitle(design::window_title(QString()));
  design::apply_window_chrome(*this);
  setAcceptDrops(true);

  auto* central = new QWidget(this);
  auto* column = new QVBoxLayout(central);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);
  // 첫(빈) 탭 (#481): 세션·편집·색인은 탭이 소유하고, 뷰는 중앙 열의 뷰 스택에 탭마다 (#483)
  document_stack_ = new QStackedWidget(central);
  document_stack_->setObjectName(QStringLiteral("document_stack"));
  tabs_.push_back(new_tab());
  Tab& first_tab = *tabs_.back();
  first_tab.view = new DocumentView(document_stack_);
  document_stack_->addWidget(first_tab.view);
  activate(first_tab);
  view_->clear_document(empty_view_text());
  column->addWidget(document_stack_, 1);
  // 시작 화면 (UX 계획 2단계): 문서가 없을 때 뷰 대신 보인다 (update_title 이 바꾼다)
  start_page_ = new StartPage(central);
  column->addWidget(start_page_, 1);
  document_stack_->hide();
  // 페이지 탭 화면 (#336, 쪽 정리 #311): 문서 보기 자리에 제목·다크 쪽 툴바·큰 썸네일 격자·힌트
  // 줄. 툴바의 동작은 메뉴를 만든 뒤 채운다
  page_organizer_ = new PageOrganizer(central);
  page_grid_ = page_organizer_->grid();
  page_grid_->set_grid_thumb_width(settings_->page_thumb_width());
  connect(page_organizer_, &PageOrganizer::escape_pressed, this,
          [this] { set_page_organizer(false); });
  column->addWidget(page_organizer_, 1);
  page_organizer_->hide();
  connect(start_page_, &StartPage::open_requested, this, &MainWindow::on_open_action);
  connect(start_page_, &StartPage::merge_requested, this, &MainWindow::on_merge_action);
  connect(start_page_, &StartPage::new_requested, this, [this] { on_new_document(); });
  // 이미지 드롭 → 새 PDF (#351). 대화상자는 다음 턴에: 드롭 처리 안에서 모달을 돌리면 끌기 원본이
  // 멈춘다 (#27)
  connect(start_page_, &StartPage::images_dropped, this, [this](const QStringList& paths) {
    QTimer::singleShot(0, this, [this, paths] { on_new_document(paths); });
  });
  connect(start_page_, &StartPage::recent_requested, this,
          [this](const QString& path) { open_remembered(path); });
  // 시작 화면 (#338): 드롭·폴더에서 보기·고정·목록에서 지우기·보기 방식
  start_page_->set_view_mode(settings_->start_view());
  connect(start_page_, &StartPage::pdf_dropped, this, &MainWindow::open_dropped_path);
  connect(start_page_, &StartPage::drop_rejected, this, [this] {
    show_transient(tr("Drop a PDF to open it, or image files to make a new PDF"));
  });
  connect(start_page_, &StartPage::reveal_requested, this, [this](const QString& path) {
    if (!reveal_in_file_manager(path)) show_transient(tr("Could not show the file"));
  });
  connect(start_page_, &StartPage::remove_requested, this, [this](const QString& path) {
    settings_->remove_recent(path);
    rebuild_recent_menu();
  });
  connect(start_page_, &StartPage::pin_requested, this, [this](const QString& path, bool on) {
    settings_->set_recent_pinned(path, on);
    rebuild_recent_menu();
  });
  connect(start_page_, &StartPage::view_mode_changed, this,
          [this](StartView view) { settings_->set_start_view(view); });

  // 사이드바(썸네일·목차) | 문서
  // 왼쪽 패널 (#326): 알약 탭 썸네일·목차·주석·검색
  sidebar_ = new SidePanel(this);
  thumbnail_panel_ = new ThumbnailPanel(sidebar_);
  outline_panel_ = new OutlinePanel(sidebar_);
  sidebar_->add_panel(thumbnail_panel_, tr("Thumbnails"), QStringLiteral("panel_tab_thumbnails"));
  sidebar_->add_panel(outline_panel_, tr("Contents"), QStringLiteral("panel_tab_contents"));
  // 주석 목록 (UX 개선 계획 3단계): 탭이 보일 때만 읽는다
  annotation_panel_ = new AnnotationPanel(sidebar_);
  annotation_panel_->set_index(annotation_index_);  // 트리·카드 공용 (#334), 탭의 것
  sidebar_->add_panel(annotation_panel_, tr("Annotations"),
                      QStringLiteral("panel_tab_annotations"));
  search_panel_ = new SearchPanel(sidebar_);
  sidebar_->add_panel(search_panel_, tr("Search"), QStringLiteral("panel_tab_search"));
  connect(annotation_panel_, &AnnotationPanel::annotation_activated, this,
          &MainWindow::on_annotation_listed);
  connect(sidebar_, &SidePanel::currentChanged, this, [this](int index) {
    if (sidebar_->widget(index) == annotation_panel_) annotation_panel_->tab_shown();
    if (sidebar_->widget(index) == search_panel_) {
      search_panel_->line_edit()->setFocus(Qt::OtherFocusReason);
      // 검색 탭을 직접 골랐다 — 입력이 남아 있으면 바로 검색 (Ctrl/⌘+F 와 같은 결과)
      if (tab_->search && !tab_->search->active() && !search_panel_->query().trimmed().isEmpty())
        on_search_query(search_panel_->query(), search_panel_->options());
    }
    if (!applying_panel_state_) search_restore_.reset();  // 직접 고른 탭이 새 기준이다
    store_panel_state();
  });
  // 고른 탭을 다시 누르면 접는다 (F4 와 같은 경로)
  connect(sidebar_, &SidePanel::collapse_requested, this, [this] {
    if (sidebar_action_ != nullptr && sidebar_action_->isChecked()) sidebar_action_->trigger();
  });
  sidebar_->setMinimumWidth(std::max(140, sidebar_->tabs()->sizeHint().width() +
                                              2 * design::current().shell_metrics.panel_tab_pad));
  sidebar_->setMaximumWidth(400);
  splitter_ = new QSplitter(Qt::Horizontal, this);
  splitter_->addWidget(sidebar_);
  splitter_->addWidget(central);
  // 오른쪽 자리 (#334): 주석 탭 = 주석 카드, 편집 탭 = 대상별 속성. 탭별로 기억한다
  right_panel_ = new RightPanel(this);
  splitter_->addWidget(right_panel_);
  right_panel_->hide();
  right_panel_->cards()->set_index(annotation_index_);
  connect(right_panel_->cards(), &AnnotationCards::annotation_activated, this,
          &MainWindow::on_annotation_listed);
  // 답글·검토 상태 (#389): 카드 작성칸·속성 패널 콤보 → Command
  connect(right_panel_->cards(), &AnnotationCards::reply_requested, this,
          [this](int page, const QString& parent, const QString& text) {
            add_reply(page, parent.toStdString(), text);
          });
  connect(right_panel_->cards(), &AnnotationCards::review_state_requested, this,
          [this](int page, const QString& parent, engine::ReviewState state) {
            set_review_state(page, parent.toStdString(), state);
          });
  connect(right_panel_->cards(), &AnnotationCards::reply_edit_requested, this,
          [this](int page, const QString& id) { edit_reply(page, id.toStdString()); });
  connect(right_panel_->cards(), &AnnotationCards::reply_delete_requested, this,
          [this](int page, const QString& id) { delete_reply(page, id.toStdString()); });
  PropertiesPanel* properties = right_panel_->properties();
  connect(properties, &PropertiesPanel::review_state_edited, this,
          [this](engine::ReviewState state) {
            if (const auto annot = view_->selected_annotation())
              set_review_state(view_->selected_annotation_page(), annot->id, state);
          });
  connect(properties, &PropertiesPanel::image_rect_edited, this, &MainWindow::on_image_rect_edited);
  connect(properties, &PropertiesPanel::find_similar_font, this, &MainWindow::find_similar_font);
  connect(properties, &PropertiesPanel::ignore_font_notice, this, [this] {
    if (tab_->font_notice) tab_->font_notice_ignored.insert(tab_->font_notice->box);
    show_font_notice(std::nullopt);
  });
  connect(properties, &PropertiesPanel::recent_activated, this, [this](int page) {
    if (view_->has_document() && page >= 0 && page < view_->page_count()) view_->go_to_page(page);
  });
  connect(properties, &PropertiesPanel::history_jump_requested, this, &MainWindow::jump_history);
  splitter_->setChildrenCollapsible(false);
  splitter_->setStretchFactor(0, 0);
  splitter_->setStretchFactor(1, 1);
  splitter_->setSizes({200, 700, design::current().shell_metrics.right_panel_width});
  // 셸 (#323): 상단 바 → 도구 줄(build_annotation_ui 가 끼운다) → 분할
  shell_root_ = new QWidget(this);
  shell_root_->setObjectName(QStringLiteral("shell_root"));
  shell_column_ = new QVBoxLayout(shell_root_);
  shell_column_->setContentsMargins(0, 0, 0, 0);
  shell_column_->setSpacing(0);
  top_bar_ = new TopBar(shell_root_);
  shell_column_->addWidget(top_bar_);
  shell_column_->addWidget(splitter_, 1);
  setCentralWidget(shell_root_);
  connect(top_bar_, &TopBar::work_tab_requested, this, &MainWindow::set_work_tab);
  connect(top_bar_, &TopBar::command_search_requested, this, [this] { open_command_palette(); });
  connect(top_bar_, &TopBar::save_requested, this, [this] {
    if (save_action_ != nullptr && save_action_->isEnabled()) save_action_->trigger();
  });
  connect(top_bar_, &TopBar::menu_requested, this, &MainWindow::show_more_menu);
  connect(top_bar_, &TopBar::settings_requested, this, &MainWindow::open_preferences);
  // 문서 탭 (#483): [+] = 파일 열기. 고르기·닫기는 탭이 여럿일 때 (activate_tab·close_tab)
  connect(top_bar_->document_tabs(), &DocumentTabBar::new_requested, this,
          &MainWindow::on_open_action);
  connect(top_bar_->document_tabs(), &DocumentTabBar::current_requested, this, [this](int index) {
    if (Tab* tab = listed_tab(index)) activate_tab(*tab);
  });
  connect(top_bar_->document_tabs(), &DocumentTabBar::close_requested, this, [this](int index) {
    if (Tab* tab = listed_tab(index)) close_tab(*tab);
  });
  // 끌어 순서 바꾸기·탭 메뉴 (#486)
  connect(top_bar_->document_tabs(), &DocumentTabBar::move_requested, this,
          &MainWindow::move_tab);
  connect(top_bar_->document_tabs(), &DocumentTabBar::context_menu_requested, this,
          &MainWindow::show_tab_menu);

  outline_highlight_timer_ = new QTimer(this);
  outline_highlight_timer_->setObjectName(QStringLiteral("outline_highlight_timer"));
  outline_highlight_timer_->setSingleShot(true);
  outline_highlight_timer_->setInterval(100);
  connect(outline_highlight_timer_, &QTimer::timeout, this, &MainWindow::update_outline_highlight);

  page_spin_ = new QSpinBox(this);
  page_spin_->setRange(1, 1);
  page_spin_->setEnabled(false);
  page_spin_->setKeyboardTracking(false);
  page_total_label_ = new QLabel(this);
  status_label_ = new QLabel(this);
  link_label_ = new QLabel(this);
  // 상태 바의 자리는 메뉴(동작)를 만든 뒤 StatusStrip 이 잡는다 (#326)
  font_notice_label_ = new QLabel(this);
  font_notice_label_->setObjectName(QStringLiteral("font_notice"));
  design::style_notice_banner(*font_notice_label_);
  font_notice_label_->setCursor(Qt::PointingHandCursor);  // 누르면 오른쪽 자리의 카드 (#334)
  font_notice_label_->installEventFilter(this);
  font_notice_label_->hide();
  tool_label_ = new QLabel(this);
  tool_label_->setObjectName(QStringLiteral("tool_state"));
  tool_label_->hide();
  set_document_status(tr("No document"));

  structure_job_ = new StructureJob(dispatcher_, this);
  new_doc_import_ = new ImageBatchImport(dispatcher_, this);  // 새 PDF (#351)
  connect(new_doc_import_, &ImageBatchImport::progress, this, [this](int done, int total) {
    if (total > 1) show_transient(tr("Reading images… %1/%2").arg(done).arg(total));
  });
  connect(new_doc_import_, &ImageBatchImport::finished, this,
          &MainWindow::on_new_doc_import_finished);
  catalog_loader_ = new FontCatalogLoader(dispatcher_, this);
  connect(catalog_loader_, &FontCatalogLoader::ready, this, [this] {
    if (font_catalog_ == nullptr)
      set_font_catalog(catalog_loader_->catalog());  // 테스트가 먼저 주입했으면 그대로
  });
  connect(structure_job_, &StructureJob::finished, this, &MainWindow::on_structure_finished);
  build_menus();
  // 상단 바 저장 버튼은 파일 > 저장 동작을 따라간다 (#323)
  connect(save_action_, &QAction::changed, this,
          [this] { top_bar_->set_save_enabled(save_action_->isEnabled()); });
  top_bar_->set_save_enabled(save_action_->isEnabled());
  status_strip_ = new StatusStrip(
      {page_spin_, page_total_label_, status_label_, link_label_, font_notice_label_, tool_label_,
       zoom_out_action_, zoom_in_action_, sidebar_action_, full_screen_action_, compare_action_,
       thumb_smaller_action_, thumb_larger_action_},
      this);
  statusBar()->addWidget(status_strip_->left(), 1);
  statusBar()->addPermanentWidget(status_strip_->right());
  build_annotation_ui();  // 도구 동작 — 보기 막대의 스냅숏 버튼(#395)이 쓴다
  // 보기 플로팅 바 (#326): 문서 viewport 아래 가운데. 자리는 place_view_bar 가 잡는다
  view_bar_ =
      new ViewControlBar({zoom_out_action_, zoom_in_action_, fit_width_action_, one_page_action_,
                          two_page_action_, reading_mode_action_, dark_paper_action_,
                          tool_action(AnnotationTool::kSnapshot)},
                         view_->viewport());
  view_bar_->hide();
  install_view_filters(*view_);
  connect(view_bar_, &ViewControlBar::zoom_requested, this, [this](double zoom) {
    if (view_->has_document()) view_->set_zoom(zoom);
  });
  connect(
      page_grid_->list()->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        update_page_selection_status();
        page_organizer_->set_selection_count(static_cast<int>(page_grid_->selected_pages().size()));
      });
  search_results_timer_ = new QTimer(this);
  search_results_timer_->setSingleShot(true);
  search_results_timer_->setInterval(100);
  connect(search_results_timer_, &QTimer::timeout, this, &MainWindow::refresh_search_results);
  update_view_controls();  // 문서 없음: 배율 동작을 끄고 시작한다
  // 속성 패널 텍스트 칸 = 선택 막대와 같은 동작 (#334). 크기·색 동작은 build_annotation_ui 가
  // 만든다
  right_panel_->properties()->set_field_actions(selection_font_action_, selection_size_action_,
                                                selection_color_action_, align_menu_->menuAction());
  connect_tab(*tab_);  // 뷰·편집·세션·색인의 신호 (#481)
  // 타일이 도착할 때마다 캐시·렌더 통계를 갱신하되 1초에 한 번으로 묶는다
  status_timer_ = new QTimer(this);
  status_timer_->setObjectName(QStringLiteral("status_timer"));
  status_timer_->setSingleShot(true);
  status_timer_->setInterval(1000);
  connect(status_timer_, &QTimer::timeout, this, &MainWindow::refresh_status);
  // 워커 멈춤 감시 (#121): 렌더 작업이 상한을 넘으면 "응답 없음" 경고
  stall_timer_ = new QTimer(this);
  stall_timer_->setObjectName(QStringLiteral("stall_timer"));
  stall_timer_->setInterval(1000);
  connect(stall_timer_, &QTimer::timeout, this, &MainWindow::check_worker_stall);
  stall_timer_->start();
  connect(search_panel_, &SearchPanel::query_changed, this, &MainWindow::on_search_query);
  connect(search_panel_, &SearchPanel::next_requested, this, &MainWindow::on_find_next);
  connect(search_panel_, &SearchPanel::previous_requested, this, &MainWindow::on_find_previous);
  connect(search_panel_, &SearchPanel::replace_requested, this, &MainWindow::on_replace_requested);
  connect(search_panel_, &SearchPanel::replace_all_requested, this,
          &MainWindow::on_replace_all_requested);
  connect(search_panel_, &SearchPanel::stop_requested, this, &MainWindow::stop_replace);
  connect(search_panel_, &SearchPanel::closed, this, &MainWindow::on_search_closed);
  connect(search_panel_, &SearchPanel::result_activated, this, [this](int page, std::size_t index) {
    if (tab_->search) tab_->search->select(page, index);
  });
  connect(thumbnail_panel_, &ThumbnailPanel::page_activated, this, [this](int page) {
    if (view_->has_document()) view_->go_to_page(page);
  });
  connect(thumbnail_panel_, &ThumbnailPanel::move_requested, this,
          [this](const std::vector<int>& pages, int drop_row) { move_pages(pages, drop_row); });
  connect(thumbnail_panel_, &ThumbnailPanel::insert_file_requested, this,
          [this](const QString& path, int drop_row) { insert_pages_from(path, drop_row); });
  connect(thumbnail_panel_, &ThumbnailPanel::insert_images_requested, this,
          [this](const QStringList& paths, int drop_row) { insert_image_pages(paths, drop_row); });
  connect(thumbnail_panel_, &ThumbnailPanel::drop_refused, this, &MainWindow::show_transient);
  connect(thumbnail_panel_, &ThumbnailPanel::delete_requested, this,
          [this](const std::vector<int>& pages) { delete_pages(pages); });
  connect(thumbnail_panel_, &ThumbnailPanel::context_menu_requested, this,
          &MainWindow::on_thumbnail_context_menu);
  // 쪽 정리 격자: 사이드바 썸네일과 같은 요청을 받는다. 한 번 누르면 현재 쪽만 옮기고, 두 번 누르면
  // 그 쪽을 연 채 문서 보기로 돌아간다
  connect(page_grid_, &ThumbnailPanel::page_activated, this, [this](int page) {
    if (view_->has_document()) view_->go_to_page(page);
  });
  connect(page_grid_->list(), &QAbstractItemView::doubleClicked, this,
          [this](const QModelIndex& index) {
            if (!index.isValid()) return;
            if (view_->has_document()) view_->go_to_page(index.row());
            set_page_organizer(false);
          });
  connect(page_grid_, &ThumbnailPanel::move_requested, this,
          [this](const std::vector<int>& pages, int drop_row) { move_pages(pages, drop_row); });
  connect(page_grid_, &ThumbnailPanel::insert_file_requested, this,
          [this](const QString& path, int drop_row) { insert_pages_from(path, drop_row); });
  connect(page_grid_, &ThumbnailPanel::insert_images_requested, this,
          [this](const QStringList& paths, int drop_row) { insert_image_pages(paths, drop_row); });
  connect(page_grid_, &ThumbnailPanel::drop_refused, this, &MainWindow::show_transient);
  connect(page_grid_, &ThumbnailPanel::delete_requested, this,
          [this](const std::vector<int>& pages) { delete_pages(pages); });
  connect(page_grid_, &ThumbnailPanel::context_menu_requested, this,
          &MainWindow::on_thumbnail_context_menu);
  connect(outline_panel_, &OutlinePanel::item_activated, this, &MainWindow::on_outline_item);
  connect(outline_panel_, &OutlinePanel::add_requested, this, &MainWindow::add_bookmark);
  connect(outline_panel_, &OutlinePanel::remove_requested, this, &MainWindow::remove_bookmarks);
  connect(outline_panel_, &OutlinePanel::rename_requested, this, &MainWindow::rename_bookmark);
  connect(outline_panel_, &OutlinePanel::move_requested, this, &MainWindow::move_bookmarks);
  connect(outline_panel_, &OutlinePanel::retarget_requested, this, &MainWindow::retarget_bookmark);
  connect(sidebar_, &SidePanel::currentChanged, this, [this] { update_outline_highlight(); });
  connect(page_spin_, &QSpinBox::valueChanged, this, [this](int value) {
    if (view_->has_document() && view_->current_page() != value - 1) view_->go_to_page(value - 1);
  });

  // 설정 (#129): 편집 기본값·캐시·멈춤 초를 반영하고 창 상태를 복원한다. 그 뒤의 변경은 changed 로
  apply_settings();
  restore_window_state();
  connect(settings_.get(), &Settings::changed, this, &MainWindow::apply_settings);
  load_bundled_text_font();  // 모든 위젯·액션이 만들어진 뒤 (update_edit_actions 를 부른다)
}

MainWindow::~MainWindow() {
  // 공유 패널은 탭의 색인·검색을 빌려 쓴다 — 탭보다 먼저 푼다 (#481)
  annotation_panel_->set_index(nullptr);
  right_panel_->cards()->set_index(nullptr);
  search_panel_->set_results(nullptr);
  if (opening_tab_) tabs_.push_back(std::move(opening_tab_));
  for (auto& tab : retired_tabs_) tabs_.push_back(std::move(tab));
  retired_tabs_.clear();
  for (auto& tab : tabs_) {
    tab->print_job.reset();       // 신호 없이 취소 (printer_ 보다 먼저)
    tab->page_image_job.reset();  // 쓰던 파일이 끝나기를 기다린다 (#385)
    if (tab->view != nullptr) tab->view->set_search(nullptr);  // 뷰는 세션 뒤에 사라진다
  }
  tabs_.clear();  // 세션·편집·색인 — 위젯(뷰·패널)보다 먼저, 멤버 순서대로
}

MainWindow::Tab::Tab(engine::PdfiumWorker& worker, UiDispatcher& dispatcher)
    : session(worker, dispatcher, nullptr),
      edit(std::make_unique<EditController>(dispatcher)),
      annotation_index(std::make_unique<AnnotationIndex>()) {}

MainWindow::Tab::~Tab() = default;

std::unique_ptr<MainWindow::Tab> MainWindow::new_tab() {
  auto tab = std::make_unique<Tab>(worker_, dispatcher_);
  tab->id = next_tab_id_++;
  // QObject 는 창이 소유한다 (탭을 닫을 때 deleteLater)
  tab->image_import = new ImageBatchImport(dispatcher_, this);  // (#349)
  tab->recovery_timer = new QTimer(this);                       // (#379)
  tab->recovery_timer->setObjectName(QStringLiteral("recovery_timer"));
  tab->recovery_timer->setSingleShot(true);
  return tab;
}

std::unique_ptr<MainWindow::Tab> MainWindow::make_tab() {
  std::unique_ptr<Tab> tab = new_tab();
  tab->view = new DocumentView(document_stack_);
  // 안 보는 탭의 뷰는 신호를 내지 않는다 (#483): 창의 처리기는 지금 뷰(별칭)를 기준으로 한다.
  // 뷰 안의 연결(타이머·편집기·스크롤바)은 뷰가 받는 쪽이라 막히지 않는다
  tab->view->blockSignals(true);
  tab->view->set_active(false);  // 보일 때 켠다 (#485)
  document_stack_->addWidget(tab->view);
  tab->view->clear_document(empty_view_text());
  install_view_filters(*tab->view);
  connect_tab(*tab);
  sync_view_settings(*tab, view_ != nullptr ? view_->tool() : AnnotationTool::kSelect);
  return tab;
}

QString MainWindow::empty_view_text() {
  // 키 표기는 플랫폼 형식 (Windows "Ctrl+O" / macOS "⌘O")
  return tr("Open a file or drop it here (%1)")
      .arg(design::shortcut_text(QKeySequence(QKeySequence::Open)));
}

void MainWindow::install_view_filters(DocumentView& view) {
  view.viewport()->installEventFilter(this);  // 떠 있는 막대 자리 (eventFilter 는 지금 뷰만 본다)
  view.installEventFilter(this);              // 읽기 모드의 Esc
}

void MainWindow::sync_view_settings(Tab& tab, AnnotationTool tool) {
  DocumentView& view = *tab.view;
  view.set_tool(tool);
  if (two_page_action_ != nullptr) view.set_two_page(two_page_action_->isChecked());
  if (dark_paper_action_ != nullptr) view.set_dark_paper(dark_paper_action_->isChecked());
  view.set_cache_limit(static_cast<std::size_t>(settings_->cache_mb()) << 20);
  view.set_double_click_edits(work_tab_ != WorkTab::kPages);
}

MainWindow::Tab* MainWindow::find_tab(TabId id) const {
  for (const auto& tab : tabs_)
    if (tab->id == id) return tab.get();
  if (opening_tab_ && opening_tab_->id == id) return opening_tab_.get();
  return nullptr;
}

void MainWindow::after_modal(std::function<void()> fn) {
  if (QApplication::activeModalWidget() == nullptr) {
    fn();
    return;
  }
  QTimer::singleShot(100, this,
                     [this, fn = std::move(fn)]() mutable { after_modal(std::move(fn)); });
}

int MainWindow::tab_index(const Tab& tab) const {
  int index = 0;
  for (const auto& t : tabs_) {
    if (!t->session.has_document()) continue;  // 빈 탭(시작 화면)은 막대에 없다
    if (t.get() == &tab) return index;
    ++index;
  }
  return -1;
}

MainWindow::Tab* MainWindow::listed_tab(int index) const {
  for (const auto& t : tabs_) {
    if (!t->session.has_document()) continue;
    if (index-- == 0) return t.get();
  }
  return nullptr;
}

namespace {
// 같은 파일인가 (#483): 둘 다 있으면 실제 경로(링크 풀기), 아니면 정리한 절대 경로. macOS·Windows
// 의 기본 파일 시스템은 대소문자를 가리지 않는다
bool same_file(const QString& a, const QString& b) {
  if (a.isEmpty() || b.isEmpty()) return false;
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
  constexpr Qt::CaseSensitivity kCase = Qt::CaseInsensitive;
#else
  constexpr Qt::CaseSensitivity kCase = Qt::CaseSensitive;
#endif
  const QFileInfo fa(a);
  const QFileInfo fb(b);
  const QString ca = fa.canonicalFilePath();
  const QString cb = fb.canonicalFilePath();
  if (!ca.isEmpty() && !cb.isEmpty()) return QString::compare(ca, cb, kCase) == 0;
  return QString::compare(QDir::cleanPath(fa.absoluteFilePath()),
                          QDir::cleanPath(fb.absoluteFilePath()), kCase) == 0;
}
}  // namespace

MainWindow::Tab* MainWindow::find_tab(const QString& path) const {
  const auto matches = [&path](const Tab& t) {
    return same_file(t.session.has_document() ? t.session.path() : t.opening_path, path);
  };
  for (const auto& t : tabs_)
    if (matches(*t)) return t.get();
  if (opening_tab_ && matches(*opening_tab_)) return opening_tab_.get();
  return nullptr;
}

void MainWindow::switch_tab(int step) {
  int count = 0;
  for (const auto& t : tabs_) count += t->session.has_document() ? 1 : 0;
  const int index = tab_index(*tab_);
  if (count < 2 || index < 0) return;
  if (Tab* next = listed_tab(((index + step) % count + count) % count)) activate_tab(*next);
}

std::unique_ptr<MainWindow::Tab> MainWindow::take_tab(Tab& tab) {
  const auto it =
      std::find_if(tabs_.begin(), tabs_.end(), [&tab](const auto& t) { return t.get() == &tab; });
  if (it == tabs_.end()) return nullptr;
  std::unique_ptr<Tab> taken = std::move(*it);
  tabs_.erase(it);
  return taken;
}

void MainWindow::adopt_opening_tab() {
  if (!opening_tab_) return;
  const auto current =
      std::find_if(tabs_.begin(), tabs_.end(), [this](const auto& t) { return t.get() == tab_; });
  tabs_.insert(current == tabs_.end() ? tabs_.end() : current + 1, std::move(opening_tab_));
}

void MainWindow::discard_opening_tab() {
  if (!opening_tab_) return;
  if (!opening_tab_->opening_path.isEmpty())  // 여는 중에 버렸다 — 그 파일의 표식 칸 (#484)
    settings_->remove_session_marker(opening_tab_->opening_path);
  retire_tab(std::move(opening_tab_));
}

MainWindow::Tab* MainWindow::stalled_tab() const {
  const auto running = worker_.running_task();
  if (running && running->document != 0) {
    auto matches = [&](const Tab& t) {
      return t.session.has_document() && t.session.handle().id() == running->document;
    };
    for (const auto& t : tabs_)
      if (matches(*t)) return t.get();
    if (opening_tab_ && matches(*opening_tab_)) return opening_tab_.get();
  }
  return tab_;
}

void MainWindow::end_opening_marker(const Tab& tab, const QString& path) {
  const QString key = marker_path(path);
  if (tab.session.has_document() && same_file(tab.session.path(), path)) {
    settings_->set_session_stage(key, QStringLiteral("viewing"));  // 다시 열기 실패 — 보던 문서
  } else {
    settings_->remove_session_marker(key);
  }
}

void MainWindow::retire_tab(std::unique_ptr<Tab> tab) {
  if (!tab) return;
  // 늦은 신호가 지운 탭을 건드리지 않게 먼저 끊는다
  disconnect(&tab->session, nullptr, this, nullptr);
  disconnect(tab->edit.get(), nullptr, this, nullptr);
  disconnect(tab->annotation_index.get(), nullptr, this, nullptr);
  discard_recovery(*tab);
  tab->outline_task.cancel();  // 닫은 탭의 목차 순회가 워커를 점유하지 않게
  tab->print_job.reset();
  tab->page_image_job.reset();
  // 렌더 자식은 메인에서 지우지 않는다 — 도는 요청이 있으면 수 초 막힌다 (#485)
  release_render_processes(*tab);
  for (QProgressDialog** progress : {&tab->print_progress, &tab->page_image_progress}) {
    if (*progress == nullptr) continue;
    (*progress)->hide();
    (*progress)->deleteLater();
    *progress = nullptr;
  }
  if (tab->compare_dialog) tab->compare_dialog->close();
  if (tab->view != nullptr) {
    disconnect(tab->view, nullptr, this, nullptr);
    disconnect(tab->view->verticalScrollBar(), nullptr, this, nullptr);
    disconnect(tab->view->horizontalScrollBar(), nullptr, this, nullptr);
    tab->view->set_search(nullptr);
    document_stack_->removeWidget(tab->view);
    tab->view->deleteLater();
    tab->view = nullptr;
  }
  tab->image_import->cancel();
  disconnect(tab->image_import, nullptr, this, nullptr);
  tab->image_import->deleteLater();
  tab->recovery_timer->stop();
  disconnect(tab->recovery_timer, nullptr, this, nullptr);
  tab->recovery_timer->deleteLater();
  // 세션은 다음 턴에 (이 탭의 신호 안에서 불렸을 수 있다)
  retired_tabs_.push_back(std::move(tab));
  QTimer::singleShot(0, this, [this] { retired_tabs_.clear(); });
}

void MainWindow::close_tab(Tab& tab) {
  close_tab(tab, CloseOptions{});
}

void MainWindow::close_tab(Tab& tab, CloseOptions options) {
  if (tab.saving) {
    show_transient(tr("Wait for saving to finish before closing this tab"));
    return;
  }
  if (tab.edit->busy()) {
    show_transient(tr("Wait for the edit to finish before closing this tab"));
    return;
  }
  const TabId id = tab.id;
  // 저장이 끝났을 때 다른 대화상자가 떠 있으면 닫힌 뒤에 이웃 탭으로 (리뷰 I5)
  auto finish = [this, id, then = std::move(options.then)]() mutable {
    after_modal([this, id, then = std::move(then)] {
      finish_close_tab(id);
      if (then) then();
    });
  };
  const bool busy_job = (tab.print_job && tab.print_job->active()) ||
                        (tab.page_image_job && tab.page_image_job->active());
  // 지금 탭은 늘 maybe_save 로 — 입력 중인 글·폼 칸을 확정해야 수정인지 안다. 안 보는 탭은 떠날
  // 때 확정했다. 리댁션 표시는 수정이 아니어도 묻는다 (#207, 리뷰 C1·C2)
  const bool marks = tab.view != nullptr && !tab.view->redaction_marks().empty();
  const bool ask = options.ask_save && (&tab == tab_ || marks || tab_modified(tab));
  if (!ask && !busy_job) {  // 물을 것이 없다: 안 보는 탭이면 건너가지 않고 닫는다 (#486)
    finish();
    return;
  }
  activate_tab(tab);  // 묻는 것은 보이는 탭에 대해서다
  if (tab_ != &tab) return;
  const QString path = session_->path();
  if (tab.print_job && tab.print_job->active() && !confirm_cancel_print_for(path, true)) return;
  if (exporting_page_images() && !confirm_cancel_page_images_for(path, true)) return;
  if (!ask) {
    finish();
    return;
  }
  maybe_save(std::move(finish));
}

void MainWindow::close_tabs(std::vector<TabId> ids) {
  // 저장·편집 중인 탭은 닫지 않는다 (close_tab 이 거절하면 뒤의 것까지 멈추므로 미리 뺀다)
  const auto busy = [this](TabId id) {
    const Tab* t = find_tab(id);
    return t == nullptr || t->saving || t->edit->busy();
  };
  const auto skipped = std::count_if(ids.begin(), ids.end(), [&](TabId id) {
    return find_tab(id) != nullptr && busy(id);
  });
  std::erase_if(ids, busy);
  if (skipped > 0) {
    show_transient(tr("%n tab(s) are busy and were not closed", nullptr, int(skipped)));
  }
  std::vector<TabId> modified;
  for (TabId id : ids)
    if (tab_modified(*find_tab(id))) modified.push_back(id);
  bool ask_save = true;
  if (modified.size() > 1) {  // 종료 때처럼 먼저 한 번에 (#484)
    switch (ask_unsaved_documents(modified)) {
      case UnsavedChoice::kCancel:
        return;
      case UnsavedChoice::kDiscardAll:
        ask_save = false;
        break;
      case UnsavedChoice::kReview:
        break;
    }
  }
  close_next_tab(std::move(ids), ask_save);
}

void MainWindow::close_next_tab(std::vector<TabId> ids, bool ask_save) {
  std::erase_if(ids, [this](TabId id) { return find_tab(id) == nullptr; });
  if (ids.empty()) return;
  Tab* tab = find_tab(ids.front());
  ids.erase(ids.begin());
  close_tab(*tab, CloseOptions{ask_save, [this, ids = std::move(ids), ask_save]() mutable {
                                 close_next_tab(std::move(ids), ask_save);
                               }});
}

void MainWindow::move_tab(int from, int to) {
  Tab* moving = listed_tab(from);
  Tab* anchor = listed_tab(to);
  if (moving == nullptr || anchor == nullptr || moving == anchor) return;
  std::unique_ptr<Tab> taken = take_tab(*moving);
  auto at = std::find_if(tabs_.begin(), tabs_.end(),
                         [anchor](const auto& t) { return t.get() == anchor; });
  if (from < to && at != tabs_.end()) ++at;  // 오른쪽으로 옮기면 그 탭 뒤, 왼쪽이면 앞
  tabs_.insert(at, std::move(taken));
  update_tab_bar();
}

void MainWindow::show_tab_menu(int index, const QPoint& global_pos) {
  Tab* tab = listed_tab(index);
  if (tab == nullptr) return;
  const TabId id = tab->id;
  const QString path = tab->session.path();
  int count = 0;
  for (const auto& t : tabs_) count += t->session.has_document() ? 1 : 0;
  auto* menu = new QMenu(this);
  menu->setObjectName(QStringLiteral("document_tab_menu"));
  menu->setAttribute(Qt::WA_DeleteOnClose);
  const auto add = [menu](const QString& text, const char* name, bool enabled, auto fn) {
    QAction* action = menu->addAction(text);
    action->setObjectName(QString::fromLatin1(name));
    action->setEnabled(enabled);
    QObject::connect(action, &QAction::triggered, menu, fn);
    return action;
  };
  add(tr("Close Tab"), "tab_menu_close", true, [this, id] {
    if (Tab* t = find_tab(id)) close_tab(*t);
  });
  add(tr("Close Other Tabs"), "tab_menu_close_others", count > 1, [this, id] {
    Tab* t = find_tab(id);
    if (t == nullptr) return;
    activate_tab(*t);  // 누른 탭이 남는다
    if (tab_ != t) return;
    std::vector<TabId> others;
    for (const auto& other : tabs_)
      if (other.get() != t && other->session.has_document()) others.push_back(other->id);
    close_tabs(std::move(others));
  });
  add(tr("Close Tabs to the Right"), "tab_menu_close_right", index + 1 < count, [this, id] {
    Tab* t = find_tab(id);
    if (t == nullptr) return;
    const int at = tab_index(*t);
    std::vector<TabId> right;
    for (Tab* r = listed_tab(at + 1); r != nullptr; r = listed_tab(at + 1 + int(right.size())))
      right.push_back(r->id);
    // 지금 탭이 닫힐 탭 가운데 있으면 누른 탭으로 먼저 간다
    if (std::find(right.begin(), right.end(), tab_->id) != right.end()) {
      activate_tab(*t);
      if (tab_ != t) return;
    }
    close_tabs(std::move(right));
  });
  menu->addSeparator();
  add(tr("Reopen Closed Tab"), "tab_menu_reopen_closed", !closed_tabs_.empty(),
      [this] { reopen_closed_tab(); });
  menu->addSeparator();
  add(reveal_in_file_manager_text(), "tab_menu_reveal", QFileInfo::exists(path), [this, path] {
    if (!reveal_in_file_manager(path)) show_transient(tr("Could not show the file"));
  });
  add(tr("Copy Path"), "tab_menu_copy_path", true, [this, path] {
    QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path));
    show_transient(tr("Copied the file path"));
  });
  menu->popup(global_pos);
}

void MainWindow::remember_closed(const QString& path, ReadingPosition position) {
  if (path.isEmpty()) return;
  std::erase_if(closed_tabs_, [&path](const ClosedTab& c) { return same_file(c.path, path); });
  closed_tabs_.push_front({path, position});
  while (closed_tabs_.size() > static_cast<std::size_t>(kMaxClosedTabs)) closed_tabs_.pop_back();
  update_reopen_closed_action();
}

void MainWindow::update_reopen_closed_action() {
  if (reopen_closed_tab_action_ != nullptr)
    reopen_closed_tab_action_->setEnabled(!closed_tabs_.empty());
}

void MainWindow::reopen_closed_tab() {
  while (!closed_tabs_.empty()) {
    const ClosedTab next = closed_tabs_.front();
    if (!QFileInfo::exists(next.path)) {  // 지우거나 옮긴 파일은 건너뛴다
      closed_tabs_.pop_front();
      continue;
    }
    // 새 탭을 만들 수 없으면 꺼내지 않는다 (탭을 하나 닫고 다시)
    if (find_tab(next.path) == nullptr && session_->has_document() &&
        document_tab_count() >= tab_limit_) {
      show_tab_limit_notice(1);
      update_reopen_closed_action();
      return;
    }
    closed_tabs_.pop_front();
    update_reopen_closed_action();
    OpenRequest request{next.path, {}, nullptr, std::nullopt};
    request.new_tab = true;
    request.position = next.position;
    open_request(std::move(request));
    return;
  }
  update_reopen_closed_action();
  show_transient(tr("The closed files no longer exist"));
}

void MainWindow::finish_close_tab(TabId id) {
  Tab* tab = find_tab(id);
  if (tab == nullptr || tab->saving) return;
  const QString path = tab->session.path();
  if (tab->session.has_document())  // 닫은 탭 다시 열기 (#486)
    remember_closed(path, tab->view != nullptr ? tab->view->reading_position() : std::nullopt);
  // (#131) 그 문서를 보던 표식 칸만 — 다른 탭의 표식은 남는다 (#484)
  if (!path.isEmpty()) settings_->remove_session_marker(marker_path(path));
  if (!tab->opening_path.isEmpty()) settings_->remove_session_marker(tab->opening_path);
  if (tab == tab_) {
    // 이웃(오른쪽, 없으면 왼쪽)으로. 마지막 탭이면 빈 탭(시작 화면)으로 바꾼다
    Tab* next = nullptr;
    const int index = tab_index(*tab);
    if (index >= 0) next = listed_tab(index + 1) != nullptr ? listed_tab(index + 1)
                                                           : listed_tab(index - 1);
    if (next == nullptr) {
      tabs_.push_back(make_tab());
      next = tabs_.back().get();
    }
    activate_tab(*next, true);
  }
  retire_tab(take_tab(*tab));
  update_title();
  update_tab_bar();
}

MainWindow::UnsavedChoice MainWindow::ask_unsaved_documents(const std::vector<TabId>& ids) {
  QStringList names;
  for (TabId id : ids) {
    if (const Tab* tab = find_tab(id)) names.append(QFileInfo(tab->session.path()).fileName());
  }
  QMessageBox box(QMessageBox::Warning, tr("Unsaved Changes"),
                  tr("%n document(s) have unsaved changes.", nullptr, int(names.size())),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("unsaved_documents"));
  box.setInformativeText(tr("If you don't review them, the changes will be lost.") +
                         QLatin1String("\n\n") + names.join(QLatin1Char('\n')));
  QPushButton* review = box.addButton(tr("Review Changes..."), QMessageBox::AcceptRole);
  review->setObjectName(QStringLiteral("unsaved_review"));
  QPushButton* discard = box.addButton(tr("Discard All"), QMessageBox::DestructiveRole);
  discard->setObjectName(QStringLiteral("unsaved_discard_all"));
  QPushButton* cancel = box.addButton(QMessageBox::Cancel);
  cancel->setObjectName(QStringLiteral("unsaved_cancel"));
  box.setDefaultButton(review);
  box.setEscapeButton(cancel);
  box.exec();
  if (box.clickedButton() == review) return UnsavedChoice::kReview;
  if (box.clickedButton() == discard) return UnsavedChoice::kDiscardAll;
  return UnsavedChoice::kCancel;
}

void MainWindow::maybe_save_all(std::vector<TabId> ids, std::function<void()> then) {
  std::erase_if(ids, [this](TabId id) { return find_tab(id) == nullptr; });
  if (ids.empty()) {
    then();
    return;
  }
  Tab* tab = find_tab(ids.front());
  ids.erase(ids.begin());
  activate_tab(*tab);  // 묻는 문서가 보이게
  if (tab_ != tab) return;
  maybe_save([this, ids = std::move(ids), then = std::move(then)]() mutable {
    maybe_save_all(std::move(ids), std::move(then));
  });
}

void MainWindow::run_for_tab(Tab& tab, std::function<void()> fn) {
  if (&tab == tab_) {
    fn();
  } else if (fn) {
    tab.deferred.push_back(std::move(fn));
  } else {
    // 빈 함수 = 편집 상태 갱신 표시: 한 번만, 가장 나중 자리에 (볼 때 마지막 상태로 한 번)
    std::erase_if(tab.deferred, [](const std::function<void()>& f) { return !f; });
    tab.deferred.emplace_back();
  }
}

void MainWindow::activate_tab(Tab& tab, bool force) {
  if (&tab == tab_) return;
  // 옛 탭의 문서 위·폼 편집기를 확정한다 (못 하면 그대로 — 그 탭에 돌아오면 편집기가 남아 있다)
  if (!settle_form_edits() && !force) return;
  // 1. 나가는 탭에 공유 패널의 것을 남긴다. 도구는 창 전체라 새 뷰로 옮긴다
  Tab& old = *tab_;
  old.outline_view = outline_panel_->view_state();
  old.search_query = search_panel_->query();
  const AnnotationTool tool = view_->tool();
  old.view->blockSignals(true);
  old.view->set_active(false);  // 미리보기 타일만 남기고 요청을 멈춘다 (#485)
  // 2. 별칭·보이는 뷰
  activate(tab);
  sync_view_settings(tab, tool);
  view_->blockSignals(false);
  document_stack_->setCurrentWidget(view_);
  view_->set_active(true);
  // 3. 떠 있는 막대를 새 뷰 위로. 선택 막대·되돌리기 안내는 옛 탭의 것이라 숨긴다
  for (QWidget* overlay : std::initializer_list<QWidget*>{view_bar_, tool_strip_,
                                                          selection_toolbar_, undo_notice_}) {
    if (overlay == nullptr) continue;
    overlay->setParent(view_->viewport());
    overlay->hide();
  }
  if (selection_toolbar_timer_ != nullptr) selection_toolbar_timer_->stop();
  // 4. 공유 패널을 그 탭의 것으로
  if (session_->has_document()) {
    thumbnail_panel_->set_document(session_->handle(), dispatcher_);
    page_grid_->set_document(session_->handle(), dispatcher_);
    thumbnail_panel_->set_current_page(std::max(0, view_->current_page()));
    page_grid_->set_current_page(std::max(0, view_->current_page()));
  } else {
    thumbnail_panel_->clear_document();
    page_grid_->clear_document();
  }
  outline_panel_->set_outline(tab.outline, tab.outline_view);
  annotation_panel_->set_index(annotation_index_);
  right_panel_->cards()->set_index(annotation_index_);
  {
    const QSignalBlocker blocker(search_panel_->line_edit());
    search_panel_->line_edit()->setText(tab.search_query);
  }
  refresh_search_results();
  update_search_status();
  // 5. 창 상태
  const int pages = session_->has_document() ? session_->handle().info().page_count : 0;
  page_spin_->setRange(1, std::max(1, pages));
  page_spin_->setEnabled(pages > 0);
  page_total_label_->setText(pages > 0 ? tr("/ %1").arg(pages) : QString());
  if (pages <= 0) set_document_status(tr("No document"));
  update_title();
  update_edit_actions();
  update_history();
  update_print_action();
  update_outline_editing();
  update_tool_state(view_->tool());
  apply_right_panel();
  update_properties_panel();
  on_current_page_changed(view_->current_page());
  place_tool_strip();
  place_view_bar();
  top_bar_->set_save_busy(tab.saving);
  // 6. 안 보는 동안 미룬 일 (문서 바뀜·편집 실패·가져오기 — 일어난 순서대로)
  const std::vector<std::function<void()>> work = std::exchange(tab.deferred, {});
  for (std::size_t i = 0; i < work.size(); ++i) {
    if (tab_ != &tab) {  // 미룬 일이 다른 탭으로 바꿨다 — 나머지는 이 탭을 다시 볼 때 (드묾)
      tab.deferred.insert(tab.deferred.begin(), work.begin() + static_cast<std::ptrdiff_t>(i),
                          work.end());
      break;
    }
    if (work[i]) {
      work[i]();
    } else {
      on_edit_state_changed();
    }
  }
  // 렌더 자식: 돌아온 탭은 다시 붙이고, 오래 안 본 탭의 것은 뗀다 (#485)
  ensure_tab_render_process(*tab_);
  keep_recent_render_processes();
  update_tab_bar();
  view_->setFocus();
}

void MainWindow::activate(Tab& tab) {
  tab.last_active = ++activation_counter_;
  tab_ = &tab;
  session_ = &tab.session;
  view_ = tab.view;
  edit_ = tab.edit.get();
  annotation_index_ = tab.annotation_index.get();
}

// 탭 하나의 신호를 창에 잇는다 (#481). 같은 신호의 연결 순서는 탭을 나누기 전 생성자·
// build_annotation_ui·build_tool_strip 의 순서 그대로다 (Qt 는 연결 순서로 부른다). 처리기 안의
// 별칭(view_·edit_·tab_)은 지금 탭의 것이다 (#483): 안 보는 탭의 뷰는 신호를 막아 두고(make_tab),
// 스크롤바·색인·편집·가져오기·복구 타이머는 탭 포인터 tp 로 가른다 — 그 탭에서 할 일은 바로,
// 화면(뷰·공유 패널)을 건드리는 일은 run_for_tab 으로 그 탭을 볼 때
void MainWindow::connect_tab(Tab& tab) {
  Tab* const tp = &tab;
  connect(tab.view, &DocumentView::redaction_marks_changed, this,
          &MainWindow::on_redaction_marks_changed);

  connect(tab.view, &DocumentView::tool_changed, this, [this](AnnotationTool tool) {
    tool_strip_->set_tool(tool);
    update_color_icon();        // 텍스트 상자 도구는 글자 색을 보인다 (#390)
    update_property_buttons();  // 두께·불투명도·크기도 그 도구의 기본값
    place_tool_strip();         // 텍스트 도구면 글자 크기 칸이 더해진다
  });

  connect(tab.view, &DocumentView::selection_changed, this,
          &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::annotation_selected, this,
          &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::annotation_reselected, this,
          &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::zoom_changed, this, &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::tool_changed, this, &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::text_box_selected, this,
          &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::text_box_reselected, this,
          &MainWindow::schedule_selection_toolbar);
  connect(tab.view, &DocumentView::text_line_selected, this,
          &MainWindow::schedule_selection_toolbar);
  // 스크롤·편집 중에는 숨겼다가 멈추면 다시 띄운다 (시안). 스크롤바는 뷰 안에서도 쓰이므로 신호를
  // 막지 않고 여기서 거른다
  connect(tab.view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this, tp] {
    if (tp == tab_) schedule_selection_toolbar();
  });
  connect(tab.view->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this, tp] {
    if (tp == tab_) schedule_selection_toolbar();
  });
  connect(tab.edit.get(), &EditController::state_changed, this, [this, tp] {
    if (tp == tab_) schedule_selection_toolbar();
  });

  connect(tab.annotation_index.get(), &AnnotationIndex::changed, this, [this, tp] {
    // 스레드(답글 수·상태)가 바뀌었다: 고른 주석의 속성·상태 메뉴를 다시 채운다
    if (tp == tab_ && view_->selected_annotation()) {
      update_properties_panel();
      sync_review_state_menu();
    }
  });

  connect(tab.image_import, &ImageBatchImport::progress, this, [this, tp](int done, int total) {
    if (tp == tab_ && total > 1)
      show_transient(tr("Reading images… %1/%2").arg(done).arg(total));
  });
  connect(tab.image_import, &ImageBatchImport::finished, this,
          [this, tp] { run_for_tab(*tp, [this] { on_image_import_finished(); }); });

  // 문서 바뀜: 세대·복구·비교 창은 그 탭에 바로, 뷰·패널 무효화는 그 탭을 볼 때
  connect(tab.edit.get(), &EditController::document_changed, this,
          [this, tp](const engine::ChangeSet& change) {
            tp->edit_generation = ++generation_counter_;
            schedule_recovery(*tp);                                   // (#379)
            if (tp->compare_dialog) tp->compare_dialog->set_stale();  // (#344) 새로 고침 안내
            run_for_tab(*tp, [this, change] { on_document_changed(change); });
          });
  connect(tab.view, &DocumentView::markup_requested, this, &MainWindow::on_markup_requested);
  connect(tab.view, &DocumentView::note_requested, this, &MainWindow::on_note_requested);
  connect(tab.view, &DocumentView::text_requested, this, &MainWindow::on_text_requested);
  connect(tab.view, &DocumentView::text_box_selected, this, &MainWindow::on_text_box_selected);
  connect(tab.view, &DocumentView::text_box_reselected, this,
          [this](const DocumentView::SelectedTextBox&) {
            update_edit_actions();
            update_property_buttons();
          });
  connect(tab.view, &DocumentView::text_move_requested, this, &MainWindow::on_text_move_requested);
  connect(tab.view, &DocumentView::annotation_move_requested, this,
          &MainWindow::on_annotation_move_requested);
  connect(tab.view, &DocumentView::annotation_nudge_requested, this,
          &MainWindow::on_annotation_nudge_requested);
  connect(tab.view, &DocumentView::text_delete_requested, this,
          &MainWindow::on_text_delete_requested);
  connect(tab.view, &DocumentView::text_edit_requested, this, &MainWindow::on_text_edit_requested);
  // 문서 위 편집기 (#342): 대상이 사라져 뷰가 닫았다 — 확정하지 않는다
  connect(tab.view, &DocumentView::inline_editor_discarded, this,
          [tp] { tp->inline_edit.reset(); });
  // 다른 편집(쪽·서식·실행 취소…) 앞에서 열린 편집기를 확정한다. 확정 명령을 시작했으면 이번
  // 요청은 하지 않는다 — 그 대상(줄 id·실행 취소 대상)이 확정으로 바뀐다
  tab.edit->set_before_run([this, tp] {
    if (tp != tab_ || tp->committing_inline || !tp->inline_edit) return true;
    const InlineSettle result = settle_inline_edit();
    if (result == InlineSettle::kCommitted)
      show_transient(tr("Applied the text you were editing. Try again"));
    return result == InlineSettle::kNone;
  });
  connect(tab.view, &DocumentView::image_requested, this, &MainWindow::on_image_requested);
  connect(tab.view, &DocumentView::object_resize_requested, this,
          &MainWindow::on_object_resize_requested);
  connect(tab.view, &DocumentView::text_width_requested, this,
          &MainWindow::on_text_width_requested);
  connect(tab.view, &DocumentView::object_nudge_requested, this,
          &MainWindow::on_object_nudge_requested);
  connect(tab.view, &DocumentView::locked_object_edit_attempted, this,
          &MainWindow::explain_locked_object);
  connect(tab.view, &DocumentView::text_line_selected, this, &MainWindow::on_text_line_selected);
  connect(tab.view, &DocumentView::text_line_edit_requested, this,
          &MainWindow::on_text_line_edit_requested);
  connect(tab.view, &DocumentView::text_line_delete_requested, this,
          &MainWindow::on_text_line_delete_requested);
  connect(tab.view, &DocumentView::text_line_move_requested, this,
          [this](int page, const QString& id, onpdf::Point delta) {
            run_text_line_move(page, id.toStdString(), delta, false);
          });
  connect(tab.view, &DocumentView::text_line_nudge_requested, this,
          &MainWindow::on_text_line_nudge_requested);
  connect(tab.view, &DocumentView::text_paragraph_edit_requested, this,
          &MainWindow::on_text_paragraph_edit_requested);
  connect(tab.view, &DocumentView::form_field_clicked, this, &MainWindow::on_form_field_clicked);
  connect(tab.view, &DocumentView::form_text_committed, this, &MainWindow::on_form_text_committed);
  connect(tab.view, &DocumentView::ink_requested, this, &MainWindow::on_ink_requested);
  connect(tab.view, &DocumentView::shape_requested, this, &MainWindow::on_shape_requested);
  connect(tab.view, &DocumentView::freetext_requested, this,
          &MainWindow::on_freetext_requested);  // (#390)
  connect(tab.view, &DocumentView::annotation_resize_requested, this,
          &MainWindow::on_annotation_resize_requested);
  connect(tab.view, &DocumentView::line_requested, this, &MainWindow::on_line_requested);  // (#391)
  connect(tab.view, &DocumentView::stamp_requested, this,
          &MainWindow::on_stamp_requested);  // (#392)
  connect(tab.view, &DocumentView::snapshot_requested, this,
          &MainWindow::on_snapshot_requested);  // (#395)
  connect(tab.view, &DocumentView::line_endpoints_requested, this,
          &MainWindow::on_line_endpoints_requested);
  connect(tab.view, &DocumentView::annotation_selected, this, &MainWindow::on_annotation_selected);
  connect(tab.view, &DocumentView::tool_changed, this, &MainWindow::update_tool_state);
  connect(tab.view, &DocumentView::select_tool_requested, this, [this] {
    if (tool_actions_[0] != nullptr) tool_actions_[0]->trigger();
  });
  // 편집 뒤 자동 재선택: 버튼·메뉴만 맞추고 상태 표시줄 안내("다시 만들었습니다" 등)는 그대로 둔다
  connect(tab.view, &DocumentView::annotation_reselected, this,
          [this](const engine::AnnotationInfo&) {
    update_edit_actions();
    update_property_buttons();
  });
  connect(tab.view, &DocumentView::annotation_edit_requested, this,
          &MainWindow::on_annotation_edit_requested);
  connect(tab.view, &DocumentView::annotation_delete_requested, this,
          [this](int, const QString&) { delete_selected_annotation(); });
  // 지우개 (#330): 권한은 도구가, 실행 중인 편집은 annotation_edits_allowed_ 가 막는다
  connect(tab.view, &DocumentView::annotation_erase_requested, this,
          [this](int page, const QString& id) { delete_annotation(page, id.toStdString()); });
  connect(tab.view, &DocumentView::erase_refused, this,
          [this] { show_transient(tr("Links and form fields cannot be erased")); });
  connect(tab.view, &DocumentView::ink_erase_requested, this, &MainWindow::on_ink_erase_requested);
  connect(tab.edit.get(), &EditController::state_changed, this, [this, tp] {
    if (tp == tab_) {
      on_edit_state_changed();
      return;
    }
    // 안 보는 탭: 복구·폼 대기열 표시·수정 점만 그 탭에, 나머지(재선택·대기열·제목)는 볼 때 한 번
    update_recovery(*tp);
    if (!tp->edit->busy()) tp->form_in_flight = false;
    run_for_tab(*tp, {});
    update_tab_bar();
  });
  connect(tab.edit.get(), &EditController::failed, this,
          [this, tp](onpdf::ErrorCode code, const QString& message) {
            run_for_tab(*tp, [this, code, message] { on_edit_failed(code, message); });
          });
  // 이력 점프 (#347): 여러 단계면 진행과 결과를 상태 표시줄에
  connect(tab.edit.get(), &EditController::jump_progress, this,
          [this, tp](int done, int total, bool undo) {
    if (tp != tab_) return;  // 안 보는 탭의 진행 문구는 띄우지 않는다
    tab_->jump_message = undo ? tr("Undoing… %1/%2").arg(done).arg(total)
                         : tr("Redoing… %1/%2").arg(done).arg(total);
    statusBar()->showMessage(tab_->jump_message);  // 시간 제한 없음: 끝나면 state_changed 가 지운다
    selection_status_shown_ = false;
  });
  connect(tab.edit.get(), &EditController::jump_finished, this,
          [this, tp](int done, int total, bool undo) {
    if (tp != tab_ || total < 2) return;  // 한 단계는 실행 취소·다시 실행처럼 조용히
    if (done < total) return;  // 중간 실패: failed 안내가 진행 문구를 이미 덮었다
    show_transient(undo ? tr("%n step(s) undone", nullptr, done)
                        : tr("%n step(s) redone", nullptr, done));
  });

  // 열기 (#483): 숨은 새 탭이면 막대에 넣고, 그 탭을 보이고 나서 처리한다 (사용자가 부탁한 열기다)
  // 다른 탭으로 바꿔야 하면 떠 있는 모달 대화상자(저장 질문 등)가 닫힌 뒤에 한다 (리뷰 C1) — 그
  // 사이 다른 파일을 열면 여는 탭은 버려지고 find_tab 이 nullptr
  connect(&tab.session, &DocumentSession::opened, this, [this, tp](const QString& path, int pages) {
    const auto finish = [this, id = tp->id, path, pages] {
      Tab* t = find_tab(id);
      if (t == nullptr) {
        schedule_next_open();
        return;
      }
      Tab* empty = nullptr;  // 새 탭 옆에 남을 빈 탭 (보던 문서를 그사이 닫았다)
      if (t == opening_tab_.get()) {
        if (!tab_->session.has_document() && tab_->opening_path.isEmpty()) empty = tab_;
        adopt_opening_tab();
      }
      if (t != tab_) activate_tab(*t, true);
      if (empty != nullptr && empty != tab_) retire_tab(take_tab(*empty));
      on_opened(path, pages);
      schedule_next_open();  // (#484)
    };
    if (tp == tab_) {
      finish();
    } else {
      after_modal(finish);
    }
  });
  connect(&tab.session, &DocumentSession::password_required, this, [this, tp](const QString& path) {
    const auto ask = [this, id = tp->id, path] {
      Tab* t = find_tab(id);
      if (t == nullptr) {
        schedule_next_open();
        return;
      }
      if (t != tab_ && t != opening_tab_.get()) activate_tab(*t, true);
      on_password_required(*t, path);
    };
    if (tp == tab_) {
      ask();
    } else {
      after_modal(ask);
    }
  });
  connect(&tab.session, &DocumentSession::open_failed, this,
          [this, tp](const QString& path, const QString& message) {
            on_open_failed(*tp, path, message);
          });
  connect(&tab.session, &DocumentSession::render_process_restarted, this,
          [this, tp](int page, const QString& reason) {
            on_render_process_restarted(*tp, page, reason);  // (#137) 안 보는 탭은 파일 이름
          });
  connect(&tab.session, &DocumentSession::render_process_unavailable, this,
          &MainWindow::on_render_process_unavailable);
  connect(tab.view, &DocumentView::current_page_changed, this,
          &MainWindow::on_current_page_changed);
  connect(tab.view, &DocumentView::current_page_changed, this,
          [this](int page) { set_action(QStringLiteral("render p.%1").arg(page + 1)); });  // (#131)
  connect(tab.view, &DocumentView::zoom_changed, this, &MainWindow::on_zoom_changed);
  connect(tab.view, &DocumentView::first_view_rendered, this, &MainWindow::on_first_view_rendered);

  connect(tab.recovery_timer, &QTimer::timeout, this, [this, tp] { write_recovery(*tp); });

  connect(tab.view, &DocumentView::tiles_changed, this, [this] {
    if (!status_timer_->isActive()) status_timer_->start();
  });

  connect(tab.view, &DocumentView::page_refused, this, &MainWindow::on_page_refused);
  connect(tab.view, &DocumentView::tool_blocked, this, &MainWindow::on_tool_blocked);
  connect(tab.view, &DocumentView::selection_changed, this, [this] { update_edit_actions(); });
  connect(tab.view, &DocumentView::link_activated, this, &MainWindow::on_link_activated);
  connect(tab.view, &DocumentView::link_hovered, this, &MainWindow::on_link_hovered);

  connect(tab.view, &DocumentView::context_menu_requested, this, &MainWindow::on_view_context_menu);

  connect(tab.view->verticalScrollBar(), &QScrollBar::valueChanged, this, [this, tp] {
    // 스로틀: 진행 중이면 다시 시작하지 않는다 → 연속(관성) 스크롤 중에도 100ms 마다 갱신
    if (tp == tab_ && sidebar_->isVisible() && sidebar_->currentWidget() == outline_panel_ &&
        !outline_highlight_timer_->isActive()) {
      outline_highlight_timer_->start();
    }
  });
}

// 지금 탭의 편집 상태가 바뀌었다: 대기열을 흘리고 고칠 것을 다시 고르고 창을 맞춘다
void MainWindow::on_edit_state_changed() {
  if (edit_->busy()) set_action(QStringLiteral("edit"));  // (#131)
  if (!edit_->busy() && !tab_->jump_message.isEmpty()) {
    // 점프가 끝났거나 그 사이 문서가 바뀌어 결과가 버려졌다 (#347): 진행 문구를 남기지 않는다
    if (statusBar()->currentMessage() == tab_->jump_message) statusBar()->clearMessage();
    tab_->jump_message.clear();
  }
  update_recovery(*tab_);  // (#379)
  update_edit_actions();
  update_history();
  update_title();
  announce_line_edit();
  (void)announce_replace(false);                      // (#467)
  if (tab_->annotation_move_reselect && !edit_->busy()) {  // (#217)
    const AnnotationMoveReselect r =
        std::exchange(tab_->annotation_move_reselect, std::nullopt).value();
    view_->reselect_annotation(r.page, r.command->annotation_id());
  }
  if (tab_->reply_reselect && !edit_->busy()) {  // (#389): "#index" 부모가 NM 을 받았다
    const ReplyReselect r = std::exchange(tab_->reply_reselect, std::nullopt).value();
    const std::string parent = r.parent_id();
    const auto selected = view_->selected_annotation();
    if (!parent.empty() && (!selected || selected->id != parent))
      view_->reselect_annotation(r.page, parent);
  }
  if (tab_->freetext_reselect && !edit_->busy()) {  // (#390): 새 상자 / NM 을 받은 상자를 고른다
    const ReplyReselect r = std::exchange(tab_->freetext_reselect, std::nullopt).value();
    const std::string id = r.parent_id();
    const auto selected = view_->selected_annotation();
    if (!id.empty() && (!selected || selected->id != id)) view_->reselect_annotation(r.page, id);
  }
  if (tab_->line_reselect && !edit_->busy()) {  // (#391): NM 을 받은 "#index" 선
    const ReplyReselect r = std::exchange(tab_->line_reselect, std::nullopt).value();
    const std::string id = r.parent_id();
    const auto selected = view_->selected_annotation();
    if (!id.empty() && (!selected || selected->id != id)) view_->reselect_annotation(r.page, id);
  }
  if (tab_->stamp_reselect && !edit_->busy()) {  // (#392): 새 도장 / NM 을 받은 도장
    const ReplyReselect r = std::exchange(tab_->stamp_reselect, std::nullopt).value();
    const std::string id = r.parent_id();
    const auto selected = view_->selected_annotation();
    if (!id.empty() && (!selected || selected->id != id)) view_->reselect_annotation(r.page, id);
  }
  flush_pending_nudge();
  if (!edit_->busy()) tab_->form_in_flight = false;
  flush_form_commands();
  flush_bookmark_renames();  // (#264)
}

namespace {
// 명령의 고정 이름: 팔레트의 최근 사용과 테스트가 쓴다 (#328). 번역·단축키와 무관하다
void name_action(QAction* action, const char* id) {
  action->setObjectName(QLatin1String(id));
}
// 팔레트 둘째 줄 설명 (statusTip 은 권한이 없을 때 이유로 덮인다)
void set_hint(QAction* action, const QString& hint) {
  action->setProperty(kPaletteHintProperty, hint);
}
}  // namespace

void MainWindow::build_menus() {
  QMenu* file = menuBar()->addMenu(tr("&File"));
  // 새 PDF (#351): 빈 쪽 또는 이미지로. 저장 위치를 먼저 고르고 만든 파일을 연다
  new_document_action_ = file->addAction(tr("&New PDF..."), this, [this] { on_new_document(); });
  new_document_action_->setShortcut(design::shortcut(design::Shortcut::kNewDocument));
  new_document_action_->setStatusTip(tr("Create a PDF with blank pages or from image files"));
  name_action(new_document_action_, "new_document");
  set_hint(new_document_action_, new_document_action_->statusTip());
  QAction* open =
      file->addAction(tr("&Open..."), QKeySequence::Open, this, &MainWindow::on_open_action);
  recent_menu_ = file->addMenu(tr("Open &Recent"));  // (#129)
  recent_menu_->setObjectName(QStringLiteral("recent_menu"));
  connect(recent_menu_, &QMenu::aboutToShow, this, &MainWindow::rebuild_recent_menu);
  rebuild_recent_menu();
  open->setStatusTip(tr("Open a PDF file"));
  name_action(open, "open");
  set_hint(open, tr("Open a PDF file"));
  // 문서 탭 (#483): 지금 탭을 닫는다 (마지막 탭이면 시작 화면)
  close_tab_action_ = file->addAction(tr("&Close Tab"), this, [this] { close_tab(*tab_); });
  close_tab_action_->setShortcuts(design::shortcuts(design::Shortcut::kCloseTab));
  name_action(close_tab_action_, "close_tab");
  close_tab_action_->setStatusTip(tr("Close the current document"));
  set_hint(close_tab_action_, close_tab_action_->statusTip());
  close_tab_action_->setEnabled(false);
  // 닫은 탭 다시 열기 (#486)
  reopen_closed_tab_action_ =
      file->addAction(tr("Reopen Closed Tab"), this, &MainWindow::reopen_closed_tab);
  reopen_closed_tab_action_->setShortcut(design::shortcut(design::Shortcut::kReopenClosedTab));
  name_action(reopen_closed_tab_action_, "reopen_closed_tab");
  reopen_closed_tab_action_->setStatusTip(tr("Open the most recently closed document again"));
  set_hint(reopen_closed_tab_action_, reopen_closed_tab_action_->statusTip());
  reopen_closed_tab_action_->setEnabled(false);
  save_action_ = file->addAction(tr("&Save"), QKeySequence::Save, this, &MainWindow::on_save);
  save_as_action_ =
      file->addAction(tr("Save &As..."), QKeySequence::SaveAs, this, &MainWindow::on_save_as);
  name_action(save_action_, "save");
  name_action(save_as_action_, "save_as");
  // 원본 백업·되돌리기 (#315): 처음 덮어써 저장할 때 원래 파일을 한 벌 남겨 둔다
  revert_action_ =
      file->addAction(tr("Re&vert to Original..."), this, &MainWindow::on_revert_action);
  revert_action_->setObjectName(QStringLiteral("revert_original"));
  revert_action_->setStatusTip(
      tr("Put back the file as it was before you first saved over it, from the backup copy"));
  set_hint(revert_action_, revert_action_->statusTip());
  revert_action_->setEnabled(false);
  file->addSeparator();
  merge_action_ = file->addAction(tr("&Merge..."), this, &MainWindow::on_merge_action);
  merge_action_->setStatusTip(
      tr("Combine several PDFs into one file (keeps the first document's outline and forms)"));
  name_action(merge_action_, "merge");
  set_hint(merge_action_, merge_action_->statusTip());
  split_action_ = file->addAction(tr("Spli&t..."), this, &MainWindow::on_split_action);
  split_action_->setStatusTip(tr("Split the current document every N pages"));
  name_action(split_action_, "split");
  set_hint(split_action_, split_action_->statusTip());
  split_action_->setEnabled(false);
  export_pages_action_ =
      file->addAction(tr("Export Pages as &Images..."), this, &MainWindow::on_export_page_images);
  name_action(export_pages_action_, "export_page_images");
  set_hint(export_pages_action_, tr("Save pages as PNG or JPEG files"));
  export_pages_action_->setEnabled(false);
  compress_action_ =
      file->addAction(tr("Reduce File Si&ze..."), this, &MainWindow::on_compress_action);
  name_action(compress_action_, "compress_document");
  compress_action_->setStatusTip(
      tr("Save a smaller copy with downsampled images (the original file is not changed)"));
  set_hint(compress_action_, compress_action_->statusTip());
  compress_action_->setEnabled(false);
  repair_action_ =
      file->addAction(tr("Save a Repaired Cop&y..."), this, &MainWindow::on_repair_action);
  repair_action_->setObjectName(QStringLiteral("repair_action"));
  repair_action_->setStatusTip(
      tr("Rewrite a damaged document into a clean copy (the original file is not changed)"));
  set_hint(repair_action_, repair_action_->statusTip());
  repair_action_->setEnabled(false);
  file->addSeparator();
  security_action_ =
      file->addAction(tr("Document Sec&urity..."), this, &MainWindow::on_security_action);
  security_action_->setObjectName(QStringLiteral("security_action"));
  security_action_->setStatusTip(tr("Set, change or remove the document's passwords"));
  set_hint(security_action_, security_action_->statusTip());
  security_action_->setEnabled(false);
  file->addSeparator();
  print_action_ =
      file->addAction(tr("&Print..."), QKeySequence::Print, this, &MainWindow::on_print);
  name_action(print_action_, "print");
  print_action_->setEnabled(false);
  file->addSeparator();
  // 종료는 창 닫기로: closeEvent 에서 저장 확인을 거친다 (마지막 창이 닫히면 앱이 끝난다)
  QAction* quit = file->addAction(tr("&Quit"), design::shortcut(design::Shortcut::kQuit), this,
                                  &QWidget::close);
  quit->setMenuRole(QAction::QuitRole);
  name_action(quit, "quit");

  QMenu* edit = menuBar()->addMenu(tr("&Edit"));
  undo_action_ = edit->addAction(tr("&Undo"), QKeySequence::Undo, this, [this] {
    // 처음 선택 없던 라디오 그룹의 첫 선택: PDFium 이 해제를 지원하지 않아 문서는 그대로다 (#51)
    const auto target = edit_->undo_command();
    const auto* radio = dynamic_cast<const edit::SetFormCheckedCommand*>(target.get());
    if (edit_->undo() && radio != nullptr && !radio->undoable()) {
      show_transient(tr("Radio buttons cannot be deselected, so the first choice stays"));
    }
  });
  redo_action_ = edit->addAction(tr("&Redo"), QKeySequence::Redo, this, [this] { edit_->redo(); });
  name_action(undo_action_, "undo");
  name_action(redo_action_, "redo");
  // 실행 취소 이력 (#347): 편집 탭 오른쪽 자리의 목록에서 한 시점으로 돌아간다
  undo_history_action_ =
      edit->addAction(tr("Undo &History…"), this, [this] { show_undo_history(); });
  name_action(undo_history_action_, "undo_history");
  undo_history_action_->setStatusTip(tr("Go back to any point in the list of edits"));
  set_hint(undo_history_action_, undo_history_action_->statusTip());
  undo_history_action_->setEnabled(false);
  edit->addSeparator();
  // 잘라내기 (#328): OnPdf 텍스트 상자만 — 다른 프로그램의 글은 줄 수정으로 지운다
  cut_action_ =
      edit->addAction(tr("Cu&t"), QKeySequence::Cut, this, [this] { cut_selected_text_box(); });
  name_action(cut_action_, "cut");
  set_hint(cut_action_, tr("Copy the selected text box and remove it from the page"));
  cut_action_->setEnabled(false);
  copy_action_ = edit->addAction(tr("&Copy"), QKeySequence::Copy, this, &MainWindow::on_copy);
  name_action(copy_action_, "copy");
  copy_action_->setEnabled(false);
  paste_action_ =
      edit->addAction(tr("&Paste"), QKeySequence::Paste, this, [this] { paste_clipboard(); });
  name_action(paste_action_, "paste_image");
  paste_action_->setStatusTip(
      tr("Place the clipboard image or text at the center of the current page"));
  set_hint(paste_action_, paste_action_->statusTip());
  select_all_action_ = edit->addAction(tr("Select &All on Page"), QKeySequence::SelectAll, this,
                                       &MainWindow::on_select_all);
  name_action(select_all_action_, "select_all");
  // 문단 선택 (#248): 텍스트 도구로 고른 줄이 문단에 속하면 문단 전체로 (세 번 클릭과 같다)
  select_paragraph_action_ = edit->addAction(tr("Select &Paragraph"), this, [this] {
    if (!view_->select_paragraph())
      show_transient(tr("Select a line that belongs to a paragraph with the text tool first"));
  });
  select_paragraph_action_->setObjectName(QStringLiteral("select_paragraph"));
  build_object_menus(edit);  // 텍스트 ▸ 이미지 ▸ (#331)
  edit->addSeparator();
  // 책갈피 추가 (#256): 지금 보는 자리 — 목차에서 고른 항목의 다음 형제, 없으면 최상위 끝
  add_bookmark_action_ =
      edit->addAction(tr("Add &Bookmark"), this, [this] { outline_panel_->add_at_selection(); });
  add_bookmark_action_->setObjectName(QStringLiteral("add_bookmark"));
  add_bookmark_action_->setShortcut(design::shortcut(design::Shortcut::kAddBookmark));
  add_bookmark_action_->setEnabled(false);
  edit->addSeparator();
  name_action(edit->addAction(tr("&Find..."), QKeySequence::Find, this, &MainWindow::open_find),
              "find");
  QAction* replace_action =
      edit->addAction(tr("Find and R&eplace..."), this, &MainWindow::open_replace);
  replace_action->setShortcut(design::shortcut(design::Shortcut::kReplace));
  name_action(replace_action, "find_replace");  // (#467)
  find_next_action_ =
      edit->addAction(tr("Find &Next"), QKeySequence::FindNext, this, &MainWindow::on_find_next);
  find_previous_action_ = edit->addAction(tr("Find &Previous"), QKeySequence::FindPrevious, this,
                                          &MainWindow::on_find_previous);
  name_action(find_next_action_, "find_next");
  name_action(find_previous_action_, "find_previous");
  edit->addSeparator();
  command_palette_action_ = edit->addAction(tr("Co&mmand Palette..."),
                                            design::shortcut(design::Shortcut::kCommandPalette),
                                            this, [this] { open_command_palette(); });
  command_palette_action_->setObjectName(QStringLiteral("command_palette_action"));
  command_palette_action_->setStatusTip(tr("Find and run any menu or toolbar command by name"));
  preferences_action_ = edit->addAction(tr("&Preferences..."), QKeySequence::Preferences, this,
                                        &MainWindow::open_preferences);  // (#129)
  preferences_action_->setObjectName(QStringLiteral("preferences"));
  preferences_action_->setMenuRole(QAction::PreferencesRole);  // macOS 는 앱 메뉴 ⌘,
  if (preferences_action_->shortcut().isEmpty())  // Windows·Linux 에는 표준 키가 없다 → Ctrl+,
    preferences_action_->setShortcut(design::shortcut(design::Shortcut::kPreferences));

  QMenu* page = menuBar()->addMenu(tr("&Page"));
  rotate_cw_action_ =
      page->addAction(tr("Rotate &Right"), design::shortcut(design::Shortcut::kRotateRight), this,
                      [this] { rotate_current_page(1); });
  rotate_ccw_action_ =
      page->addAction(tr("Rotate &Left"), design::shortcut(design::Shortcut::kRotateLeft), this,
                      [this] { rotate_current_page(3); });
  name_action(rotate_cw_action_, "rotate_right");
  name_action(rotate_ccw_action_, "rotate_left");
  set_hint(rotate_cw_action_, tr("Turn the current page 90° to the right"));
  set_hint(rotate_ccw_action_, tr("Turn the current page 90° to the left"));
  page->addSeparator();
  // Delete 단축키는 썸네일 목록이 직접 처리한다 (목록 밖에서는 현재 쪽). 메뉴에 단축키를 두면
  // 목록의 키와 겹친다
  delete_pages_action_ =
      page->addAction(tr("&Delete Pages"), this, [this] { delete_pages(target_pages()); });
  move_up_action_ = page->addAction(tr("Move &Up"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Up),
                                    this, [this] { move_selection(-1); });
  move_down_action_ =
      page->addAction(tr("Move Do&wn"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Down), this,
                      [this] { move_selection(+1); });
  page->addSeparator();
  insert_pages_action_ =
      page->addAction(tr("&Insert Pages from File..."), this, &MainWindow::on_insert_pages_action);
  name_action(delete_pages_action_, "delete_pages");
  name_action(move_up_action_, "move_up");
  name_action(move_down_action_, "move_down");
  name_action(insert_pages_action_, "insert_pages");
  set_hint(delete_pages_action_, tr("Delete the selected pages (undo brings them back)"));
  set_hint(insert_pages_action_,
           tr("Add the pages of another PDF, or images as new pages, after the current page"));
  // 쪽 추출 (#313): 고른 쪽만 새 PDF 로 (원본 불변)
  extract_pages_action_ = page->addAction(tr("E&xtract Pages..."), this,
                                          [this] { on_extract_pages_action(target_pages()); });
  extract_pages_action_->setObjectName(QStringLiteral("extract_pages"));
  extract_pages_action_->setStatusTip(tr("Save the selected pages as a new PDF"));
  set_hint(extract_pages_action_, extract_pages_action_->statusTip());
  extract_pages_action_->setEnabled(false);
  // 쪽 복제·빈 쪽 (#336). 단축키 없음 (⌘D 는 macOS 책갈피)
  duplicate_pages_action_ =
      page->addAction(tr("D&uplicate Pages"), this, [this] { duplicate_pages(target_pages()); });
  name_action(duplicate_pages_action_, "duplicate_pages");
  set_hint(duplicate_pages_action_, tr("Copy the selected pages and put each copy after its page"));
  insert_blank_page_action_ = page->addAction(tr("Insert &Blank Page"), this, [this] {
    const std::vector<int> targets = target_pages();
    insert_blank_page(targets.empty() ? std::max(0, view_->current_page()) + 1
                                      : targets.back() + 1);
  });
  name_action(insert_blank_page_action_, "insert_blank_page");
  set_hint(insert_blank_page_action_,
           tr("Add an empty page the size of the page before it, after the selected pages"));
  page->addSeparator();
  // 쪽 꾸밈 (#260): 쪽 번호·머리말·꼬리말·워터마크
  page_decorations_action_ = page->addAction(tr("Page Numbers, Headers && &Watermark..."), this,
                                             &MainWindow::open_page_decorations);
  page_decorations_action_->setObjectName(QStringLiteral("page_decorations_action"));
  set_hint(page_decorations_action_,
           tr("Put page numbers, headers, footers and a text or image watermark on many pages"));
  page_decorations_action_->setEnabled(false);

  QMenu* view = menuBar()->addMenu(tr("&View"));
  view_menu_ = view;
  // 맞춤 두 동작은 지금 맞춤 방식을 체크로 보인다 (직접 배율이면 둘 다 꺼짐, update_view_controls)
  fit_width_action_ =
      view->addAction(design::glyph_icon(design::Glyph::kFitWidth), tr("Fit &Width"),
                      design::shortcut(design::Shortcut::kFitWidth), this,
                      [this] { view_->set_zoom_mode(ZoomMode::kFitWidth); });
  fit_width_action_->setObjectName(QStringLiteral("fit_width"));
  fit_width_action_->setCheckable(true);
  fit_page_action_ = view->addAction(design::glyph_icon(design::Glyph::kFitPage), tr("Fit &Page"),
                                     design::shortcut(design::Shortcut::kFitPage), this,
                                     [this] { view_->set_zoom_mode(ZoomMode::kFitPage); });
  fit_page_action_->setObjectName(QStringLiteral("fit_page"));
  fit_page_action_->setCheckable(true);
  name_action(view->addAction(tr("&Actual Size"), design::shortcut(design::Shortcut::kActualSize),
                              this, [this] { view_->set_zoom(1.0); }),
              "actual_size");
  view->addSeparator();
  zoom_in_action_ = view->addAction(design::glyph_icon(design::Glyph::kZoomIn), tr("Zoom &In"),
                                    QKeySequence::ZoomIn, this, [this] { view_->zoom_in(); });
  zoom_in_action_->setObjectName(QStringLiteral("zoom_in"));
  zoom_out_action_ = view->addAction(design::glyph_icon(design::Glyph::kZoomOut), tr("Zoom &Out"),
                                     QKeySequence::ZoomOut, this, [this] { view_->zoom_out(); });
  zoom_out_action_->setObjectName(QStringLiteral("zoom_out"));
  view->addSeparator();
  // 전체 화면 (UX 계획 2단계): Windows F11, macOS ⌃⌘F — Qt 표준 키가 플랫폼 관례를 안다
  full_screen_action_ =
      view->addAction(design::glyph_icon(design::Glyph::kFullScreen), tr("&Full Screen"),
                      QKeySequence::FullScreen, this, [this](bool on) { set_full_screen(on); });
  full_screen_action_->setObjectName(QStringLiteral("full_screen"));
  full_screen_action_->setCheckable(true);
  view->addSeparator();
  // 두 쪽 보기·어두운 종이 (UX 계획 2단계): 보기 설정이라 다음 실행에도 남는다
  two_page_action_ = view->addAction(tr("&Two-Page View"), this, [this](bool on) {
    view_->set_two_page(on);
    settings_->set_two_page(on);
  });
  two_page_action_->setObjectName(QStringLiteral("two_page"));
  two_page_action_->setCheckable(true);
  two_page_action_->setStatusTip(tr("Show two pages side by side"));
  set_hint(two_page_action_, two_page_action_->statusTip());
  // 한 쪽 보기 (#326): 두 쪽 보기의 반대 — 플로팅 바의 "한 쪽" 버튼이 쓴다
  one_page_action_ = view->addAction(tr("&One-Page View"), this, [this] {
    if (two_page_action_->isChecked()) {
      two_page_action_->trigger();
    } else {
      one_page_action_->setChecked(true);  // 이미 한 쪽: 체크를 지킨다
    }
  });
  one_page_action_->setObjectName(QStringLiteral("one_page"));
  one_page_action_->setCheckable(true);
  one_page_action_->setChecked(true);
  connect(two_page_action_, &QAction::toggled, this, [this](bool on) {
    one_page_action_->setChecked(!on);
    if (status_strip_ != nullptr) status_strip_->set_two_page(on);
  });
  dark_paper_action_ = view->addAction(tr("&Dark Paper"), this, [this](bool on) {
    view_->set_dark_paper(on);
    settings_->set_dark_paper(on);
  });
  dark_paper_action_->setObjectName(QStringLiteral("dark_paper"));
  dark_paper_action_->setCheckable(true);
  dark_paper_action_->setStatusTip(
      tr("Show text and backgrounds dark on screen; pictures keep their colors (printing and "
         "saving are unchanged)"));
  set_hint(dark_paper_action_, dark_paper_action_->statusTip());
  reading_mode_action_ =
      view->addAction(tr("R&eading Mode"), design::shortcut(design::Shortcut::kReadingMode), this,
                      [this](bool on) { set_reading_mode(on); });
  reading_mode_action_->setObjectName(QStringLiteral("reading_mode"));
  reading_mode_action_->setCheckable(true);
  reading_mode_action_->setEnabled(false);  // 문서가 열리면 켠다 (update_title)
  reading_mode_action_->setStatusTip(tr("Hide the panels and tools and show only the document"));
  set_hint(reading_mode_action_, reading_mode_action_->statusTip());
  properties_action_ = view->addAction(tr("P&roperties Panel"), this, [this](bool on) {
    // 지금 탭의 오른쪽 자리를 켜고 끈다 (#334). 보기·페이지 탭에서는 꺼져 있다
    if (!RightPanel::has_content(work_tab_)) return;
    right_visible_[static_cast<int>(work_tab_)] = on;
    settings_->set_right_panel(QLatin1String(work_tab_ == WorkTab::kAnnotate ? "annotate" : "edit"),
                               on);
    apply_right_panel();
  });
  properties_action_->setObjectName(QStringLiteral("properties_panel_toggle"));
  properties_action_->setCheckable(true);
  properties_action_->setShortcut(design::shortcut(design::Shortcut::kToggleProperties));
  properties_action_->setStatusTip(
      tr("Show annotations or the selection's properties on the right"));
  set_hint(properties_action_, properties_action_->statusTip());
  page_organizer_action_ =
      view->addAction(tr("&Organize Pages"), this, [this](bool on) { set_page_organizer(on); });
  page_organizer_action_->setObjectName(QStringLiteral("page_organizer_toggle"));
  page_organizer_action_->setCheckable(true);
  page_organizer_action_->setEnabled(false);
  page_organizer_action_->setStatusTip(
      tr("Show all pages as a grid to reorder, rotate, delete and insert them"));
  set_hint(page_organizer_action_, page_organizer_action_->statusTip());
  page->insertAction(page->actions().value(0), page_organizer_action_);
  // 전후 비교 (#317): 원본과 지금 문서를 나란히
  compare_action_ =
      view->addAction(tr("&Compare with Original"), design::shortcut(design::Shortcut::kCompare),
                      this, [this] { compare_with_original(); });
  compare_action_->setObjectName(QStringLiteral("compare_original"));
  compare_action_->setEnabled(false);
  compare_action_->setStatusTip(
      tr("Show the original file and the current document side by side, page by page"));
  set_hint(compare_action_, compare_action_->statusTip());
  page->insertSeparator(page->actions().value(1));
  // 페이지 탭 다크 쪽 툴바 (#336): 격자에서 고른 쪽에 적용된다 (target_pages). 파일 삽입은 "⋯"
  delete_pages_action_->setIcon(design::glyph_icon(design::Glyph::kDelete));
  insert_pages_action_->setIcon(design::glyph_icon(design::Glyph::kAdd));
  page_organizer_->toolbar()->set_actions(
      {rotate_ccw_action_, rotate_cw_action_, duplicate_pages_action_, extract_pages_action_,
       insert_blank_page_action_, insert_pages_action_, delete_pages_action_});
  // 격자 썸네일 크기 (#336): 상태 바 −/+ 가 이 동작을 따른다
  page->addSeparator();
  thumb_smaller_action_ =
      page->addAction(tr("Smaller Thumbnails"), this, [this] { step_page_thumb(-1); });
  thumb_larger_action_ =
      page->addAction(tr("Larger Thumbnails"), this, [this] { step_page_thumb(+1); });
  name_action(thumb_smaller_action_, "page_thumb_smaller");
  name_action(thumb_larger_action_, "page_thumb_larger");
  set_hint(thumb_smaller_action_, tr("Show smaller page thumbnails in the Pages tab"));
  set_hint(thumb_larger_action_, tr("Show larger page thumbnails in the Pages tab"));
  view->addSeparator();
  // 작업 탭 (#323): 상단 바의 탭과 같은 동작. 단축키는 Ctrl/⌘+Alt+1~4
  {
    QMenu* tabs = view->addMenu(tr("&Work Tab"));
    auto* group = new QActionGroup(this);
    group->setExclusive(true);
    const QString names[kWorkTabCount] = {tr("&View"), tr("&Annotate"), tr("&Edit"), tr("&Pages")};
    const QString tips[kWorkTabCount] = {
        tr("Hide the tools to read"), tr("Show highlight, note, pen and shape tools"),
        tr("Show text, image and redaction tools"),
        tr("Show all pages as a grid to reorder, rotate, delete and insert them")};
    const char* ids[kWorkTabCount] = {"work_tab_view_action", "work_tab_annotate_action",
                                      "work_tab_edit_action", "work_tab_pages_action"};
    const design::Shortcut keys[kWorkTabCount] = {
        design::Shortcut::kWorkTab1, design::Shortcut::kWorkTab2, design::Shortcut::kWorkTab3,
        design::Shortcut::kWorkTab4};
    for (int i = 0; i < kWorkTabCount; ++i) {
      QAction* a = group->addAction(names[i]);
      a->setCheckable(true);
      a->setChecked(i == 0);
      a->setObjectName(QLatin1String(ids[i]));
      a->setStatusTip(tips[i]);
      set_hint(a, tips[i]);
      a->setShortcut(design::shortcut(keys[i]));
      a->setEnabled(false);  // 문서가 열리면 켠다 (update_title)
      connect(a, &QAction::triggered, this, [this, i] { set_work_tab(static_cast<WorkTab>(i)); });
      tabs->addAction(a);
      work_tab_actions_[i] = a;
    }
  }
  view->addSeparator();
  sidebar_action_ =
      view->addAction(tr("&Sidebar"), design::shortcut(design::Shortcut::kToggleSidebar), this,
                      [this](bool checked) {
                        sidebar_->setVisible(checked);
                        search_restore_.reset();
                        store_panel_state();  // 탭별 기억 (#326)
                        if (checked) update_outline_highlight();
                      });
  name_action(sidebar_action_, "sidebar");
  sidebar_action_->setCheckable(true);
  sidebar_action_->setChecked(true);
  // 문서 탭 (#483): 막대의 다음·이전 탭 (끝에서 돌아간다). 탭이 둘 이상일 때 켠다
  view->addSeparator();
  next_tab_action_ = view->addAction(tr("Ne&xt Tab"), this, [this] { switch_tab(1); });
  next_tab_action_->setShortcuts(design::shortcuts(design::Shortcut::kNextTab));
  name_action(next_tab_action_, "next_tab");
  next_tab_action_->setStatusTip(tr("Show the next document tab"));
  set_hint(next_tab_action_, next_tab_action_->statusTip());
  next_tab_action_->setEnabled(false);
  prev_tab_action_ = view->addAction(tr("Pre&vious Tab"), this, [this] { switch_tab(-1); });
  prev_tab_action_->setShortcuts(design::shortcuts(design::Shortcut::kPrevTab));
  name_action(prev_tab_action_, "prev_tab");
  prev_tab_action_->setStatusTip(tr("Show the previous document tab"));
  set_hint(prev_tab_action_, prev_tab_action_->statusTip());
  prev_tab_action_->setEnabled(false);

  QMenu* help = menuBar()->addMenu(tr("&Help"));
  QAction* report_folder = help->addAction(tr("Open &Report Folder"), this,
                                           &MainWindow::open_report_folder);  // (#131)
  report_folder->setObjectName(QStringLiteral("open_report_folder"));
  QAction* about = help->addAction(tr("&About OnPdf"), this, [this] {
    QString text = tr("OnPdf %1 — PDF viewer and editor based on PDFium\nApache License 2.0\n\n"
                      "PDFium %2 · Qt %3")
                       .arg(QApplication::applicationVersion(), pdfium_version(),
                            QString::fromLatin1(qVersion()));
    if (platform::distribution() == platform::Distribution::kAppStore)  // (#360)
      text += QLatin1Char('\n') + tr("Mac App Store edition — updates come from the App Store");
    QMessageBox::about(this, tr("About OnPdf"), text);
  });
  name_action(about, "about");
}

void MainWindow::screenshot_after_render(const QString& png_path) {
  screenshot_path_ = png_path;
  // 어떤 경로로든 렌더가 끝나지 않으면 CI 가 멈추지 않도록 워치독을 둔다
  QTimer::singleShot(15000, this, [this] {
    if (!screenshot_path_.isEmpty()) fail_screenshot(QStringLiteral("timeout"));
  });
}

void MainWindow::fail_screenshot(const QString& reason) {
  qWarning("screenshot failed: %s", qPrintable(reason));
  screenshot_path_.clear();
  QApplication::exit(1);
}

void MainWindow::open_file(const QString& path, const QString& password) {
  open_request({path, password, nullptr, std::nullopt});
}

void MainWindow::open_files(const QStringList& paths) {
  std::vector<OpenRequest> requests;
  for (const QString& path : paths) requests.push_back({path, {}, nullptr, std::nullopt});
  open_many(std::move(requests));
}

void MainWindow::open_request(OpenRequest request) {
  if (queue_active_) {  // 대기열 뒤에 — 앞의 열기를 버리지 않는다 (#484)
    open_queue_.push_back(std::move(request));
    schedule_next_open();
    return;
  }
  start_open(std::move(request));
}

void MainWindow::open_many(std::vector<OpenRequest> requests) {
  for (OpenRequest& request : requests) {
    request.new_tab = true;  // 바꿔 열면 앞의 것(복구본 등)을 버린다 (#486)
    open_queue_.push_back(std::move(request));
  }
  if (open_queue_.empty()) return;
  queue_active_ = true;
  open_next_queued();
}

void MainWindow::open_next_queued() {
  if (!queue_active_ || any_opening()) return;  // 여는 일이 끝나면 다시 온다
  if (open_queue_.empty()) {
    queue_active_ = false;
    return;
  }
  if (worker_stalled()) {  // 멈춘 워커로는 아무것도 못 연다 — 남은 것을 버린다
    open_queue_.clear();
    queue_active_ = false;
    show_stall_warning();
    return;
  }
  OpenRequest next = std::move(open_queue_.front());
  open_queue_.pop_front();
  start_open(std::move(next));
  if (!any_opening()) schedule_next_open();  // 같은 파일이라 그 탭으로 갔다 등 — 바로 다음 것
}

void MainWindow::schedule_next_open() {
  if (queue_active_) QTimer::singleShot(0, this, [this] { open_next_queued(); });
}

bool MainWindow::any_opening() const {
  if (opening_tab_) return true;
  return std::any_of(tabs_.begin(), tabs_.end(),
                     [](const auto& t) { return !t->opening_path.isEmpty(); });
}

void MainWindow::start_open(OpenRequest request) {
  if (worker_stalled()) {  // 워커가 멈춰 있으면 저장도 열기도 못 한다 (#121)
    show_stall_warning();
    return;
  }
  // 같은 파일은 그 탭으로 (#483). 여는 중이면 그 열기를 기다린다. 접근 권한은 그 탭이 쥐고 있다
  if (Tab* same = find_tab(request.path)) {
    if (same->session.has_document() && same != opening_tab_.get()) {
      activate_tab(*same);
      settings_->add_recent(same->session.path());  // 다시 고른 파일은 최근 목록 맨 위로
    }
    return;
  }
  discard_opening_tab();  // 다른 파일을 열던 중이면 마지막 요청이 이긴다
  // 지금 탭이 비었으면(시작 화면) 그 탭에서, 아니면 숨은 새 탭에서 — 아무것도 버리지 않으므로
  // 저장을 묻지 않는다
  if (!session_->has_document() && !document_in_use()) {
    continue_open(*tab_, std::move(request));
    return;
  }
  // 설정 "새 탭으로 열기" 끔 (#486): 지금 탭의 문서를 바꾼다 — 새 탭이 아니라 상한과 무관
  if (!request.new_tab && !settings_->open_in_new_tab() && session_->has_document()) {
    replace_current(std::move(request));
    return;
  }
  // 탭 상한 (#485): 새 탭을 만들지 않는다. 남은 대기열도 같은 까닭으로 열지 못하니 비우고 한 번만
  // 알린다 — 여는 일이 없으므로 대기열도 끝난다
  if (document_tab_count() >= tab_limit_) {
    const int refused = 1 + static_cast<int>(open_queue_.size());
    open_queue_.clear();
    queue_active_ = false;
    show_tab_limit_notice(refused);
    return;
  }
  opening_tab_ = make_tab();
  continue_open(*opening_tab_, std::move(request));
}

void MainWindow::replace_current(OpenRequest request) {
  const TabId id = tab_->id;
  // 리댁션 표시 → 저장 → (continue_open 의) 인쇄·쪽 이미지 확인: 탭 전 한 창 한 문서의 순서
  maybe_save([this, id, request = std::move(request)]() mutable {
    Tab* t = find_tab(id);
    if (t == nullptr || t != tab_ || !t->session.has_document()) return;
    t->replacing_path = marker_path(t->session.path());
    t->replacing_position = t->view->reading_position();
    continue_open(*t, std::move(request));
  });
}

void MainWindow::continue_open(Tab& tab, OpenRequest request) {
  const QString path = request.path;
  if (&tab == tab_) {
    // 같은 탭에서 다시 연다: 인쇄 중이면 먼저 묻는다. 그대로 두면 열지 않고, 취소하고 열기를 고르면
    // 인쇄를 취소한 뒤 연다
    if (tab.print_job && tab.print_job->active() && !confirm_cancel_print_for(path)) {
      show_transient(tr("Not opened because a print job is running"));
      return;
    }
    if (exporting_page_images() && !confirm_cancel_page_images_for(path)) return;  // (#385)
  }
  show_transient(tr("Opening: %1").arg(QFileInfo(path).fileName()));
  tab.print_unlock.reset();
  // 세션 표식 (#131): 여는 중에 죽으면 다음 실행이 어떤 파일이었는지 안다
  SessionMarker marker;
  marker.path = marker_path(path);
  marker.stage = QStringLiteral("opening");
  marker.since = QDateTime::currentDateTime();
  marker.last_action = QStringLiteral("open");
  marker.version = app_version();
  settings_->set_session_marker(marker);  // 탭마다 한 칸 (#484)
  // 권한이 있는 지금 북마크를 만든다 — 여는 중에 죽어도 다음 실행이 다시 열 수 있게 (#360)
  file_access_->remember(marker.path);
  last_action_ = marker.last_action;
  last_action_path_ = marker.path;
  crash::set_last_action("open");
  ensure_render_process(tab);  // (#137)
  tab.backed_up_path.clear();  // 새로 연 파일은 다음 덮어쓰기 저장 때 다시 백업한다 (#315)
  tab.opened_page_count = 0;   // (#344) 열기에 성공하면 채운다
  tab.disk_ids.reset();
  tab.backup_ids.reset();
  tab.opening_path = marker.path;
  tab.opening_position = std::move(request.position);
  tab.pending_access = std::move(request.access);
  tab.opening_recovery = std::move(request.recovery);
  if (tab.opening_recovery) {
    tab.session.open_copy(tab.opening_recovery->file, path);
  } else {
    tab.session.open(path, request.password);
  }
}

void MainWindow::on_open_action() {
  const QString path = QFileDialog::getOpenFileName(this, tr("Open PDF"), start_dir(DirKind::kOpen),
                                                    tr("PDF documents (*.pdf);;All files (*)"));
  if (!path.isEmpty()) open_file(path);
}

void MainWindow::on_opened(const QString& path, int page_count) {
  tab_->output_security.reset();  // 보안 설정은 문서마다 (#181)
  tab_->security_pending = false;
  tab_->recovery_redacted = false;  // (#379)
  const std::optional<recovery::Entry> recovered =
      std::exchange(tab_->opening_recovery, std::nullopt);
  tab_->opening_path.clear();
  const QString replaced = std::exchange(tab_->replacing_path, QString());  // (#486)
  const ReadingPosition replaced_position = std::exchange(tab_->replacing_position, std::nullopt);
  const ReadingPosition go_to = std::exchange(tab_->opening_position, std::nullopt);
  // 바꿔 열었다 (#486): 옛 문서는 닫힌 것 — 그 표식 칸·복구를 지우고 다시 열 수 있게 남긴다
  if (!replaced.isEmpty() && !same_file(replaced, path)) {
    settings_->remove_session_marker(replaced);
    if (!recovered) discard_recovery(*tab_);
    remember_closed(replaced, replaced_position);
  }
  edit_->set_document(page_count > 0 ? session_->handle() : engine::DocumentHandle{});
  update_title();
  statusBar()->clearMessage();  // "여는 중" 임시 메시지가 문서 정보를 가리지 않게
  tab_->pending_form_commands.clear();
  tab_->form_in_flight = false;
  if (page_count > 0 && session_->handle().info().form_type == engine::FormType::kXfaFull) {
    show_transient(tr("XFA forms are not supported (only the AcroForm part is shown)"));
  }
  if (page_count <= 0) {
    tab_->print_unlock.reset();
    settings_->remove_session_marker(marker_path(path));  // (#131) 그 칸만 (#484)
    if (!screenshot_path_.isEmpty()) {
      fail_screenshot(QStringLiteral("no pages"));
      return;
    }
    reset_search();
    discard_print_job();
    discard_page_image_job();
    tab_->print_prefs_applied = false;
    update_print_action();
    tab_->outline_task.cancel();
    tab_->outline_generation = ++generation_counter_;
    tab_->document_generation = ++generation_counter_;
    tab_->pending_insert.reset();
    cancel_image_import();
    thumbnail_panel_->clear_document();
    page_grid_->clear_document();
    annotation_index_->clear_document();
    outline_panel_->set_outline(nullptr);
    view_->clear_document(tr("The document has no pages"));
    page_spin_->setEnabled(false);
    page_total_label_->clear();
    set_document_status(tr("%1 · 0 pages").arg(QFileInfo(path).fileName()));
    return;
  }
  page_spin_->setRange(1, page_count);
  page_spin_->setEnabled(true);
  page_total_label_->setText(tr("/ %1").arg(page_count));
  const StartZoom start_zoom = settings_->start_zoom();  // set_document 전에 읽는다 (#129)
  const ZoomKind last_kind = settings_->last_zoom_kind();
  const double last_zoom = settings_->last_zoom();
  view_->set_document(session_->handle(), dispatcher_);
  apply_start_zoom(start_zoom, last_kind, last_zoom);
  if (go_to && go_to->first < page_count) view_->scroll_to_page_point(go_to->first, go_to->second);
  view_->setFocus();
  // (#360) 새 권한이 있으면 바꾼다. 없으면(같은 파일을 다시 열었다) 쥐고 있던 권한 그대로
  if (tab_->pending_access) tab_->document_access = std::move(tab_->pending_access);
  settings_->add_recent(path);
  remember_dir(DirKind::kOpen, path);
  settings_->set_session_stage(marker_path(path), QStringLiteral("viewing"));  // (#131)
  set_action(QStringLiteral("view"));
  discard_print_job();
  discard_page_image_job();
  tab_->print_prefs_applied = false;
  update_print_action();
  thumbnail_panel_->set_document(session_->handle(), dispatcher_);
  page_grid_->set_document(session_->handle(), dispatcher_);
  annotation_index_->set_document(session_->handle(), dispatcher_);
  tab_->font_notice_ignored.clear();
  tab_->opened_page_count = page_count;  // 쪽 id 1..N = 이 순서 (#344)
  thumbnail_panel_->set_current_page(std::max(0, view_->current_page()));
  page_grid_->set_current_page(std::max(0, view_->current_page()));
  tab_->document_generation = ++generation_counter_;
  record_recent(*tab_, path, session_->handle().info().security.requires_open_password);  // (#338)
  tab_->pending_insert.reset();
  cancel_image_import();
  tab_->signature_warned = false;
  load_outline(true);
  reset_search();
  // 검색 바가 열려 있으면 새 문서에서 같은 검색어로 다시 찾는다
  if (sidebar_->currentWidget() == search_panel_ && !search_panel_->query().trimmed().isEmpty()) {
    on_search_query(search_panel_->query(), search_panel_->options());
  }
  if (recovered) {
    tab_->recovery_slot.adopt(*recovered);  // 저장하거나 버릴 때까지 파일을 남겨 둔다
    tab_->disk_ids.emplace();               // 디스크 파일과 쪽 순서를 맞출 수 없다 (#344)
    edit_->mark_recovered();
    show_transient(tr("Your unsaved changes were restored. Save to keep them"));
  }
  refresh_status();
  show_hazard_notice();  // 렌더 위험 쪽이 있으면 한 번 알린다 (#121)
  show_repair_notice();  // qpdf 가 손상을 복구하며 열었으면 복구 저장 안내 (#281)
  if (tab_->print_unlock) {   // 권한 암호로 다시 열었다 (#23)
    const PendingPrintUnlock unlock = *tab_->print_unlock;
    tab_->print_unlock.reset();
    if (unlock.page > 0) view_->go_to_page(unlock.page);
    if (unlock.kind == UnlockKind::kSecurity) {  // (#181)
      if (session_->handle().info().security.owner_access) {
        QTimer::singleShot(0, this, &MainWindow::show_security_dialog);
      } else {
        prompt_print_unlock_password(tr("That is not the permissions password."),
                                     UnlockKind::kSecurity);
      }
    } else if (unlock.kind == UnlockKind::kRedaction) {  // (#207)
      if (session_->handle().info().security.owner_access) {
        update_edit_actions();
        if (QAction* redact = tool_actions_[static_cast<int>(AnnotationTool::kRedact)];
            redact != nullptr && redact->isEnabled()) {
          redact->setChecked(true);
          view_->set_tool(AnnotationTool::kRedact);
        }
      } else {
        prompt_print_unlock_password(tr("That is not the permissions password."),
                                     UnlockKind::kRedaction);
      }
    } else if (session_->handle().info().print.allowed) {
      show_transient(tr("Printing unlocked"));
      if (auto_print_after_unlock_)
        QTimer::singleShot(0, this, &MainWindow::on_print);  // 바로 인쇄 대화상자로
    } else {
      prompt_print_unlock_password(tr("That is not the permissions password."));
    }
  }
}

// ---------------------------------------------------------------- 편집·저장

// 주석 속성 표시용 (두께는 도형·펜만)
namespace {
using engine::has_border_width;
QString width_text(double width) {
  return MainWindow::tr("%1 pt").arg(width);
}
QString opacity_text(double opacity) {
  return MainWindow::tr("%1%").arg(qRound(opacity * 100.0));
}
}  // namespace

QString MainWindow::command_label(std::string_view id) const {
  if (id == "rotate_page") return tr("Rotate Pages");
  if (id == "delete_pages") return tr("Delete Pages");
  if (id == "move_pages") return tr("Move Pages");
  if (id == "insert_pages") return tr("Insert Pages");
  if (id == "duplicate_pages") return tr("Duplicate Pages");
  if (id == "insert_image_pages") return tr("Insert Images as Pages");
  if (id == "insert_blank_pages") return tr("Insert Blank Page");
  if (id == "add_highlight") return tr("Add Highlight");
  if (id == "add_underline") return tr("Add Underline");
  if (id == "add_strikeout") return tr("Add Strikeout");
  if (id == "add_note") return tr("Add Note");
  if (id == "add_ink") return tr("Add Pen Stroke");
  if (id == "add_square") return tr("Add Rectangle");
  if (id == "add_circle") return tr("Add Ellipse");
  if (id == "add_text") return tr("Add Text");
  if (id == "add_image") return tr("Add Image");
  if (id == "resize_object") return tr("Resize");
  if (id == "rotate_object") return tr("Rotate Image");  // (#331)
  if (id == "replace_image") return tr("Replace Image");
  if (id == "reorder_object") return tr("Change Image Order");
  if (id == "remove_object") return tr("Delete");
  if (id == "move_object") return tr("Move Objects");
  if (id == "remove_text") return tr("Delete Text");
  if (id == "replace_text") return tr("Edit Text");
  if (id == "resize_text") return tr("Change Text Width");
  if (id == "replace_line") return tr("Edit Line");
  if (id == "format_line") return tr("Format Line");
  if (id == "edit_paragraph") return tr("Edit Paragraph");  // (#248)
  if (id == "format_paragraph") return tr("Format Paragraph");
  if (id == "move_text") return tr("Move Text");  // (#465)
  if (id == "replace_matches") return tr("Replace Text");  // (#467)
  if (id == "remove_line") return tr("Delete Line");
  if (id == "form_text") return tr("Fill Form Field");
  if (id == "form_check" || id == "form_choice") return tr("Choose Form Option");
  if (id == "set_annotation_border_width") return tr("Change Line Width");
  if (id == "set_annotation_opacity") return tr("Change Opacity");
  if (id == "set_annotation_style") return tr("Paste Style");
  if (id == "remove_annotation") return tr("Delete Annotation");
  if (id == "erase_ink") return tr("Erase Ink");  // (#395)
  if (id == "add_freetext") return tr("Add Text Box");  // (#390)
  if (id == "set_freetext") return tr("Edit Text Box");
  if (id == "resize_annotation") return tr("Resize Annotation");
  if (id == "add_line") return tr("Add Line");  // (#391)
  if (id == "add_polyline") return tr("Add Polyline");
  if (id == "set_line_endpoints") return tr("Move Line Endpoint");
  if (id == "set_line_style") return tr("Change Line Style");
  if (id == "add_stamp") return tr("Add Stamp");  // (#392)
  if (id == "rotate_stamp") return tr("Rotate Stamp");
  if (id == "set_stamp_style") return tr("Change Stamp Style");
  if (id == "move_annotation") return tr("Move Annotation");
  if (id == "set_annotation_color") return tr("Change Annotation Color");
  if (id == "set_annotation_contents") return tr("Edit Note");
  if (id == "redact") return tr("Redact");
  if (id == "page_decorations") return tr("Page Decorations");  // (#260)
  if (id == "add_bookmark") return tr("Add Bookmark");          // (#256)
  if (id == "remove_bookmarks") return tr("Delete Bookmarks");
  if (id == "rename_bookmark") return tr("Rename Bookmark");
  if (id == "move_bookmarks") return tr("Move Bookmarks");
  if (id == "retarget_bookmark") return tr("Change Bookmark Destination");
  return QString::fromUtf8(id.data(), static_cast<qsizetype>(id.size()));
}

void MainWindow::update_title() {
  update_save_state();
  update_view_controls();
  if (start_page_ != nullptr && start_page_->isHidden() != session_->has_document()) {
    // 문서가 생기거나 사라질 때만 바꾼다 (편집마다 부르므로 목록을 매번 다시 읽지 않는다)
    if (!session_->has_document()) refresh_start_page();
    start_page_->setVisible(!session_->has_document());
    document_stack_->setVisible(session_->has_document());
    // 문서가 닫히면 쪽 정리 화면도 닫는다 (새 문서는 문서 보기로 연다)
    set_page_organizer(false);
  }
  page_organizer_action_->setEnabled(session_->has_document());
  for (QAction* a : work_tab_actions_)
    if (a != nullptr) a->setEnabled(session_->has_document());
  if (reading_mode_action_ != nullptr) reading_mode_action_->setEnabled(session_->has_document());
  if (!session_->has_document() && reading_mode_) set_reading_mode(false);
  if (!session_->has_document()) {
    top_bar_->clear_document();
    setWindowTitle(design::window_title(QString()));
    design::set_window_document(*this, QString());
    setWindowModified(false);
    show_font_notice(std::nullopt);
    apply_right_panel();
    update_document_info();
    return;
  }
  // [*] 자리에 수정 표시가 붙는다 (macOS 는 닫기 버튼의 점). 형식은 플랫폼 관례
  // (Windows "a.pdf - OnPdf", macOS "a.pdf" + 프록시 아이콘) — design/platform.h
  setWindowTitle(design::window_title(QFileInfo(session_->path()).fileName()));
  if (top_bar_->document_title() != QFileInfo(session_->path()).fileName() ||
      !top_bar_->has_document())
    top_bar_->set_document(QFileInfo(session_->path()).fileName(),
                           QDir::toNativeSeparators(session_->path()));
  update_tab_bar();
  design::set_window_document(*this, session_->path());
  setWindowModified(document_modified());
  // 문서를 열었다 (#334): 자리가 기억과 다르거나, 문서 없을 때 꺼 둔 켜고 끄기 동작이 그대로면
  if (right_panel_ != nullptr &&
      (right_panel_->isHidden() != !right_visible_[static_cast<int>(work_tab_)] ||
       (properties_action_ != nullptr &&
        properties_action_->isEnabled() != (RightPanel::has_content(work_tab_) && !reading_mode_))))
    apply_right_panel();
}

void MainWindow::update_save_state() {
  if (top_bar_ == nullptr) return;
  QString text;
  design::StatusChip::Tone tone = design::StatusChip::Tone::kNeutral;
  if (session_->has_document()) {
    tone = document_modified() ? design::StatusChip::Tone::kWarn : design::StatusChip::Tone::kGood;
    const std::optional<std::size_t> steps = edit_->unsaved_steps();
    if (!document_modified()) {
      text = tr("All changes saved");  // "Saved" 는 저장 완료 알림이 이미 쓴다
    } else if (steps && *steps > 0) {
      text = tr("%n unsaved change(s)", nullptr, static_cast<int>(*steps));
    } else {
      text = tr("Unsaved changes");  // 저장 지점을 잃었거나 보안 설정만 바뀌었다
    }
  }
  top_bar_->set_save_state(text, tone);
}

QString MainWindow::save_state_text() const {
  return top_bar_->save_state_text();
}

void MainWindow::show_font_notice(const std::optional<FontNotice>& notice) {
  tab_->font_notice = notice;
  if (font_notice_label_ == nullptr) return;
  const int count = notice ? static_cast<int>(notice->missing.toUcs4().size()) : 0;
  const QString text = !notice     ? QString()
                       : count > 0 ? tr("Font substituted: %n character(s)", nullptr, count)
                                   : tr("Font substituted: %1").arg(notice->used_family);
  font_notice_label_->setText(text);
  font_notice_label_->setToolTip(notice ? tr("Show details on the right") : QString());
  font_notice_label_->setVisible(!text.isEmpty());
  right_panel_->properties()->set_font_notice(notice);
}

QString MainWindow::font_notice_text() const {
  return font_notice_label_->text();
}

bool MainWindow::document_modified() const {
  return tab_modified(*tab_);
}

bool MainWindow::tab_modified(const Tab& tab) const {
  return tab.edit->is_modified() || tab.security_pending;
}

void MainWindow::update_tab_bar() {
  if (top_bar_ == nullptr) return;
  QList<DocumentTabItem> items;
  int current = -1;
  for (const auto& tab : tabs_) {
    if (!tab->session.has_document()) continue;
    if (tab.get() == tab_) current = static_cast<int>(items.size());
    const QString path = tab->session.path();
    items.append({QFileInfo(path).fileName(), QDir::toNativeSeparators(path), tab_modified(*tab)});
  }
  top_bar_->document_tabs()->set_tabs(items, current);
  if (next_tab_action_ != nullptr) next_tab_action_->setEnabled(items.size() > 1);
  if (prev_tab_action_ != nullptr) prev_tab_action_->setEnabled(items.size() > 1);
  if (close_tab_action_ != nullptr) close_tab_action_->setEnabled(session_->has_document());
}

void MainWindow::update_edit_actions() {
  if (updating_actions_) return;  // set_tool → annotation_selected → 여기로 되돌아오는 재진입 차단
  const QScopedValueRollback guard(updating_actions_, true);
  const bool has_pages = session_->has_document() && session_->handle().valid() &&
                         session_->handle().info().page_count > 0;
  const bool printing = document_in_use();
  // 편집 가능 상태(작업 중이 아님)와 편집 종류별 문서 권한을 따로 본다
  const bool idle = has_pages && !edit_->busy() && !tab_->saving && !printing;
  const bool can_assemble =
      has_pages && session_->handle().info().permissions.assemble;  // 쪽 회전·삭제·삽입
  form_edits_allowed_ =
      has_pages && session_->handle().info().permissions.fill_forms;  // 폼 (#51): 바쁘면 대기열
  view_->set_form_fillable(form_edits_allowed_);
  rotate_cw_action_->setEnabled(idle && can_assemble);
  rotate_ccw_action_->setEnabled(idle && can_assemble);
  const QString assemble_tip =
      has_pages && !can_assemble
          ? tr("This document does not allow page editing (rotate, delete, insert)")
          : QString();
  rotate_cw_action_->setStatusTip(assemble_tip);
  rotate_ccw_action_->setStatusTip(assemble_tip);
  for (QAction* action :
       {delete_pages_action_, move_up_action_, move_down_action_, insert_pages_action_,
        duplicate_pages_action_, insert_blank_page_action_}) {
    action->setEnabled(idle && can_assemble);
    action->setStatusTip(assemble_tip);
  }
  thumbnail_panel_->set_editable(idle && can_assemble);
  page_grid_->set_editable(idle && can_assemble);
  if (idle && can_assemble && tab_->pending_image_pages && tab_->pending_image_pages->images &&
      !tab_->last_image_pages_command) {
    // 디코딩이 끝났을 때 바빴다: 지금 넣는다 (이 함수 안에서 바로 실행하지 않는다 — 재진입)
    QTimer::singleShot(0, this, [this] { run_image_pages(); });
  }
  {  // 썸네일 크기 (#336): 끝 단계에서 꺼짐
    const int width = page_grid_->grid_thumb_width();
    thumb_smaller_action_->setEnabled(has_pages &&
                                      ThumbnailPanel::step_grid_thumb(width, -1) != width);
    thumb_larger_action_->setEnabled(has_pages &&
                                     ThumbnailPanel::step_grid_thumb(width, +1) != width);
  }
  update_outline_editing();  // (#256)
  const bool can_annotate = has_pages && session_->handle().info().permissions.annotate;
  const QString annotate_tip =
      has_pages && !can_annotate ? tr("This document does not allow annotations") : QString();
  // 도구는 권한으로만 켜고 끈다. 바쁨·저장·인쇄 중에는 요청(annotation_edits_allowed_)만 막아
  // 도구가 유지된다 (리뷰 W1)
  annotation_edits_allowed_ = idle && can_annotate;
  {  // 답글·검토 상태 (#389): 주석 권한 + 서명 아님 + qpdf 가 읽음 (저장이 /IRT 를 쓴다)
    const std::string reply_block =
        has_pages ? session_->handle().info().reply_block : std::string();
    reply_allowed_ = annotation_edits_allowed_ && reply_block.empty();
    const QString reply_reason = !has_pages             ? QString()
                                 : !can_annotate        ? annotate_tip
                                 : !reply_block.empty() ? reply_block_text(reply_block)
                                 : !idle                ? tr("Wait for the current edit to finish")
                                                        : QString();
    if (right_panel_ != nullptr) {
      right_panel_->cards()->set_reply_enabled(reply_allowed_, reply_reason);
      right_panel_->properties()->set_review_state_enabled(reply_allowed_, reply_reason);
    }
    if (reply_annotation_action_ != nullptr) {
      const auto annot = view_->selected_annotation();
      const bool target = annot.has_value() && annot->editable;
      reply_annotation_action_->setEnabled(reply_allowed_ && target);
      reply_annotation_action_->setStatusTip(
          reply_reason.isEmpty() ? tr("Reply to the selected annotation") : reply_reason);
      review_state_menu_->menuAction()->setEnabled(reply_allowed_ && target);
      sync_review_state_menu();
    }
  }
  view_->set_annotation_movable(annotation_edits_allowed_);  // 끌기 (#217)
  view_->set_annotation_nudge_enabled(can_annotate);         // 화살표: 바쁘면 모은다
  for (QAction* action : tool_actions_) {
    // 스냅숏(#395)은 주석 권한이 아니라 복사 권한 — 아래 블록이 켜고 끈다
    if (action == nullptr || action == tool_actions_[static_cast<int>(AnnotationTool::kSnapshot)])
      continue;
    const bool select = action == tool_actions_[0];
    action->setEnabled(select || can_annotate);
    action->setStatusTip(select ? QString() : annotate_tip);
  }
  {  // 텍스트 상자·타자기 (#390): 주석 권한 + 번들 글꼴 (AP 의 글리프 외곽선을 그린다)
    const bool freetext_ok = can_annotate && text_font_ != nullptr;
    freetext_allowed_ = annotation_edits_allowed_ && text_font_ != nullptr;
    const QString tip = has_pages && can_annotate && text_font_ == nullptr
                            ? tr("The bundled font is missing, so text boxes cannot be made")
                            : annotate_tip;
    for (AnnotationTool tool : {AnnotationTool::kFreeText, AnnotationTool::kTypewriter}) {
      if (QAction* action = tool_actions_[static_cast<int>(tool)]; action != nullptr) {
        action->setEnabled(freetext_ok);
        action->setStatusTip(tip);
      }
    }
    if (fill_menu_ != nullptr) fill_menu_->menuAction()->setEnabled(freetext_ok);
    view_->set_freetext_editable(freetext_allowed_);
    if (!freetext_ok && freetext_tool_active()) {
      tool_actions_[0]->setChecked(true);
      view_->set_tool(AnnotationTool::kSelect);
    }
  }
  {  // 선·화살표 (#391): 주석 권한 + 서명 아님 + qpdf 가 읽음 (저장이 /Subtype /Line 을 쓴다)
    const std::string block = has_pages ? session_->handle().info().reply_block : std::string();
    const bool line_ok = can_annotate && block.empty();
    line_allowed_ = annotation_edits_allowed_ && block.empty();
    const QString tip = has_pages && can_annotate && !block.empty() ? line_block_text(block)
                                                                    : annotate_tip;
    for (AnnotationTool tool : {AnnotationTool::kLine, AnnotationTool::kArrow}) {
      if (QAction* action = tool_actions_[static_cast<int>(tool)]; action != nullptr) {
        action->setEnabled(line_ok);
        action->setStatusTip(tip);
      }
    }
    const auto annot = view_->selected_annotation();
    const bool line_selected = annot.has_value() && annot->line.has_value();
    if (line_ending_menu_ != nullptr) {
      line_ending_menu_->menuAction()->setEnabled(line_ok);
      // 시작 끝은 고른 선에만 — 새 화살표 기본값은 끝 모양 하나다
      line_start_menu_->menuAction()->setEnabled(line_ok && line_selected && !annot->line->has_leader);
      line_dash_menu_->menuAction()->setEnabled(line_ok);
      // 끝 "없음" 은 고른 선에만 — 새 화살표의 기본값으로는 뜻이 없다
      if (line_end_actions_[0] != nullptr) line_end_actions_[0]->setEnabled(line_selected);
      sync_line_menus();
    }
    view_->set_line_editable(line_allowed_);
    if (!line_ok && line_tool_active()) {
      tool_actions_[0]->setChecked(true);
      view_->set_tool(AnnotationTool::kSelect);
    }
  }
  {  // 도장 (#392): 주석 권한. 텍스트 프리셋은 번들 글꼴도 (AP 의 글리프 외곽선), 이미지는 무관
    stamp_allowed_ = annotation_edits_allowed_;
    if (QAction* action = tool_actions_[static_cast<int>(AnnotationTool::kStamp)];
        action != nullptr) {
      action->setEnabled(can_annotate);
      action->setStatusTip(annotate_tip);
    }
    if (stamp_menu_ != nullptr) {
      stamp_menu_->menuAction()->setEnabled(can_annotate);
      const bool text_ok = can_annotate && text_font_ != nullptr;
      const QString text_tip =
          has_pages && can_annotate && text_font_ == nullptr
              ? tr("The bundled font is missing, so text stamps cannot be made")
              : annotate_tip;
      for (QAction* a : stamp_preset_actions_) {
        if (a == nullptr) continue;
        a->setEnabled(text_ok);
        a->setStatusTip(text_tip);
      }
    }
    const auto annot = view_->selected_annotation();
    const bool stamp_changeable =
        annot && annot->stamp && stamp_allowed_ && stamp_change_block(*annot).isEmpty();
    if (stamp_rotate_menu_ != nullptr) {
      stamp_rotate_menu_->menuAction()->setEnabled(stamp_changeable);
      stamp_rotate_menu_->menuAction()->setStatusTip(
          annot && annot->stamp && !stamp_changeable ? stamp_change_block(*annot) : QString());
    }
    view_->set_stamp_editable(stamp_allowed_);
    if (!can_annotate && stamp_tool_active()) {
      tool_actions_[0]->setChecked(true);
      view_->set_tool(AnnotationTool::kSelect);
    }
  }
  if (const AnnotationTool tool = view_->tool();
      !can_annotate && tool != AnnotationTool::kSelect && tool != AnnotationTool::kText &&
      tool != AnnotationTool::kImage && tool != AnnotationTool::kRedact &&
      tool != AnnotationTool::kSnapshot) {  // 주석 권한을 잃으면(문서 교체) 선택 도구로 — 내용
                                            // 수정 도구·스냅숏(#395)은 아래에서 제 권한으로 본다
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
  }
  {  // 스냅숏 (#395)·글자 복사: 복사 권한(비트 5)으로만. 권한을 잃으면 선택 도구로
    const bool may_copy = has_pages && session_->handle().info().permissions.extract;
    QAction* snapshot = tool_action(AnnotationTool::kSnapshot);
    snapshot->setEnabled(may_copy);
    snapshot->setStatusTip(has_pages && !may_copy
                               ? tr("This document does not allow copying its content")
                               : tr("Drag an area to copy it to the clipboard as an image"));
    if (!may_copy && view_->tool() == AnnotationTool::kSnapshot) {
      tool_actions_[0]->setChecked(true);
      view_->set_tool(AnnotationTool::kSelect);
    }
    // 복사는 글자 선택이나 고른 텍스트 상자, 잘라내기는 고른 상자만 (#328)
    copy_action_->setEnabled(
        may_copy && (view_->has_selection() || view_->selected_text_box().has_value()));
    copy_action_->setStatusTip(has_pages && !may_copy
                                   ? tr("This document does not allow copying its content")
                                   : QString());
  }
  for (QAction* action : markup_selection_actions_) {
    if (action != nullptr) action->setEnabled(idle && can_annotate && view_->has_selection());
  }
  {
    const auto annot = view_->selected_annotation();
    const bool text = !annot && text_target().has_value();  // (#331)
    copy_style_action_->setEnabled(annot.has_value() || text);
    // 선(#391)은 서식·삭제도 저장 재작성이 필요하다 — 막힌 문서(서명)면 꺼진다
    const bool line_blocked = (annot && annot->line && !line_allowed_) ||
                              (annot && annot->stamp && !stamp_change_block(*annot).isEmpty());
    paste_style_action_->setEnabled(annot ? annotation_edits_allowed_ && !line_blocked &&
                                                copied_style_.has_value() && annot->editable
                                          : text && idle && copied_text_style_.has_value());
  }
  const bool selected_line_blocked = [&] {
    const auto annot = view_->selected_annotation();
    return (annot && annot->line && !line_allowed_) ||
           (annot && stamp_delete_blocked(*annot));  // 도장 (#392): 서명 문서의 외부 도장
  }();
  delete_annotation_action_->setEnabled(
      (annotation_edits_allowed_ && !selected_line_blocked &&
       view_->selected_annotation().has_value()) ||
      (content_edits_allowed_ && view_->selected_object().has_value() &&
       !view_->selected_object_locked()) ||
      (content_edits_allowed_ && view_->selected_line().has_value() &&
       view_->selected_line()->info.editable));
  tool_strip_->set_color_enabled(can_annotate);
  // 텍스트 추가는 내용 수정 권한(비트 4) + 번들 폰트. 바쁨·저장·인쇄 중 요청은
  // annotation_edits_allowed_ 와 같은 규칙으로 막는다
  if (QAction* text_tool = tool_actions_[static_cast<int>(AnnotationTool::kText)];
      text_tool != nullptr) {
    const bool can_edit_contents =
        has_pages && session_->handle().info().permissions.modify_contents;
    const bool text_ok = can_edit_contents && text_font_ != nullptr;
    text_edits_allowed_ = idle && text_ok;
    // 쪽 꾸밈 (#260): 텍스트 추가와 같은 조건
    page_decorations_action_->setEnabled(idle && text_ok);
    page_decorations_action_->setStatusTip(
        !has_pages              ? QString()
        : !can_edit_contents    ? tr("This document does not allow content changes")
        : text_font_ == nullptr ? tr("The bundled font is missing, so text cannot be added")
                                : QString());
    content_edits_allowed_ = idle && can_edit_contents;
    if (paste_action_ != nullptr) paste_action_->setEnabled(can_edit_contents);
    // 상자 안의 글자를 골랐으면 끈다: 일부만 골랐는데 상자가 통째로 지워지지 않게
    update_replace_state();  // (#467)
    cut_action_->setEnabled(content_edits_allowed_ && !view_->has_selection() &&
                            view_->selected_text_box().has_value());
    view_->set_original_images_editable(!session_->has_document() ||
                                        session_->handle().info().signature_count == 0);
    view_->set_text_editable(content_edits_allowed_);  // 이동·크기 조절 (글꼴과 무관)
    view_->set_nudge_enabled(can_edit_contents);       // 화살표는 바쁜 동안에도 받아 모은다
    if (QAction* image_tool = tool_actions_[static_cast<int>(AnnotationTool::kImage)];
        image_tool != nullptr) {
      image_tool->setEnabled(can_edit_contents);
      image_tool->setStatusTip(has_pages && !can_edit_contents
                                   ? tr("This document does not allow content changes")
                                   : QString());
      if (!can_edit_contents && view_->tool() == AnnotationTool::kImage) {
        tool_actions_[0]->setChecked(true);
        view_->set_tool(AnnotationTool::kSelect);
      }
    }
    if (QAction* redact_tool = tool_actions_[static_cast<int>(AnnotationTool::kRedact)];
        redact_tool !=
        nullptr) {  // 리댁션 (#207): 내용 수정 권한 + 서명 없음 (+ 소유자 — 도구가 해제)
      const engine::DocumentInfo& info = session_->handle().info();
      const bool signed_doc = has_pages && info.signature_count > 0;
      const bool restricted = has_pages && info.security.encrypted && !info.security.owner_access;
      const bool tool_ok = can_edit_contents && !signed_doc;
      const bool can_redact = tool_ok && !restricted;
      redact_tool->setEnabled(tool_ok);
      redact_tool->setStatusTip(
          !has_pages           ? QString()
          : !can_edit_contents ? tr("This document does not allow content changes")
          : signed_doc         ? tr("A signed document cannot be redacted")
          : restricted         ? tr("Redaction needs the permissions (owner) password")
                               : QString());
      if (!tool_ok && view_->tool() == AnnotationTool::kRedact) {
        tool_actions_[0]->setChecked(true);
        view_->set_tool(AnnotationTool::kSelect);
      }
      const bool has_marks = !view_->redaction_marks().empty();
      apply_redactions_action_->setEnabled(content_edits_allowed_ && can_redact && has_marks);
      clear_redaction_marks_action_->setEnabled(has_marks);
    }
    text_tool->setEnabled(text_ok);
    text_tool->setStatusTip(
        !has_pages              ? QString()
        : !can_edit_contents    ? tr("This document does not allow content changes")
        : text_font_ == nullptr ? tr("Font file is missing (python3 third_party/fetch_fonts.py)")
                                : QString());
    if (text_size_combo_ != nullptr) text_size_combo_->setEnabled(text_ok);
    if (!text_ok && view_->tool() == AnnotationTool::kText) {
      tool_actions_[0]->setChecked(true);
      view_->set_tool(AnnotationTool::kSelect);
    }
  }
  {
    const auto selected = view_->selected_annotation();
    const bool width_ok = can_annotate && (!selected || has_border_width(selected->kind));
    tool_strip_->width_button()->setEnabled(width_ok);
    tool_strip_->opacity_button()->setEnabled(can_annotate);
    width_menu_->menuAction()->setEnabled(width_ok);
    opacity_menu_->menuAction()->setEnabled(can_annotate);
  }
  update_object_actions();  // (#331)
  const bool structure_busy = structure_job_ != nullptr && structure_job_->active();
  split_action_->setEnabled(has_pages && !structure_busy);
  extract_pages_action_->setEnabled(has_pages && !structure_busy);
  {  // 쪽을 이미지로 (#385): 내용 복사를 막은 문서에서는 이유를 보인다
    const bool may_copy = has_pages && session_->handle().info().permissions.extract;
    export_pages_action_->setEnabled(idle && may_copy);
    export_pages_action_->setStatusTip(has_pages && !may_copy
                                           ? tr("This document does not allow copying its content")
                                           : tr("Save pages as PNG or JPEG files"));
  }
  merge_action_->setEnabled(!structure_busy);
  start_page_->set_merge_enabled(!structure_busy);
  // 복구(#281)는 디스크 파일을 읽는다 — 쪽이 없어도(0쪽) 시도할 수 있다
  repair_action_->setEnabled(session_->has_document() && !structure_busy);
  compress_action_->setEnabled(session_->has_document() && !structure_busy);  // (#473) 복구와 같다
  // 실행 취소 대상은 이미 허용된 편집이므로 작업 중이 아니면 된다
  undo_action_->setEnabled(idle && edit_->can_undo());
  redo_action_->setEnabled(idle && edit_->can_redo());
  if (undo_history_action_ != nullptr) undo_history_action_->setEnabled(has_pages);
  update_history_gate();
  undo_action_->setText(edit_->can_undo() ? tr("&Undo %1").arg(command_label(edit_->undo_id()))
                                          : tr("&Undo"));
  redo_action_->setText(edit_->can_redo() ? tr("&Redo %1").arg(command_label(edit_->redo_id()))
                                          : tr("&Redo"));
  save_action_->setEnabled(session_->has_document() && document_modified() && !tab_->saving &&
                           !edit_->busy());
  security_action_->setEnabled(session_->has_document() && !tab_->saving && !edit_->busy());
  save_as_action_->setEnabled(has_pages && !tab_->saving && !edit_->busy());
  revert_action_->setEnabled(session_->has_document() && !tab_->saving && !edit_->busy() &&
                             backup::exists_for(session_->path()));
  compare_action_->setEnabled(session_->has_document() && !tab_->saving && !edit_->busy());
  if (status_strip_ != nullptr)
    status_strip_->set_backup(session_->has_document() && backup::exists_for(session_->path()));
}

void MainWindow::rotate_current_page(int quarter_turns) {
  rotate_pages(target_pages(), quarter_turns);
}

std::vector<int> MainWindow::target_pages() const {
  if (!view_->has_document()) return {};
  if (page_organizer_visible()) {  // 쪽 정리 화면: 도구 모음은 격자에서 고른 쪽에 적용된다
    std::vector<int> selected = page_grid_->selected_pages();
    if (!selected.empty()) return selected;
  }
  if (thumbnail_panel_->list_has_focus()) {
    std::vector<int> selected = thumbnail_panel_->selected_pages();
    if (!selected.empty()) return selected;
  }
  return {std::max(0, view_->current_page())};
}

bool MainWindow::rotate_pages(std::vector<int> pages, int quarter_turns) {
  if (!rotate_cw_action_->isEnabled() || !view_->has_document() || pages.empty()) return false;
  return edit_->run(std::make_shared<edit::RotatePageCommand>(std::move(pages), quarter_turns));
}

bool MainWindow::warn_signature_once() {
  if (tab_->signature_warned || session_->handle().info().signature_count <= 0) return true;
  QMessageBox box(QMessageBox::Warning, tr("Signed Document"),
                  tr("This document has a digital signature. Changing pages or annotations may "
                     "invalidate it.\nContinue?"),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("signature_warning"));
  QPushButton* go = box.addButton(tr("Continue"), QMessageBox::AcceptRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(cancel);
  box.exec();
  if (box.clickedButton() != go) return false;
  tab_->signature_warned = true;
  return true;
}

bool MainWindow::confirm_mixed_line(const engine::TextLineInfo& info) {
  if (!info.mixed_fonts && !info.mixed_colors) return true;
  if (preserves_runs(info)) return true;  // 구간을 지킨다 (#239) — 잃는 글꼴은 confirm_run_fonts
  // 구간 판정이 추출 순서와 맞지 않는 줄: 줄 전체가 첫 객체의 글꼴·크기·색으로 바뀐다
  QMessageBox box(QMessageBox::Question, tr("Edit Line"),
                  tr("This line mixes fonts, sizes or colors.\nEditing it applies the style of its "
                     "first part (%1, %2 pt) to the whole line.")
                      .arg(QString::fromStdString(info.font_name))
                      .arg(info.font_size, 0, 'f', 1),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("mixed_line_confirm"));
  QPushButton* go = box.addButton(tr("Edit Anyway"), QMessageBox::AcceptRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(cancel);
  box.exec();
  return box.clickedButton() == go;
}

bool MainWindow::delete_pages(std::vector<int> pages) {
  if (!delete_pages_action_->isEnabled() || !view_->has_document()) return false;
  pages = edit::normalize_pages(std::move(pages));
  if (pages.empty()) return false;
  if (static_cast<int>(pages.size()) >= session_->handle().info().page_count) {
    show_transient(tr("A document must have at least one page"));
    return false;
  }
  if (!warn_signature_once()) return false;
  const int count = static_cast<int>(pages.size());
  auto command = std::make_shared<edit::DeletePagesCommand>(std::move(pages));
  if (!edit_->run(command)) return false;
  show_undo_notice(tr("Deleted %n page(s)", nullptr, count), command);
  return true;
}

bool MainWindow::duplicate_pages(std::vector<int> pages) {
  if (!duplicate_pages_action_->isEnabled() || !view_->has_document()) return false;
  pages = edit::normalize_pages(std::move(pages));
  const int count = session_->handle().info().page_count;
  if (pages.empty() || pages.front() < 0 || pages.back() >= count) return false;
  if (!warn_signature_once()) return false;
  const int n = static_cast<int>(pages.size());
  auto command = std::make_shared<edit::DuplicatePagesCommand>(std::move(pages));
  if (!edit_->run(command)) return false;
  show_undo_notice(tr("Duplicated %n page(s)", nullptr, n), command);
  return true;
}

bool MainWindow::insert_blank_page(int at) {
  if (!insert_blank_page_action_->isEnabled() || !view_->has_document()) return false;
  const auto& sizes = session_->handle().info().page_sizes;
  const int count = static_cast<int>(sizes.size());
  if (count == 0) return false;
  at = std::clamp(at, 0, count);
  // 보이는 크기 (회전 반영) — 옆 쪽과 화면에서 같은 모양
  const engine::PageSize size = sizes[static_cast<std::size_t>(at > 0 ? at - 1 : 0)];
  if (!warn_signature_once()) return false;
  auto command = std::make_shared<edit::InsertBlankPagesCommand>(at, size);
  if (!edit_->run(command)) return false;
  show_undo_notice(tr("Inserted a blank page"), command);
  return true;
}

void MainWindow::step_page_thumb(int delta) {
  const int width = ThumbnailPanel::step_grid_thumb(page_grid_->grid_thumb_width(), delta);
  page_grid_->set_grid_thumb_width(width);
  settings_->set_page_thumb_width(width);
  update_edit_actions();
}

PageToolbar* MainWindow::page_toolbar() const {
  return page_organizer_ != nullptr ? page_organizer_->toolbar() : nullptr;
}

bool MainWindow::move_pages(std::vector<int> pages, int drop_row) {
  if (!move_up_action_->isEnabled() || !view_->has_document()) return false;
  pages = edit::normalize_pages(std::move(pages));
  const int count = session_->handle().info().page_count;
  if (pages.empty() || drop_row < 0 || drop_row > count) return false;
  // 썸네일 행 기준 자리 → 블록을 뺀 뒤의 삽입 자리
  int dest = drop_row;
  for (int p : pages) {
    if (p < drop_row) --dest;
  }
  if (!edit::validate_move(count, pages, dest)) return false;
  // 자리가 그대로인 이동은 편집으로 치지 않는다
  const std::vector<int> order = edit::simulate_move(count, pages, dest);
  bool identity = true;
  for (std::size_t i = 0; i < order.size(); ++i)
    identity = identity && order[i] == static_cast<int>(i);
  if (identity) return false;
  if (!warn_signature_once()) return false;
  return edit_->run(std::make_shared<edit::MovePagesCommand>(std::move(pages), dest));
}

void MainWindow::move_selection(int delta) {
  std::vector<int> pages = edit::normalize_pages(target_pages());
  if (pages.empty()) return;
  const int count = session_->handle().info().page_count;
  if (delta < 0 && pages.front() == 0) return;
  if (delta > 0 && pages.back() >= count - 1) return;
  // 블록을 한 자리 위/아래로: 행 기준 자리는 첫 쪽 − 1 / 마지막 쪽 + 2
  move_pages(pages, delta < 0 ? pages.front() - 1 : pages.back() + 2);
}

void MainWindow::on_insert_pages_action() {
  if (!insert_pages_action_->isEnabled() || !view_->has_document()) return;
  // PDF 하나 또는 이미지 여러 장 (#349 — 이미지는 장마다 새 쪽)
  const QStringList paths = QFileDialog::getOpenFileNames(
      this, tr("PDF or Images to Insert Pages From"),
      start_dir(DirKind::kInsert, QFileInfo(session_->path()).absolutePath()),
      // 첫 형식이 둘 다 받아야 이미지도 고를 수 있다는 것이 보인다 (#349 리뷰 W3)
      tr("PDF documents and images (*.pdf %1)").arg(image_file_patterns()) + QStringLiteral(";;") +
          tr("PDF documents (*.pdf)") + QStringLiteral(";;") + image_file_filter());
  if (paths.isEmpty()) return;
  remember_dir(DirKind::kInsert, paths.front());
  // 현재 쪽 뒤. 쪽 정리 화면에서는 고른 쪽들 뒤
  const std::vector<int> targets = target_pages();
  const int at = targets.empty() ? std::max(0, view_->current_page()) + 1 : targets.back() + 1;
  int images = 0;
  for (const QString& path : paths) images += looks_like_image_file(path) ? 1 : 0;
  if (images == paths.size()) {
    insert_image_pages(paths, at);
  } else if (images == 0 && paths.size() == 1) {
    insert_pages_from(paths.front(), at);
  } else if (images == 0) {
    show_transient(tr("Choose one PDF at a time"));
  } else {
    show_transient(tr("Insert PDF files and images separately"));
  }
}

bool MainWindow::insert_pages_from(const QString& path, int at, const QString& password) {
  return insert_pages_with(path, at, password_candidates(password));
}

bool MainWindow::insert_pages_with(const QString& path, int at, QStringList candidates) {
  if (!insert_pages_action_->isEnabled() || !view_->has_document() || path.isEmpty()) return false;
  const int count = session_->handle().info().page_count;
  at = std::clamp(at, 0, count);
  if (!warn_signature_once()) return false;
  const QString password = candidates.takeFirst();  // 나머지는 암호가 틀리면 조용히 (#204)
  tab_->pending_insert = PendingInsert{path, at, std::move(candidates)};
  const QByteArray utf8 = path.toUtf8();
  return edit_->run(std::make_shared<edit::InsertPagesCommand>(
      onpdf::path_from_utf8(std::string(utf8.constData(), static_cast<std::size_t>(utf8.size()))),
      password.toStdString(), std::vector<int>{}, at));
}

bool MainWindow::insert_image_pages(const QStringList& paths, int at) {
  if (!insert_pages_action_->isEnabled() || !view_->has_document() || paths.isEmpty()) return false;
  if (tab_->image_import->active() || tab_->pending_image_pages) {
    show_transient(tr("Still inserting the previous images"));
    return false;
  }
  if (paths.size() > edit::kMaxImagePages) {
    show_transient(tr("Drop at most %n image(s) at a time", nullptr, edit::kMaxImagePages));
    return false;
  }
  const int count = session_->handle().info().page_count;
  if (!warn_signature_once()) return false;
  PendingImagePages pending;
  pending.paths = paths;
  pending.at = std::clamp(at, 0, count);
  pending.document = tab_->document_generation;
  start_image_import(std::move(pending), {});
  return true;
}

void MainWindow::start_image_import(PendingImagePages pending, std::vector<bool> force_pixels) {
  const QStringList paths = pending.paths;
  tab_->pending_image_pages = std::move(pending);
  if (!tab_->image_import->start(paths, std::move(force_pixels))) {
    tab_->pending_image_pages.reset();
    return;
  }
  if (paths.size() > 1) show_transient(tr("Reading images… %1/%2").arg(0).arg(paths.size()));
}

void MainWindow::on_image_import_finished() {
  auto outcome = tab_->image_import->take_outcome();
  if (!tab_->pending_image_pages ||
      tab_->pending_image_pages->document != tab_->document_generation) {
    tab_->pending_image_pages.reset();
    return;
  }
  if (!outcome) {
    tab_->pending_image_pages.reset();
    const Error& error = outcome.error().error;
    show_transient(tr("Cannot read %1: %2")
                       .arg(QFileInfo(outcome.error().path).fileName(),
                            QString::fromStdString(error.message)));
    return;
  }
  std::vector<engine::ImageSource> images;
  std::vector<bool> jpeg;
  images.reserve(outcome->size());
  for (ImportedImage& image : *outcome) {
    jpeg.push_back(std::holds_alternative<engine::JpegBytes>(image.spec.source));
    images.push_back(std::move(image.spec.source));
  }
  tab_->pending_image_pages->jpeg = std::move(jpeg);
  tab_->pending_image_pages->images = std::move(images);
  run_image_pages();
}

void MainWindow::run_image_pages() {
  if (!tab_->pending_image_pages || !tab_->pending_image_pages->images ||
      tab_->last_image_pages_command)
    return;
  if (tab_->pending_image_pages->document != tab_->document_generation || !view_->has_document()) {
    tab_->pending_image_pages.reset();
    return;
  }
  // 바쁘면(다른 편집·저장·인쇄) update_edit_actions 가 끝난 뒤 다시 부른다
  if (!insert_pages_action_->isEnabled()) {
    if (!session_->handle().info().permissions.assemble) tab_->pending_image_pages.reset();
    return;
  }
  const auto& sizes = session_->handle().info().page_sizes;
  const int count = static_cast<int>(sizes.size());
  if (count == 0) {
    tab_->pending_image_pages.reset();
    return;
  }
  // 디코딩 동안 쪽이 줄었을 수 있다
  const int at = std::clamp(tab_->pending_image_pages->at, 0, count);
  tab_->pending_image_pages->at = at;
  // 보이는 크기 (회전 반영) — 빈 쪽 넣기와 같은 이웃 쪽
  const engine::PageSize neighbor = sizes[static_cast<std::size_t>(at > 0 ? at - 1 : 0)];
  auto command = std::make_shared<edit::InsertImagePagesCommand>(
      at, neighbor, std::move(*tab_->pending_image_pages->images));
  tab_->pending_image_pages->images.reset();
  tab_->last_image_pages_command = command;
  if (!edit_->run(command)) {
    tab_->last_image_pages_command.reset();
    tab_->pending_image_pages.reset();
    return;
  }
  show_undo_notice(tr("Inserted %n image(s) as pages", nullptr, command->count()), command);
}

// ---------------------------------------------------------------- 새 PDF (#351)

void MainWindow::on_new_document(const QStringList& images) {
  if (worker_stalled()) {  // 새 문서도 워커에서 만든다 (#121)
    show_stall_warning();
    return;
  }
  if (pending_new_) {
    show_transient(tr("Still creating the previous new PDF"));
    return;
  }
  // 만든 문서는 새 탭에서 연다 (#483) — 지금 문서를 버리지 않으므로 묻지 않는다
  show_new_document_dialog(images);
}

void MainWindow::show_new_document_dialog(const QStringList& images) {
  NewDocumentDialog dialog(settings_->new_document_defaults(), this);
  if (!images.isEmpty()) dialog.set_images(images);
  if (dialog.exec() != QDialog::Accepted) return;
  const NewDocumentRequest request = dialog.request();
  settings_->set_new_document_defaults(request.options);
  QString name = tr("Untitled.pdf");
  if (request.options.images && !request.images.isEmpty())
    name = QFileInfo(request.images.front()).completeBaseName() + QStringLiteral(".pdf");
  const QString path = QFileDialog::getSaveFileName(this, tr("New PDF"),
                                                    QDir(start_dir(DirKind::kNew)).filePath(name),
                                                    tr("PDF documents (*.pdf)"));
  if (path.isEmpty()) return;
  remember_dir(DirKind::kNew, path);
  start_new_document_job(request, path);
}

bool MainWindow::create_new_document(const NewDocumentRequest& request, const QString& path) {
  return start_new_document_job(request, path);
}

bool MainWindow::start_new_document_job(const NewDocumentRequest& request, const QString& path) {
  if (path.isEmpty()) return false;
  if (pending_new_) {
    show_transient(tr("Still creating the previous new PDF"));
    return false;
  }
  const int count =
      request.options.images ? static_cast<int>(request.images.size()) : request.count;
  if (count < 1 || count > engine::kMaxNewPages) {
    show_transient(tr("A new PDF can have 1 to %n page(s)", nullptr, engine::kMaxNewPages));
    return false;
  }
  if (find_tab(path) != nullptr) {  // 열린 문서 위에 만들면 그 문서의 원본을 잃는다 (모든 탭)
    show_transient(tr("The new PDF must be a different file from the open document"));
    return false;
  }
  PendingNewDocument pending;
  pending.request = request;
  pending.path = path;
  pending.generation = ++new_doc_generation_;
  pending_new_ = std::move(pending);
  if (!request.options.images) {
    write_new_document(
        edit::blank_pages(request.options.paper, request.options.landscape, request.count));
  } else {
    start_new_document({});
  }
  return pending_new_.has_value();
}

void MainWindow::start_new_document(std::vector<bool> force_pixels) {
  if (!pending_new_) return;
  const QStringList& paths = pending_new_->request.images;
  if (!new_doc_import_->start(paths, std::move(force_pixels))) {
    pending_new_.reset();
    return;
  }
  if (paths.size() > 1) show_transient(tr("Reading images… %1/%2").arg(0).arg(paths.size()));
}

void MainWindow::on_new_doc_import_finished() {
  auto outcome = new_doc_import_->take_outcome();
  if (!pending_new_) return;
  if (!outcome) {
    const Error& error = outcome.error().error;
    fail_new_document(tr("Cannot read %1: %2")
                          .arg(QFileInfo(outcome.error().path).fileName(),
                               QString::fromStdString(error.message)));
    return;
  }
  std::vector<engine::ImageSource> images;
  std::vector<bool> jpeg;
  images.reserve(outcome->size());
  for (ImportedImage& image : *outcome) {
    jpeg.push_back(std::holds_alternative<engine::JpegBytes>(image.spec.source));
    images.push_back(std::move(image.spec.source));
  }
  if (!pending_new_->retried) pending_new_->jpeg = std::move(jpeg);
  const NewDocumentDefaults& options = pending_new_->request.options;
  write_new_document(edit::image_pages(std::move(images), options.paper, options.fit));
}

void MainWindow::write_new_document(std::vector<engine::NewPageSpec> pages) {
  if (!pending_new_) return;
  show_transient(tr("Creating %1…").arg(QFileInfo(pending_new_->path).fileName()));
  const int generation = pending_new_->generation;
  const QString path = pending_new_->path;
  const QByteArray utf8 = path.toUtf8();
  const auto target =
      onpdf::path_from_utf8(std::string(utf8.constData(), static_cast<std::size_t>(utf8.size())));
  auto shared_pages = std::make_shared<std::vector<engine::NewPageSpec>>(std::move(pages));
  const QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  // PDFium 은 워커에서만 (원칙 2). 결과는 메인으로 넘기기만
  worker_.post(
      [dispatcher, self, generation, path, target, shared_pages](bool cancelled) {
        const auto progress = [dispatcher, self, generation](int done, int total) {
          if (total < 10 || (done % 10 != 0 && done != total)) return;
          dispatcher->post_to(self, [generation, done, total](MainWindow* window) {
            if (window->pending_new_ && window->pending_new_->generation == generation)
              window->show_transient(MainWindow::tr("Creating pages… %1/%2").arg(done).arg(total));
          });
        };
        auto result =
            cancelled ? onpdf::Result<engine::SaveResult>(
                            std::unexpected(Error{ErrorCode::kCancelled, "cancelled"}))
                      : engine::create_document_safely(target, std::move(*shared_pages), progress);
        auto shared = std::make_shared<onpdf::Result<engine::SaveResult>>(std::move(result));
        dispatcher->post_to(self, [generation, path, shared](MainWindow* window) {
          window->on_new_document_written(generation, path, std::move(*shared));
        });
      },
      engine::Priority::kHigh, engine::TaskKind::kSave);
}

void MainWindow::on_new_document_written(int generation, const QString& path,
                                         onpdf::Result<engine::SaveResult> result) {
  if (!pending_new_ || pending_new_->generation != generation) {
    // 만드는 동안 다른 문서를 열었다: 워커 작업은 멈추지 않으므로 파일은 생겼을 수 있다 (리뷰 I1)
    if (result) show_transient(tr("Created %1 (not opened)").arg(QFileInfo(path).fileName()));
    return;
  }
  if (!result) {
    // PDFium 이 넣지 못한 JPEG 은 픽셀로 한 번 더 (#349 와 같다)
    const auto& jpeg = pending_new_->jpeg;
    if (result.error().code == ErrorCode::kInvalidFormat && !pending_new_->retried &&
        std::find(jpeg.begin(), jpeg.end(), true) != jpeg.end()) {
      pending_new_->retried = true;
      start_new_document(jpeg);
      return;
    }
    fail_new_document(QString::fromStdString(result.error().message));
    return;
  }
  const PendingNewDocument done = std::move(*pending_new_);
  pending_new_.reset();
  open_file(done.path);  // 새 탭에서 (#483)
}

void MainWindow::fail_new_document(const QString& reason) {
  const QString name = pending_new_ ? QFileInfo(pending_new_->path).fileName() : QString();
  pending_new_.reset();
  show_transient(tr("Could not create %1").arg(name));
  QMessageBox box(QMessageBox::Warning, tr("New PDF"), tr("Could not create %1.").arg(name),
                  QMessageBox::Ok, this);
  box.setObjectName(QStringLiteral("new_document_failed"));
  box.setInformativeText(tr("%1\n\nNo file was created or changed.").arg(reason));
  box.exec();
}

void MainWindow::cancel_new_document() {
  if (new_doc_import_ != nullptr) new_doc_import_->cancel();
  if (pending_new_) {
    ++new_doc_generation_;
    pending_new_.reset();
  }
}

void MainWindow::cancel_image_import() {
  tab_->image_import->cancel();
  tab_->pending_image_pages.reset();
  tab_->last_image_pages_command.reset();
}

void MainWindow::on_edit_failed(onpdf::ErrorCode code, const QString& message) {
  view_->line_move_failed();         // (#465) 미리 옮긴 선택 테두리를 되돌린다
  tab_->last_decoration_command.reset();  // (#260) 결과 안내는 성공했을 때만
  if (tab_->pending_paragraph) {          // 문단 리플로우 (#248)
    PendingParagraph pending = std::move(*tab_->pending_paragraph);
    tab_->pending_paragraph.reset();
    const std::string text = message.toStdString();
    if (auto overlap = engine::parse_paragraph_overlap(text)) {
      QMessageBox box(QMessageBox::Question, tr("Edit Paragraph"),
                      tr("The edited paragraph is longer and overlaps the content below it."),
                      QMessageBox::NoButton, this);
      box.setObjectName(QStringLiteral("paragraph_overlap_confirm"));
      // 아래 내용 내리기 (#252): 못 하면 단추를 끄고 이유를 보인다
      QPushButton* push = box.addButton(tr("Move Content Down"), QMessageBox::AcceptRole);
      push->setObjectName(QStringLiteral("paragraph_push_below"));
      QPushButton* go = box.addButton(tr("Place Anyway"), QMessageBox::AcceptRole);
      QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
      if (overlap->push_possible) {
        box.setInformativeText(
            tr("Move Content Down shifts the text and images below the paragraph in the same "
               "column by the added height."));
        box.setDefaultButton(push);
      } else {
        push->setEnabled(false);
        box.setInformativeText(push_refusal_text(overlap->push_refusal));
        box.setDefaultButton(cancel);
      }
      box.exec();
      if (box.clickedButton() == push || box.clickedButton() == go)
        run_paragraph_replace(pending.page, pending.id, pending.text, pending.size, pending.color,
                              pending.runs, pending.probe, box.clickedButton() == go,
                              box.clickedButton() == push, pending.restyle);
      return;
    }
    if (text.starts_with(engine::kParagraphPushPrefix)) {
      show_transient(push_refusal_text(text.substr(engine::kParagraphPushPrefix.size())));
      return;
    }
    if (message == QLatin1String("paragraph-overflows-page")) {
      show_transient(tr("The edited paragraph does not fit on the page"));
      return;
    }
  }
  if (announce_replace(true)) return;             // (#467)
  if (object_edit_failed(code, message)) return;  // (#331)
  if (tab_->last_image_pages_command) {                // 이미지 쪽 삽입 (#349): 문서는 그대로다
    tab_->last_image_pages_command.reset();
    PendingImagePages pending = std::move(*tab_->pending_image_pages);
    tab_->pending_image_pages.reset();
    const bool any_jpeg = std::ranges::find(pending.jpeg, true) != pending.jpeg.end();
    if (code == ErrorCode::kInvalidFormat && !pending.retried && any_jpeg) {
      // PDFium 이 넣지 못한 JPEG(CMYK·일부 프로그레시브 등): JPEG 만 픽셀로 다시 디코딩한다
      std::vector<bool> force = pending.jpeg;
      pending.retried = true;
      pending.images.reset();
      start_image_import(std::move(pending), std::move(force));
      return;
    }
    show_transient(tr("Could not insert the images: %1").arg(message));
    return;
  }
  if (tab_->pending_image) {
    const PendingImage pending = *tab_->pending_image;
    tab_->pending_image.reset();
    tab_->last_image_command.reset();
    // PDFium 이 넣지 못한 JPEG(CMYK·일부 프로그레시브 등)은 디코딩해 픽셀로 다시 넣는다
    if (pending.jpeg && code == ErrorCode::kInvalidFormat && !pending.path.isEmpty()) {
      if (auto imported = import_image_file(pending.path, true)) {
        const engine::PageSize size =
            session_->handle().info().page_sizes.at(static_cast<std::size_t>(pending.page));
        imported->spec.rect = place_image(size, pending.origin, imported->pixel_width,
                                          imported->pixel_height, pending.center);
        tab_->pending_image =
            PendingImage{pending.path, pending.page, pending.origin, pending.center, false};
        if (run_add_image(pending.page, std::move(imported->spec))) return;
      }
    }
  }
  if (tab_->pending_insert && code == ErrorCode::kPasswordRequired) {
    // 삽입 소스가 암호 문서: 묻고 같은 삽입을 다시 시도한다 (취소하면 끝)
    const PendingInsert pending = *tab_->pending_insert;
    tab_->pending_insert.reset();
    if (!pending.alternates.isEmpty()) {  // 같은 입력의 다음 후보(원문)로 먼저 (#204)
      insert_pages_with(pending.path, pending.at, pending.alternates);
      return;
    }
    QInputDialog dialog(this);
    dialog.setObjectName(QStringLiteral("insert_password"));
    dialog.setWindowTitle(tr("Password"));
    dialog.setLabelText(tr("%1 is password protected. Enter the password.")
                            .arg(QFileInfo(pending.path).fileName()));
    dialog.setTextEchoMode(QLineEdit::Password);
    if (dialog.exec() != QDialog::Accepted || dialog.textValue().isEmpty()) return;
    insert_pages_from(pending.path, pending.at, dialog.textValue());
    return;
  }
  tab_->pending_insert.reset();
  if (tab_->last_redaction_command) {  // 리댁션 적용 실패 (#207): 표시는 그대로 남는다
    tab_->last_redaction_command.reset();
    tab_->redaction_remaining.clear();
    if (message.startsWith(QStringLiteral("redaction verify"))) {
      show_transient(tr("Redaction could not be verified, so nothing was changed"));
    } else if (message.startsWith(QStringLiteral("redaction: "))) {
      show_transient(tr("Could not redact: %1").arg(message.mid(11)));
    } else {
      show_transient(tr("Could not redact: %1").arg(message));
    }
    return;
  }
  if (code == ErrorCode::kPermissionDenied) {
    show_transient(
        tr("This document does not allow page extraction, so its pages cannot be inserted"));
    return;
  }
  // 줄 수정(#65)의 거절 사유는 사용자 문구로
  if (message.startsWith(QStringLiteral("displacement"))) {
    show_transient(tr("This line cannot be edited because text continues it on the same line"));
    return;
  }
  if (message.startsWith(QStringLiteral("shared-form"))) {
    show_transient(tr("Text inside a form shared by several pages cannot be edited"));
    return;
  }
  if (message.startsWith(QStringLiteral("content stream does not match")) ||
      message.startsWith(QStringLiteral("object-map-mismatch"))) {  // 순번 어긋남 (#393)
    show_transient(
        tr("The content structure of this document cannot be read, so the line cannot be edited"));
    return;
  }
  if (message.startsWith(QStringLiteral("line edit changed other content"))) {
    show_transient(tr("The line edit was cancelled because other content could change"));
    return;
  }
  if (message.startsWith(QStringLiteral("undo history evicted"))) {
    show_transient(tr("Undo history was cleared to stay within the memory limit"));
    return;
  }
  show_transient(tr("Could not edit: %1").arg(message));
}

// ---------------------------------------------------------------- 주석

namespace {

QIcon color_icon(engine::Color c) {
  return design::color_swatch_icon(c);
}

QString kind_name(engine::AnnotationKind kind) {
  switch (kind) {
    case engine::AnnotationKind::kHighlight:
      return MainWindow::tr("Highlight");
    case engine::AnnotationKind::kUnderline:
      return MainWindow::tr("Underline");
    case engine::AnnotationKind::kStrikeOut:
      return MainWindow::tr("Strikeout");
    case engine::AnnotationKind::kSquiggly:
      return MainWindow::tr("Squiggly");
    case engine::AnnotationKind::kText:
      return MainWindow::tr("Note");
    case engine::AnnotationKind::kInk:
      return MainWindow::tr("Pen");
    case engine::AnnotationKind::kSquare:
      return MainWindow::tr("Rectangle");
    case engine::AnnotationKind::kCircle:
      return MainWindow::tr("Ellipse");
    case engine::AnnotationKind::kLink:
      return MainWindow::tr("Link");
    case engine::AnnotationKind::kFreeText:
      return MainWindow::tr("Text Box");
    case engine::AnnotationKind::kLine:  // (#391)
      return MainWindow::tr("Line");
    case engine::AnnotationKind::kPolyLine:
      return MainWindow::tr("Polyline");
    case engine::AnnotationKind::kStamp:  // (#392)
      return MainWindow::tr("Stamp");
    case engine::AnnotationKind::kOther:
      break;
  }
  return MainWindow::tr("Annotation");
}

// PDF 날짜 "D:YYYYMMDDHHmmSS…" → "YYYY-MM-DD"
QString short_date(const std::string& pdf_date) {
  if (pdf_date.size() < 10 || pdf_date.rfind("D:", 0) != 0) return QString::fromStdString(pdf_date);
  const QString d = QString::fromStdString(pdf_date.substr(2, 8));
  return d.left(4) + QLatin1Char('-') + d.mid(4, 2) + QLatin1Char('-') + d.mid(6, 2);
}

}  // namespace

void MainWindow::build_annotation_ui() {
  // 도구·색·두께·투명도 동작은 주석 메뉴에 있고, 떠 있는 도구 줄(#330)과 선택 막대가 같이 쓴다
  QMenu* menu = menuBar()->addMenu(tr("A&nnotate"));
  tool_group_ = new QActionGroup(this);
  tool_group_->setExclusive(true);
  const QString names[kAnnotationToolCount] = {
      tr("&Select"),    tr("&Highlight"), tr("&Underline"), tr("Stri&keout"), tr("&Note"),
      tr("&Pen"),       tr("&Rectangle"), tr("&Ellipse"),   tr("&Text"),      tr("Ima&ge"),
      tr("Re&dact"),    tr("Er&aser"),    tr("Text &Box"),  tr("Type&writer"), tr("&Line"),
      tr("Arro&w"),     tr("Stam&p"),     tr("Copy &Area as Image")};
  const QString tips[kAnnotationToolCount] = {
      tr("Select text or pick an annotation"),
      tr("Highlight the dragged text"),
      tr("Underline the dragged text"),
      tr("Strike out the dragged text"),
      tr("Note at the clicked spot"),
      tr("Freehand line by dragging"),
      tr("Rectangle around the dragged area"),
      tr("Ellipse in the dragged area"),
      tr("Text box at the clicked spot (becomes page content)"),
      tr("Choose a file and place the image at the clicked spot"),
      tr("Mark text or an area to remove from the document (Apply Redactions removes it)"),
      tr("Delete the annotation you click"),
      tr("Text box annotation in the dragged area (other viewers show it the same way)"),
      tr("Single line of text at the clicked spot, without a border"),
      tr("Straight line by dragging (hold Shift for 45° steps)"),
      tr("Arrow by dragging; the head is at the end you release (hold Shift for 45° steps)"),
      tr("Stamp in the dragged area (click for the default size) — pick the stamp in Stamp ▸"),
      tr("Drag an area to copy it to the clipboard as an image")};
  const char* tool_ids[kAnnotationToolCount] = {
      "tool_select", "tool_highlight", "tool_underline", "tool_strikeout",  "tool_note",
      "tool_pen",    "tool_rectangle", "tool_ellipse",   "tool_text",       "tool_image",
      "tool_redact", "tool_eraser",    "tool_freetext",  "tool_typewriter", "tool_line",
      "tool_arrow",  "tool_stamp",     "tool_snapshot"};
  for (int i = 0; i < kAnnotationToolCount; ++i) {
    QAction* action = tool_group_->addAction(
        design::glyph_icon(tool_glyph(static_cast<AnnotationTool>(i))), names[i]);
    action->setCheckable(true);
    action->setStatusTip(tips[i]);
    name_action(action, tool_ids[i]);
    set_hint(action, tips[i]);
    action->setChecked(i == 0);
    connect(action, &QAction::triggered, this, [this, i](bool checked) {
      if (!checked) return;
      if (static_cast<AnnotationTool>(i) ==
          AnnotationTool::kRedact) {  // 제한 문서는 해제 먼저 (#207)
        on_redact_tool_triggered();
        return;
      }
      view_->set_tool(static_cast<AnnotationTool>(i));
      if (static_cast<AnnotationTool>(i) == AnnotationTool::kText)
        ensure_font_catalog();  // 줄 수정 전에 미리 (#73)
      if (static_cast<AnnotationTool>(i) == AnnotationTool::kSnapshot)
        show_transient(tr("Drag the area to copy"));  // (#395)
    });
    tool_actions_[i] = action;
    // 스냅숏(#395)은 주석이 아니라 보기 도구 — 보기 메뉴의 전체 화면 앞에 둔다
    if (static_cast<AnnotationTool>(i) == AnnotationTool::kSnapshot) {
      view_menu_->insertAction(full_screen_action_, action);
      view_menu_->insertSeparator(full_screen_action_);
    } else {
      menu->addAction(action);
    }
  }
  menu->addSeparator();
  // 색·두께·투명도: 선택이 있으면 그 주석, 없으면 새 도형·펜의 기본값
  color_menu_ = menu->addMenu(tr("&Color"));
  for (int i = 0; i < kPaletteSize; ++i) {
    const engine::Color c = kPalette[i];
    QAction* a = color_menu_->addAction(color_icon(c), tr(kPaletteNames[i]));
    a->setObjectName(QStringLiteral("color_%1").arg(i));
    connect(a, &QAction::triggered, this, [this, c] { set_annotation_color(c); });
  }
  width_menu_ = menu->addMenu(tr("&Width"));
  for (double w : {1.0, 2.0, 4.0, 8.0}) {
    QAction* a = width_menu_->addAction(tr("%1 pt").arg(w));
    a->setData(w);
    a->setObjectName(QStringLiteral("width_%1").arg(w));
    connect(a, &QAction::triggered, this, [this, w] { set_annotation_border_width(w); });
  }
  opacity_menu_ = menu->addMenu(tr("&Opacity"));
  for (int percent : {25, 50, 75, 100}) {
    const auto alpha = static_cast<std::uint8_t>((percent * 255 + 50) / 100);
    QAction* a = opacity_menu_->addAction(tr("%1%").arg(percent));
    a->setData(percent);
    a->setObjectName(QStringLiteral("opacity_%1").arg(percent));
    connect(a, &QAction::triggered, this, [this, alpha] { set_annotation_opacity(alpha); });
  }
  // 채움 (#390): 텍스트 상자의 배경 — 선택한 상자, 없으면 새 상자의 기본값
  fill_menu_ = menu->addMenu(tr("&Fill"));
  fill_menu_->menuAction()->setObjectName(QStringLiteral("annotation_fill"));
  {
    QAction* none = fill_menu_->addAction(tr("No Fill"));
    none->setObjectName(QStringLiteral("fill_none"));
    connect(none, &QAction::triggered, this, [this] { set_annotation_fill(std::nullopt); });
    for (int i = 0; i < kPaletteSize; ++i) {
      const engine::Color c = kPalette[i];
      QAction* a = fill_menu_->addAction(color_icon(c), tr(kPaletteNames[i]));
      a->setObjectName(QStringLiteral("fill_%1").arg(i));
      connect(a, &QAction::triggered, this, [this, c] { set_annotation_fill(c); });
    }
    QAction* custom = fill_menu_->addAction(tr("Choose Color…"));
    custom->setObjectName(QStringLiteral("fill_custom"));
    connect(custom, &QAction::triggered, this, [this] {
      const auto selected = view_->selected_annotation();
      const std::optional<engine::Color> current =
          selected && selected->freetext ? selected->freetext->fill : freetext_style_.fill;
      const QColor start = current ? QColor(current->r, current->g, current->b) : Qt::white;
      const QColor picked = QColorDialog::getColor(start, this, tr("Fill Color"));
      if (!picked.isValid()) return;
      set_annotation_fill(engine::Color{static_cast<std::uint8_t>(picked.red()),
                                        static_cast<std::uint8_t>(picked.green()),
                                        static_cast<std::uint8_t>(picked.blue()), 255});
    });
  }
  // 선·화살표 (#391): 끝 모양(시작 ▸·끝 ▸ 배타 체크)·선 모양(실선·점선) — 선택한 선, 없으면 새
  // 화살표·선의 기본값(설정 edit/arrow_end·edit/line_dashed)
  line_ending_menu_ = menu->addMenu(tr("Line &Ending"));
  line_ending_menu_->setObjectName(QStringLiteral("line_ending"));
  line_ending_menu_->menuAction()->setObjectName(QStringLiteral("line_ending"));
  line_ending_menu_->menuAction()->setEnabled(false);
  {
    const engine::LineEnding endings[kLineEndingChoices] = {
        engine::LineEnding::kNone, engine::LineEnding::kOpenArrow,
        engine::LineEnding::kClosedArrow, engine::LineEnding::kCircle, engine::LineEnding::kSquare};
    const char* suffixes[kLineEndingChoices] = {"none", "open_arrow", "closed_arrow", "circle",
                                                "square"};
    const auto build = [&](QMenu* sub, bool start, QAction** actions, const char* prefix) {
      auto* group = new QActionGroup(this);
      group->setExclusive(true);
      for (int i = 0; i < kLineEndingChoices; ++i) {
        const engine::LineEnding ending = endings[i];
        QAction* a = group->addAction(line_ending_text(ending));
        a->setCheckable(true);
        a->setChecked(i == 0);
        a->setData(static_cast<int>(ending));
        name_action(a, (std::string(prefix) + suffixes[i]).c_str());
        connect(a, &QAction::triggered, this, [this, start, ending](bool checked) {
          if (checked) set_line_ending(start, ending);
        });
        sub->addAction(a);
        actions[i] = a;
      }
    };
    line_start_menu_ = line_ending_menu_->addMenu(tr("&Start"));
    line_start_menu_->setObjectName(QStringLiteral("line_start"));
    line_start_menu_->menuAction()->setObjectName(QStringLiteral("line_start"));
    line_start_menu_->menuAction()->setEnabled(false);
    build(line_start_menu_, true, line_start_actions_, "line_start_");
    line_end_menu_ = line_ending_menu_->addMenu(tr("&End"));
    line_end_menu_->setObjectName(QStringLiteral("line_end"));
    line_end_menu_->menuAction()->setObjectName(QStringLiteral("line_end"));
    build(line_end_menu_, false, line_end_actions_, "line_end_");
  }
  line_dash_menu_ = menu->addMenu(tr("Line St&yle"));
  line_dash_menu_->setObjectName(QStringLiteral("line_dash"));
  line_dash_menu_->menuAction()->setObjectName(QStringLiteral("line_dash"));
  line_dash_menu_->menuAction()->setEnabled(false);
  {
    auto* group = new QActionGroup(this);
    group->setExclusive(true);
    const QString texts[2] = {tr("Solid"), tr("Dashed")};
    const char* ids[2] = {"line_dash_solid", "line_dash_dashed"};
    for (int i = 0; i < 2; ++i) {
      QAction* a = group->addAction(texts[i]);
      a->setCheckable(true);
      a->setChecked(i == 0);
      name_action(a, ids[i]);
      const bool dashed = i == 1;
      connect(a, &QAction::triggered, this, [this, dashed](bool checked) {
        if (checked) set_line_dashed(dashed);
      });
      line_dash_menu_->addAction(a);
      line_dash_actions_[i] = a;
    }
  }
  build_stamp_menus(menu);  // 도장 ▾ · 회전 ▸ (#392)
  delete_annotation_action_ =
      menu->addAction(design::glyph_icon(design::Glyph::kDelete), tr("Delete Annotation"), this,
                      [this] { delete_selected_annotation(); });
  delete_annotation_action_->setStatusTip(tr("Delete the selected annotation (Delete)"));
  name_action(delete_annotation_action_, "delete_annotation");
  delete_annotation_action_->setEnabled(false);
  // 서식 스포이트 (#319): 주석의 색·불투명도·두께를 다른 주석으로
  copy_style_action_ = menu->addAction(tr("Copy S&tyle"), this, [this] { copy_style(); });
  copy_style_action_->setObjectName(QStringLiteral("copy_annotation_style"));
  copy_style_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_C));
  copy_style_action_->setStatusTip(tr("Copy the style of the selected annotation or text"));
  copy_style_action_->setEnabled(false);
  paste_style_action_ = menu->addAction(tr("Paste Styl&e"), this, [this] { paste_style(); });
  paste_style_action_->setObjectName(QStringLiteral("paste_annotation_style"));
  paste_style_action_->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_V));
  paste_style_action_->setStatusTip(
      tr("Apply the copied style to the selected annotation or text"));
  paste_style_action_->setEnabled(false);
  menu->addSeparator();
  // 리댁션 (#207): 표시 → 적용
  apply_redactions_action_ =
      menu->addAction(design::glyph_icon(design::Glyph::kApplyRedaction), tr("Apply Redactions…"),
                      this, [this] { on_apply_redactions(); });
  apply_redactions_action_->setObjectName(QStringLiteral("apply_redactions"));
  apply_redactions_action_->setStatusTip(
      tr("Remove the text and images under the redaction marks from the document"));
  set_hint(apply_redactions_action_, apply_redactions_action_->statusTip());
  apply_redactions_action_->setEnabled(false);
  clear_redaction_marks_action_ =
      menu->addAction(tr("Clear Redaction Marks"), this, [this] { on_clear_redaction_marks(); });
  clear_redaction_marks_action_->setObjectName(QStringLiteral("clear_redaction_marks"));
  clear_redaction_marks_action_->setStatusTip(tr("Remove all redaction marks without applying"));
  clear_redaction_marks_action_->setEnabled(false);
  menu->addSeparator();
  const engine::AnnotationKind kinds[3] = {engine::AnnotationKind::kHighlight,
                                           engine::AnnotationKind::kUnderline,
                                           engine::AnnotationKind::kStrikeOut};
  const QString sel_names[3] = {tr("Highlight Selection"), tr("Underline Selection"),
                                tr("Strike Out Selection")};
  const QKeySequence keys[3] = {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H),
                                QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_U),
                                QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K)};
  const char* sel_ids[3] = {"highlight_selection", "underline_selection", "strikeout_selection"};
  for (int i = 0; i < 3; ++i) {
    const engine::AnnotationKind kind = kinds[i];
    markup_selection_actions_[i] = menu->addAction(
        sel_names[i], keys[i], this, [this, kind] { add_markup_from_selection(kind); });
    name_action(markup_selection_actions_[i], sel_ids[i]);
    markup_selection_actions_[i]->setEnabled(false);
    markup_selection_actions_[i]->setIcon(design::glyph_icon(i == 0   ? design::Glyph::kHighlight
                                                             : i == 1 ? design::Glyph::kUnderline
                                                                      : design::Glyph::kStrikeOut));
  }
  // 답글·검토 상태 (#389): 고른 주석에 답글(카드 작성칸으로) / 검토 상태 (배타 체크)
  menu->addSeparator();
  reply_annotation_action_ = menu->addAction(design::glyph_icon(design::Glyph::kReply),
                                             tr("Reply..."), this, [this] { on_reply_action(); });
  name_action(reply_annotation_action_, "reply_annotation");
  reply_annotation_action_->setStatusTip(tr("Reply to the selected annotation"));
  set_hint(reply_annotation_action_, reply_annotation_action_->statusTip());
  reply_annotation_action_->setEnabled(false);
  review_state_menu_ = menu->addMenu(tr("Review State"));
  review_state_menu_->setObjectName(QStringLiteral("review_state_menu"));
  review_state_menu_->menuAction()->setObjectName(QStringLiteral("review_state_menu"));
  review_state_menu_->menuAction()->setEnabled(false);
  {
    auto* group = new QActionGroup(this);
    group->setExclusive(true);
    const engine::ReviewState states[5] = {
        engine::ReviewState::kNone, engine::ReviewState::kAccepted, engine::ReviewState::kRejected,
        engine::ReviewState::kCancelled, engine::ReviewState::kCompleted};
    const char* ids[5] = {"review_state_none", "review_state_accepted", "review_state_rejected",
                          "review_state_cancelled", "review_state_completed"};
    for (int i = 0; i < 5; ++i) {
      const engine::ReviewState state = states[i];
      QAction* a = group->addAction(review_state_text(state));
      a->setCheckable(true);
      a->setChecked(i == 0);
      name_action(a, ids[i]);
      connect(a, &QAction::triggered, this, [this, state](bool checked) {
        if (!checked) return;
        const auto annot = view_->selected_annotation();
        if (!annot || !set_review_state(view_->selected_annotation_page(), annot->id, state))
          sync_review_state_menu();  // 거절되면 체크를 지금 상태로 되돌린다
      });
      review_state_menu_->addAction(a);
      review_state_actions_[i] = a;
    }
  }
  build_tool_strip();
  // 선택 막대·속성 패널·오른쪽 클릭 메뉴의 색 ▾·글자 크기 ▾ — 동작 이름이 있는 하위 메뉴
  selection_color_action_ = new QAction(tr("Annotation color"), this);
  selection_color_action_->setObjectName(QStringLiteral("selection_color"));
  selection_color_action_->setMenu(color_menu_);
  auto* size_menu = new QMenu(this);
  for (int i = 0; i < text_size_combo_->count(); ++i) {
    const double size = text_size_combo_->itemData(i).toDouble();
    QAction* a = size_menu->addAction(text_size_combo_->itemText(i));
    a->setData(size);
    connect(a, &QAction::triggered, this, [this, size] { set_text_size(size); });
  }
  selection_size_action_ = new QAction(tr("Text size"), this);
  selection_size_action_->setObjectName(QStringLiteral("selection_text_size"));
  selection_size_action_->setMenu(size_menu);
  edit_note_action_ = new QAction(tr("Edit Note..."), this);
  edit_note_action_->setObjectName(QStringLiteral("edit_note"));
  connect(edit_note_action_, &QAction::triggered, this, [this] {
    if (const auto annot = view_->selected_annotation())
      on_annotation_edit_requested(view_->selected_annotation_page(), *annot);
  });
  right_panel_->properties()->set_actions(
      {selection_color_action_, opacity_menu_->menuAction(), width_menu_->menuAction(),
       copy_style_action_, paste_style_action_, edit_note_action_, delete_annotation_action_});
  right_panel_->cards()->set_actions({selection_color_action_, opacity_menu_->menuAction(),
                                      width_menu_->menuAction(), edit_note_action_,
                                      delete_annotation_action_});
  undo_notice_ = new UndoNotice(view_->viewport());
  connect(undo_notice_, &UndoNotice::undo_requested, this, [this] {
    // 안내 뒤에 다른 편집이 있었으면 그것을 되돌리지 않는다
    const auto want = tab_->undo_notice_command.lock();
    if (want != nullptr && edit_->undo_command() == want && undo_action_->isEnabled()) {
      undo_action_->trigger();
    } else {
      show_transient(tr("Another edit was made since then, so nothing was undone"));
    }
  });
  selection_toolbar_ = new SelectionToolbar(view_->viewport());
  selection_toolbar_timer_ = new QTimer(this);
  selection_toolbar_timer_->setSingleShot(true);
  selection_toolbar_timer_->setInterval(120);  // 끌어서 고르는 동안 깜박이지 않게
  connect(selection_toolbar_timer_, &QTimer::timeout, this, &MainWindow::update_selection_toolbar);
}

// 탭별 도구 줄 (#330): 문서 viewport 위 가운데. 보일지·자리는 place_tool_strip 이 정한다
void MainWindow::build_tool_strip() {
  ToolStripActions actions;
  std::copy(std::begin(tool_actions_), std::end(tool_actions_), actions.tools.begin());
  actions.apply_redactions = apply_redactions_action_;
  actions.color = color_menu_;
  actions.width = width_menu_;
  actions.opacity = opacity_menu_;
  actions.stamp = stamp_menu_;  // (#392)
  tool_strip_ = new ToolStrip(actions, view_->viewport());
  connect(tool_strip_, &ToolStrip::color_picked, this,
          [this](const engine::Color& color) { set_annotation_color(color); });
  update_color_icon();
  // 텍스트 크기 (텍스트 도구 전용)
  text_size_combo_ = tool_strip_->text_size_combo();
  for (int pt : {8, 10, 12, 14, 18, 24, 36, 48, 72})
    text_size_combo_->addItem(tr("%1 pt").arg(pt), pt);
  // 직접 입력 (#141): 목록에 없는 크기(10.5pt 등)도 넣을 수 있다. 입력은 "12.5" 또는 "12.5 pt" —
  // 검사는 parse_text_size
  text_size_combo_->setEditable(true);
  text_size_combo_->setInsertPolicy(QComboBox::NoInsert);
  text_size_combo_->setMinimumContentsLength(6);
  text_size_combo_->setCurrentIndex(5);  // 24pt
  connect(text_size_combo_, &QComboBox::currentIndexChanged, this, [this](int index) {
    if (index < 0 || syncing_text_size_) return;
    set_text_size(text_size_combo_->itemData(index).toDouble());
  });
  connect(text_size_combo_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
    if (syncing_text_size_) return;
    if (const auto typed = parse_text_size(text_size_combo_->currentText())) {
      set_text_size(*typed);
    } else {
      update_property_buttons();  // 못 읽으면 현재 값으로 되돌린다
    }
  });
  update_property_buttons();
}

void MainWindow::place_tool_strip() {
  if (tool_strip_ == nullptr) return;
  const bool wanted = tool_strip_->mode() != ToolStrip::Mode::kNone && session_->has_document() &&
                      view_->has_document() && !page_organizer_visible() && !reading_mode_;
  const design::ShellMetrics& m = design::current().shell_metrics;
  const int width = view_->viewport()->width();
  if (!wanted || !tool_strip_->fit(width - 2 * design::space::kXs)) {
    tool_strip_->hide();
    view_->set_top_inset(0);
    return;
  }
  const QSize size = tool_strip_->sizeHint();
  const int shadow = tool_strip_->shadow_extent();
  tool_strip_->setGeometry((width - size.width()) / 2, m.tool_strip_margin - shadow, size.width(),
                           size.height());
  tool_strip_->show();
  tool_strip_->raise();
  view_->set_top_inset(m.tool_strip_margin + size.height() - 2 * shadow);
}

void MainWindow::schedule_selection_toolbar() {
  if (selection_toolbar_ == nullptr) return;
  selection_toolbar_->hide();
  selection_toolbar_timer_->start();
}

void MainWindow::show_undo_notice(const QString& text,
                                  std::shared_ptr<const edit::Command> command) {
  if (undo_notice_ == nullptr) return;
  tab_->undo_notice_command = command;
  undo_notice_->show_message(text);
}

void MainWindow::update_properties_panel() {
  if (right_panel_ == nullptr) return;
  PropertiesPanel* panel = right_panel_->properties();
  if (const auto annot = view_->selected_annotation()) {
    selection_color_action_->setIcon(color_icon(annotation_color_));
    edit_note_action_->setEnabled(annotation_edits_allowed_ &&
                                  annot->kind == engine::AnnotationKind::kText);
    const std::optional<AnnotationThread> thread = selected_thread();  // (#389)
    panel->show_annotation(view_->selected_annotation_page(), *annot, thread ? &*thread : nullptr);
    right_panel_->cards()->set_selected(view_->selected_annotation_page(),
                                        QString::fromStdString(annot->id));
    return;
  }
  edit_note_action_->setEnabled(false);
  right_panel_->cards()->set_selected(-1, QString());
  if (const auto target = text_target()) {
    panel->show_text(text_field_values(*target));
    return;
  }
  if (const auto object = view_->selected_object();
      object && object->kind == engine::ObjectKind::kImage && session_->has_document() &&
      object->page >= 0 && object->page < session_->handle().info().page_count) {
    const engine::PageSize size =
        session_->handle().info().page_sizes[static_cast<std::size_t>(object->page)];
    panel->show_image({object->bbox,
                       {size.width, size.height},
                       object->pixel_width,
                       object->pixel_height,
                       object->filter,
                       view_->selected_object_locked() || !content_edits_allowed_,
                       view_->selected_object_locked() ? locked_image_reason() : QString()});
    return;
  }
  update_document_info();
  panel->show_document();
}

void MainWindow::update_selection_toolbar() {
  update_properties_panel();
  if (selection_toolbar_ == nullptr) return;
  // 읽기 모드(#326)·편집 실행 중·오른쪽 클릭 메뉴가 열린 동안에는 띄우지 않는다. 편집이 끝나면
  // state_changed 가 다시 부른다
  if (reading_mode_ || edit_->busy() || context_menu_open_ || page_organizer_visible()) {
    selection_toolbar_->hide();
    return;
  }
  if (QApplication::mouseButtons() != Qt::NoButton) {  // 아직 끌고 있다
    selection_toolbar_->hide();
    selection_toolbar_timer_->start();
    return;
  }
  QRectF anchor;
  SelectionTarget target = SelectionTarget::kNone;
  std::optional<engine::Color> color;
  double text_size = 0.0;
  const auto add_rect = [&](int page, const onpdf::Rect& r) {
    const QPointF a = view_->page_point_to_viewport(page, {r.x, r.y});
    const QPointF b = view_->page_point_to_viewport(page, {r.x + r.w, r.y + r.h});
    anchor = anchor.united(QRectF(a, b).normalized());
  };
  if (view_->has_selection()) {
    target = SelectionTarget::kGlyphs;
    for (const auto& [page, rects] : view_->selection_markup_items())
      for (const onpdf::Rect& r : rects) add_rect(page, r);
  } else if (const auto annot = view_->selected_annotation()) {
    if (annot->kind == engine::AnnotationKind::kFreeText && annot->freetext) {  // (#390)
      target = SelectionTarget::kFreeText;
      color = annot->freetext->text_color;
      text_size = annot->freetext->font_size;
    } else if (annot->line) {  // (#391)
      target = SelectionTarget::kLine;
      if (annot->has_color) color = annot->color;
    } else if (annot->stamp) {  // (#392)
      target = SelectionTarget::kStamp;
      if (annot->stamp->text) color = annot->stamp->text->color;
    } else {
      target = has_border_width(annot->kind) ? SelectionTarget::kShape : SelectionTarget::kMarkup;
      if (annot->has_color) color = annot->color;
    }
    add_rect(view_->selected_annotation_page(), annot->rect);
  } else if (const auto line = view_->selected_line();
             line && line->info.editable && session_->handle().info().signature_count == 0) {
    target = SelectionTarget::kText;
    const bool paragraph = line->paragraph && line->info.paragraph != nullptr;
    add_rect(line->page, paragraph ? line->info.paragraph->bbox : line->info.bbox);
    text_size = line->info.font_size;
    color = paragraph ? line->info.paragraph->color : line->info.color;
  } else if (const auto object = view_->selected_object()) {
    add_rect(object->page, object->bbox);
    if (object->kind == engine::ObjectKind::kText) {
      target = SelectionTarget::kText;
      text_size = object->font_size;
      color = object->color;
    } else {
      target = view_->selected_object_locked()     ? SelectionTarget::kLockedImage
               : view_->selected_object_original() ? SelectionTarget::kOriginalImage
                                                   : SelectionTarget::kImage;
    }
  }
  const bool text_target = target == SelectionTarget::kText;
  const bool freetext_target = target == SelectionTarget::kFreeText;
  selection_color_action_->setEnabled(text_target       ? content_edits_allowed_
                                      : freetext_target ? freetext_allowed_
                                                        : annotation_edits_allowed_);
  selection_size_action_->setEnabled(freetext_target ? freetext_allowed_ : content_edits_allowed_);
  update_object_actions();
  const std::optional<TextTarget> text =
      target == SelectionTarget::kText ? this->text_target() : std::nullopt;
  QList<SelectionButton> buttons;
  const auto stamp_annot = view_->selected_annotation();
  const bool stamp_ours = target == SelectionTarget::kStamp && stamp_annot && stamp_annot->stamp &&
                          stamp_change_block(*stamp_annot).isEmpty();
  for (const SelectionEntry& entry : selection_layout(target)) {
    if (entry.item == SelectionItem::kPasteStyle && !copied_text_style_) continue;
    if (target == SelectionTarget::kStamp) {  // (#392) 색은 우리 텍스트 도장, 회전·불투명도는 우리 것
      if (entry.item == SelectionItem::kColor &&
          !(stamp_ours && stamp_annot->stamp->kind == engine::StampKind::kText))
        continue;
      if ((entry.item == SelectionItem::kRotate || entry.item == SelectionItem::kOpacity) &&
          !stamp_ours)
        continue;
    }
    SelectionButton b{entry, nullptr, QString(), std::nullopt};
    switch (entry.item) {
      case SelectionItem::kHighlight:
        b.action = markup_selection_actions_[0];
        b.text = tr("Highlight");
        break;
      case SelectionItem::kUnderline:
        b.action = markup_selection_actions_[1];
        b.text = tr("Underline");
        break;
      case SelectionItem::kStrikeOut:
        b.action = markup_selection_actions_[2];
        b.text = tr("Strikeout");
        break;
      case SelectionItem::kCopy:
        b.action = copy_action_;
        b.text = tr("Copy");
        break;
      case SelectionItem::kFont:
        b.action = selection_font_action_;
        b.text = !text ? tr("Font") : font_button_text(*text);
        break;
      case SelectionItem::kAlign:
        b.action = align_menu_->menuAction();
        b.text = tr("Align");
        break;
      case SelectionItem::kCopyStyle:
        b.action = copy_style_action_;
        b.text = tr("Copy Style");
        break;
      case SelectionItem::kPasteStyle:
        b.action = paste_style_action_;
        b.text = tr("Paste Style");
        break;
      case SelectionItem::kReplaceImage:
        b.action = replace_image_action_;
        b.text = tr("Replace");
        break;
      case SelectionItem::kRotateImage:
        b.action = rotate_image_action_;
        b.text = tr("Rotate");
        break;
      case SelectionItem::kSendToBack:
        b.action = image_back_action_;
        b.text = tr("Send to Back");
        break;
      case SelectionItem::kExportImage:
        b.action = export_image_action_;
        b.text = tr("Export");
        break;
      case SelectionItem::kTextSize:
        b.action = selection_size_action_;
        b.text = tr("%1 pt").arg(QString::number(text_size, 'g', 4));
        break;
      case SelectionItem::kColor:
        b.action = selection_color_action_;
        b.text = tr("Color");
        b.swatch = color;
        break;
      case SelectionItem::kCompare:
        b.action = compare_action_;
        b.text = tr("Before/After");
        break;
      case SelectionItem::kWidth:
        b.action = width_menu_->menuAction();
        b.text = tr("Width");
        break;
      case SelectionItem::kOpacity:
        b.action = opacity_menu_->menuAction();
        b.text = tr("Opacity");
        break;
      case SelectionItem::kFill:  // (#390)
        b.action = fill_menu_->menuAction();
        b.text = tr("Fill");
        if (const auto annot = view_->selected_annotation(); annot && annot->freetext)
          b.swatch = annot->freetext->fill;
        break;
      case SelectionItem::kReply:  // (#389)
        b.action = reply_annotation_action_;
        b.text = tr("Reply");
        break;
      case SelectionItem::kReviewState:  // (#475) 오른쪽 클릭 메뉴와 같은 하위 메뉴
        sync_review_state_menu();
        b.action = review_state_menu_->menuAction();
        b.text = tr("Review");
        break;
      case SelectionItem::kLineEnding:  // (#391)
        b.action = line_ending_menu_->menuAction();
        b.text = tr("Ending");
        break;
      case SelectionItem::kDash:
        b.action = line_dash_menu_->menuAction();
        b.text = tr("Style");
        break;
      case SelectionItem::kRotate:  // (#392)
        b.action = stamp_rotate_menu_->menuAction();
        b.text = tr("Rotate");
        break;
      case SelectionItem::kDelete:
        b.action = delete_annotation_action_;
        b.text = tr("Delete");
        break;
    }
    buttons.push_back(b);
  }
  if (buttons.isEmpty() || anchor.isEmpty()) {
    selection_toolbar_->hide();
    return;
  }
  selection_toolbar_->set_buttons(buttons);
  selection_toolbar_->show_near(anchor.toAlignedRect(), view_->top_inset());
}

QAction* MainWindow::tool_action(AnnotationTool tool) const {
  return tool_actions_[static_cast<int>(tool)];
}

void MainWindow::update_color_icon() {
  // 텍스트 상자 도구(#390)에서는 팔레트가 새 상자의 글자 색을 보인다
  if (tool_strip_ != nullptr)
    tool_strip_->set_colors(
        freetext_tool_active() ? freetext_style_.text_color : annotation_color_, text_color_);
}

bool MainWindow::freetext_tool_active() const noexcept {
  return view_ != nullptr && (view_->tool() == AnnotationTool::kFreeText ||
                              view_->tool() == AnnotationTool::kTypewriter);
}

bool MainWindow::line_tool_active() const noexcept {
  return view_ != nullptr && is_line_tool(view_->tool());
}

const engine::AnnotationInfo* MainWindow::annotation_info(int page, const std::string& id) const {
  const auto* list = view_->annotations(page);
  if (list == nullptr) return nullptr;
  for (const engine::AnnotationInfo& a : *list)
    if (a.id == id) return &a;
  return nullptr;
}

void MainWindow::update_property_buttons() {
  if (text_size_combo_ != nullptr) {
    // 선택한 텍스트 상자의 크기를 콤보에 비춘다 (선택이 없으면 기본값)
    const auto selected = view_->selected_text_box();
    const auto line = view_->selected_line();
    const auto annot = view_->selected_annotation();
    const double shown = annot && annot->freetext ? annot->freetext->font_size  // (#390)
                         : line                   ? line->info.font_size
                         : selected               ? selected->font_size
                         : freetext_tool_active() ? freetext_style_.font_size
                                                  : text_size_;
    show_text_size(shown);
  }
  if (tool_strip_ == nullptr) return;
  design::ShellButton* const width = tool_strip_->width_button();
  design::ShellButton* const opacity = tool_strip_->opacity_button();
  // 선택이 있으면 그 주석의 값, 없으면 새 도형·펜(텍스트 상자 도구면 새 상자)의 기본값
  if (auto selected = view_->selected_annotation(); selected) {
    const bool unknown = selected->has_bs && !selected->has_border;  // /BS /W 는 읽을 수 없다
    width->setText(selected->freetext ? width_text(selected->freetext->border_width)
                   : selected->line   ? width_text(selected->has_border ? selected->border_width
                                                                        : 1.0)  // (#391)
                   : has_border_width(selected->kind) && !unknown
                       ? width_text(selected->has_border ? selected->border_width : 1.0)
                       : tr("Width"));
    opacity->setText(opacity_text(selected->opacity));
  } else if (freetext_tool_active()) {
    width->setText(width_text(freetext_style_.border_width));
    opacity->setText(opacity_text(freetext_style_.opacity / 255.0));
  } else if (stamp_tool_active()) {  // (#392): 도장에는 두께가 없다
    width->setText(tr("Width"));
    opacity->setText(opacity_text(stamp_alpha_ / 255.0));
  } else {
    width->setText(width_text(shape_border_width_));
    opacity->setText(opacity_text(shape_alpha_ / 255.0));
  }
  place_tool_strip();  // 값의 글 폭이 바뀌었을 수 있다
}

void MainWindow::set_annotation_border_width(double width) {
  if (set_selected_freetext_style([width](engine::FreeTextStyle& s) { s.border_width = width; },
                                  tr("Changed the border of the text box")))
    return;  // (#390)
  if (set_selected_line_style([width](engine::LineState& s) { s.border_width = width; },
                              tr("Changed the width of the line")))
    return;  // (#391)
  if (!view_->selected_annotation() && freetext_tool_active()) {  // 새 상자의 기본값
    freetext_style_.border_width = width;
    settings_->set_freetext_border_width(width);
    update_property_buttons();
    return;
  }
  if (auto selected = view_->selected_annotation(); selected) {
    if (!annotation_edits_allowed_ || !has_border_width(selected->kind) || !warn_signature_once())
      return;
    const bool recreate = selected->has_bs;
    if (edit_->run(std::make_shared<edit::SetAnnotationBorderWidthCommand>(
            view_->selected_annotation_page(), selected->id, width))) {
      show_transient(recreate ? tr("The annotation was made by another program, so it was "
                                   "recreated (undo may not restore the original width)")
                              : tr("Changed the width of the selected annotation"));
    }
    return;
  }
  shape_border_width_ = width;
  settings_->set_border_width(width);  // (#129) — changed → apply_settings 는 같은 값이라 no-op
  update_property_buttons();
}

void MainWindow::set_annotation_opacity(std::uint8_t alpha) {
  // 텍스트 상자(#390)의 불투명도는 채움(/C)과 함께 /CA 로만 써진다 — 채움 없는 상자는 안내만
  if (const auto selected = view_->selected_annotation();
      selected && selected->freetext && !selected->freetext->fill && alpha < 255) {
    show_transient(tr("Give the text box a fill first; opacity applies to the fill"));
    update_property_buttons();
    return;
  }
  if (set_selected_freetext_style([alpha](engine::FreeTextStyle& s) { s.opacity = alpha; },
                                  tr("Changed the opacity of the text box")))
    return;  // (#390)
  if (set_selected_line_style([alpha](engine::LineState& s) { s.color.a = alpha; },
                              tr("Changed the opacity of the line")))
    return;  // (#391)
  {  // 도장 (#392)
    engine::StampUpdate update;
    update.opacity = alpha;
    if (set_selected_stamp(std::move(update), tr("Changed the opacity of the stamp"))) return;
  }
  if (!view_->selected_annotation() && stamp_tool_active()) {  // 새 도장의 기본값
    stamp_alpha_ = alpha;
    settings_->set_stamp_opacity_percent((alpha * 100 + 127) / 255);
    update_property_buttons();
    return;
  }
  if (!view_->selected_annotation() && freetext_tool_active()) {
    freetext_style_.opacity = alpha;
    settings_->set_freetext_opacity_percent((alpha * 100 + 127) / 255);
    update_property_buttons();
    return;
  }
  if (auto selected = view_->selected_annotation(); selected) {
    if (!annotation_edits_allowed_ || !warn_signature_once()) return;
    if (edit_->run(std::make_shared<edit::SetAnnotationOpacityCommand>(
            view_->selected_annotation_page(), selected->id, alpha))) {
      show_transient(tr("Changed the opacity of the selected annotation"));
    }
    return;
  }
  shape_alpha_ = alpha;
  settings_->set_opacity_percent((alpha * 100 + 127) / 255);  // (#129)
  update_property_buttons();
}

std::string MainWindow::annotation_author() const {
  // OS 로그인 이름은 개인 정보라 파일에 쓰지 않는다. 설정의 작성자 이름(#129, 기본 빈 값)만 쓴다
  return settings_->author().toStdString();
}

void MainWindow::set_annotation_color(engine::Color color) {
  // 주석이 선택돼 있으면 그 주석의 색만 바꾼다 (다음 주석의 기본 색은 그대로). 선택이 없을 때만
  // 기본 색을 바꾼다
  if (set_selected_freetext_style(
          [color](engine::FreeTextStyle& s) {
            s.text_color = color;
            s.text_color.a = 255;
          },
          tr("Changed the text color of the text box")))
    return;  // (#390)
  if (set_selected_line_style(
          [color](engine::LineState& s) {
            const std::uint8_t a = s.color.a;  // 불투명도는 따로
            s.color = color;
            s.color.a = a;
          },
          tr("Changed the color of the line")))
    return;  // (#391)
  if (const auto selected = view_->selected_annotation(); selected && selected->stamp) {  // (#392)
    if (selected->stamp->kind != engine::StampKind::kText) {
      show_transient(tr("Image stamps have no color to change"));
      return;
    }
    engine::StampUpdate update;
    update.color = color;
    set_selected_stamp(std::move(update), tr("Changed the color of the stamp"));
    return;
  }
  if (!view_->selected_annotation() && !view_->selected_line() && !view_->selected_text_box() &&
      freetext_tool_active()) {  // 새 상자의 글자 색
    freetext_style_.text_color = color;
    freetext_style_.text_color.a = 255;
    settings_->set_freetext_text_color(freetext_style_.text_color);
    update_color_icon();
    return;
  }
  if (auto selected = view_->selected_annotation(); selected) {
    if (!annotation_edits_allowed_ || !warn_signature_once()) return;
    if (edit_->run(std::make_shared<edit::SetAnnotationColorCommand>(
            view_->selected_annotation_page(), selected->id, color))) {
      show_transient(
          tr("Changed the color of the selected annotation (the default color for new annotations "
             "is unchanged)"));
    }
    return;
  }
  if (auto line = view_->selected_line();
      line) {  // 기존 줄의 색만 (#69). 불가 줄은 안내만 (기본값도 그대로)
    if (!line->info.editable) {
      show_transient(line_reason_text(line->info));
      return;
    }
    if (line->paragraph && line->info.paragraph) {  // 문단 (#248)
      const auto& para = *line->info.paragraph;
      run_paragraph_replace(line->page, para.id, std::nullopt, std::nullopt, color, para.runs,
                            QString::fromStdString(para.text));
      return;
    }
    if (line->info.color.r == color.r && line->info.color.g == color.g &&
        line->info.color.b == color.b && !line->info.mixed_colors)
      return;
    if (!confirm_mixed_line(line->info)) return;
    std::vector<std::shared_ptr<const edit::FontFace>> faces;
    if (preserves_runs(line->info)) {  // 구간마다 자기 글꼴로 (#239)
      RunFonts fonts = run_fonts_for(line->info.runs, QString::fromStdString(line->info.text));
      if (!confirm_run_fonts(fonts.missing)) return;
      faces = std::move(fonts.faces);
    }
    run_line_replace(
        line->page, line->info.id, std::nullopt, std::nullopt, color,
        fallback_font_for(line->info.font_name, QString::fromStdString(line->info.text)),
        std::move(faces));
    return;
  }
  if (auto selected = view_->selected_text_box(); selected) {  // 선택한 텍스트 상자의 색만
    if (selected->paragraph) {                                 // 문단 상자 (#248)
      run_paragraph_replace(selected->page, selected->box, std::nullopt, std::nullopt, color,
                            selected->style_runs(), QString::fromStdString(selected->text));
      return;
    }
    if (selected->color.r == color.r && selected->color.g == color.g &&
        selected->color.b == color.b && selected->runs.size() <= 1)
      return;
    if (selected->runs.size() > 1) {  // 구간을 지켜 고친 줄 (#239)
      RunFonts fonts = run_fonts_for(selected->runs, QString::fromStdString(selected->text));
      if (!confirm_run_fonts(fonts.missing)) return;
      run_line_replace(
          selected->page, selected->box, std::nullopt, std::nullopt, color,
          fallback_font_for(selected->font_name, QString::fromStdString(selected->text)),
          std::move(fonts.faces));
    } else if (selected->original_font)
      run_line_replace(
          selected->page, selected->box, std::nullopt, std::nullopt, color,
          fallback_font_for(selected->font_name,
                            QString::fromStdString(selected->text)));  // 원본 글꼴 유지
    else
      replace_selected_text(std::nullopt, std::nullopt, color);
    return;
  }
  annotation_color_ = color;
  text_color_ = color;                     // 새 텍스트도 같은 색 (기본값만 다르다: 텍스트는 검정)
  settings_->set_annotation_color(color);  // (#129)
  settings_->set_text_color(color);
  update_color_icon();
}

bool MainWindow::add_markup_from_selection(engine::AnnotationKind kind) {
  if (!annotation_edits_allowed_ || !view_->has_document()) return false;
  const MarkupItems items = view_->selection_markup_items();
  if (items.empty()) return false;
  on_markup_requested(kind, items);
  return true;
}

void MainWindow::on_markup_requested(engine::AnnotationKind kind, const MarkupItems& items) {
  if (!annotation_edits_allowed_ || items.empty()) return;
  if (!warn_signature_once()) return;
  std::vector<std::pair<int, engine::AnnotationSpec>> specs;
  for (const auto& [page, rects] : items) {
    engine::AnnotationSpec spec;
    spec.kind = kind;
    spec.quads = rects;
    spec.color = annotation_color_;
    spec.flags = engine::kAnnotFlagPrint;
    spec.author = annotation_author();
    specs.emplace_back(page, std::move(spec));
  }
  edit_->run(std::make_shared<edit::AddAnnotationsCommand>(std::move(specs)));
}

void MainWindow::on_note_requested(int page, onpdf::Point pt) {
  if (!annotation_edits_allowed_) return;
  AnnotationDialog dialog(tr("Note"), QString(), this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QString text = dialog.text().trimmed();
  if (text.isEmpty()) return;  // 빈 메모는 만들지 않는다
  add_note(page, pt, text);
}

bool MainWindow::add_note(int page, onpdf::Point pt, const QString& contents) {
  if (!annotation_edits_allowed_ || !view_->has_document()) return false;
  if (!warn_signature_once()) return false;
  engine::AnnotationSpec spec;
  spec.kind = engine::AnnotationKind::kText;
  spec.rect = {pt.x - 10, pt.y - 10, 20, 20};
  spec.flags = engine::kAnnotFlagPrint | engine::kAnnotFlagNoZoom | engine::kAnnotFlagNoRotate;
  spec.color = annotation_color_;
  spec.contents = contents.toStdString();
  spec.author = annotation_author();
  return edit_->run(std::make_shared<edit::AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{page, std::move(spec)}}));
}

// ---------------------------------------------------------------- 텍스트 추가 (#45)

void MainWindow::load_bundled_text_font() {
  // 빌드가 third_party/fonts/ 의 Noto Sans KR 을 실행 파일 옆 fonts/ 로 복사한다 (fetch_fonts.py).
  // 없으면 도구 비활성
  const QString dir = QCoreApplication::applicationDirPath();
  for (const QString& candidate :
       {dir + QStringLiteral("/fonts/NotoSansKR[wght].ttf"),
        dir + QStringLiteral("/../Resources/fonts/NotoSansKR[wght].ttf")}) {
    if (QFileInfo::exists(candidate) && set_text_font(candidate)) return;
  }
}

void MainWindow::set_font_catalog(std::shared_ptr<const edit::FontCatalog> catalog) {
  font_catalog_ = std::move(catalog);
  fallback_cache_.clear();
  if (font_popup_ != nullptr && font_popup_->isVisible()) refresh_font_popup();
}

void MainWindow::ensure_font_catalog() {
  if (font_catalog_ != nullptr || font_scan_started_) return;
  font_scan_started_ = true;
  catalog_loader_->start(platform::system_font_dirs());
}

std::shared_ptr<const edit::FontFace> MainWindow::load_catalog_font(const edit::FontEntry& entry) {
  const std::string key = onpdf::path_to_utf8(entry.path) + "#" + std::to_string(entry.face_index);
  for (auto it = fallback_cache_.begin(); it != fallback_cache_.end(); ++it) {
    if (it->first != key) continue;
    auto face = it->second;
    fallback_cache_.erase(it);
    fallback_cache_.emplace_back(key, face);  // 최근 사용을 뒤로
    return face;
  }
  auto face = edit::FontFace::load(entry.path, entry.face_index);
  if (!face) return nullptr;
  fallback_cache_.emplace_back(key, *face);
  if (fallback_cache_.size() > 8) fallback_cache_.erase(fallback_cache_.begin());
  return *face;
}

std::shared_ptr<const edit::FontFace> MainWindow::fallback_font_for(
    const std::string& base_font_name, const QString& text) {
  return fallback_font_for(base_font_name, text, style_from_name(base_font_name), nullptr);
}

std::shared_ptr<const edit::FontFace> MainWindow::fallback_font_for(
    const std::string& base_font_name, const QString& text, FontStyle style, bool* matched) {
  if (font_catalog_ == nullptr) ensure_font_catalog();  // 끝나기 전에는 번들
  return choose_fallback_font(
      font_catalog_.get(), text_font_, session_->handle().info().signature_count == 0,
      base_font_name, text.toUtf8().toStdString(), style,
      [this](const edit::FontEntry& entry) { return load_catalog_font(entry); }, matched);
}

std::shared_ptr<const edit::FontFace> MainWindow::choose_fallback_font(
    const edit::FontCatalog* catalog, const std::shared_ptr<const edit::FontFace>& bundled,
    bool allow_cff, const std::string& base_font_name, const std::string& utf8, FontStyle style,
    const std::function<std::shared_ptr<const edit::FontFace>(const edit::FontEntry&)>& load,
    bool* matched) {
  if (matched != nullptr) *matched = false;
  // 번들 글꼴로 쓴 글은 번들 글꼴로 — 같은 이름의 시스템 글꼴이 없다고 한글 기본 글꼴로 바꾸지
  // 않는다
  if (bundled != nullptr && base_font_name == bundled->postscript_name() &&
      bundled->missing(utf8).empty()) {
    if (matched != nullptr) *matched = true;
    return bundled;
  }
  if (catalog == nullptr) return bundled;
  std::vector<const edit::FontEntry*> candidates = catalog->match(base_font_name, allow_cff, style);
  const std::size_t named = candidates.size();
  const std::u32string text = edit::decode_utf8(utf8);
  const bool hangul = std::any_of(text.begin(), text.end(), [](char32_t u) {
    return (u >= 0xAC00 && u <= 0xD7A3) || (u >= 0x1100 && u <= 0x11FF) ||
           (u >= 0x3130 && u <= 0x318F);
  });
  if (hangul) {
    if (const edit::FontEntry* sans = catalog->default_hangul_sans(allow_cff); sans != nullptr)
      candidates.push_back(sans);
  }
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    auto face = load(*candidates[i]);
    if (face != nullptr && face->missing(utf8).empty()) {
      if (matched != nullptr) *matched = i < named;
      return face;
    }
  }
  return bundled;
}

MainWindow::RunFonts MainWindow::run_fonts_for(const std::vector<engine::TextRunInfo>& runs,
                                               const QString& text) {
  RunFonts out;
  for (const auto& run : runs) {
    bool matched = false;
    out.faces.push_back(
        fallback_font_for(run.font_name, text, FontStyle{run.weight, run.italic}, &matched));
    // 원본 글꼴로 그릴 수 없는 구간(비임베딩)인데 같은 이름 글꼴이 없고, 다른 구간과 글꼴이 다르면
    // 그 구간은 번들·기본 글꼴이 되어 다른 구간과 구별되지 않는다
    const bool distinct = std::any_of(runs.begin(), runs.end(), [&](const auto& other) {
      return other.font_name != run.font_name;
    });
    const bool drawable_by_original = run.font_embedded && !run.font_type3;
    if (!matched && !drawable_by_original && !run.original_font && distinct) {
      const QString name = QString::fromStdString(run.font_name);
      if (!out.missing.contains(name)) out.missing << name;
    }
  }
  return out;
}

bool MainWindow::confirm_run_fonts(const QStringList& missing) {
  if (missing.isEmpty()) return true;
  QMessageBox box(QMessageBox::Question, tr("Edit Line"),
                  tr("Some fonts in this line are not available on this computer: %1\nThose parts "
                     "will use a substitute font and may lose their style (such as bold).")
                      .arg(missing.join(QStringLiteral(", "))),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("mixed_line_confirm"));
  QPushButton* go = box.addButton(tr("Edit Anyway"), QMessageBox::AcceptRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(cancel);
  box.exec();
  return box.clickedButton() == go;
}

bool MainWindow::set_text_font(const QString& path) {
  auto face = edit::FontFace::load(onpdf::path_from_utf8(path.toUtf8().toStdString()));
  if (!face) {
    text_font_.reset();
    text_font_path_.clear();
    form_appearance_builder_.reset();
    update_edit_actions();
    return false;
  }
  text_font_ = *face;
  text_font_path_ = path;
  form_appearance_builder_ = std::make_shared<edit::FontFormAppearanceBuilder>(text_font_);
  update_edit_actions();
  return true;
}

void MainWindow::set_text_size(double size) {
  // 텍스트 상자 주석 (#390): 그 상자의 글자 크기
  if (set_selected_freetext_style([size](engine::FreeTextStyle& s) { s.font_size = size; },
                                  tr("Changed the text size of the text box"))) {
    return;
  }
  if (view_->selected_annotation() && view_->selected_annotation()->freetext) {
    update_property_buttons();  // 거절(권한·바쁨): 콤보를 되돌린다
    return;
  }
  if (!view_->selected_line() && !view_->selected_text_box() && freetext_tool_active()) {
    freetext_style_.font_size = size;  // 새 상자의 기본값
    settings_->set_freetext_size(size);
    update_property_buttons();
    return;
  }
  // 기존 줄(텍스트 도구)이 선택돼 있으면 그 줄의 크기만 (#69)
  if (auto line = view_->selected_line(); line) {
    if (!line->info.editable) {  // 불가 줄은 안내만 (기본값도 그대로, 콤보는 되돌린다)
      show_transient(line_reason_text(line->info));
      update_property_buttons();
      return;
    }
    if (std::abs(line->info.font_size - size) < 0.01) return;
    if (line->paragraph && line->info.paragraph) {  // 문단 (#248)
      const auto& para = *line->info.paragraph;
      if (!run_paragraph_replace(line->page, para.id, std::nullopt, size, std::nullopt, para.runs,
                                 QString::fromStdString(para.text)))
        update_property_buttons();
      return;
    }
    if (!confirm_mixed_line(line->info)) {
      update_property_buttons();  // 콤보를 줄 크기로 되돌린다
      return;
    }
    std::vector<std::shared_ptr<const edit::FontFace>> faces;
    if (preserves_runs(line->info)) {  // 구간마다 같은 비율로 (#239)
      RunFonts fonts = run_fonts_for(line->info.runs, QString::fromStdString(line->info.text));
      if (!confirm_run_fonts(fonts.missing)) {
        update_property_buttons();
        return;
      }
      faces = std::move(fonts.faces);
    }
    run_line_replace(
        line->page, line->info.id, std::nullopt, size, std::nullopt,
        fallback_font_for(line->info.font_name, QString::fromStdString(line->info.text)),
        std::move(faces));
    return;
  }
  // 텍스트 상자가 선택돼 있으면 그 상자의 크기만 바꾼다 (주석 색 버튼과 같은 규칙). 없으면 새
  // 텍스트의 기본값
  if (auto selected = view_->selected_text_box(); selected && !view_->selected_annotation()) {
    if (std::abs(selected->font_size - size) < 0.01) return;
    if (selected->paragraph) {  // 문단 상자 (#248)
      if (!run_paragraph_replace(selected->page, selected->box, std::nullopt, size, std::nullopt,
                                 selected->style_runs(), QString::fromStdString(selected->text)))
        update_property_buttons();
      return;
    }
    if (selected->runs.size() > 1) {  // 구간을 지켜 고친 줄 (#239)
      RunFonts fonts = run_fonts_for(selected->runs, QString::fromStdString(selected->text));
      if (!confirm_run_fonts(fonts.missing)) {
        update_property_buttons();
        return;
      }
      run_line_replace(
          selected->page, selected->box, std::nullopt, size, std::nullopt,
          fallback_font_for(selected->font_name, QString::fromStdString(selected->text)),
          std::move(fonts.faces));
    } else if (selected->original_font)
      run_line_replace(
          selected->page, selected->box, std::nullopt, size, std::nullopt,
          fallback_font_for(selected->font_name,
                            QString::fromStdString(selected->text)));  // 원본 글꼴 유지
    else
      replace_selected_text(std::nullopt, size, std::nullopt);
    return;
  }
  text_size_ = size;
  settings_->set_text_size(size);  // (#129)
  sync_text_size_combo();
}

void MainWindow::on_text_requested(int page, onpdf::Point pt) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return;
  for (;;) {
    AnnotationDialog dialog(tr("Text"), QString(), this);
    dialog.setObjectName(QStringLiteral("text_input"));
    if (dialog.exec() != QDialog::Accepted) return;
    const QString text = dialog.text().normalized(
        QString::NormalizationForm_C);     // NFD 입력(macOS 파일명 등)은 NFC 로 (리뷰 W3)
    if (text.trimmed().isEmpty()) return;  // 빈 텍스트는 만들지 않는다
    const std::u32string missing = text_font_->missing(text.toUtf8().toStdString());
    if (missing.empty()) {
      add_text(page, pt, text);
      return;
    }
    QMessageBox box(QMessageBox::Warning, tr("Text"),
                    tr("Some characters are not in the font: %1\nPlease use other characters.")
                        .arg(QString::fromStdU32String(missing.substr(0, 10))),
                    QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("text_missing_glyphs"));
    box.exec();
  }
}

bool MainWindow::add_text(int page, onpdf::Point pt, const QString& utf8, double width) {
  if (!text_edits_allowed_ || !view_->has_document() || text_font_ == nullptr) return false;
  if (utf8.trimmed().isEmpty()) return false;
  if (!warn_signature_once()) return false;
  edit::TextBoxSpec spec;
  spec.page = page;
  spec.origin = pt;
  spec.size = text_size_;
  spec.color = text_color_;
  spec.color.a = 255;
  spec.utf8 = utf8.normalized(QString::NormalizationForm_C).toUtf8().toStdString();
  spec.face = text_font_;
  spec.width = width;
  return edit_->run(std::make_shared<edit::AddTextCommand>(std::move(spec)));
}

// ---------------------------------------------------------------- 텍스트 상자 편집 (#47)

void MainWindow::on_text_box_selected(bool has, const DocumentView::SelectedTextBox& box) {
  update_edit_actions();
  update_property_buttons();
  if (!has) {
    if (selection_status_shown_) show_transient(QString());
    show_font_notice(std::nullopt);  // 고친 상자에서 벗어났다
    return;
  }
  if (box.kind == engine::ObjectKind::kText && !is_bundled_font(box.font_name))
    ensure_font_catalog();  // 서식을 바꿀 때 같은 글꼴을 찾는다 (#331)
  if (tab_->pending_font_notice && tab_->pending_font_notice->box == box.box &&
      !tab_->font_notice_ignored.contains(box.box)) {
    show_font_notice(std::exchange(tab_->pending_font_notice, std::nullopt));
  } else if (tab_->font_notice && tab_->font_notice->box != box.box) {
    show_font_notice(std::nullopt);  // 다른 상자
  }
  if (!tab_->pending_line_notice.isEmpty()) {  // 줄 수정 뒤 새 상자 선택: 선택 문구 대신 안내 (#65)
    statusBar()->showMessage(std::exchange(tab_->pending_line_notice, QString()), 6000);
    selection_status_shown_ = true;
    return;
  }
  QStringList parts;
  if (box.kind == engine::ObjectKind::kImage) {
    parts << tr("Image") << tr("%1×%2 px").arg(box.pixel_width).arg(box.pixel_height)
          << tr("%1×%2 pt").arg(qRound(box.bbox.w)).arg(qRound(box.bbox.h));
    if (!box.filter.empty())
      parts << QString::fromStdString(box.filter == "DCTDecode" ? "JPEG" : box.filter);
  } else {
    parts << tr("Text") << tr("%1 pt").arg(box.font_size)
          << tr("%n line(s)", nullptr, static_cast<int>(box.lines));
    if (!box.text.empty())
      parts << QString::fromStdString(box.text).left(60).replace(QLatin1Char('\n'),
                                                                 QLatin1Char(' '));
  }
  statusBar()->showMessage(parts.join(QStringLiteral(" · ")));
  selection_status_shown_ = true;
}

void MainWindow::on_text_move_requested(int page, const std::vector<std::string>& ids,
                                        onpdf::Point delta) {
  if (!content_edits_allowed_ || ids.empty()) return;
  if (!warn_signature_once()) return;
  edit_->run(std::make_shared<edit::MoveObjectsCommand>(page, ids, delta));
}

void MainWindow::on_text_delete_requested(int, const QString&) {
  delete_selected_text_box();
}

// ---------------------------------------------------------------- 이미지 (#49)

void MainWindow::on_image_requested(int page, onpdf::Point pt) {
  if (!content_edits_allowed_) return;
  const QString path = QFileDialog::getOpenFileName(
      this, tr("Insert Image"),
      start_dir(DirKind::kImage, QFileInfo(session_->path()).absolutePath()), image_file_filter());
  if (path.isEmpty()) return;
  remember_dir(DirKind::kImage, path);
  add_image_file(path, page, pt, false);
}

bool MainWindow::add_image_file(const QString& path, int page, onpdf::Point origin, bool center) {
  if (!content_edits_allowed_ || !view_->has_document()) return false;
  auto imported = import_image_file(path);
  if (!imported) {
    QMessageBox box(
        QMessageBox::Warning, tr("Image"),
        tr("Cannot open this image: %1\n%2")
            .arg(QFileInfo(path).fileName(), QString::fromStdString(imported.error().message)),
        QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("image_open_failed"));
    box.exec();
    return false;
  }
  const engine::PageSize size =
      session_->handle().info().page_sizes.at(static_cast<std::size_t>(page));
  imported->spec.rect =
      place_image(size, origin, imported->pixel_width, imported->pixel_height, center);
  tab_->pending_image = PendingImage{path, page, origin, center,
                                std::holds_alternative<engine::JpegBytes>(imported->spec.source)};
  return run_add_image(page, std::move(imported->spec));
}

bool MainWindow::add_image(const QImage& image, int page, onpdf::Point origin, bool center) {
  if (!content_edits_allowed_ || !view_->has_document()) return false;
  auto imported = import_image(image);
  if (!imported) {
    show_transient(
        tr("Cannot insert this image: %1").arg(QString::fromStdString(imported.error().message)));
    return false;
  }
  const engine::PageSize size =
      session_->handle().info().page_sizes.at(static_cast<std::size_t>(page));
  imported->spec.rect =
      place_image(size, origin, imported->pixel_width, imported->pixel_height, center);
  tab_->pending_image = PendingImage{QString(), page, origin, center, false};
  return run_add_image(page, std::move(imported->spec));
}

bool MainWindow::run_add_image(int page, engine::ImageSpec spec) {
  if (!warn_signature_once()) return false;
  auto command = std::make_shared<edit::AddImageCommand>(page, std::move(spec));
  if (!edit_->run(command)) {
    tab_->pending_image.reset();
    return false;
  }
  tab_->last_image_command = std::move(command);
  return true;
}

// ---------------------------------------------------------------- 주석 이동 (#217)

void MainWindow::on_annotation_move_requested(int page, const QString& id, onpdf::Point delta) {
  if (!annotation_edits_allowed_ || id.isEmpty()) return;
  run_annotation_move(page, id.toStdString(), delta, false);
}

void MainWindow::on_annotation_nudge_requested(int page, const QString& id, onpdf::Point delta) {
  if (!view_->has_document() || !session_->handle().info().permissions.annotate || id.isEmpty())
    return;
  const std::vector<std::string> ids{id.toStdString()};
  if (tab_->pending_nudge &&
      (!tab_->pending_nudge->annotation || tab_->pending_nudge->page != page ||
       tab_->pending_nudge->ids != ids))
    tab_->pending_nudge.reset();
  if (!tab_->pending_nudge) tab_->pending_nudge = PendingNudge{page, ids, {0.0, 0.0}, true};
  tab_->pending_nudge->delta.x += delta.x;
  tab_->pending_nudge->delta.y += delta.y;
  flush_pending_nudge();
}

void MainWindow::run_annotation_move(int page, const std::string& id, onpdf::Point delta,
                                     bool keyboard) {
  // 텍스트 상자(#390)는 옮기면서 AP 를 다시 그리므로 글꼴이 필요하다. 선(#391)은 set_line 으로 가
  // 저장 재작성이 필요하다 — 막힌 문서(서명)면 안내만
  std::shared_ptr<const edit::FontFace> face;
  if (const engine::AnnotationInfo* info = annotation_info(page, id); info != nullptr) {
    if (info->line && !line_allowed_) return explain_line_block();
    if (info->kind == engine::AnnotationKind::kFreeText) {
      if (!freetext_allowed_) return;
      face = freetext_face_for(*info, QString::fromStdString(info->contents));
    }
  }
  if (!warn_signature_once()) return;
  auto command = std::make_shared<edit::MoveAnnotationCommand>(page, id, delta, keyboard, face);
  if (edit_->run(command) && id.starts_with('#'))
    tab_->annotation_move_reselect = AnnotationMoveReselect{page, std::move(command)};
}

// ---------------------------------------------------------------- 텍스트 상자 (#390)

std::shared_ptr<const edit::FontFace> MainWindow::freetext_face_for(
    const engine::AnnotationInfo& info, const QString& text) {
  if (!info.freetext) return text_font_;
  return freetext_face_for(info.id, *info.freetext, text);
}

std::shared_ptr<const edit::FontFace> MainWindow::freetext_face_for(
    const std::string& id, const engine::FreeTextStyle& style, const QString& text) {
  // 다른 프로그램 상자("#index")는 /DA 글꼴 이름과 같은 계열을 찾아 본다. 우리 상자(NM onpdf-…)는
  // 번들 글꼴 — 다시 열어도 같은 모양으로 고친다
  if (id.starts_with('#')) {
    if (auto face = fallback_font_for(style.font_name, text); face != nullptr) return face;
  }
  return text_font_;
}

bool MainWindow::set_selected_freetext_style(
    const std::function<void(engine::FreeTextStyle&)>& change, const QString& message) {
  const auto selected = view_->selected_annotation();
  if (!selected || selected->kind != engine::AnnotationKind::kFreeText || !selected->freetext)
    return false;
  if (!freetext_allowed_ || !warn_signature_once()) return true;  // 상자는 맞지만 지금은 못 한다
  engine::FreeTextStyle style = *selected->freetext;
  change(style);
  if (style == static_cast<const engine::FreeTextStyle&>(*selected->freetext)) return true;
  engine::FreeTextUpdate update;
  update.style = style;
  auto command = std::make_shared<edit::SetFreeTextCommand>(
      view_->selected_annotation_page(), selected->id, std::move(update),
      freetext_face_for(*selected, QString::fromStdString(selected->contents)));
  if (edit_->run(command)) {
    if (selected->id.starts_with('#'))
      tab_->freetext_reselect = ReplyReselect{view_->selected_annotation_page(),
                                         [command] { return command->annotation_id(); }};
    show_transient(message);
  }
  return true;
}

void MainWindow::set_annotation_fill(std::optional<engine::Color> fill) {
  if (fill) fill->a = 255;
  if (set_selected_freetext_style([fill](engine::FreeTextStyle& s) { s.fill = fill; },
                                  fill ? tr("Changed the fill of the text box")
                                       : tr("Removed the fill of the text box")))
    return;
  if (view_->selected_annotation()) return;  // 다른 주석에는 채움이 없다
  freetext_style_.fill = fill;  // 새 상자의 기본값
  settings_->set_freetext_fill(fill);
  update_property_buttons();
}

void MainWindow::on_freetext_requested(int page, onpdf::Rect rect, bool typewriter) {
  if (!freetext_allowed_ || text_font_ == nullptr) return;
  if (!warn_signature_once()) return;
  TextEditTarget target;
  target.kind = TextEditTarget::Kind::kFreeText;
  target.page = page;
  target.bbox = rect;
  target.typewriter = typewriter;
  engine::FreeTextStyle style = freetext_style_;
  if (typewriter) {  // 타자기: 테두리·채움 없이 한 줄
    style.border_width = 0.0;
    style.fill.reset();
    style.opacity = 255;
    style.typewriter = true;
  }
  target.freetext = style;
  begin_text_edit(std::move(target));
}

void MainWindow::on_annotation_resize_requested(int page, const QString& id, onpdf::Rect rect) {
  if (rect.w < 1.0 || rect.h < 1.0) return;
  const std::string annot_id = id.toStdString();
  const engine::AnnotationInfo* info = annotation_info(page, annot_id);
  if (info == nullptr) return;
  if (info->kind == engine::AnnotationKind::kStamp) {  // 도장 (#392): /Rect 만, 비율 고정
    if (!stamp_allowed_ || !info->stamp || !info->stamp->has_appearance) return;
    if (!warn_signature_once()) return;
    auto command = std::make_shared<edit::ResizeAnnotationCommand>(page, annot_id, rect, nullptr);
    if (edit_->run(command) && annot_id.starts_with('#'))
      tab_->stamp_reselect = ReplyReselect{page, [command] { return command->annotation_id(); }};
    return;
  }
  if (!freetext_allowed_ || info->kind != engine::AnnotationKind::kFreeText) return;
  if (!warn_signature_once()) return;
  auto command = std::make_shared<edit::ResizeAnnotationCommand>(
      page, annot_id, rect, freetext_face_for(*info, QString::fromStdString(info->contents)));
  // run 뒤에는 뷰 캐시 포인터(info)를 읽지 않는다 (리뷰 I2)
  if (edit_->run(command) && annot_id.starts_with('#'))
    tab_->freetext_reselect = ReplyReselect{page, [command] { return command->annotation_id(); }};
}

// ---------------------------------------------------------------- 선·화살표 (#391)

QString MainWindow::line_block_text(const std::string& block) const {
  if (block == "signed") return tr("Lines cannot be added to a signed document");
  if (block == "unwritable")
    return tr("Lines cannot be saved because the document structure cannot be rewritten");
  return QString();
}

void MainWindow::explain_line_block() {
  const std::string block =
      session_->has_document() ? session_->handle().info().reply_block : std::string();
  const QString reason = line_block_text(block);
  show_transient(reason.isEmpty() ? tr("Lines cannot be changed in this document right now")
                                  : reason);
}

void MainWindow::on_line_requested(int page, onpdf::Point from, onpdf::Point to, bool arrow) {
  if (!line_allowed_) return;
  if (std::hypot(to.x - from.x, to.y - from.y) < 4.0) return;
  if (!warn_signature_once()) return;
  engine::AnnotationSpec spec;
  spec.kind = engine::AnnotationKind::kLine;
  spec.line_points = {from, to};
  engine::LineStyle style;
  if (arrow) style.end = arrow_end_;
  if (line_dashed_) {
    const double w = std::max(shape_border_width_, 1.0);
    style.dash = {3.0 * w, 3.0 * w};
  }
  spec.line_style = style;
  spec.border_width = shape_border_width_;
  spec.color = annotation_color_;
  spec.color.a = shape_alpha_;
  spec.flags = engine::kAnnotFlagPrint;
  spec.author = annotation_author();
  edit_->run(std::make_shared<edit::AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{page, std::move(spec)}}));
}

void MainWindow::on_line_endpoints_requested(int page, const QString& id,
                                             const std::vector<onpdf::Point>& points) {
  if (!line_allowed_ || points.size() < 2) return;
  const std::string annot_id = id.toStdString();
  const engine::AnnotationInfo* info = annotation_info(page, annot_id);
  if (info == nullptr || !info->line || info->line->has_leader) return;
  if (!warn_signature_once()) return;
  engine::LineUpdate update;
  update.points = points;
  auto command = std::make_shared<edit::SetLineCommand>(page, annot_id, std::move(update));
  if (edit_->run(command) && annot_id.starts_with('#'))
    tab_->line_reselect = ReplyReselect{page, [command] { return command->annotation_id(); }};
}

bool MainWindow::set_selected_line_style(const std::function<void(engine::LineState&)>& change,
                                         const QString& message) {
  const auto selected = view_->selected_annotation();
  if (!selected || !selected->line) return false;
  if (!line_allowed_ || !warn_signature_once()) return true;  // 선은 맞지만 지금은 못 한다
  if (selected->line->has_leader) {
    show_transient(tr("Lines with a leader or caption cannot be changed here"));
    return true;
  }
  engine::LineState before;
  before.info = *selected->line;
  before.color = selected->has_color ? selected->color : engine::Color{0, 0, 0, 255};
  before.color.a = static_cast<std::uint8_t>(std::clamp(selected->opacity, 0.0f, 1.0f) * 255.0f +
                                             0.5f);
  before.border_width = selected->has_border ? selected->border_width : 1.0;
  engine::LineState after = before;
  change(after);
  engine::LineUpdate update;
  if (static_cast<const engine::LineStyle&>(after.info) !=
      static_cast<const engine::LineStyle&>(before.info))
    update.style = static_cast<const engine::LineStyle&>(after.info);
  if (after.color != before.color) update.color = after.color;
  if (std::abs(after.border_width - before.border_width) > 1e-6)
    update.border_width = after.border_width;
  if (!update.style && !update.color && !update.border_width) return true;  // 같은 값
  auto command = std::make_shared<edit::SetLineCommand>(view_->selected_annotation_page(),
                                                        selected->id, std::move(update));
  if (edit_->run(command)) {
    if (selected->id.starts_with('#'))
      tab_->line_reselect = ReplyReselect{view_->selected_annotation_page(),
                                     [command] { return command->annotation_id(); }};
    show_transient(message);
  }
  return true;
}

void MainWindow::set_line_ending(bool start, engine::LineEnding ending) {
  if (set_selected_line_style(
          [start, ending](engine::LineState& s) {
            if (start)
              s.info.start = ending;
            else
              s.info.end = ending;
          },
          tr("Changed the line ending")))
    return;
  // 다른 주석에는 끝 모양이 없다. 기본값은 끝만, "없음" 은 화살표 도구의 기본값이 될 수 없다
  // (설정 edit/arrow_end 가 None 을 OpenArrow 로 읽어 다음 실행에 되돌아간다)
  if (view_->selected_annotation() || start || ending == engine::LineEnding::kNone) {
    sync_line_menus();
    return;
  }
  arrow_end_ = ending;  // 새 화살표의 기본값
  settings_->set_arrow_end(ending);
  sync_line_menus();
}

void MainWindow::set_line_dashed(bool dashed) {
  if (set_selected_line_style(
          [dashed](engine::LineState& s) {
            if (dashed) {
              const double w = std::max(s.border_width, 1.0);
              s.info.dash = {3.0 * w, 3.0 * w};
            } else {
              s.info.dash.clear();
            }
          },
          dashed ? tr("Made the line dashed") : tr("Made the line solid")))
    return;
  if (view_->selected_annotation()) {
    sync_line_menus();
    return;
  }
  line_dashed_ = dashed;  // 새 선의 기본값
  settings_->set_line_dashed(dashed);
  sync_line_menus();
}

void MainWindow::sync_line_menus() {
  if (line_end_actions_[0] == nullptr) return;
  const auto selected = view_->selected_annotation();
  const engine::LineInfo* line = selected && selected->line ? &*selected->line : nullptr;
  const engine::LineEnding start = line ? line->start : engine::LineEnding::kNone;
  const engine::LineEnding end = line ? line->end : arrow_end_;
  const bool dashed = line ? !line->dash.empty() : line_dashed_;
  const auto check = [](QAction* const* actions, engine::LineEnding value) {
    // 목록에 없는 끝 모양(마름모·역화살표…)이면 아무것도 체크하지 않는다
    bool any = false;
    for (int i = 0; i < kLineEndingChoices; ++i) {
      const auto data = static_cast<engine::LineEnding>(actions[i]->data().toInt());
      const bool on = data == value;
      actions[i]->setChecked(on);
      any = any || on;
    }
    return any;
  };
  check(line_start_actions_, start);
  check(line_end_actions_, end);
  line_dash_actions_[0]->setChecked(!dashed);
  line_dash_actions_[1]->setChecked(dashed);
}

void MainWindow::on_object_nudge_requested(int page, const std::vector<std::string>& ids,
                                           onpdf::Point delta) {
  if (!view_->has_document() || !session_->handle().info().permissions.modify_contents) return;
  if (tab_->pending_nudge &&
      (tab_->pending_nudge->annotation || tab_->pending_nudge->original_text ||
       tab_->pending_nudge->page != page || tab_->pending_nudge->ids != ids))
    tab_->pending_nudge.reset();
  if (!tab_->pending_nudge) tab_->pending_nudge = PendingNudge{page, ids, {0.0, 0.0}};
  tab_->pending_nudge->delta.x += delta.x;
  tab_->pending_nudge->delta.y += delta.y;
  flush_pending_nudge();
}

void MainWindow::flush_pending_nudge() {
  if (!tab_->pending_nudge || edit_->busy()) return;  // 끝나면 state_changed 에서 다시
  if (!(tab_->pending_nudge->annotation ? annotation_edits_allowed_ : content_edits_allowed_))
    return;
  const PendingNudge nudge = std::move(*tab_->pending_nudge);
  tab_->pending_nudge.reset();
  if (nudge.delta.x == 0.0 && nudge.delta.y == 0.0) return;
  if (nudge.annotation) {
    run_annotation_move(nudge.page, nudge.ids.front(), nudge.delta, true);
    return;
  }
  if (nudge.original_text) {
    run_text_line_move(nudge.page, nudge.ids.front(), nudge.delta, true);
    return;
  }
  if (!warn_signature_once()) return;
  edit_->run(std::make_shared<edit::MoveObjectsCommand>(nudge.page, nudge.ids, nudge.delta, true));
}

// 원본 글 옮기기 (#465)
void MainWindow::on_text_line_nudge_requested(int page, const QString& id, onpdf::Point delta) {
  if (!view_->has_document() || !session_->handle().info().permissions.modify_contents) return;
  const std::vector<std::string> ids{id.toStdString()};
  if (tab_->pending_nudge &&
      (!tab_->pending_nudge->original_text || tab_->pending_nudge->page != page ||
       tab_->pending_nudge->ids != ids))
    tab_->pending_nudge.reset();
  if (!tab_->pending_nudge) tab_->pending_nudge = PendingNudge{page, ids, {0.0, 0.0}, false, true};
  tab_->pending_nudge->delta.x += delta.x;
  tab_->pending_nudge->delta.y += delta.y;
  flush_pending_nudge();
}

void MainWindow::run_text_line_move(int page, const std::string& id, onpdf::Point delta,
                                    bool keyboard) {
  if (session_->handle().info().signature_count > 0) {
    show_transient(tr("Text in a signed document cannot be edited"));
    view_->line_move_failed();
    return;
  }
  if (!content_edits_allowed_ ||
      !edit_->run(std::make_shared<edit::MoveOriginalTextCommand>(page, id, delta, keyboard))) {
    view_->line_move_failed();
    return;
  }
  view_->keep_line_selection();
}

// ---------------------------------------------------------------- 폼 채우기 (#51)

void MainWindow::on_form_field_clicked(int page, const engine::FormWidgetInfo& widget) {
  if (!form_edits_allowed_) {
    show_transient(tr("This document does not allow filling forms"));
    return;
  }
  if (widget.read_only) {
    show_transient(tr("Read-only field: %1").arg(QString::fromStdString(widget.ref.name)));
    return;
  }
  statusBar()->showMessage(tr("Form · %1").arg(QString::fromStdString(widget.ref.name)), 4000);
  switch (widget.type) {
    case engine::FieldType::kText:
      view_->open_form_editor(page, widget);
      break;
    case engine::FieldType::kCheckBox:
      run_form_command(
          std::make_shared<edit::SetFormCheckedCommand>(page, widget.ref, !widget.checked));
      break;
    case engine::FieldType::kRadio:
      if (!widget.checked)
        run_form_command(std::make_shared<edit::SetFormCheckedCommand>(page, widget.ref, true));
      break;
    case engine::FieldType::kComboBox:
    case engine::FieldType::kListBox:
      show_form_choice_menu(page, widget);
      break;
    default:
      show_transient(tr("This field cannot be filled"));
      break;
  }
}

void MainWindow::show_form_choice_menu(int page, const engine::FormWidgetInfo& widget) {
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("form_choice_menu"));
  for (int i = 0; i < static_cast<int>(widget.options.size()); ++i) {
    QAction* action =
        menu.addAction(QString::fromStdString(widget.options[static_cast<std::size_t>(i)]));
    action->setCheckable(true);
    action->setChecked(std::find(widget.selected.begin(), widget.selected.end(), i) !=
                       widget.selected.end());
    connect(action, &QAction::triggered, this, [this, page, widget, i] {
      std::vector<int> indices{i};
      if (widget.multi_select) {  // 다중 선택: 누른 항목만 켜고 끈다
        indices = widget.selected;
        if (auto it = std::find(indices.begin(), indices.end(), i); it != indices.end()) {
          indices.erase(it);
        } else {
          indices.push_back(i);
        }
      }
      choose_form_option(page, widget.ref, std::move(indices));
    });
  }
  if (widget.editable_combo) {
    menu.addSeparator();
    QAction* typed = menu.addAction(tr("Enter a value…"));
    connect(typed, &QAction::triggered, this,
            [this, page, widget] { view_->open_form_editor(page, widget); });
  }
  const QRectF rect = view_->page_rect_to_viewport(page, widget.rect);
  menu.exec(view_->viewport()->mapToGlobal(rect.bottomLeft().toPoint()));
}

bool MainWindow::choose_form_option(int page, const engine::FieldRef& ref,
                                    std::vector<int> indices) {
  if (!form_edits_allowed_ || !view_->has_document()) return false;
  std::sort(indices.begin(), indices.end());
  run_form_command(std::make_shared<edit::SetFormChoiceCommand>(page, ref, std::move(indices)));
  return true;
}

void MainWindow::on_form_text_committed(int page, const engine::FormWidgetInfo& widget,
                                        const QString& text) {
  if (!form_edits_allowed_) return;
  const std::string value =
      text.normalized(QString::NormalizationForm_C).toStdString();  // 한글은 NFC 로 (#45 와 같다)
  if (value == widget.value) return;  // 바뀌지 않았으면 Command 를 만들지 않는다
  run_form_command(std::make_shared<edit::SetFormTextCommand>(page, widget.ref, value));
}

void MainWindow::run_form_command(std::shared_ptr<edit::Command> command) {
  tab_->pending_form_commands.push_back(std::move(command));
  flush_form_commands();
}

void MainWindow::flush_form_commands() {
  // 하나씩 순서대로: 앞 Command 가 끝나면(state_changed) 다음을 보낸다
  if (tab_->pending_form_commands.empty() || edit_->busy() || tab_->saving) return;
  auto command = std::move(tab_->pending_form_commands.front());
  tab_->pending_form_commands.pop_front();
  if (edit_->run(command)) {
    tab_->form_in_flight = true;
  } else {
    tab_->pending_form_commands.clear();  // 문서 없음: 버린다
  }
}

bool MainWindow::settle_form_edits() {
  // 문서 위 텍스트 편집기 (#342): 확정하고 그 명령이 끝날 때까지 (글꼴에 없는 글자면 멈춤)
  switch (settle_inline_edit()) {
    case InlineSettle::kBlocked:
      return false;
    case InlineSettle::kCommitted:
      wait_for_edit(30000);
      break;
    case InlineSettle::kNone:
      break;
  }
  view_->commit_form_editor();
  // 폼 편집만 기다린다 (다른 편집이 바쁜 경우는 호출자가 기존 규칙대로 "잠시 후" 안내)
  if (tab_->pending_form_commands.empty() && !tab_->form_in_flight) return true;
  // 폼 Command 는 수 ms 다. 끝날 때까지 이벤트를 돌리며 기다린다 (상한 5초)
  QEventLoop loop;
  QTimer timeout;
  timeout.setSingleShot(true);
  connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
  const auto check = [this, &loop] {
    if (tab_->pending_form_commands.empty() && !tab_->form_in_flight) loop.quit();
  };
  const QMetaObject::Connection connection =
      connect(edit_, &EditController::state_changed, &loop, check, Qt::QueuedConnection);
  timeout.start(5000);
  QTimer::singleShot(0, &loop, check);
  loop.exec(QEventLoop::ExcludeUserInputEvents);
  disconnect(connection);
  return true;
}

bool MainWindow::paste_clipboard(std::optional<std::pair<int, onpdf::Point>> at) {
  if (!content_edits_allowed_ || !view_->has_document()) return false;
  const QMimeData* mime = QApplication::clipboard()->mimeData();
  const int page = at ? at->first : std::max(0, view_->current_page());
  // 메뉴가 열려 있는 동안 앞선 편집이 끝나 쪽이 줄었을 수 있다
  if (page >= session_->handle().info().page_count) return false;
  if (view_->refused_pages().contains(page)) {  // 표시할 수 없는 쪽 (#121)
    on_tool_blocked(page);
    return false;
  }
  const engine::PageSize size =
      session_->handle().info().page_sizes.at(static_cast<std::size_t>(page));
  const onpdf::Point where = at ? at->second : onpdf::Point{size.width / 2, size.height / 2};
  if (mime != nullptr && mime->hasImage()) {
    const QImage image = qvariant_cast<QImage>(mime->imageData());
    if (!image.isNull()) return add_image(image, page, where, true);
  }
  if (mime != nullptr && mime->hasUrls()) {
    for (const QUrl& url : mime->urls()) {
      const QString path = url.toLocalFile();
      if (looks_like_image_file(path)) return add_image_file(path, page, where, true);
    }
  }
  if (mime != nullptr && mime->hasText()) return paste_text(mime->text(), page, at);
  show_transient(tr("There is no text or image on the clipboard to paste"));
  return false;
}

bool MainWindow::paste_text(const QString& clipboard_text, int page,
                            std::optional<std::pair<int, onpdf::Point>> at) {
  constexpr int kMaxPasteLength = 20'000;  // 한 쪽에 놓을 글. 더 길면 배치·임베딩이 창을 세운다
  if (clipboard_text.size() > kMaxPasteLength) {
    show_transient(tr("The text on the clipboard is too long to paste into a page"));
    return false;
  }
  QString text = clipboard_text.normalized(QString::NormalizationForm_C);
  text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
  while (text.endsWith(QLatin1Char('\n'))) text.chop(1);  // 줄째 복사한 글의 끝 줄바꿈
  if (text.trimmed().isEmpty()) {
    show_transient(tr("There is no text or image on the clipboard to paste"));
    return false;
  }
  if (text_font_ == nullptr) {
    show_transient(tr("The bundled font is missing, so text cannot be added"));
    return false;
  }
  const std::u32string missing = text_font_->missing(text.toUtf8().toStdString());
  if (!missing.empty()) {
    QMessageBox box(QMessageBox::Warning, tr("Paste"),
                    tr("Some characters are not in the font: %1\nPlease use other characters.")
                        .arg(QString::fromStdU32String(missing.substr(0, 10))),
                    QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("text_missing_glyphs"));
    box.exec();
    return false;
  }
  // 긴 줄은 쪽 안에서 줄을 바꾼다. 자리를 누르지 않았으면 쪽 가운데에 맞춘다
  constexpr double kMargin = 36.0, kMinWidth = 72.0;
  const engine::PageSize size =
      session_->handle().info().page_sizes.at(static_cast<std::size_t>(page));
  const std::string utf8 = text.toUtf8().toStdString();
  const auto measure = [&](double width) {
    return edit::layout_text(*text_font_, utf8, text_size_, {}, 1.2, width);
  };
  double natural = 0.0;
  for (const auto& line : measure(0.0).lines) natural = std::max(natural, line.width);
  const double room =
      std::max(kMinWidth, at ? size.width - kMargin - at->second.x : size.width - 2 * kMargin);
  const double width = natural > room ? room : 0.0;
  onpdf::Point where;
  if (at) {
    where = at->second;
  } else {
    where.x = std::max(0.0, (size.width - std::min(natural, room)) / 2);
    where.y = std::max(0.0, (size.height - measure(width).bbox.h) / 2);
  }
  return add_text(page, where, text, width);
}

bool MainWindow::cut_selected_text_box() {
  const auto selected = view_->selected_text_box();
  if (!selected || view_->has_selection()) return false;
  const QString text = QString::fromStdString(selected->text);
  // 지우기가 거절되면(서명 경고 취소 등) 클립보드를 건드리지 않는다
  if (!delete_selected_text_box()) return false;
  // 복사 권한(비트 5)이 없으면 지우기만 하고 클립보드에는 쓰지 않는다 (#395)
  if (!session_->handle().info().permissions.extract) {
    show_transient(tr("This document does not allow copying its content"));
    return true;
  }
  QGuiApplication::clipboard()->setText(text);
  return true;
}

void MainWindow::edit_text_at(int page, onpdf::Point pt) {
  if (!text_edits_allowed_ || text_font_ == nullptr || !view_->has_document()) return;
  // 보기·주석 탭의 "텍스트 편집" (#342): 편집 탭으로 가서 연다 (도구 줄이 생겨 쪽이 내려가므로
  // 두 번 클릭으로 여는 편집기(#469)는 탭을 바꾸지 않는다)
  if (work_tab_ != WorkTab::kEdit) set_work_tab(WorkTab::kEdit);
  if (const auto box = view_->text_box_at(page, pt);
      box && box->kind == engine::ObjectKind::kText) {
    on_text_edit_requested(page, *box);
    return;
  }
  // 줄 id 는 같은 문서 바이트에서만 유효하다 → 지금 바이트로 새로 받고, 그동안 편집했으면 버린다
  QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  const std::uint64_t document = tab_->document_generation;
  const std::uint64_t edits = tab_->edit_generation;
  session_->handle().load_text_lines(
      page, engine::Priority::kHigh,
      [self, dispatcher, page, pt, document,
       edits](onpdf::Result<std::vector<engine::TextLineInfo>> result) {  // 워커 스레드
        if (!result && (result.error().code == onpdf::ErrorCode::kCancelled ||
                        result.error().code == onpdf::ErrorCode::kInvalidState))
          return;  // 문서가 닫혔다
        std::optional<engine::TextLineInfo> line;
        if (result) {
          for (auto it = result->rbegin(); it != result->rend(); ++it) {
            if (!it->bbox.contains(pt)) continue;
            line = std::move(*it);
            break;
          }
        }
        dispatcher->post_to(
            self, [page, document, edits, line = std::move(line)](MainWindow* window) {
              if (document != window->tab_->document_generation ||
                  edits != window->tab_->edit_generation)
                return;
              if (QApplication::activeModalWidget() != nullptr) return;  // 그새 다른 창을 열었다
              if (!line) {
                window->show_transient(tr("There is no text here that can be edited"));
              } else if (line->paragraph != nullptr) {
                window->on_text_paragraph_edit_requested(page, *line);
              } else {
                window->on_text_line_edit_requested(page, *line);
              }
            });
      });
}

void MainWindow::on_text_width_requested(int page, const QString& box, double left_x,
                                         double width) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return;  // 재배치에 글꼴이 필요하다
  auto selected = view_->selected_text_box();
  if (!selected || selected->box != box.toStdString()) return;
  if (!fonts_ready(selected->font_name) || !warn_signature_once()) return;
  // 가운데·오른쪽으로 맞춘 글은 상자 왼쪽 끝과 글 왼쪽 끝이 다르다: 끌어 놓은 테두리가 새 상자다
  // (#331)
  std::optional<double> origin_x;
  if (selected->align != engine::ParagraphAlign::kLeft ||
      std::abs(left_x - selected->bbox.x) >= 0.5)
    origin_x = left_x;
  edit_->run(std::make_shared<edit::ReplaceTextBoxCommand>(
      page, box.toStdString(),
      fallback_font_for(selected->font_name, QString::fromStdString(selected->text)), std::nullopt,
      std::nullopt, std::nullopt, width, origin_x));
}

void MainWindow::on_object_resize_requested(int page, const QString& id, onpdf::Rect before,
                                            onpdf::Rect after) {
  if (!content_edits_allowed_) return;
  if (!warn_signature_once()) return;
  edit_->run(std::make_shared<edit::ResizeObjectCommand>(page, id.toStdString(), before, after));
}

// ---- 기존 텍스트 줄 (#65) ----

QString MainWindow::line_reason_text(const engine::TextLineInfo& info) const {
  if (info.reason == "multi-line-object")
    return tr("This line shares an object with another line and cannot be edited separately");
  if (info.reason == "vertical") return tr("Vertical or rotated text cannot be edited");
  if (info.reason == "nested-form")
    return tr("Text in a form nested inside another form cannot be edited");
  return tr("This line cannot be edited");
}

void MainWindow::on_text_line_selected(bool has, int page, const engine::TextLineInfo& info) {
  // 고른 글은 곧 고치거나 옮긴다 — 입력하는 동안 준비해 둔다 (#471)
  if (has && content_edits_allowed_ && session_->has_document() &&
      session_->handle().info().signature_count == 0 && (info.editable || info.movable()))
    (void)session_->handle().warm_page_edit(page);
  update_edit_actions();
  update_property_buttons();
  if (has) ensure_font_catalog();
  if (!has) {
    if (selection_status_shown_) show_transient(QString());
    return;
  }
  QString text;
  if (session_->has_document() && session_->handle().info().signature_count > 0) {
    text = tr("Text in a signed document cannot be edited");
  } else if (!info.editable) {
    text = line_reason_text(info);
  } else if (auto selected = view_->selected_line();
             selected && selected->paragraph && info.paragraph) {  // 문단 (#248)
    const auto& para = *info.paragraph;
    QStringList parts;
    parts << tr("Paragraph") << tr("%n line(s)", nullptr, para.line_count);
    switch (para.alignment) {  // #252
      case engine::ParagraphAlign::kJustified:
        parts << tr("justified");
        break;
      case engine::ParagraphAlign::kCenter:
        parts << tr("centered");
        break;
      case engine::ParagraphAlign::kRight:
        parts << tr("right-aligned");
        break;
      case engine::ParagraphAlign::kLeft:
        break;
    }
    if (para.runs.size() > 1)
      parts << tr("%n style run(s)", nullptr, static_cast<int>(para.runs.size()));
    parts << QString::fromStdString(para.text).left(60);
    text = parts.join(QStringLiteral(" · "));
  } else {
    QStringList parts;
    parts << tr("Line")
          << QStringLiteral("%1 %2pt")
                 .arg(QString::fromStdString(info.font_name))
                 .arg(info.font_size, 0, 'f', 1);
    if (preserves_runs(info)) {
      parts << tr("%n style run(s)", nullptr, static_cast<int>(info.runs.size()));
    } else {
      if (info.mixed_fonts) parts << tr("mixed fonts");
      if (info.mixed_colors) parts << tr("mixed colors");
    }
    if (!info.font_embedded || info.font_type3) parts << tr("Edited with a substitute font");
    parts << QString::fromStdString(info.text).left(60);
    text = parts.join(QStringLiteral(" · "));
  }
  statusBar()->showMessage(text);
  selection_status_shown_ = true;
}

bool MainWindow::run_line_replace(int page, const std::string& line_id, std::optional<QString> text,
                                  std::optional<double> size, std::optional<engine::Color> color,
                                  std::shared_ptr<const edit::FontFace> fallback_face,
                                  std::vector<std::shared_ptr<const edit::FontFace>> run_faces,
                                  std::shared_ptr<const edit::FontFace> new_face) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return false;
  if (!warn_signature_once()) return false;
  std::optional<std::string> utf8;
  if (text) utf8 = text->toUtf8().toStdString();
  if (fallback_face == nullptr) fallback_face = text_font_;
  auto command = std::make_shared<edit::ReplaceTextLineCommand>(
      page, line_id, utf8, size, color, std::move(fallback_face), std::move(run_faces));
  if (new_face != nullptr) command->set_new_face(std::move(new_face));
  tab_->pending_original_family.clear();  // 글꼴 대체 카드의 검색어 (#334)
  if (const auto* lines = view_->text_lines(page))
    for (const engine::TextLineInfo& line : *lines)
      if (line.id == line_id) tab_->pending_original_family = font_family_of(line.font_name);
  if (tab_->pending_original_family.isEmpty())
    if (const auto box = view_->selected_text_box(); box && box->page == page)
      tab_->pending_original_family = font_family_of(box->font_name);
  tab_->pending_line_edit = command;
  if (!edit_->run(command)) {
    tab_->pending_line_edit.reset();
    return false;
  }
  return true;
}

void MainWindow::on_text_line_edit_requested(int page, const engine::TextLineInfo& info) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return;
  if (session_->handle().info().signature_count > 0) {
    show_transient(tr("Text in a signed document cannot be edited"));
    return;
  }
  if (!info.editable) {
    show_transient(line_reason_text(info));
    return;
  }
  if (!confirm_mixed_line(info)) return;  // 글을 쓰기 전에 묻는다
  TextEditTarget target;                  // (#342) 문서 위 편집기 — 회전 쪽은 모달
  target.kind = TextEditTarget::Kind::kLine;
  target.page = page;
  target.id = info.id;
  target.text = info.text;
  target.runs = info.runs;
  target.font_name = info.font_name;
  target.bbox = info.bbox;
  target.upright = info.upright;
  target.line = info;
  begin_text_edit(std::move(target));
}

void MainWindow::on_text_line_delete_requested(int page, const engine::TextLineInfo& info) {
  if (!content_edits_allowed_) return;
  if (session_->handle().info().signature_count > 0) {
    show_transient(tr("Text in a signed document cannot be edited"));
    return;
  }
  if (!info.editable) {
    show_transient(line_reason_text(info));
    return;
  }
  edit_->run(std::make_shared<edit::RemoveTextLineCommand>(page, info.id));
}

void MainWindow::announce_line_edit() {
  if (edit_->busy()) return;
  auto command = tab_->pending_line_edit.lock();
  if (!command) return;
  tab_->pending_line_edit.reset();
  if (edit_->undo_command() != command) return;  // 실패했다 (on_edit_failed 가 알린다)
  if (auto* para = dynamic_cast<edit::ReplaceParagraphCommand*>(command.get())) {  // (#248)
    tab_->pending_paragraph.reset();
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
    view_->select_after_refresh(para->page(), para->box());
    if (para->font_chosen()) {  // 대체가 아니라 고른 글꼴이다 (#331)
      tab_->pending_line_notice =
          tr("Changed the font to %1").arg(QString::fromStdString(para->fallback_family()));
      tab_->pending_font_notice.reset();
      return;
    }
    tab_->pending_line_notice = para->used_fallback()
                               ? tr("Some characters are not in the original font, so %1 was used")
                                     .arg(QString::fromStdString(para->fallback_family()))
                               : QString();
    // 임시 문구와 달리 그 상자를 고르고 있는 동안 상태 막대에 남는다 (UX 계획 5번). 새로 고침이
    // 선택을 한 번 풀므로 다시 선택될 때(on_text_box_selected) 보인다
    tab_->pending_font_notice.reset();
    if (para->used_fallback())
      tab_->pending_font_notice = FontNotice{
          para->page(), para->box(), QString::fromStdString(para->missing_text()),
          tab_->pending_original_family, QString::fromStdString(para->fallback_family())};
    return;
  }
  auto* replace = dynamic_cast<edit::ReplaceTextLineCommand*>(command.get());
  if (replace == nullptr) return;
  if (!replace->box().empty()) {  // 고친 줄은 OnPdf 텍스트 상자가 됐다: 선택 도구로 돌아가 그
                                  // 상자를 고른다 (이미지 추가와 같다)
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
    view_->select_after_refresh(replace->page(), replace->box());
  }
  // 안내는 새 상자의 선택 문구 뒤에 보여야 남는다 (재선택이 상태 표시줄을 덮는다)
  if (replace->font_chosen()) {  // (#331)
    tab_->pending_line_notice =
        tr("Changed the font to %1").arg(QString::fromStdString(replace->fallback_family()));
    tab_->pending_font_notice.reset();
    return;
  }
  tab_->pending_line_notice = replace->used_fallback()
                             ? tr("Some characters are not in the original font, so %1 was used")
                                   .arg(QString::fromStdString(replace->fallback_family()))
                             : QString();
  tab_->pending_font_notice.reset();
  if (replace->used_fallback() && !replace->box().empty())
    tab_->pending_font_notice = FontNotice{
        replace->page(), replace->box(), QString::fromStdString(replace->missing_text()),
        tab_->pending_original_family, QString::fromStdString(replace->fallback_family())};
  if (replace->box().empty() && !tab_->pending_line_notice.isEmpty())
    show_transient(std::exchange(tab_->pending_line_notice, QString()));
}

// 아래 내용 내리기를 할 수 없는 이유 (#252, engine::parse_paragraph_overlap 의 사유)
QString MainWindow::push_refusal_text(std::string_view reason) {
  if (reason == "push-overflows-page")
    return tr("Moving the content below down would push it off the page.");
  if (reason == "push-annotations")
    return tr("Comments or form fields below the paragraph cannot be moved with it.");
  if (reason == "push-collides")
    return tr("The moved content would overlap other content on the page.");
  if (reason == "push-no-growth")
    return tr("The paragraph overlaps content beside it, not below it.");
  return tr("Some of the content below the paragraph cannot be moved.");
}

bool MainWindow::run_paragraph_replace(int page, const std::string& id, std::optional<QString> text,
                                       std::optional<double> size,
                                       std::optional<engine::Color> color,
                                       const std::vector<engine::TextRunInfo>& runs,
                                       const QString& probe, bool allow_overlap, bool push_below,
                                       edit::TextRestyle restyle) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return false;
  if (!warn_signature_once()) return false;
  RunFonts fonts = run_fonts_for(runs, probe);
  // 겹침 확인 뒤 다시 실행할 때·새 글꼴을 고른 때는 글꼴 확인을 묻지 않는다
  if (!allow_overlap && !push_below && restyle.face == nullptr && !confirm_run_fonts(fonts.missing))
    return false;
  std::optional<std::string> utf8;
  if (text) utf8 = text->toUtf8().toStdString();
  if (color) color->a = 255;
  auto command = std::make_shared<edit::ReplaceParagraphCommand>(
      page, id, utf8, size, color, text_font_, std::move(fonts.faces), allow_overlap, push_below,
      restyle);
  tab_->pending_paragraph =
      PendingParagraph{page, id, text, size, color, runs, probe, std::move(restyle)};
  tab_->pending_original_family = runs.empty() ? QString() : font_family_of(runs.front().font_name);
  tab_->pending_line_edit = command;
  if (!edit_->run(command)) {
    tab_->pending_paragraph.reset();
    tab_->pending_line_edit.reset();
    return false;
  }
  return true;
}

void MainWindow::on_text_paragraph_edit_requested(int page, const engine::TextLineInfo& line) {
  if (!text_edits_allowed_ || text_font_ == nullptr || line.paragraph == nullptr) return;
  if (session_->handle().info().signature_count > 0) {
    show_transient(tr("Text in a signed document cannot be edited"));
    return;
  }
  const auto& para = *line.paragraph;
  TextEditTarget target;  // (#342)
  target.kind = TextEditTarget::Kind::kParagraph;
  target.page = page;
  target.id = para.id;
  target.text = para.text;
  target.runs = para.runs;
  target.font_name = para.font_name;
  target.bbox = para.bbox;
  target.upright = line.upright;
  target.paragraph = line.paragraph;
  begin_text_edit(std::move(target));
}

QString MainWindow::locked_image_reason() const {
  return view_->original_images_editable()
             ? tr("This image covers the whole page, so it cannot be moved, resized or deleted")
             : tr("Images that were already in a signed document cannot be changed");
}

void MainWindow::explain_locked_object() {
  statusBar()->showMessage(locked_image_reason(), 6000);
}

bool MainWindow::delete_selected_text_box() {
  if (auto line = view_->selected_line()) {  // 기존 줄 (#65)
    on_text_line_delete_requested(line->page, line->info);
    return true;
  }
  // 텍스트 상자·이미지 공용: 떼어 문서가 보관 (재생성이 아니라 빈 줄·옛 객체 문제가 없다, #49)
  auto selected = view_->selected_object();
  if (!selected || !content_edits_allowed_) return false;
  if (view_->selected_object_locked()) {
    explain_locked_object();
    return false;
  }
  if (!warn_signature_once()) return false;
  if (!edit_->run(std::make_shared<edit::RemoveObjectsCommand>(selected->page, selected->ids)))
    return false;
  view_->clear_text_box_selection();
  return true;
}

void MainWindow::on_text_edit_requested(int, const DocumentView::SelectedTextBox& box) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return;
  TextEditTarget target;  // (#342)
  // 문단으로 고친 상자 (#248): 다시 리플로우
  target.kind = box.paragraph ? TextEditTarget::Kind::kParagraph : TextEditTarget::Kind::kBox;
  target.page = box.page;
  target.id = box.box;
  target.text = box.text;
  target.runs = box.paragraph ? box.style_runs() : box.runs;
  target.font_name = box.font_name;
  target.bbox = box.bbox;
  target.upright = box.upright;
  target.box = box;
  begin_text_edit(std::move(target));
}

bool MainWindow::replace_selected_text(std::optional<QString> utf8, std::optional<double> size,
                                       std::optional<engine::Color> color,
                                       std::shared_ptr<const edit::FontFace> face,
                                       edit::TextRestyle restyle) {
  auto selected = view_->selected_text_box();
  if (!selected) return false;
  return replace_text_box(*selected, std::move(utf8), size, color, std::move(face),
                          std::move(restyle));
}

bool MainWindow::replace_text_box(const DocumentView::SelectedObject& box,
                                  std::optional<QString> utf8, std::optional<double> size,
                                  std::optional<engine::Color> color,
                                  std::shared_ptr<const edit::FontFace> face,
                                  edit::TextRestyle restyle) {
  if (!text_edits_allowed_ || text_font_ == nullptr) return false;
  if (face == nullptr && !fonts_ready(box.font_name)) return false;
  if (!warn_signature_once()) return false;
  std::optional<std::string> text;
  if (utf8) text = utf8->toUtf8().toStdString();
  if (color) color->a = 255;
  if (face == nullptr)
    face = fallback_font_for(box.font_name,
                             QString::fromStdString(box.text));  // 같은 글꼴 유지 (#73)
  return edit_->run(std::make_shared<edit::ReplaceTextBoxCommand>(
      box.page, box.box, std::move(face), text, size, color, std::nullopt, std::nullopt,
      std::move(restyle)));
}

void MainWindow::on_ink_requested(int page, const std::vector<onpdf::Point>& points,
                                  onpdf::Rect bbox) {
  if (!annotation_edits_allowed_ || points.size() < 2) return;
  if (!warn_signature_once()) return;
  engine::AnnotationSpec spec;
  spec.kind = engine::AnnotationKind::kInk;
  spec.ink = {points};
  spec.rect = bbox;
  spec.border_width = shape_border_width_;
  spec.color = annotation_color_;
  spec.color.a = shape_alpha_;
  spec.flags = engine::kAnnotFlagPrint;
  spec.author = annotation_author();
  edit_->run(std::make_shared<edit::AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{page, std::move(spec)}}));
}

void MainWindow::on_snapshot_requested(int page, onpdf::Rect rect) {
  if (!session_->has_document()) return;
  copy_region_image(page, rect, /*may_retry=*/true);
}

void MainWindow::copy_region_image(int page, onpdf::Rect rect, bool may_retry) {
  const engine::DocumentInfo& info = session_->handle().info();
  if (page < 0 || page >= info.page_count || rect.w <= 0.0 || rect.h <= 0.0) return;
  if (!info.permissions.extract) {
    show_transient(tr("This document does not allow copying its content"));
    return;
  }
  if (view_->refused_pages().contains(page)) {  // 렌더 위험 쪽 (#121)
    on_tool_blocked(page);
    return;
  }
  const engine::PageSize size = info.page_sizes.at(static_cast<std::size_t>(page));
  // 배율 = 화면 배율 × 화면 픽셀 비 × 2 — 결과가 16M px 를 넘으면 그만큼 줄인다 (#385 띠와 같은
  // 한도: 렌더 자식의 공유 메모리 안)
  constexpr double kMaxPixels = 16.0e6;
  double s = std::max(0.05, view_->zoom() * devicePixelRatioF() * 2.0);
  bool shrunk = false;
  if (const double px = rect.w * rect.h * s * s; px > kMaxPixels) {
    s *= std::sqrt(kMaxPixels / px);
    shrunk = true;
  }
  const double pw = size.width * s, ph = size.height * s;
  const double x0 = std::clamp(std::floor(rect.x * s), 0.0, pw);
  const double y0 = std::clamp(std::floor(rect.y * s), 0.0, ph);
  const double x1 = std::clamp(std::ceil(rect.right() * s), 0.0, pw);
  const double y1 = std::clamp(std::ceil(rect.bottom() * s), 0.0, ph);
  if (x1 - x0 < 1.0 || y1 - y0 < 1.0) return;
  const onpdf::Rect region{x0, y0, x1 - x0, y1 - y0};
  engine::RenderOptions options;
  options.scale = static_cast<float>(s);
  tab_->snapshot_task.cancel();
  const int ticket = ++tab_->snapshot_ticket;
  const std::uint64_t doc_gen = tab_->document_generation, edit_gen = tab_->edit_generation;
  QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  tab_->snapshot_task = session_->handle().render_region(
      page, options, region, engine::Priority::kHigh,
      [=](onpdf::Result<Bitmap> result) {
        auto shared = std::make_shared<onpdf::Result<Bitmap>>(std::move(result));
        dispatcher->post_to(self, [=](MainWindow* w) {
          if (ticket != w->tab_->snapshot_ticket || doc_gen != w->tab_->document_generation ||
              edit_gen != w->tab_->edit_generation)
            return;  // 그 사이 다른 요청·문서 교체·편집이 있었다
          if (!*shared) {
            const onpdf::ErrorCode code = shared->error().code;
            if (code == onpdf::ErrorCode::kCancelled) return;
            if (code == onpdf::ErrorCode::kRenderRefused) {
              w->on_tool_blocked(page);
            } else if (code == onpdf::ErrorCode::kRenderProcessLost && may_retry) {
              w->copy_region_image(page, rect, /*may_retry=*/false);  // 자식 재시작 뒤 한 번 더
            } else {
              w->show_transient(tr("Could not render the selected area"));
            }
            return;
          }
          QImage image = to_qimage(std::move(**shared), 1.0).copy();  // 공유 버퍼와 분리
          if (image.isNull()) {
            w->show_transient(tr("Could not render the selected area"));
            return;
          }
          {  // 리댁션 표시는 화면과 같이 보이는 대로 (#207)
            QPainter painter(&image);
            w->view_->paint_redaction_marks_on(painter, page, QRectF(-region.x, -region.y, pw, ph),
                                               s);
          }
          image.setDevicePixelRatio(1.0);
          QGuiApplication::clipboard()->setImage(image);
          w->show_transient(
              shrunk ? tr("Copied a %1×%2 image (reduced from the requested size)")
                           .arg(image.width())
                           .arg(image.height())
                     : tr("Copied a %1×%2 image").arg(image.width()).arg(image.height()));
        });
      });
}

void MainWindow::on_ink_erase_requested(int page, const QString& id,
                                        const std::vector<onpdf::Point>& path,
                                        double radius_pt) {
  if (!annotation_edits_allowed_ || path.empty() || radius_pt <= 0.0) return;
  const std::string nm = id.toStdString();
  const engine::AnnotationInfo* info = annotation_info(page, nm);
  if (info == nullptr || info->kind != engine::AnnotationKind::kInk || info->ink.empty()) return;
  // 보이는 잉크는 중심선 밖으로 굵기/2 더 나와 있다: 반지름에 더해 띠(폭 2r)가 덮은 잉크가 지워지고
  // 남은 획의 둥근 끝이 띠 가장자리에 맞는다 (굵은 펜의 가장자리를 끌어도 잘린다)
  const double reach = radius_pt + std::max(0.0, static_cast<double>(info->border_width)) / 2.0;
  const edit::InkStrokes cut = edit::erase_ink(info->ink, path, reach);
  if (cut == info->ink) return;  // 지우개가 획에 닿지 않았다
  if (cut.empty()) {             // 남은 조각이 없다 — 주석 자체를 지운다 (기존 지우개 경로)
    delete_annotation(page, nm);
    return;
  }
  if (!warn_signature_once()) return;
  auto command = std::make_shared<edit::SetInkStrokesCommand>(page, nm, cut);
  if (!edit_->run(command)) return;
  show_undo_notice(tr("Erased part of the pen stroke"), command);
}

void MainWindow::on_shape_requested(int page, engine::AnnotationKind kind, onpdf::Rect rect) {
  if (!annotation_edits_allowed_ || rect.empty()) return;
  if (!warn_signature_once()) return;
  engine::AnnotationSpec spec;
  spec.kind = kind;
  spec.rect = rect;
  spec.border_width = shape_border_width_;
  spec.color = annotation_color_;
  spec.color.a = shape_alpha_;
  spec.flags = engine::kAnnotFlagPrint;
  spec.author = annotation_author();
  edit_->run(std::make_shared<edit::AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{page, std::move(spec)}}));
}

void MainWindow::set_work_tab(WorkTab tab) {
  if (syncing_work_tab_) return;
  // 페이지 탭은 문서가 있어야 한다 — 없으면 고른 탭 표시만 되돌린다
  if (tab == WorkTab::kPages && !session_->has_document()) tab = last_document_tab_;
  // 문서 위 편집기는 탭을 떠나기 전에 확정한다 (#342). 막히면 탭을 바꾸지 않는다
  if (tab != work_tab_ && settle_inline_edit() == InlineSettle::kBlocked) {
    if (top_bar_ != nullptr) top_bar_->set_current_tab(work_tab_);
    if (QAction* a = work_tab_actions_[static_cast<int>(work_tab_)]; a != nullptr)
      a->setChecked(true);
    return;
  }
  // 읽기 모드에서 탭을 고르면 읽기 모드를 끝내고 그 탭으로 간다 (#326)
  if (reading_mode_ && !syncing_reading_) {
    reading_return_tab_ = tab;
    set_reading_mode(false);
    return;
  }
  const QScopedValueRollback<bool> guard(syncing_work_tab_, true);
  work_tab_ = tab;
  if (tab != WorkTab::kPages) {
    last_document_tab_ = tab;
    static const char* const ids[kWorkTabCount] = {"view", "annotate", "edit", "pages"};
    settings_->set_work_tab(QLatin1String(ids[static_cast<int>(tab)]));
  }
  show_page_organizer(tab == WorkTab::kPages);
  if (tab != WorkTab::kPages) {
    const ToolStrip::Mode mode = tab == WorkTab::kView       ? ToolStrip::Mode::kNone
                                 : tab == WorkTab::kAnnotate ? ToolStrip::Mode::kAnnotate
                                                             : ToolStrip::Mode::kEdit;
    // 지금 도구가 이 탭에 없으면 선택 도구로
    const AnnotationTool tool = view_->tool();
    if (tool != AnnotationTool::kSelect && !ToolStrip::offers(mode, tool))
      tool_actions_[0]->trigger();
    tool_strip_->set_mode(mode);
  }
  if (QAction* a = work_tab_actions_[static_cast<int>(tab)]; a != nullptr && !a->isChecked())
    a->setChecked(true);
  if (top_bar_ != nullptr) top_bar_->set_current_tab(tab);
  // 두 번 클릭 = 그 자리 편집 (#342 편집 탭 → #469 보기·주석 탭도). 선택 도구일 때만이고, 편집할
  // 수 없는 줄은 낱말 선택 그대로. 페이지 탭은 격자라 문서 보기가 없다
  view_->set_double_click_edits(tab != WorkTab::kPages);
  // 2단계 (#326): 탭별 왼쪽 패널·상태 바 묶음·보기 플로팅 바. 페이지 탭은 격자가 썸네일이라 왼쪽
  // 패널을 숨긴다 (#336 — 기억하지 않는다: 다른 탭으로 가면 그 탭 기억대로)
  if (tab != WorkTab::kPages && !reading_mode_) apply_panel_state(tab);
  if (tab == WorkTab::kPages && !reading_mode_) show_sidebar(false);
  apply_right_panel();  // (#334)
  if (status_strip_ != nullptr) status_strip_->set_work_tab(tab);
  update_page_selection_status();
  place_view_bar();
  place_tool_strip();
  schedule_selection_toolbar();
}

// ---------------------------------------------------------------- 탭별 왼쪽 패널 (#326)

namespace {
constexpr const char* kTabIds[3] = {"view", "annotate", "edit"};
constexpr const char* kPanelIds[4] = {"thumbnails", "contents", "annotations", "search"};
}  // namespace

void MainWindow::load_panel_states() {
  // 기본: 보기 = 접힘, 주석 = 주석 목록, 편집 = 썸네일
  panel_state_[0] = {false, 0};
  panel_state_[1] = {true, sidebar_->indexOf(annotation_panel_)};
  panel_state_[2] = {true, 0};
  for (int i = 0; i < 3; ++i) {
    const QStringList parts =
        settings_->panel_state(QLatin1String(kTabIds[i])).split(QLatin1Char(':'));
    if (parts.size() != 2) continue;
    for (int panel = 0; panel < 4; ++panel) {
      if (parts[1] != QLatin1String(kPanelIds[panel])) continue;
      // 검색 탭으로 시작하지 않는다 (입력이 비어 있다) — 썸네일로
      panel_state_[i] = {parts[0] == QLatin1String("1"), panel == 3 ? 0 : panel};
    }
  }
}

void MainWindow::store_panel_state() {
  if (applying_panel_state_ || reading_mode_ || work_tab_ == WorkTab::kPages ||
      sidebar_action_ == nullptr)
    return;
  const int tab = static_cast<int>(work_tab_);
  panel_state_[tab] = {sidebar_action_->isChecked(), std::clamp(sidebar_->currentIndex(), 0, 3)};
  settings_->set_panel_state(QLatin1String(kTabIds[tab]),
                             QStringLiteral("%1:%2")
                                 .arg(panel_state_[tab].visible ? 1 : 0)
                                 .arg(QLatin1String(kPanelIds[panel_state_[tab].panel])));
}

void MainWindow::show_sidebar(bool visible) {
  if (sidebar_action_ != nullptr && sidebar_action_->isChecked() != visible)
    sidebar_action_->setChecked(visible);  // 동작을 트리거하지 않는다 (기억하지 않는다)
  sidebar_->setVisible(visible);
  if (visible) update_outline_highlight();
}

void MainWindow::apply_panel_state(WorkTab tab) {
  if (tab == WorkTab::kPages || sidebar_ == nullptr) return;
  const QScopedValueRollback<bool> guard(applying_panel_state_, true);
  const PanelState state = panel_state_[static_cast<int>(tab)];
  sidebar_->setCurrentIndex(state.panel);
  show_sidebar(state.visible);
  search_restore_.reset();
}

void MainWindow::update_page_selection_status() {
  if (status_strip_ == nullptr || page_grid_ == nullptr) return;
  const bool pages = work_tab_ == WorkTab::kPages && session_->has_document();
  status_strip_->set_page_selection(
      pages ? view_->page_count() : 0,
      pages ? static_cast<int>(page_grid_->selected_pages().size()) : 0);
}

// ---------------------------------------------------------------- 읽기 모드·보기 플로팅 바 (#326)

void MainWindow::set_reading_mode(bool on) {
  on = on && session_->has_document();
  if (reading_mode_action_ != nullptr && reading_mode_action_->isChecked() != on) {
    reading_mode_action_->setChecked(on);  // triggered 가 아니라 다시 들어오지 않는다
  }
  if (reading_mode_ == on || syncing_reading_) return;
  const QScopedValueRollback<bool> guard(syncing_reading_, true);
  if (on) {
    reading_return_tab_ = work_tab_ == WorkTab::kPages ? last_document_tab_ : work_tab_;
    set_work_tab(WorkTab::kView);
    reading_mode_ = true;  // 이 뒤로 패널 변화는 기억하지 않는다
    show_sidebar(false);
    apply_right_panel();
  } else {
    reading_mode_ = false;
    set_work_tab(reading_return_tab_);  // 그 탭의 패널 기억대로 돌아온다
    apply_right_panel();
  }
  update_selection_toolbar();
  place_view_bar();
  place_tool_strip();
}

void MainWindow::place_view_bar() {
  if (view_bar_ == nullptr) return;
  const bool wanted = work_tab_ == WorkTab::kView && session_->has_document() &&
                      view_->has_document() && !page_organizer_visible();
  const design::ShellMetrics& m = design::current().shell_metrics;
  const QSize viewport = view_->viewport()->size();
  // 좁으면 단계적으로 줄이고, 그래도 안 들어가면 숨긴다
  if (!wanted || !view_bar_->fit(viewport.width() - 2 * design::space::kS)) {
    view_bar_->hide();
    return;
  }
  const QSize size = view_bar_->sizeHint();
  const int margin =
      std::min(m.float_bar_margin, std::max(0, viewport.height() - size.height()) / 2);
  view_bar_->setGeometry((viewport.width() - size.width()) / 2,
                         viewport.height() - size.height() - margin, size.width(), size.height());
  view_bar_->show();
  view_bar_->raise();
}

void MainWindow::update_tool_state(AnnotationTool tool) {
  const int index = static_cast<int>(tool);
  if (tool == AnnotationTool::kSelect || index < 0 || index >= kAnnotationToolCount ||
      tool_actions_[index] == nullptr) {
    tool_label_->hide();
    return;
  }
  // 메뉴 이름에서 단축 글자 표시("(&H)" 또는 "&")를 뺀다
  QString name = tool_actions_[index]->text();
  name.remove(QRegularExpression(QStringLiteral("\\(&.\\)")));
  name.remove(QLatin1Char('&'));
  tool_label_->setText(tr("Tool: %1 · Esc returns to Select").arg(name.trimmed()));
  tool_label_->show();
}

void MainWindow::on_annotation_listed(int page, const QString& id, const onpdf::Rect& rect) {
  if (!session_->has_document()) return;
  // 주석 목록에서 고른 주석: 선택 도구로 바꾸고 그 주석이 보이게 옮긴 뒤 고른다
  if (view_->tool() != AnnotationTool::kSelect) {
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
  }
  constexpr double kMarginPt = 24.0;
  view_->scroll_to_page_point(page, onpdf::Point{rect.x, std::max(0.0, rect.y - kMarginPt)});
  view_->reselect_annotation(page, id.toStdString());
}

void MainWindow::on_annotation_selected(bool has, const engine::AnnotationInfo& info) {
  update_edit_actions();
  update_property_buttons();
  if (!has) {
    // 선택 정보만 지운다: "다시 만들었습니다" 같은 안내가 편집 완료 직후의 해제로 사라지지 않게
    // (리뷰 W1)
    if (selection_status_shown_) show_transient(QString());
    return;
  }
  QStringList parts{kind_name(info.kind)};
  // /BS 주석의 두께는 읽을 수 없어 표시하지 않는다
  if (has_border_width(info.kind) && !(info.has_bs && !info.has_border))
    parts << width_text(info.has_border ? info.border_width : 1.0);
  if (info.opacity < 0.999f) parts << opacity_text(info.opacity);
  if (!info.author.empty()) parts << QString::fromStdString(info.author);
  if (!info.modified.empty()) parts << short_date(info.modified);
  if (!info.contents.empty()) parts << QString::fromStdString(info.contents).left(60);
  statusBar()->showMessage(parts.join(QStringLiteral(" · ")));
  selection_status_shown_ = true;
}

bool MainWindow::delete_selected_annotation() {
  auto selected = view_->selected_annotation();
  if (!selected)
    return delete_selected_text_box();  // 툴바 "주석 삭제" 는 선택한 텍스트 상자에도 동작한다
  if (!delete_annotation_action_->isEnabled()) return false;
  if (!delete_annotation(view_->selected_annotation_page(), selected->id)) return false;
  view_->clear_annotation_selection();  // 거절되면 선택을 남긴다
  return true;
}

bool MainWindow::delete_annotation(int page, const std::string& id) {
  if (!annotation_edits_allowed_) return false;
  // 선(#391)의 삭제 취소는 운반체 + 우리 AP 로 되살려 저장 재작성이 필요하다 — 막힌 문서(서명)면
  // 지우지 않는다 (지웠다 되살린 채 저장하면 증분 저장이 거절된다)
  if (const engine::AnnotationInfo* info = annotation_info(page, id);
      info != nullptr && info->line && !line_allowed_) {
    explain_line_block();
    return false;
  }
  if (const engine::AnnotationInfo* info = annotation_info(page, id);
      info != nullptr && stamp_delete_blocked(*info)) {  // (#392)
    show_transient(tr("Stamps made by another program cannot be deleted from a signed document"));
    return false;
  }
  if (!warn_signature_once()) return false;
  auto command = std::make_shared<edit::RemoveAnnotationCommand>(page, id);
  if (!edit_->run(command)) return false;
  show_undo_notice(tr("Deleted the annotation"), command);
  return true;
}

bool MainWindow::copy_annotation_style() {
  const auto selected = view_->selected_annotation();
  if (!selected) return false;
  CopiedStyle style;
  if (selected->has_color) style.color = selected->color;
  style.alpha =
      static_cast<std::uint8_t>(std::clamp(selected->opacity, 0.0f, 1.0f) * 255.0f + 0.5f);
  if (engine::has_border_width(selected->kind) && selected->has_border &&
      selected->border_width > 0.0f)
    style.border_width = selected->border_width;
  copied_style_ = style;
  update_edit_actions();
  show_transient(style.color ? tr("Copied the style. Select another annotation and paste it")
                             : tr("Copied the opacity and line width (this annotation's color "
                                  "cannot be read). Select another annotation and paste it"));
  return true;
}

bool MainWindow::paste_annotation_style() {
  const auto selected = view_->selected_annotation();
  if (!selected || !copied_style_ || !paste_style_action_->isEnabled()) return false;
  if (selected->line && !line_allowed_) {  // (#391) 선의 서식은 set_line → 저장 재작성
    explain_line_block();
    return false;
  }
  if (selected->stamp) {  // (#392) 불투명도 + (텍스트 도장) 색 — SetStampCommand 로 위임
    if (const QString block = stamp_change_block(*selected); !block.isEmpty()) {
      show_transient(block);
      return false;
    }
  }
  if (!warn_signature_once()) return false;
  const CopiedStyle& style = *copied_style_;
  if (selected->kind == engine::AnnotationKind::kFreeText) {  // (#390) 글자색·불투명도·테두리
    return set_selected_freetext_style(
        [style](engine::FreeTextStyle& s) {
          if (style.color) {
            s.text_color = *style.color;
            s.text_color.a = 255;
          }
          s.opacity = style.alpha;
          if (style.border_width) s.border_width = *style.border_width;
        },
        tr("Pasted the style"));
  }
  std::optional<double> width;
  if (style.border_width && engine::has_border_width(selected->kind) &&
      !(selected->has_border && std::abs(selected->border_width - *style.border_width) < 0.01))
    width = style.border_width;
  return edit_->run(std::make_shared<edit::SetAnnotationStyleCommand>(
      view_->selected_annotation_page(), selected->id, style.color,
      std::optional<std::uint8_t>(style.alpha), width,
      selected->stamp ? text_font_ : std::shared_ptr<const edit::FontFace>()));
}

void MainWindow::on_annotation_edit_requested(int page, const engine::AnnotationInfo& info) {
  if (info.kind == engine::AnnotationKind::kFreeText) {  // 텍스트 상자 (#390): 문서 위 편집기
    if (!freetext_allowed_ || !info.freetext) return;
    if (info.freetext->has_callout) {
      show_transient(tr("Text boxes with a callout line cannot be edited here"));
      return;
    }
    TextEditTarget target;
    target.kind = TextEditTarget::Kind::kFreeText;
    target.page = page;
    target.id = info.id;
    target.text = info.contents;
    target.font_name = info.freetext->font_name;
    target.bbox = info.rect;
    target.freetext = *info.freetext;
    target.typewriter = info.freetext->typewriter;
    begin_text_edit(std::move(target));
    return;
  }
  if (!annotation_edits_allowed_ || info.kind != engine::AnnotationKind::kText) return;
  AnnotationDialog dialog(tr("Edit Note"), QString::fromStdString(info.contents), this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QString text = dialog.text();
  if (text.toStdString() == info.contents) return;
  if (!warn_signature_once()) return;
  edit_->run(
      std::make_shared<edit::SetAnnotationContentsCommand>(page, info.id, text.toStdString()));
}

// ---------------------------------------------------------------- 답글·검토 상태 (#389)

bool MainWindow::add_reply(int page, const std::string& parent_id, const QString& text) {
  const QString body = text.trimmed();
  if (!reply_allowed_ || parent_id.empty() || body.isEmpty()) return false;
  auto command = std::make_shared<edit::AddReplyCommand>(page, parent_id, body.toStdString(),
                                                         annotation_author());
  if (!edit_->run(command)) return false;
  tab_->reply_reselect = ReplyReselect{page, [command] { return command->parent_id(); }};
  return true;
}

bool MainWindow::set_review_state(int page, const std::string& parent_id,
                                  engine::ReviewState state) {
  if (!reply_allowed_ || parent_id.empty()) return false;
  if (const auto thread = selected_thread();
      thread && thread->root->id == parent_id && thread->state == state)
    return false;  // 이미 그 상태
  auto command =
      std::make_shared<edit::SetReviewStateCommand>(page, parent_id, state, annotation_author());
  if (!edit_->run(command)) return false;
  tab_->reply_reselect = ReplyReselect{page, [command] { return command->parent_id(); }};
  return true;
}

void MainWindow::edit_reply(int page, const std::string& reply_id) {
  if (!reply_allowed_ || annotation_index_ == nullptr) return;
  const auto it = annotation_index_->lists().find(page);
  if (it == annotation_index_->lists().end()) return;
  const engine::AnnotationInfo* info = nullptr;
  for (const engine::AnnotationInfo& a : it->second)
    if (a.id == reply_id) info = &a;
  if (info == nullptr) return;
  const std::string before = info->contents;
  AnnotationDialog dialog(tr("Edit Reply"), QString::fromStdString(before), this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QString text = dialog.text().trimmed();
  if (text.isEmpty() || text.toStdString() == before || !reply_allowed_) return;
  edit_->run(
      std::make_shared<edit::SetAnnotationContentsCommand>(page, reply_id, text.toStdString()));
}

bool MainWindow::delete_reply(int page, const std::string& reply_id) {
  if (!reply_allowed_) return false;
  auto command = std::make_shared<edit::RemoveAnnotationCommand>(page, reply_id);
  if (!edit_->run(command)) return false;
  show_undo_notice(tr("Deleted the reply"), command);
  return true;
}

// "답글…" 동작: 주석 탭의 오른쪽 자리(카드)를 열고 작성칸에 포커스
void MainWindow::on_reply_action() {
  const auto annot = view_->selected_annotation();
  if (!annot || !annot->editable || !reply_allowed_) return;
  const int page = view_->selected_annotation_page();
  if (work_tab_ != WorkTab::kAnnotate) set_work_tab(WorkTab::kAnnotate);
  if (!right_visible_[static_cast<int>(WorkTab::kAnnotate)] && properties_action_ != nullptr &&
      properties_action_->isEnabled() && !properties_action_->isChecked())
    properties_action_->trigger();
  right_panel_->cards()->focus_composer(page, QString::fromStdString(annot->id));
}

QString MainWindow::reply_block_text(const std::string& block) const {
  if (block == "signed") return tr("Replies cannot be added to a signed document");
  if (block == "unwritable")
    return tr("Replies cannot be saved because the document structure cannot be rewritten");
  return QString();
}

std::optional<AnnotationThread> MainWindow::selected_thread() const {
  const auto annot = view_->selected_annotation();
  if (!annot || annotation_index_ == nullptr) return std::nullopt;
  const auto it = annotation_index_->lists().find(view_->selected_annotation_page());
  if (it == annotation_index_->lists().end()) return std::nullopt;
  for (const AnnotationThread& t : build_threads(it->second)) {
    if (t.root->id == annot->id) return t;
    for (const ThreadReply& r : t.replies)
      if (r.info->id == annot->id) return t;
  }
  return std::nullopt;
}

void MainWindow::sync_review_state_menu() {
  if (review_state_actions_[0] == nullptr) return;
  const std::optional<AnnotationThread> thread = selected_thread();
  const engine::ReviewState state = thread ? thread->state : engine::ReviewState::kNone;
  for (int i = 0; i < 5; ++i) review_state_actions_[i]->setChecked(static_cast<int>(state) == i);
}

// ---------------------------------------------------------------- 병합·분할

namespace {

QString q_filename(const std::filesystem::path& p) {
  return QString::fromStdString(onpdf::path_to_utf8(p.filename()));
}

QString structure_error_text(const onpdf::Error& e) {
  switch (e.code) {
    case ErrorCode::kPasswordRequired:
      return MainWindow::tr("A document needs a password: %1")
          .arg(QString::fromStdString(e.message));
    case ErrorCode::kPermissionDenied:
      return MainWindow::tr("A document does not allow page extraction: %1")
          .arg(QString::fromStdString(e.message));
    case ErrorCode::kSecurityError:  // (#195) 열기 암호로 연 보호 문서의 보안을 풀거나 바꾸려 했다
      return MainWindow::tr(
                 "A protected document was opened without its permissions (owner) password, so "
                 "its security cannot be removed or changed. Keep the original security, or use "
                 "the permissions password: %1")
          .arg(QString::fromStdString(e.message));
    case ErrorCode::kNotWritable:
      return MainWindow::tr("Cannot write the file. It is read-only or in use by another program.");
    case ErrorCode::kFolderNotWritable:
      return MainWindow::tr("Cannot create a new file in this folder. Choose another folder.");
    case ErrorCode::kSaveVerifyFailed:
      return MainWindow::tr("Could not verify the created file: %1")
          .arg(QString::fromStdString(e.message));
    default:
      return QString::fromStdString(e.message);
  }
}

// 용량 줄이기 (#473): 손실 단계의 권한 거절은 병합의 "추출 금지" 문구와 다르다. 읽지 못하거나
// 검증에 실패하면 먼저 복구 사본을 권한다
QString compress_error_text(const onpdf::Error& e) {
  switch (e.code) {
    case ErrorCode::kPermissionDenied:
      return MainWindow::tr(
          "This document does not allow changing its content, so its images cannot be "
          "recompressed. Choose the lossless level, or open the document with its permissions "
          "(owner) password.");
    case ErrorCode::kInvalidFormat:
    case ErrorCode::kSaveVerifyFailed:
    case ErrorCode::kJobFailed:
      return structure_error_text(e) + QStringLiteral("\n\n") +
             MainWindow::tr("If the document is damaged, save a repaired copy first (File > Save a "
                            "Repaired Copy) and reduce the size of that copy.");
    default:
      return structure_error_text(e);
  }
}

}  // namespace

void MainWindow::show_structure_progress(const QString& title) {
  delete structure_progress_;
  structure_progress_ = new QProgressDialog(title, tr("Cancel"), 0, 100, this);
  structure_progress_->setObjectName(QStringLiteral("structure_progress"));
  structure_progress_->setWindowTitle(title);
  structure_progress_->setWindowModality(
      Qt::NonModal);  // 모달 진행 창은 setValue 마다 이벤트를 재진입 처리한다 (인쇄와 같은 이유)
  structure_progress_->setMinimumDuration(0);
  structure_progress_->setAutoClose(false);
  structure_progress_->setAutoReset(false);
  structure_progress_->setRange(0, 0);  // 입력을 읽는 동안은 진행률이 없다 → busy 표시 (리뷰 I9)
  structure_progress_->setLabelText(tr("%1 (preparing…)").arg(title));
  structure_progress_->show();
  QProgressDialog* progress = structure_progress_;
  connect(
      structure_job_, &StructureJob::progress, progress,
      [progress, title](int percent) {
        if (progress->maximum() == 0) {
          progress->setRange(0, 100);
          progress->setLabelText(title);
        }
        progress->setValue(percent);
      },
      Qt::QueuedConnection);
  connect(progress, &QProgressDialog::canceled, this, [this] {
    structure_job_->cancel();
    show_transient(tr("The result will be discarded when the job finishes…"));
  });
}

void MainWindow::on_merge_action() {
  if (!merge_action_->isEnabled()) return;
  const QString merge_dir =
      start_dir(DirKind::kMerge,
                session_->has_document() ? QFileInfo(session_->path()).absolutePath() : QString());
  const QStringList files =
      QFileDialog::getOpenFileNames(this, tr("PDFs to merge (combined in the order chosen)"),
                                    merge_dir, tr("PDF documents (*.pdf)"));
  if (files.isEmpty()) return;
  remember_dir(DirKind::kMerge, files.first());
  // 파일은 작업 스레드에서 읽는다 (큰 파일을 메인에서 열면 UI 가 멈춘다). 암호가 필요하면 결과로
  // 돌아와 묻고 다시 시도한다
  std::vector<engine::StructureInput> inputs;
  for (const QString& file : files)
    inputs.push_back({onpdf::path_from_utf8(file.toUtf8().toStdString()), ""});
  const QFileInfo first(files.first());
  const QString suggested =
      first.absolutePath() + QLatin1Char('/') + first.completeBaseName() + tr("-merged.pdf");
  const QString output = QFileDialog::getSaveFileName(this, tr("Save Merged PDF"), suggested,
                                                      tr("PDF documents (*.pdf)"));
  if (output.isEmpty()) return;
  // 결과 보안 (#195): 기본 "첫 파일과 같게" — 첫 파일이 평문이면 결과도 평문
  StructureOptionsDialog options(StructureOptionsDialog::Mode::kMerge, {}, this);
  if (options.exec() != QDialog::Accepted) return;
  // 인자 평가 순서는 정해져 있지 않다 — inputs 를 옮기기 전에 보안을 만든다
  engine::OutputSecurity security = output_security_for(options, inputs.front());
  merge_files(std::move(inputs), output, std::move(security));
}

engine::OutputSecurity MainWindow::output_security_for(const StructureOptionsDialog& options,
                                                       const engine::StructureInput& source) {
  switch (options.choice()) {
    case StructureOptionsDialog::Choice::kKeep:
      return engine::OutputSecurity::copy(source.path, source.password);
    case StructureOptionsDialog::Choice::kSet:
      return engine::OutputSecurity::set(options.security());
    case StructureOptionsDialog::Choice::kPlain:
      break;
  }
  return engine::OutputSecurity::plain();
}

bool MainWindow::merge_files(std::vector<engine::StructureInput> inputs, const QString& output,
                             engine::OutputSecurity security) {
  if (inputs.empty() || output.isEmpty() || structure_job_->active()) return false;
  const auto out = onpdf::path_from_utf8(output.toUtf8().toStdString());
  for (const auto& in : inputs) {
    std::error_code ec;
    if (std::filesystem::exists(out, ec) && std::filesystem::equivalent(out, in.path, ec)) {
      show_transient(tr("The output file is the same as an input file"));
      return false;
    }
  }
  structure_kind_ = StructureKind::kMerge;
  structure_outputs_ = {out};
  structure_folder_ = QFileInfo(output).absolutePath();
  // 원본 보안 복사는 첫 입력에서 — 암호 재시도로 첫 입력의 암호가 바뀌면 그 암호로
  if (security.kind == engine::OutputSecurity::Kind::kCopy) {
    security.copy_from = inputs.front().path;
    security.copy_password = inputs.front().password;
  }
  pending_merge_inputs_ = inputs;
  pending_merge_output_ = output;
  pending_merge_security_ = security;
  show_structure_progress(tr("Merging…"));
  const bool started =
      structure_job_->start([inputs = std::move(inputs), out, security = std::move(security)](
                                const engine::ProgressFn& progress) -> StructureJob::Outcome {
        auto saved = engine::merge_files_safely(inputs, out, security, progress);
        if (!saved) return std::unexpected(saved.error());
        return std::vector<engine::SaveResult>{*saved};
      });
  update_edit_actions();
  return started;
}

void MainWindow::on_split_action() {
  if (!split_action_->isEnabled() || !session_->has_document()) return;
  // 분할은 디스크의 파일을 읽는다: 수정됐으면 먼저 저장할지 묻는다 (저장 안 함이면 디스크 상태로
  // 나눈다)
  if (document_modified() || !view_->redaction_marks().empty()) {
    maybe_save([this] { prompt_split(); });
    return;
  }
  prompt_split();
}

void MainWindow::prompt_split() {
  if (!session_->has_document()) return;
  const engine::DocumentInfo& info = session_->handle().info();
  // 쪽 수 + 결과 보안 (#195): 암호 문서는 기본 "원본과 같게", 권한 암호 없이 열었으면 풀거나 바꿀
  // 수 없다
  StructureOptionsDialog dialog(
      StructureOptionsDialog::Mode::kSplit,
      {info.page_count, info.security.encrypted, info.security.owner_access}, this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QString dir = QFileDialog::getExistingDirectory(
      this, tr("Folder for the split files"),
      start_dir(DirKind::kSplit, QFileInfo(session_->path()).absolutePath()));
  if (dir.isEmpty()) return;
  remember_dir(DirKind::kSplit, dir);
  split_document(dialog.every(), dir,
                 output_security_for(dialog, {onpdf::path_from_utf8(session_->path().toStdString()),
                                              session_->password().toStdString()}));
}

bool MainWindow::split_document(int every, const QString& directory,
                                engine::OutputSecurity security) {
  if (!session_->has_document() || every <= 0 || directory.isEmpty() || structure_job_->active())
    return false;
  const int count = session_->handle().info().page_count;
  const auto ranges = onpdf::ranges_every(every, count);
  if (ranges.empty()) return false;
  const engine::StructureInput input{
      onpdf::path_from_utf8(session_->path().toUtf8().toStdString()),
      session_->password().toStdString()};  // 암호 문서도 나눌 수 있게 (리뷰 W2)
  const std::string stem = QFileInfo(session_->path()).completeBaseName().toUtf8().toStdString();
  const auto dir = onpdf::path_from_utf8(directory.toUtf8().toStdString());
  std::vector<std::filesystem::path> outs;
  for (std::size_t i = 0; i < ranges.size(); ++i) {
    outs.push_back(dir / onpdf::path_from_utf8(onpdf::output_name(
                             stem + "-%d.pdf", static_cast<int>(i) + 1,
                             static_cast<int>(ranges.size()), ranges[i], count)));
  }
  int existing = 0;
  for (const auto& p : outs) {
    std::error_code ec;
    if (std::filesystem::exists(p, ec)) ++existing;
  }
  if (existing > 0) {  // 폴더 선택 창은 덮어쓰기를 묻지 않으므로 여기서 한 번 묻는다 (리뷰 W3)
    QMessageBox box(QMessageBox::Question, tr("Split"),
                    tr("%n file(s) with the same name will be overwritten. Continue?", nullptr,
                       static_cast<int>(existing)),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("split_overwrite"));
    QPushButton* go = box.addButton(tr("Overwrite"), QMessageBox::AcceptRole);
    QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.exec();
    if (box.clickedButton() != go) return false;
  }
  structure_kind_ = StructureKind::kSplit;
  structure_outputs_ = outs;
  structure_folder_ = directory;
  show_structure_progress(tr("Splitting…"));
  if (security.kind == engine::OutputSecurity::Kind::kCopy) {  // 원본(디스크 파일)의 암호화
    security.copy_from = input.path;
    security.copy_password = input.password;
  }
  const bool started =
      structure_job_->start([input, ranges, outs, security = std::move(security)](
                                const engine::ProgressFn& progress) -> StructureJob::Outcome {
        return engine::split_file_safely(input, ranges, outs, security, progress);
      });
  update_edit_actions();
  return started;
}

void MainWindow::on_repair_action() {
  if (!repair_action_->isEnabled() || !session_->has_document()) return;
  // 복구는 디스크의 파일을 읽는다: 수정됐으면 먼저 저장할지 묻는다 (분할과 같다)
  if (document_modified() || !view_->redaction_marks().empty()) {
    maybe_save([this] { prompt_repair(); });
    return;
  }
  prompt_repair();
}

void MainWindow::prompt_repair() {
  if (!session_->has_document()) return;
  const engine::DocumentInfo& info = session_->handle().info();
  if (info.signature_count > 0) {
    // 재작성은 서명 검증을 깨뜨린다 — 원본은 불변이지만 사본에 대해 미리 알린다
    QMessageBox box(QMessageBox::Warning, tr("Save a Repaired Copy"),
                    tr("This document is digitally signed. The repaired copy is fully rewritten, "
                       "so its signatures will no longer validate.\nThe original file is not "
                       "changed."),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("repair_signature_warning"));
    QPushButton* go = box.addButton(tr("Continue"), QMessageBox::AcceptRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(go);
    box.exec();
    if (box.clickedButton() != go) return;
  }
  // 결과 보안 (#195 와 같은 규칙): 암호 문서는 기본 "원본과 같게", 권한 암호 없이 열었으면 풀거나
  // 바꿀 수 없다
  StructureOptionsDialog dialog(
      StructureOptionsDialog::Mode::kRepair,
      {info.page_count, info.security.encrypted, info.security.owner_access}, this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QFileInfo fi(session_->path());
  const QString suggested = start_dir(DirKind::kRepair, fi.absolutePath()) + QLatin1Char('/') +
                            fi.completeBaseName() + tr("-repaired.pdf");
  const QString output = QFileDialog::getSaveFileName(this, tr("Save Repaired Copy"), suggested,
                                                      tr("PDF documents (*.pdf)"));
  if (output.isEmpty()) return;
  remember_dir(DirKind::kRepair, output);
  repair_document(output, output_security_for(
                              dialog, {onpdf::path_from_utf8(session_->path().toStdString()),
                                       session_->password().toStdString()}));
}

void MainWindow::on_extract_pages_action(std::vector<int> pages) {
  if (!extract_pages_action_->isEnabled() || !session_->has_document() || pages.empty()) return;
  // 추출은 디스크의 파일을 읽는다: 수정됐으면 먼저 저장할지 묻는다 (분할과 같다)
  if (document_modified() || !view_->redaction_marks().empty()) {
    maybe_save([this, pages] { prompt_extract(pages); });
    return;
  }
  prompt_extract(pages);
}

void MainWindow::prompt_extract(const std::vector<int>& pages) {
  if (!session_->has_document() || pages.empty()) return;
  const int count = session_->handle().info().page_count;
  std::vector<int> valid;
  for (int page : pages) {
    if (page >= 0 && page < count) valid.push_back(page);
  }
  if (valid.empty()) return;
  const QFileInfo source(session_->path());
  const QString name = tr("%1 (pages).pdf").arg(source.completeBaseName());
  const QString output = QFileDialog::getSaveFileName(
      this, tr("Extract Pages"),
      QDir(start_dir(DirKind::kSplit, source.absolutePath())).filePath(name),
      tr("PDF documents (*.pdf)"));
  if (output.isEmpty()) return;
  remember_dir(DirKind::kSplit, output);
  extract_pages(valid, output);
}

bool MainWindow::extract_pages(const std::vector<int>& pages, const QString& output) {
  if (!session_->has_document() || output.isEmpty() || structure_job_->active()) return false;
  const std::vector<PageRange> ranges = onpdf::ranges_from_pages(pages);
  if (ranges.empty() || ranges.back().last > session_->handle().info().page_count) return false;
  const engine::StructureInput input{onpdf::path_from_utf8(session_->path().toUtf8().toStdString()),
                                     session_->password().toStdString()};
  const auto out = onpdf::path_from_utf8(output.toUtf8().toStdString());
  std::error_code ec;
  if (std::filesystem::exists(out, ec) && std::filesystem::equivalent(out, input.path, ec)) {
    show_transient(tr("The extracted pages must be saved to a different file from the original"));
    return false;
  }
  // 원본 보안 그대로 (평문 원본이면 결과도 평문). 권한 암호 없이 연 암호 문서도 된다
  engine::OutputSecurity security = engine::OutputSecurity::copy(input.path, input.password);
  structure_kind_ = StructureKind::kExtract;
  structure_source_password_ = session_->password();
  structure_outputs_ = {out};
  structure_folder_ = QFileInfo(output).absolutePath();
  show_structure_progress(tr("Extracting pages…"));
  const bool started =
      structure_job_->start([input, ranges, out, security = std::move(security)](
                                const engine::ProgressFn& progress) -> StructureJob::Outcome {
        auto saved = engine::extract_pages_safely(input, ranges, out, security, progress);
        if (!saved) return std::unexpected(saved.error());
        return std::vector<engine::SaveResult>{*saved};
      });
  update_edit_actions();
  return started;
}

bool MainWindow::repair_document(const QString& output, engine::OutputSecurity security) {
  if (!session_->has_document() || output.isEmpty() || structure_job_->active()) return false;
  const engine::StructureInput input{onpdf::path_from_utf8(session_->path().toUtf8().toStdString()),
                                     session_->password().toStdString()};
  const auto out = onpdf::path_from_utf8(output.toUtf8().toStdString());
  std::error_code ec;
  if (std::filesystem::exists(out, ec) && std::filesystem::equivalent(out, input.path, ec)) {
    show_transient(tr("The repaired copy must be a different file from the original"));
    return false;
  }
  if (security.kind == engine::OutputSecurity::Kind::kCopy) {  // 원본(디스크 파일)의 암호화
    security.copy_from = input.path;
    security.copy_password = input.password;
  }
  structure_kind_ = StructureKind::kRepair;
  structure_outputs_ = {out};
  structure_folder_ = QFileInfo(output).absolutePath();
  pending_copy_security_ = security;
  auto warnings = std::make_shared<std::vector<std::string>>();
  repair_warnings_ = warnings;
  show_structure_progress(tr("Repairing…"));
  const bool started =
      structure_job_->start([input, out, security = std::move(security), warnings](
                                const engine::ProgressFn& progress) -> StructureJob::Outcome {
        auto saved = engine::repair_file_safely(input, out, security, progress, warnings.get());
        if (!saved) return std::unexpected(saved.error());
        return std::vector<engine::SaveResult>{*saved};
      });
  update_edit_actions();
  return started;
}

void MainWindow::on_compress_action() {
  if (!compress_action_->isEnabled() || !session_->has_document()) return;
  // 디스크의 파일을 읽는다: 수정됐으면 먼저 저장할지 묻는다 (복구와 같다)
  if (document_modified() || !view_->redaction_marks().empty()) {
    maybe_save([this] { prompt_compress(); });
    return;
  }
  prompt_compress();
}

void MainWindow::prompt_compress() {
  if (!session_->has_document()) return;
  const engine::DocumentInfo& info = session_->handle().info();
  if (info.signature_count > 0) {  // 다시 쓰면 서명 검증이 깨진다 (복구와 같다)
    QMessageBox box(QMessageBox::Warning, tr("Reduce File Size"),
                    tr("This document is digitally signed. The smaller copy is fully rewritten, "
                       "so its signatures will no longer validate.\nThe original file is not "
                       "changed."),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("compress_signature_warning"));
    QPushButton* go = box.addButton(tr("Continue"), QMessageBox::AcceptRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(go);
    box.exec();
    if (box.clickedButton() != go) return;
  }
  // 손실 단계는 엔진과 같은 규칙: 평문·소유자·수정 권한 (core compress_images)
  StructureOptionsDialog::Context context{info.page_count, info.security.encrypted,
                                          info.security.owner_access};
  context.lossy_allowed =
      !info.security.encrypted || info.security.owner_access || info.permissions.modify_contents;
  context.level = settings_->compress_level();
  StructureOptionsDialog dialog(StructureOptionsDialog::Mode::kCompress, context, this);
  if (dialog.exec() != QDialog::Accepted) return;
  const QFileInfo fi(session_->path());
  const QString suggested = start_dir(DirKind::kCompress, fi.absolutePath()) + QLatin1Char('/') +
                            fi.completeBaseName() + tr("-smaller.pdf");
  const QString output = QFileDialog::getSaveFileName(this, tr("Save Smaller Copy"), suggested,
                                                      tr("PDF documents (*.pdf)"));
  if (output.isEmpty()) return;
  remember_dir(DirKind::kCompress, output);
  if (context.lossy_allowed) settings_->set_compress_level(dialog.level());
  compress_document(
      output, dialog.level(),
      output_security_for(dialog, {onpdf::path_from_utf8(session_->path().toStdString()),
                                   session_->password().toStdString()}));
}

bool MainWindow::compress_document(const QString& output, engine::CompressLevel level,
                                   engine::OutputSecurity security) {
  if (!session_->has_document() || output.isEmpty() || structure_job_->active()) return false;
  const engine::StructureInput input{onpdf::path_from_utf8(session_->path().toUtf8().toStdString()),
                                     session_->password().toStdString()};
  const auto out = onpdf::path_from_utf8(output.toUtf8().toStdString());
  std::error_code ec;
  if (std::filesystem::exists(out, ec) && std::filesystem::equivalent(out, input.path, ec)) {
    show_transient(tr("The smaller copy must be a different file from the original"));
    return false;
  }
  if (security.kind == engine::OutputSecurity::Kind::kCopy) {  // 원본(디스크 파일)의 암호화
    security.copy_from = input.path;
    security.copy_password = input.password;
  }
  engine::CompressOptions options;
  options.level = level;
  // 사본의 쪽 수는 PDFium 이 센 값과 같아야 한다 — qpdf 가 손상 입력을 다르게 읽으면 거절
  if (const int pages = session_->handle().info().page_count; pages > 0)
    options.expected_pages = pages;
  if (compress_cancel_for_testing_) {
    options.should_cancel = compress_cancel_for_testing_;
  } else {
    // StructureJob 은 창이 소유하고 소멸자가 작업 스레드를 기다리므로 포인터가 살아 있다
    options.should_cancel = [job = structure_job_] { return job->cancelled(); };
  }
  structure_kind_ = StructureKind::kCompress;
  structure_outputs_ = {out};
  structure_folder_ = QFileInfo(output).absolutePath();
  pending_copy_security_ = security;
  pending_compress_level_ = level;
  auto box = std::make_shared<engine::CompressResult>();
  compress_result_ = box;
  show_structure_progress(tr("Reducing file size…"));
  const bool started = structure_job_->start(
      [input, out, options = std::move(options), security = std::move(security),
       box](const engine::ProgressFn& progress) -> StructureJob::Outcome {
        auto result = engine::compress_file_safely(input, out, options, security, progress);
        if (!result) return std::unexpected(result.error());
        *box = std::move(*result);
        if (!box->saved) return std::vector<engine::SaveResult>{};  // 줄지 않음: 쓰지 않았다
        return std::vector<engine::SaveResult>{*box->saved};
      });
  update_edit_actions();
  return started;
}

void MainWindow::open_structure_copy(const std::filesystem::path& copy,
                                     const engine::OutputSecurity& security) {
  open_file(QString::fromStdString(onpdf::path_to_utf8(copy)),
            QString::fromStdString(security.reopen_password()));
}

void MainWindow::show_compress_result(const std::shared_ptr<engine::CompressResult>& result,
                                      const std::vector<std::filesystem::path>& outputs) {
  // 그림 자리를 다 세지 못했으면 그림을 건드리지 않았다 — 왜 줄지 않았는지 알린다 (리뷰 W1)
  const QString budget_note =
      result && result->report.walk_over_budget
          ? tr("The pages are too complex to measure how large their images are drawn, so "
               "images were left unchanged.")
          : QString();
  if (!result || !result->saved || outputs.empty()) {
    QString text = tr("This document is already as small as this level can make it, so no file "
                      "was written.");
    if (!budget_note.isEmpty())
      text += QLatin1Char('\n') + budget_note;
    else if (pending_compress_level_ != engine::CompressLevel::kSmall)
      text += QLatin1Char('\n') + tr("A smaller level may still reduce it.");
    QMessageBox box(QMessageBox::Information, tr("Reduce File Size"), text, QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("compress_nothing"));
    box.exec();
    return;
  }
  const engine::CompressReport& r = result->report;
  const QLocale locale;
  const double percent = r.input_bytes > 0 ? 100.0 * static_cast<double>(r.output_bytes) /
                                                 static_cast<double>(r.input_bytes)
                                           : 0.0;
  QString text = tr("Saved a smaller copy: %1 → %2 (%3% of the original).")
                     .arg(locale.formattedDataSize(static_cast<qint64>(r.input_bytes)),
                          locale.formattedDataSize(static_cast<qint64>(r.output_bytes)),
                          locale.toString(percent, 'f', 0));
  text += QLatin1Char('\n');
  text += r.recompressed > 0
              ? tr("%n image(s) recompressed.", nullptr, r.recompressed)
              : tr("Images were not changed; the file structure was cleaned up.");
  if (!budget_note.isEmpty()) text += QLatin1Char('\n') + budget_note;
  text += QLatin1Char('\n') + tr("Open the smaller copy?");
  QMessageBox box(QMessageBox::Information, tr("Reduce File Size"), text, QMessageBox::NoButton,
                  this);
  box.setObjectName(QStringLiteral("compress_done"));
  QPushButton* open_copy = box.addButton(tr("Open Copy"), QMessageBox::AcceptRole);
  open_copy->setObjectName(QStringLiteral("compress_open"));
  box.addButton(tr("Keep Current Document"), QMessageBox::RejectRole);
  box.setDefaultButton(open_copy);
  box.exec();
  if (box.clickedButton() == open_copy)
    open_structure_copy(outputs.front(), pending_copy_security_);
}

void MainWindow::on_structure_finished(bool cancelled) {
  const StructureJob::Outcome& outcome = structure_job_->outcome();
  if (structure_progress_ != nullptr) {
    structure_progress_->hide();
    structure_progress_->deleteLater();
    structure_progress_ = nullptr;
  }
  const StructureKind kind = structure_kind_;
  const std::vector<std::filesystem::path> outputs = std::move(structure_outputs_);
  structure_kind_ = StructureKind::kNone;
  const std::shared_ptr<std::vector<std::string>> repair_warnings =
      std::move(repair_warnings_);  // (#281) finished 신호가 happens-before 를 보장
  const std::shared_ptr<engine::CompressResult> compress_result =
      std::move(compress_result_);  // (#473) 같은 보장
  update_edit_actions();
  if (cancelled) {
    merge_password_attempts_ = 0;
    merge_password_alternates_.clear();
    // qpdf 작업은 중단할 수 없어 끝까지 돈다. 결과 파일은 지우지 않는다 — 사용자가 덮어쓰기로 고른
    // 기존 파일이나 이전 분할 결과를 지워 버릴 수 있기 때문 (리뷰 C2). 성공했으면 알리기만,
    // 실패했으면 원래 아무것도 없다
    show_transient(
        outcome ? tr("The job finished before it could be cancelled, so the files were created")
                : tr("Cancelled"));
    return;
  }
  if (!outcome && kind == StructureKind::kMerge &&
      outcome.error().code == ErrorCode::kPasswordRequired && merge_password_attempts_ < 5) {
    // 어느 입력인지는 메시지 앞의 경로로 찾는다 ("<파일>: ..."). 묻고 같은 병합을 다시 시도한다
    // (리뷰 I4·W1)
    const std::string& message = outcome.error().message;
    for (auto& input : pending_merge_inputs_) {
      const std::string path = onpdf::path_to_utf8(input.path);
      if (message.rfind(path, 0) != 0) continue;
      if (auto alt = merge_password_alternates_.find(path);
          alt != merge_password_alternates_.end() && !alt->second.isEmpty()) {
        // 같은 입력의 다음 후보(원문)로 먼저 (#204)
        input.password = alt->second.takeFirst().toStdString();
        merge_files(pending_merge_inputs_, pending_merge_output_, pending_merge_security_);
        return;
      }
      QInputDialog dialog(this);
      dialog.setObjectName(QStringLiteral("merge_password"));
      dialog.setWindowTitle(tr("Password"));
      dialog.setLabelText(
          tr("%1 is password protected. Enter the password.").arg(q_filename(input.path)));
      dialog.setTextEchoMode(QLineEdit::Password);
      if (dialog.exec() != QDialog::Accepted || dialog.textValue().isEmpty()) {
        show_transient(tr("Merge cancelled"));
        return;
      }
      QStringList candidates = password_candidates(dialog.textValue());
      input.password = candidates.takeFirst().toStdString();
      merge_password_alternates_[path] = std::move(candidates);
      ++merge_password_attempts_;
      merge_files(pending_merge_inputs_, pending_merge_output_, pending_merge_security_);
      return;
    }
  }
  merge_password_attempts_ = 0;
  merge_password_alternates_.clear();
  if (!outcome) {
    const QString title = kind == StructureKind::kMerge      ? tr("Could not merge")
                          : kind == StructureKind::kRepair   ? tr("Could not repair")
                          : kind == StructureKind::kExtract  ? tr("Could not extract pages")
                          : kind == StructureKind::kCompress ? tr("Could not reduce the file size")
                                                             : tr("Could not split");
    // 복구(#281)·용량(#473)은 원본 불변을 함께 못박는다 — 복구로도 못 여는 입력(kInvalidFormat)이
    // 대표 사례
    const bool copy_job = kind == StructureKind::kRepair || kind == StructureKind::kCompress;
    QString reason = structure_error_text(outcome.error());
    if (kind == StructureKind::kCompress) reason = compress_error_text(outcome.error());
    const QString body =
        copy_job
            ? tr("%1\n\nThe original file was not changed and no copy was created.").arg(reason)
            : tr("%1\n\nNo files were created.").arg(reason);
    QMessageBox box(QMessageBox::Warning, title, body, QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("structure_failed"));
    box.exec();
    return;
  }
  if (kind == StructureKind::kMerge) {
    show_transient(tr("Merged"));
    // 보안을 걸었으면 그 암호로 바로 연다 — 방금 정한 암호를 다시 묻지 않는다 (#195)
    open_file(QString::fromStdString(onpdf::path_to_utf8(outputs.front())),
              QString::fromStdString(pending_merge_security_.reopen_password()));
    return;
  }
  if (kind == StructureKind::kExtract && !outputs.empty()) {  // (#313) 새 파일을 열지 묻는다
    const int pages =
        engine::QpdfTools::page_count(outputs.front(),
                                      structure_source_password_.toStdString())
            .value_or(0);
    QMessageBox box(
        QMessageBox::Information, tr("Extract Pages"),
        tr("Saved %n page(s) to %1.", nullptr, pages)
            .arg(QString::fromStdString(onpdf::path_to_utf8(outputs.front().filename()))),
        QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("extract_done"));
    QPushButton* open_new = box.addButton(tr("Open File"), QMessageBox::AcceptRole);
    box.addButton(tr("OK"), QMessageBox::RejectRole);
    box.setDefaultButton(open_new);
    box.exec();
    if (box.clickedButton() == open_new) {
      open_file(QString::fromStdString(onpdf::path_to_utf8(outputs.front())),
                structure_source_password_);
    }
    return;
  }
  if (kind == StructureKind::kRepair) {  // (#281) 사본을 열지 묻는다 — 보던 문서의 맥락 보존
    const int fixed = repair_warnings ? static_cast<int>(repair_warnings->size()) : 0;
    QMessageBox box(QMessageBox::Information, tr("Repaired"),
                    (fixed > 0 ? tr("Saved a clean copy. %n issue(s) in the original were "
                                    "repaired.",
                                    nullptr, fixed)
                               : tr("Saved a clean copy.")) +
                        QLatin1Char('\n') + tr("Open the repaired copy?"),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("repair_done"));
    QPushButton* open_copy = box.addButton(tr("Open Copy"), QMessageBox::AcceptRole);
    box.addButton(tr("Keep Current Document"), QMessageBox::RejectRole);
    box.setDefaultButton(open_copy);
    box.exec();
    if (box.clickedButton() == open_copy)
    open_structure_copy(outputs.front(), pending_copy_security_);
    return;
  }
  if (kind == StructureKind::kCompress) {
    show_compress_result(compress_result, outputs);
    return;
  }
  QMessageBox box(QMessageBox::Information, tr("Split"),
                  tr("Saved %n file(s).", nullptr, static_cast<int>(outcome->size())),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("split_done"));
  QPushButton* open_folder = box.addButton(tr("Open Folder"), QMessageBox::ActionRole);
  box.addButton(tr("OK"), QMessageBox::AcceptRole);
  box.exec();
  if (box.clickedButton() == open_folder)
    QDesktopServices::openUrl(QUrl::fromLocalFile(structure_folder_));
}

void MainWindow::populate_thumbnail_menu(QMenu* menu, const std::vector<int>& pages) {
  if (pages.empty()) return;
  const bool editable = delete_pages_action_->isEnabled();
  const auto insert_at = [this](int index) {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("PDF to Insert Pages From"),
        start_dir(DirKind::kInsert, QFileInfo(session_->path()).absolutePath()),
        tr("PDF documents (*.pdf)"));
    if (path.isEmpty()) return;
    remember_dir(DirKind::kInsert, path);
    insert_pages_from(path, index);
  };
  const auto make = [&](MenuItem item, QMenu* target) -> QAction* {
    QAction* a = nullptr;
    switch (item) {
      case MenuItem::kRotateRight:
        a = target->addAction(tr("Rotate Right"), this, [this, pages] { rotate_pages(pages, 1); });
        break;
      case MenuItem::kRotateLeft:
        a = target->addAction(tr("Rotate Left"), this, [this, pages] { rotate_pages(pages, 3); });
        break;
      case MenuItem::kDelete:
        a = target->addAction(design::glyph_icon(design::Glyph::kDelete), tr("Delete Pages"), this,
                              [this, pages] { delete_pages(pages); });
        break;
      case MenuItem::kInsertBefore:
        a = target->addAction(tr("Insert Pages from File (Before)..."), this,
                              [insert_at, index = pages.front()] { insert_at(index); });
        break;
      case MenuItem::kInsertAfter:
        a = target->addAction(tr("Insert Pages from File (After)..."), this,
                              [insert_at, index = pages.back() + 1] { insert_at(index); });
        break;
      case MenuItem::kDuplicate:  // (#336)
        a = target->addAction(tr("Duplicate Pages"), this,
                              [this, pages] { duplicate_pages(pages); });
        break;
      case MenuItem::kInsertBlank:
        a = target->addAction(tr("Insert Blank Page (After)"), this,
                              [this, at = pages.back() + 1] { insert_blank_page(at); });
        break;
      case MenuItem::kExtract:
        a = target->addAction(tr("Extract Pages..."), this,
                              [this, pages] { on_extract_pages_action(pages); });
        a->setEnabled(extract_pages_action_->isEnabled());
        return a;
      default:
        return nullptr;
    }
    a->setEnabled(editable);
    return a;
  };
  const MenuLayout layout = menu_layout(MenuTarget::kThumbnail);
  for (MenuItem item : layout.primary) {
    if (item == MenuItem::kSeparator) {
      menu->addSeparator();
    } else {
      make(item, menu);
    }
  }
  menu->addSeparator();
  QMenu* more = menu->addMenu(tr("More"));
  more->setObjectName(QStringLiteral("thumbnail_menu_more"));
  for (MenuItem item : layout.more) make(item, more);
}

void MainWindow::on_thumbnail_context_menu(const QPoint& global_pos,
                                           const std::vector<int>& pages) {
  if (pages.empty() || !view_->has_document()) return;
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("thumbnail_menu"));
  populate_thumbnail_menu(&menu, pages);
  menu.exec(global_pos);
}

void MainWindow::set_page_organizer(bool on) {
  // 쪽 정리 = 페이지 탭 (#323). 끄면 마지막 문서 탭으로
  on = on && session_->has_document();
  if (syncing_work_tab_) return;
  if (on != (work_tab_ == WorkTab::kPages)) {
    set_work_tab(on ? WorkTab::kPages : last_document_tab_);
  } else {
    const QScopedValueRollback<bool> guard(syncing_work_tab_, true);
    show_page_organizer(on);  // 문서가 닫힐 때 격자·동작 체크를 맞춘다
  }
}

void MainWindow::show_page_organizer(bool on) {
  on = on && session_->has_document();
  if (page_organizer_action_->isChecked() != on) {
    const QSignalBlocker blocker(page_organizer_action_);
    page_organizer_action_->setChecked(on);
  }
  if (page_organizer_->isVisible() == on) return;
  // 격자를 펴는 동안 문서 보기는 숨긴다. 현재 쪽을 격자에서 고른 상태로 연다
  document_stack_->setVisible(!on && session_->has_document());
  page_organizer_->setVisible(on);
  if (on) {
    page_grid_->set_current_page(std::max(0, view_->current_page()));
    page_grid_->list()->setFocus();
  } else {
    view_->setFocus();
  }
  update_selection_toolbar();
}

bool MainWindow::page_organizer_visible() const {
  return page_organizer_ != nullptr && !page_organizer_->isHidden();
}

std::optional<std::pair<int, onpdf::Point>> MainWindow::note_anchor(
    std::optional<std::pair<int, onpdf::Point>> clicked) const {
  if (!view_->has_selection()) return clicked;
  // 글자 선택: 선택이 끝나는 줄의 오른쪽 위 (글을 덜 가린다)
  const int page = view_->selection().end().page;
  const view::PageTextIndex* index = view_->text_index(page);
  if (index == nullptr) return clicked;
  const auto rects = index->selection_rects(view_->selection().range_on(page, index->char_count()));
  if (rects.empty()) return clicked;
  return std::make_pair(page, onpdf::Point{rects.back().right(), rects.back().y});
}

void MainWindow::populate_view_menu(QMenu* menu,
                                    std::optional<std::pair<int, onpdf::Point>> clicked) {
  // 자주 쓰는 것만 위에 (7개 이하), 나머지는 "더 보기" 아래로. 배치는 context_menus.h 의 표
  const auto object = view_->selected_object();
  const auto annotation = view_->selected_annotation();
  MenuTarget target = MenuTarget::kPage;
  if (view_->has_selection()) {
    target = MenuTarget::kTextSelection;
  } else if (annotation) {
    target = MenuTarget::kAnnotation;
  } else if (object && object->kind == engine::ObjectKind::kText) {
    target = MenuTarget::kTextBox;
  } else if (object) {
    target = view_->selected_object_locked()     ? MenuTarget::kLockedImage
             : view_->selected_object_original() ? MenuTarget::kOriginalImage
                                                 : MenuTarget::kImage;
  }
  const bool refused = clicked && view_->refused_pages().contains(clicked->first);  // (#121)

  // 항목 하나를 넣는다. 지금 뜻이 없는 항목(누른 자리에 글이 없는 "텍스트 편집" 등)은 넣지 않는다
  const auto add = [&](MenuItem item, QMenu* to) -> bool {
    QAction* shared = nullptr;
    switch (item) {
      case MenuItem::kSeparator:
        return false;
      case MenuItem::kCut:
        shared = cut_action_;
        break;
      case MenuItem::kCopy:
        shared = copy_action_;
        break;
      case MenuItem::kPaste: {
        if (!clicked) {
          shared = paste_action_;
          break;
        }
        // 누른 자리에 붙인다 (단축키는 쪽 가운데라 여기에 적지 않는다)
        QAction* a =
            to->addAction(tr("Paste"), this, [this, clicked] { paste_clipboard(clicked); });
        a->setObjectName(QStringLiteral("menu_paste"));
        a->setEnabled(paste_action_->isEnabled() && !refused);
        return true;
      }
      case MenuItem::kEditText: {
        QAction* a = nullptr;
        if (target == MenuTarget::kAnnotation) {  // 텍스트 상자 (#390)만
          if (!annotation || annotation->kind != engine::AnnotationKind::kFreeText ||
              !annotation->freetext)
            return false;
          const bool callout = annotation->freetext->has_callout;
          a = to->addAction(tr("Edit Text..."), this, [this] {
            if (const auto annot = view_->selected_annotation())
              on_annotation_edit_requested(view_->selected_annotation_page(), *annot);
          });
          a->setObjectName(QStringLiteral("menu_edit_text"));
          a->setEnabled(freetext_allowed_ && !refused && !callout);
          if (callout) a->setStatusTip(tr("Text boxes with a callout line cannot be edited here"));
          return true;
        }
        if (target == MenuTarget::kTextBox) {
          a = to->addAction(tr("Edit Text..."), this, [this] {
            if (work_tab_ != WorkTab::kEdit) set_work_tab(WorkTab::kEdit);  // (#342)
            if (const auto box = view_->selected_text_box())
              on_text_edit_requested(box->page, *box);
          });
        } else {
          if (!clicked || !view_->has_text_at(clicked->first, clicked->second)) return false;
          a = to->addAction(tr("Edit Text..."), this,
                            [this, clicked] { edit_text_at(clicked->first, clicked->second); });
        }
        a->setObjectName(QStringLiteral("menu_edit_text"));
        a->setEnabled(text_edits_allowed_ && !refused);
        return true;
      }
      case MenuItem::kAddNote: {
        const auto at = note_anchor(clicked);
        if (!at) return false;
        QAction* a = to->addAction(design::glyph_icon(design::Glyph::kNote), tr("Add Note..."),
                                   this, [this, at] { on_note_requested(at->first, at->second); });
        a->setObjectName(QStringLiteral("menu_add_note"));
        a->setEnabled(annotation_edits_allowed_ && !refused);
        return true;
      }
      case MenuItem::kLockedNotice: {
        QAction* a = to->addAction(tr("This image cannot be changed"));
        a->setObjectName(QStringLiteral("menu_locked_image"));
        a->setEnabled(false);
        return true;
      }
      case MenuItem::kDelete: {
        if (target == MenuTarget::kAnnotation) {
          shared = delete_annotation_action_;
          break;
        }
        QAction* a = to->addAction(design::glyph_icon(design::Glyph::kDelete), tr("Delete"), this,
                                   [this] { delete_selected_text_box(); });
        a->setObjectName(QStringLiteral("menu_delete"));
        a->setEnabled(content_edits_allowed_);
        return true;
      }
      case MenuItem::kEditNote:
        if (!annotation || annotation->kind != engine::AnnotationKind::kText) return false;
        shared = edit_note_action_;
        break;
      case MenuItem::kReply:  // (#389)
        if (!annotation || !annotation->editable) return false;
        shared = reply_annotation_action_;
        break;
      case MenuItem::kReviewState:
        if (!annotation || !annotation->editable) return false;
        sync_review_state_menu();
        shared = review_state_menu_->menuAction();
        break;
      case MenuItem::kLineEnding:  // (#391) 선에만
        if (!annotation || !annotation->line) return false;
        sync_line_menus();
        shared = line_ending_menu_->menuAction();
        break;
      case MenuItem::kDash:
        if (!annotation || !annotation->line) return false;
        sync_line_menus();
        shared = line_dash_menu_->menuAction();
        break;
      case MenuItem::kRotate:  // (#392) 우리 도장에만
        if (!annotation || !annotation->stamp || !stamp_change_block(*annotation).isEmpty())
          return false;
        shared = stamp_rotate_menu_->menuAction();
        break;
      case MenuItem::kHighlight:
        shared = markup_selection_actions_[0];
        break;
      case MenuItem::kUnderline:
        shared = markup_selection_actions_[1];
        break;
      case MenuItem::kStrikeOut:
        shared = markup_selection_actions_[2];
        break;
      case MenuItem::kColor:  // (#392) 도장은 우리 텍스트 도장만 — 선택 막대와 같은 규칙
        if (annotation && annotation->stamp &&
            !(stamp_change_block(*annotation).isEmpty() &&
              annotation->stamp->kind == engine::StampKind::kText))
          return false;
        selection_color_action_->setIcon(color_icon(annotation_color_));
        shared = selection_color_action_;
        break;
      case MenuItem::kOpacity:  // (#392) 도장은 우리 것만
        if (annotation && annotation->stamp && !stamp_change_block(*annotation).isEmpty())
          return false;
        shared = opacity_menu_->menuAction();
        break;
      case MenuItem::kWidth:
        shared = width_menu_->menuAction();
        break;
      case MenuItem::kCopyStyle:
        shared = copy_style_action_;
        break;
      case MenuItem::kPasteStyle:
        shared = paste_style_action_;
        break;
      case MenuItem::kReplaceImage:
        shared = replace_image_action_;
        break;
      case MenuItem::kRotateImage:
        shared = rotate_image_action_;
        break;
      case MenuItem::kExportImage:
        shared = export_image_action_;
        break;
      case MenuItem::kBringToFront:
        shared = image_front_action_;
        break;
      case MenuItem::kSendToBack:
        shared = image_back_action_;
        break;
      case MenuItem::kRotateRight:
        shared = rotate_cw_action_;
        break;
      case MenuItem::kRotateLeft:
        shared = rotate_ccw_action_;
        break;
      case MenuItem::kSelectAll:
        shared = select_all_action_;
        break;
      case MenuItem::kZoomIn:
        shared = zoom_in_action_;
        break;
      case MenuItem::kZoomOut:
        shared = zoom_out_action_;
        break;
      case MenuItem::kFitWidth:
        shared = fit_width_action_;
        break;
      case MenuItem::kFitPage:
        shared = fit_page_action_;
        break;
      case MenuItem::kSnapshot:  // (#395)
        shared = tool_action(AnnotationTool::kSnapshot);
        break;
      case MenuItem::kFullScreen:
        shared = full_screen_action_;
        break;
      case MenuItem::kPrint:
        shared = print_action_;
        break;
      case MenuItem::kExtract:
      case MenuItem::kInsertBefore:
      case MenuItem::kInsertAfter:
      case MenuItem::kDuplicate:
      case MenuItem::kInsertBlank:
        return false;  // 썸네일 전용
    }
    if (shared == nullptr) return false;
    to->addAction(shared);
    return true;
  };
  // 빠진 항목 때문에 구분선이 처음·끝이나 연달아 오지 않게 한다
  const auto fill = [&add](QMenu* to, const std::vector<MenuItem>& items) {
    bool pending = false;
    bool any = false;
    for (MenuItem item : items) {
      if (item == MenuItem::kSeparator) {
        pending = any;
        continue;
      }
      QAction* separator = pending ? to->addSeparator() : nullptr;
      if (add(item, to)) {
        any = true;
        pending = false;
      } else if (separator != nullptr) {
        to->removeAction(separator);
        separator->deleteLater();
      }
    }
  };
  const MenuLayout layout = menu_layout(target);
  fill(menu, layout.primary);
  if (!layout.more.empty()) {
    menu->addSeparator();
    QMenu* more = menu->addMenu(tr("More"));
    more->setObjectName(QStringLiteral("view_menu_more"));
    fill(more, layout.more);
  }
}

void MainWindow::on_view_context_menu(const QPoint& global_pos, int page, onpdf::Point pt) {
  if (!view_->has_document()) return;
  if (selection_toolbar_ != nullptr) selection_toolbar_->hide();  // 메뉴와 겹치지 않게
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("view_menu"));
  std::optional<std::pair<int, onpdf::Point>> clicked;
  if (page >= 0) clicked = std::make_pair(page, pt);
  populate_view_menu(&menu, clicked);
  {
    const QScopedValueRollback<bool> guard(context_menu_open_, true);
    menu.exec(global_pos);
  }
  schedule_selection_toolbar();
}

// 지금 탭의 뷰·패널을 맞춘다. 세대·복구·비교 창은 connect_tab 이 그 탭에 먼저 했다 (#483)
void MainWindow::on_document_changed(const onpdf::engine::ChangeSet& change) {
  tab_->pending_insert.reset();
  if (tab_->last_image_pages_command) {  // 이미지 쪽 삽입 결과 (#349)
    tab_->last_image_pages_command.reset();
    tab_->pending_image_pages.reset();
  }
  if (!change.outline_changed) tab_->decorations_absent_for.reset();  // (#264) 내용이 바뀌었다
  if (change.structural) warn_if_numbers_stale();
  if (tab_->last_decoration_command) {  // 쪽 꾸밈 적용 결과 (#260)
    const auto command = std::move(tab_->last_decoration_command);
    QString text =
        command->decorated_pages() > 0
            ? tr("Added page decorations to %n page(s)", nullptr, command->decorated_pages())
            : tr("Removed page decorations from %n page(s)", nullptr, command->removed_pages());
    if (command->skipped_pages() > 0)
      text += QLatin1String(". ") + tr("%n page(s) that cannot be displayed were skipped", nullptr,
                                       command->skipped_pages());
    statusBar()->showMessage(text, 6000);
  }
  if (change.outline_changed && !change.structural && change.pages.empty()) {
    // 목차만 바뀌었다 (#256): 쪽·검색은 그대로, 목차만 다시 읽는다 (펼침·선택 유지)
    if (tab_->last_bookmark_add && !tab_->last_bookmark_add->item_id().empty())
      outline_panel_->select_after_reload(
          QString::fromStdString(tab_->last_bookmark_add->item_id()), true);
    tab_->last_bookmark_add.reset();
    load_outline(false);
    return;
  }
  if (change.structural) {
    // 쪽 수·순서가 바뀌었다: 뷰·썸네일을 새 쪽 목록으로 다시 세우고(현재 쪽은 새 범위로 클램프), 쪽
    // 번호·목차를 갱신한다
    const int n = session_->handle().info().page_count;
    page_spin_->setRange(
        1, std::max(1, n));  // 뷰 재구성이 current_page_changed 로 값을 넣기 전에 범위를 넓힌다
    page_total_label_->setText(tr("/ %1").arg(n));
    const bool had_marks = !view_->redaction_marks().empty();  // rebuild_pages 가 비운다 (#207)
    view_->rebuild_pages(change.focus_page >= 0 ? change.focus_page
                                                : std::max(0, view_->current_page()));
    if (had_marks) show_transient(tr("Redaction marks were cleared because pages changed"));
    thumbnail_panel_->reset_pages(std::max(0, view_->current_page()));
    page_grid_->reset_pages(std::max(0, view_->current_page()));
    annotation_index_->reset_pages();
    page_grid_->select_pages(change.selected_pages);
    thumbnail_panel_->select_pages(
        change.selected_pages);    // 옮긴·넣은·되살린 쪽을 다시 선택해 연속 조작이 이어진다
    tab_->print_prefs_applied = false;  // 인쇄 기본값의 쪽 범위는 이전 쪽 수 기준이었다
    load_outline(false);           // 목차 항목의 쪽 번호가 밀렸다 (탭은 바꾸지 않는다)
  } else {
    view_->invalidate_pages(change.pages, !change.new_sizes.empty());
    thumbnail_panel_->invalidate_pages(change.pages, !change.new_sizes.empty());
    page_grid_->invalidate_pages(change.pages, !change.new_sizes.empty());
    annotation_index_->invalidate_pages(change.pages);
    // 쪽 회전: 표시의 쪽 포인트 좌표가 더는 맞지 않는다 (#207)
    if (!change.new_sizes.empty() && view_->remove_redaction_marks_on(change.pages))
      show_transient(tr("Redaction marks on the rotated pages were cleared"));
    // 이력 점프(#347)는 목차 편집과 내용 편집을 한 번에 되돌릴 수 있다
    if (change.outline_changed) load_outline(false);
  }
  // 검색 결과 사각형은 이전 모양 기준 → 같은 검색어로 다시 찾는다
  if (tab_->search && tab_->search->active() && !search_panel_->query().trimmed().isEmpty()) {
    reset_search();
    on_search_query(search_panel_->query(), search_panel_->options());
  }
  announce_object_edit();  // (#331)
  if (tab_->last_image_command && !tab_->last_image_command->object_id().empty() &&
      tab_->pending_image) {
    // 방금 넣은 이미지: 선택 도구로 돌아가 그 이미지를 고른다 (목록이 새로 오면)
    const int page = tab_->pending_image->page;
    const std::string id = tab_->last_image_command->object_id();
    tab_->pending_image.reset();
    tab_->last_image_command.reset();
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
    view_->select_after_refresh(page, id);
  }
  if (change.spacing_lost) {
    // 편집은 됐지만 PDFium 재생성으로 사라진 자간을 다시 넣지 못했다 (#87)
    statusBar()->showMessage(
        tr("Letter spacing could not be restored; the edited text uses default spacing"), 6000);
  }
  if (tab_->last_redaction_command) {  // 리댁션 적용 완료 (#207): 적용한 표시는 지우고 결과를 알린다
    const engine::RedactionResult& result = tab_->last_redaction_command->result();
    std::set<int> pages;
    int shared = 0;
    for (const auto& p : result.pages) {
      pages.insert(p.page);
      shared += p.shared_images;
    }
    QString text = tr("Redacted %n glyph(s)", nullptr, result.glyphs()) + QLatin1String(", ") +
                   tr("%n image(s)", nullptr, result.images()) + QLatin1Char(' ') +
                   tr("on %n page(s)", nullptr, static_cast<int>(pages.size()));
    if (shared > 0) {
      text += QLatin1String(". ") +
              tr("%n image(s) are also used elsewhere and stay in the file", nullptr, shared);
    }
    if (!tab_->redaction_remaining.empty()) {
      text += QLatin1String(". ") + tr("%n mark(s) could not be applied", nullptr,
                                       static_cast<int>(tab_->redaction_remaining.size()));
    }
    tab_->last_redaction_command.reset();
    view_->set_redaction_marks(std::move(tab_->redaction_remaining));
    tab_->redaction_remaining.clear();
    statusBar()->showMessage(text, 8000);
  }
  refresh_status();
}

void MainWindow::on_save() {
  if (!save_action_->isEnabled()) return;
  start_save(session_->path(), [] {});
}

void MainWindow::on_save_as() {
  if (!save_as_action_->isEnabled()) return;
  const QString path = QFileDialog::getSaveFileName(this, tr("Save As"), session_->path(),
                                                    tr("PDF documents (*.pdf)"));
  if (!path.isEmpty()) start_save(path, [] {});
}

bool MainWindow::save_to(const QString& path) {
  return start_save(path, [] {});
}

bool MainWindow::start_save(const QString& path, std::function<void()> then) {
  if (!session_->has_document() || path.isEmpty()) return false;
  set_action(QStringLiteral("save"));      // (#131)
  if (!settle_form_edits()) return false;  // 입력 중인 칸·글까지 저장한다 (#51·#342)
  if (tab_->saving || edit_->busy()) {          // 몇 ms 의 창이지만 조용히 멈추지 않는다 (리뷰 I1)
    show_transient(tr("Cannot save right now. Try again in a moment"));
    return false;
  }
  // 원본 백업 (#315): 이번에 연 파일에 처음 덮어쓸 때만. 다른 이름으로 저장은 원본을 건드리지
  // 않는다
  if (tab_->backed_up_path.isEmpty() && QFileInfo::exists(path) &&
      QFileInfo(path).canonicalFilePath() == QFileInfo(session_->path()).canonicalFilePath()) {
    tab_->backed_up_path = path;
    if (!backup::make(session_->path())) {
      tab_->backed_up_path.clear();  // 다음 저장에서 다시 시도한다. 저장 자체는 막지 않는다
    } else {
      tab_->backup_ids = tab_->disk_ids;  // 백업한 디스크 파일의 쪽 순서 (#344 — 없으면 연 순서)
    }
  }
  tab_->saving = true;
  top_bar_->set_save_busy(true);
  update_edit_actions();
  show_transient(tr("Saving…"));
  const QByteArray utf8 = path.toUtf8();
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  const std::uint64_t generation = tab_->document_generation;  // 문서를 열 때마다 증가
  const TabId id = tab_->id;  // 저장 중에 탭을 바꾸거나 닫을 수 있다 (#483)
  engine::SaveOptions options;
  options.form_appearances = form_appearance_builder_;  // 폼 한글 값 AP 임베딩 (#163)
  options.security = tab_->output_security;                  // 문서 보안 (#181)
  // 저장한 순간의 쪽 id (#344): 저장 중에는 편집이 막혀 있어 저장한 상태 그대로다. 저장 결과와
  // 어느 쪽이 먼저 오든 둘 다 오면 disk_ids_ 에
  struct SavedIds {
    std::optional<std::vector<std::uint64_t>> ids;
    bool saved = false;
  };
  auto saved_ids = std::make_shared<SavedIds>();
  session_->handle().save(
      onpdf::path_from_utf8(std::string(utf8.constData(), static_cast<std::size_t>(utf8.size()))),
      std::move(options),
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, path, generation, id, saved_ids,
       then = std::move(then)](onpdf::Result<engine::SaveResult> result) {
        auto shared = std::make_shared<onpdf::Result<engine::SaveResult>>(std::move(result));
        dispatcher->post_to(self, [path, generation, id, then, shared,
                                   saved_ids](MainWindow* window) {
          Tab* tab = window->find_tab(id);
          if (tab == nullptr) return;  // 닫은 탭 (닫기는 저장 중에 막히므로 창이 닫히는 중)
          tab->saving = false;
          const bool current = tab == window->tab_;
          if (current) window->top_bar_->set_save_busy(false);
          // 저장 중 쌓인 폼 입력 (#51) — 그 탭을 볼 때
          QTimer::singleShot(0, window, [window, id] {
            if (Tab* t = window->find_tab(id))
              window->run_for_tab(*t, [window] { window->flush_form_commands(); });
          });
          if (generation != tab->document_generation) return;  // 다른 문서로 바뀌었다
          if (!*shared) {
            QString reason = QString::fromStdString(shared->error().message);
            if (shared->error().code == ErrorCode::kNotWritable) {
              reason = MainWindow::tr(
                  "Cannot write the file. It is read-only or in use by another program.\nSave it "
                  "under another name.");
            } else if (shared->error().code == ErrorCode::kFolderNotWritable) {
              reason = MainWindow::tr(
                  "Cannot create a new file in this folder.\nSave it under another name in another "
                  "folder.");
            }
            // 실패는 그 탭을 볼 때 알린다
            window->run_for_tab(*tab, [window, reason] {
              window->update_edit_actions();
              QMessageBox box(
                  QMessageBox::Warning, MainWindow::tr("Could Not Save"),
                  MainWindow::tr("%1\n\nThe original file was not changed.").arg(reason),
                  QMessageBox::Ok, window);
              box.setObjectName(QStringLiteral("save_failed"));
              box.exec();
            });
            return;
          }
          tab->session.set_path(path);
          saved_ids->saved = true;
          // 아직 ids 가 없으면 빈 목록(대응 불가) — ids 가 오면 채운다
          tab->disk_ids = saved_ids->ids.value_or(std::vector<std::uint64_t>{});
          if (tab->output_security) {  // 디스크 파일의 암호가 바뀌었다 (#181) — 분할·다시 열기용
            tab->session.set_password(
                QString::fromStdString(tab->output_security->reopen_password()));
          }
          tab->security_pending = false;
          tab->edit->mark_saved();              // state_changed → 제목·동작 갱신
          window->settings_->add_recent(path);  // (#129)
          // 저장한 디스크 파일의 열기 암호 (#338): 이번 저장의 보안 설정, 없으면 연 때 그대로
          window->record_recent(
              *tab, path,
              tab->output_security
                  ? !tab->output_security->user_password.empty()
                  : tab->session.handle().info().security.requires_open_password);
          window->remember_dir(DirKind::kSave, path);
          window->update_title();  // 편집 없이 보안만 바꾼 저장 (#181)
          window->update_tab_bar();
          if (current) {
            const engine::SaveResult& saved = **shared;
            window->show_transient(
                saved.incremental ? MainWindow::tr("Saved (incrementally, to keep the signature)")
                : saved.security_changed ? MainWindow::tr("Saved with the new security settings")
                                         : MainWindow::tr("Saved"));
          }
          then();
        });
      });
  session_->handle().load_page_ids(
      engine::Priority::kHigh,
      [dispatcher, self, generation, id,
       saved_ids](onpdf::Result<std::vector<std::uint64_t>> ids) {
        auto shared = std::make_shared<onpdf::Result<std::vector<std::uint64_t>>>(std::move(ids));
        dispatcher->post_to(self, [generation, id, saved_ids, shared](MainWindow* window) {
          Tab* tab = window->find_tab(id);
          if (tab == nullptr || generation != tab->document_generation || !*shared) return;
          saved_ids->ids = std::move(**shared);
          if (saved_ids->saved) tab->disk_ids = saved_ids->ids;
        });
      });
  return true;
}

CompareDialog* MainWindow::compare_with_original() {
  if (!session_->has_document() || tab_->saving) return nullptr;
  if (!settle_form_edits()) return nullptr;  // 입력 중인 칸·글도 "지금 문서" 에 들어간다
  if (edit_->busy()) return nullptr;
  if (tab_->compare_dialog) tab_->compare_dialog->close();  // 새로 고침: 지금 상태로 다시 만든다
  auto* dialog = new CompareDialog(worker_, dispatcher_, this);
  tab_->compare_dialog = dialog;
  const TabId id = tab_->id;  // 비교 창은 연 탭의 것이다 (#483)
  connect(dialog, &CompareDialog::page_selected, this, [this, id](int page) {
    Tab* tab = find_tab(id);
    if (tab == nullptr) return;
    if (tab != tab_) activate_tab(*tab);
    if (tab != tab_) return;
    if (session_->has_document() && page >= 0 && page < view_->page_count())
      view_->go_to_page(page);
  });
  connect(dialog, &CompareDialog::refresh_requested, this, [this, id] {
    QTimer::singleShot(0, this, [this, id] {
      Tab* tab = find_tab(id);
      if (tab == nullptr) return;
      if (tab != tab_) activate_tab(*tab);
      if (tab == tab_) compare_with_original();
    });
  });

  const QString path = session_->path();
  const bool has_backup = backup::exists_for(path);
  auto info = std::make_shared<CompareDialog::StartInfo>();
  info->before_path = has_backup ? backup::path_for(path) : path;
  const QString name = QFileInfo(path).fileName();
  if (has_backup) {
    info->before_caption =
        tr("Original · %1 · backup from %2")
            .arg(name, QLocale().toString(backup::time_for(path), QLocale::ShortFormat));
  } else {
    info->before_caption =
        tr("Original · %1 · saved %2")
            .arg(name, QLocale().toString(QFileInfo(path).lastModified(), QLocale::ShortFormat));
  }
  info->after_caption = tr("Current · %1").arg(save_state_text());
  info->password = session_->password();
  info->show_revert_hint = has_backup;
  info->page = std::max(0, view_->current_page());
  for (const std::optional<FontNotice>* notice : {&tab_->font_notice, &tab_->pending_font_notice}) {
    if (!*notice || (*notice)->page < 0 || tab_->font_notice_ignored.contains((*notice)->box))
      continue;
    const FontNotice& n = **notice;
    info->font_notices.insert(n.page,
                              n.original_family.isEmpty()
                                  ? tr("A font was substituted on this page: %1").arg(n.used_family)
                                  : tr("A font was substituted on this page: %1 → %2")
                                        .arg(n.original_family, n.used_family));
  }

  // 임시 저장과 쪽 id 가 둘 다 오면 시작한다 (둘 다 메인 스레드에서 dialog 로)
  struct Pending {
    std::optional<std::vector<std::uint64_t>> ids;
    bool ids_done = false;
    bool saved = false;
    QString error;
  };
  auto pending = std::make_shared<Pending>();
  const bool before_is_backup = has_backup;
  QPointer<MainWindow> self(this);
  auto maybe_start = [self, id, pending, info, before_is_backup](CompareDialog* dialog) {
    if (!pending->saved || !pending->ids_done) return;
    if (!pending->error.isEmpty()) {
      dialog->fail(
          CompareDialog::tr("Could not prepare the current document: %1").arg(pending->error));
      return;
    }
    const Tab* tab = self ? self->find_tab(id) : nullptr;
    if (tab != nullptr && pending->ids)
      info->origin_of_after = self->compare_origin(*tab, *pending->ids, before_is_backup);
    dialog->start(*info);
  };
  const QByteArray utf8 = dialog->current_file_path().toUtf8();
  engine::SaveOptions options;
  options.form_appearances = form_appearance_builder_;  // 저장과 같은 모양으로 (#163)
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<CompareDialog> target(dialog);
  session_->handle().save(
      onpdf::path_from_utf8(std::string(utf8.constData(), static_cast<std::size_t>(utf8.size()))),
      std::move(options),
      [dispatcher, target, pending, maybe_start](onpdf::Result<engine::SaveResult> result) {
        // 워커 스레드: 메인으로 넘기기만
        const QString message = result ? QString() : QString::fromStdString(result.error().message);
        dispatcher->post_to(target, [pending, maybe_start, message](CompareDialog* dialog) {
          pending->saved = true;
          pending->error = message;
          maybe_start(dialog);
        });
      });
  session_->handle().load_page_ids(
      engine::Priority::kHigh,
      [dispatcher, target, pending, maybe_start](onpdf::Result<std::vector<std::uint64_t>> ids) {
        auto shared = std::make_shared<onpdf::Result<std::vector<std::uint64_t>>>(std::move(ids));
        dispatcher->post_to(target, [pending, maybe_start, shared](CompareDialog* dialog) {
          pending->ids_done = true;
          if (*shared) pending->ids = std::move(**shared);
          maybe_start(dialog);
        });
      });
  dialog->show();
  return dialog;
}

std::optional<std::vector<int>> MainWindow::compare_origin(
    const Tab& tab, const std::vector<std::uint64_t>& current_ids, bool before_is_backup) const {
  // 원본 쪽 번호 ← 쪽 id. 백업은 이번 세션에 만든 것만 — 그때의 디스크 순서(backup_ids_, 없으면
  // 연 순서). 디스크 파일은 이번 세션에 저장했으면 그때의 목록, 아니면 연 순서. 다른 세션 백업은
  // 알 수 없다
  const std::optional<std::vector<std::uint64_t>>* known = nullptr;  // nullptr = 알 수 없음
  bool opened_order = false;
  if (before_is_backup) {
    if (QFileInfo(tab.backed_up_path).canonicalFilePath() ==
        QFileInfo(tab.session.path()).canonicalFilePath()) {
      if (tab.backup_ids)
        known = &tab.backup_ids;
      else
        opened_order = true;
    }
  } else if (tab.disk_ids) {
    known = &tab.disk_ids;
  } else {
    opened_order = true;
  }
  std::map<std::uint64_t, int> index_of;
  if (opened_order) {
    for (int k = 1; k <= tab.opened_page_count; ++k)
      index_of[static_cast<std::uint64_t>(k)] = k - 1;
  } else if (known != nullptr) {
    for (std::size_t i = 0; i < (*known)->size(); ++i)
      index_of.emplace((**known)[i], static_cast<int>(i));
  }
  std::vector<int> origin;
  origin.reserve(current_ids.size());
  bool any = false;
  for (const std::uint64_t id : current_ids) {
    const auto it = index_of.find(id);
    origin.push_back(it == index_of.end() ? -1 : it->second);
    any = any || it != index_of.end();
  }
  if (!any && !current_ids.empty()) return std::nullopt;  // 하나도 맞지 않으면 번호 대응 + 안내
  return origin;
}

void MainWindow::on_revert_action() {
  if (!revert_action_->isEnabled()) return;
  const QString path = session_->path();
  const QDateTime when = backup::time_for(path);
  QMessageBox box(
      QMessageBox::Question, tr("Revert to Original"),
      tr("Replace %1 with the version from before you first saved over it (%2)?\n\nChanges saved "
         "since then and any unsaved changes will be lost.")
          .arg(QFileInfo(path).fileName(), QLocale().toString(when, QLocale::ShortFormat)),
      QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("revert_confirm"));
  QPushButton* revert = box.addButton(tr("Revert"), QMessageBox::DestructiveRole);
  box.addButton(QMessageBox::Cancel);
  box.setDefaultButton(QMessageBox::Cancel);
  box.exec();
  if (box.clickedButton() != revert) return;
  revert_to_original();
}

bool MainWindow::revert_to_original() {
  if (!session_->has_document() || tab_->saving || edit_->busy()) return false;
  const QString path = session_->path();
  if (!backup::exists_for(path)) return false;
  if (!backup::restore(path)) {
    QMessageBox box(QMessageBox::Warning, tr("Could Not Revert"),
                    tr("Cannot write the file. It is read-only or in use by another program.\n\n"
                       "The current file was not changed."),
                    QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("revert_failed"));
    box.exec();
    return false;
  }
  // 되돌린 파일을 다시 연다. 저장할지 묻지 않는다 — 버리기로 이미 확인했다
  view_->clear_redaction_marks();
  continue_open(*tab_, {path, session_->password(), nullptr, std::nullopt});
  show_transient(tr("Reverted to the original"));
  return true;
}

void MainWindow::maybe_save(std::function<void()> then) {
  // 입력 중인 칸·글도 "저장하지 않은 변경" 에 들어간다 (#51). 글꼴에 없는 글자로 막히면 멈춘다
  if (!settle_form_edits()) return;
  // 묻는 탭 (리뷰 C1): 대화상자가 떠 있는 동안 탭이 바뀌어도 답은 이 탭에. 닫혔으면 그만둔다
  const TabId asked = tab_->id;
  const auto back_to_asked = [this, asked] {
    Tab* tab = find_tab(asked);
    if (tab == nullptr) return false;
    if (tab != tab_) activate_tab(*tab, true);
    return tab == tab_;
  };
  if (session_->has_document() && !view_->redaction_marks().empty()) {  // (#207)
    if (!confirm_discard_redaction_marks() || !back_to_asked()) return;
    // 뒤의 저장 질문을 취소하면 표시도 남아야 한다 → 실제로 이어 갈 때 지운다 (저장이 끝난 뒤일
    // 수 있어 탭으로 찾는다)
    then = [this, asked, then = std::move(then)] {
      if (Tab* tab = find_tab(asked); tab != nullptr && tab->view != nullptr)
        tab->view->clear_redaction_marks();
      then();
    };
  }
  if (!session_->has_document() || !document_modified()) {
    then();
    return;
  }
  QMessageBox box(QMessageBox::Warning, tr("Unsaved Changes"),
                  tr("Save changes to %1?").arg(QFileInfo(session_->path()).fileName()),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("save_changes_question"));
  box.setInformativeText(tr("Your changes will be lost if you don't save them."));
  QPushButton* save = box.addButton(tr("Save"), QMessageBox::AcceptRole);
  box.addButton(tr("Don't Save"), QMessageBox::DestructiveRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(save);
  box.setEscapeButton(cancel);
  box.exec();
  if (box.clickedButton() == cancel || box.clickedButton() == nullptr) return;
  if (!back_to_asked()) return;
  if (box.clickedButton() == save) {
    start_save(session_->path(), std::move(then));
    return;
  }
  then();  // 저장 안 함
}

void MainWindow::closeEvent(QCloseEvent* event) {
  if (worker_stalled()) {  // 워커가 멈춰 있으면 저장 확인도 종료(join)도 불가 — 강제 종료만 (#121)
    show_stall_warning();
    event->ignore();
    return;
  }
  if (structure_job_ != nullptr &&
      structure_job_->active()) {  // 병합·분할이 끝나기 전에는 닫지 않는다 (임시 파일 정리를 위해)
    show_transient(tr("You can close after merging or splitting finishes"));
    event->ignore();
    return;
  }
  // 모든 탭을 본다 (#483): 내보내는 중·저장 중인 탭이 있으면 닫지 않고, 수정된 탭은 차례로 묻는다
  bool exporting = false;
  bool saving = false;
  std::vector<TabId> modified;
  for (const auto& tab : tabs_) {
    exporting = exporting || (tab->page_image_job && tab->page_image_job->active());
    saving = saving || tab->saving;
    if (tab->session.has_document() &&
        (tab_modified(*tab) || !tab->view->redaction_marks().empty()))
      modified.push_back(tab->id);
  }
  if (exporting) {  // 조용히 끊지 않는다: 진행 창의 [취소] 로 멈출 수 있다 (#385)
    show_transient(tr("You can close after the export finishes or is cancelled"));
    event->ignore();
    return;
  }
  if (allow_close_ || modified.empty()) {
    if (saving) {  // 저장이 끝날 때까지 닫지 않는다 (원본 교체 중)
      event->ignore();
      return;
    }
    save_window_state();                // 실제로 닫히는 유일한 경로 (#129)
    settings_->clear_session_marker();  // 정상 종료 (#131)
    for (const auto& tab : tabs_) discard_recovery(*tab);  // (#379)
    event->accept();
    return;
  }
  event->ignore();  // 묻고, 저장이 끝난 뒤 다시 닫는다
  if (saving) return;
  // 지금 탭을 먼저 묻는다
  std::stable_partition(modified.begin(), modified.end(),
                        [this](TabId id) { return id == tab_->id; });
  if (modified.size() > 1) {  // 여럿이면 먼저 한 번에 (#484)
    switch (ask_unsaved_documents(modified)) {
      case UnsavedChoice::kCancel:
        return;
      case UnsavedChoice::kDiscardAll:  // 리댁션 표시는 세션 상태라 그냥 닫는다
        allow_close_ = true;
        QTimer::singleShot(0, this, &QWidget::close);  // 수락 경로가 복구 파일을 지운다
        return;
      case UnsavedChoice::kReview:
        break;
    }
  }
  maybe_save_all(std::move(modified), [this] {
    allow_close_ = true;
    QTimer::singleShot(0, this, &QWidget::close);
  });
}

// ---------------------------------------------------------------- 인쇄

void MainWindow::update_print_action() {
  const bool has_pages = session_->has_document() && session_->handle().valid() &&
                         session_->handle().info().page_count > 0;
  const bool allowed = has_pages && session_->handle().info().print.allowed;
  const bool busy = tab_->print_job && tab_->print_job->active();
  // 금지 문서도 켜 둔다: Cmd+P 가 권한 암호 해제 안내로 이어진다 (#23)
  print_action_->setEnabled(has_pages && !busy);
  const QString tip = has_pages && !allowed ? tr("This document does not allow printing. You can "
                                                 "unlock it with its permissions password")
                                            : tr("Print the document");
  print_action_->setStatusTip(tip);
  print_action_->setToolTip(tip);
  update_edit_actions();  // 인쇄 중에는 편집을 막는다
}

void MainWindow::on_print() {
  if (!print_action_->isEnabled() || !session_->has_document()) return;
  if (!session_->handle().info().print.allowed) {  // 권한 암호로 해제할 수 있다 (#23)
    offer_print_unlock();
    return;
  }
  if (!printer_) printer_ = std::make_unique<QPrinter>(QPrinter::HighResolution);
  const auto& info = session_->handle().info();
  if (!tab_->print_prefs_applied) {
    apply_print_preferences(*printer_, info.print, info.page_count);
    tab_->print_prefs_applied = true;
  }
  const int current = std::max(0, view_->current_page());
  const auto run_dialog = [&](QWidget* parent) {
    QPrintDialog dialog(printer_.get(), parent);
    dialog.setWindowTitle(tr("Print"));
    dialog.setOptions(QAbstractPrintDialog::PrintPageRange |
                      QAbstractPrintDialog::PrintCurrentPage |
                      QAbstractPrintDialog::PrintCollateCopies | QAbstractPrintDialog::PrintToFile |
                      QAbstractPrintDialog::PrintShowPageSize);
    dialog.setMinMax(1, session_->handle().info().page_count);
    return dialog.exec() == QDialog::Accepted;
  };
  if (!run_dialog(this)) return;
  // 미리보기(#23): 용지 배치를 보고 배율·흑백을 고른다. 범위·용지를 바꾸려면 "설정…" 으로
  // 대화상자를 다시 연다 (선택한 배율·흑백은 유지)
  PrintPreviewDialog preview(session_->handle(), dispatcher_, *printer_,
                             make_print_request(*printer_, session_->handle().info(), current),
                             this);
  connect(&preview, &PrintPreviewDialog::settings_requested, &preview, [&] {
    if (!run_dialog(&preview)) return;
    PrintJob::Request again = make_print_request(*printer_, session_->handle().info(), current);
    again.scaling = preview.request().scaling;
    again.grayscale = preview.request().grayscale;
    preview.set_request(std::move(again));
  });
  if (preview.exec() != QDialog::Accepted) return;
  print_with(*printer_, preview.request());
}

void MainWindow::offer_print_unlock() {
  QMessageBox box(QMessageBox::Question, tr("Printing Not Allowed"),
                  tr("This document does not allow printing.\nIf you know its permissions (owner) "
                     "password, you can unlock printing."),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("print_unlock_question"));
  QPushButton* enter = box.addButton(tr("Enter Permissions Password…"), QMessageBox::AcceptRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(enter);
  box.setEscapeButton(cancel);
  box.exec();
  if (box.clickedButton() != enter) return;
  // 다시 열면 편집 기록이 사라진다 → 분할과 같은 규칙으로 먼저 저장 여부를 묻는다
  maybe_save([this] { prompt_print_unlock_password(QString()); });
}

void MainWindow::prompt_print_unlock_password(const QString& note, UnlockKind kind) {
  if (!session_->has_document()) return;
  QInputDialog dialog(this);
  dialog.setObjectName(QStringLiteral("print_unlock_password"));
  dialog.setWindowTitle(tr("Permissions Password"));
  dialog.setLabelText(
      (note.isEmpty() ? QString() : note + QLatin1Char('\n')) +
      tr("Permissions password for %1:").arg(QFileInfo(session_->path()).fileName()));
  dialog.setTextEchoMode(QLineEdit::Password);
  if (dialog.exec() != QDialog::Accepted) return;
  // 같은 파일을 그 암호로 다시 연다. 소유자 암호면 PDFium 이 권한 비트를 전부 켠다. 틀리면 세션이
  // 기존 문서를 유지한 채 password_required 를, 사용자 암호면 opened 를 보낸다
  tab_->print_unlock = PendingPrintUnlock{std::max(0, view_->current_page()), kind};
  session_->open(session_->path(), dialog.textValue());
}

// ---------------------------------------------------------------- 문서 보안 (#181)

void MainWindow::on_security_action() {
  if (!session_->has_document() || tab_->saving) return;
  if (!settle_form_edits() || edit_->busy()) return;
  const engine::DocumentInfo& info = session_->handle().info();
  if (info.signature_count > 0) {  // 보안을 바꾸면 서명이 깨진다 — 저장은 증분 저장뿐
    QMessageBox box(QMessageBox::Information, tr("Document Security"),
                    tr("This document is signed. Changing its passwords would invalidate the "
                       "signatures, so security cannot be changed."),
                    QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("security_signed"));
    box.exec();
    return;
  }
  if (!info.security.owner_access) {  // 사용자 암호로 연 제한 문서: 권한 암호로 다시 연다
    QMessageBox box(QMessageBox::Question, tr("Document Security"),
                    tr("Changing this document's security needs its permissions (owner) "
                       "password."),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("security_unlock_question"));
    QPushButton* enter = box.addButton(tr("Enter Permissions Password…"), QMessageBox::AcceptRole);
    QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(enter);
    box.setEscapeButton(cancel);
    box.exec();
    if (box.clickedButton() != enter) return;
    maybe_save([this] { prompt_print_unlock_password(QString(), UnlockKind::kSecurity); });
    return;
  }
  show_security_dialog();
}

void MainWindow::show_security_dialog() {
  if (!session_->has_document()) return;
  DocumentSecurityDialog::Initial initial;
  if (tab_->output_security) {  // 이미 정한 (저장 전후) 설정
    initial.open_required = !tab_->output_security->user_password.empty();
    initial.restricted = !tab_->output_security->owner_password.empty();
    initial.permissions = tab_->output_security->permissions;
  } else {
    const engine::SecurityInfo& current = session_->handle().info().security;
    initial.open_required = current.requires_open_password;
    initial.restricted = current.encrypted && !current.user_permissions.all();
    initial.permissions = current.user_permissions;
  }
  DocumentSecurityDialog dialog(initial, this);
  if (dialog.exec() != QDialog::Accepted) return;
  const engine::DocumentSecurity chosen = dialog.security();
  const bool was_plain = !session_->handle().info().security.encrypted;
  if (!tab_->output_security && was_plain && !chosen.encrypted()) return;  // 평문 그대로: 바꿀 것 없음
  tab_->output_security = chosen;
  tab_->security_pending = true;
  update_recovery(*tab_);  // 암호를 정했으면 평문 복구 파일을 남기지 않는다 (#379)
  update_title();
  update_edit_actions();
  show_transient(chosen.encrypted() ? tr("Security settings will be applied when you save")
                                    : tr("Passwords will be removed when you save"));
}

// ---------------------------------------------------------------- 리댁션 (#207)

void MainWindow::on_redact_tool_triggered() {
  if (!session_->has_document()) {
    tool_actions_[0]->setChecked(true);
    return;
  }
  const engine::DocumentInfo& info = session_->handle().info();
  if (info.security.encrypted && !info.security.owner_access) {
    // 사용자 암호로 연 제한 문서: 권한 암호로 다시 연다 (보안 변경과 같은 흐름, #185 규칙)
    tool_actions_[0]->setChecked(true);
    view_->set_tool(AnnotationTool::kSelect);
    QMessageBox box(QMessageBox::Question, tr("Redact"),
                    tr("Redacting this document needs its permissions (owner) password."),
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("redaction_unlock_question"));
    QPushButton* enter = box.addButton(tr("Enter Permissions Password…"), QMessageBox::AcceptRole);
    QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(enter);
    box.setEscapeButton(cancel);
    box.exec();
    if (box.clickedButton() != enter) return;
    maybe_save([this] { prompt_print_unlock_password(QString(), UnlockKind::kRedaction); });
    return;
  }
  view_->set_tool(AnnotationTool::kRedact);
}

void MainWindow::on_redaction_marks_changed(int count) {
  update_edit_actions();
  if (count > 0 && view_->tool() == AnnotationTool::kRedact) {
    show_transient(
        tr("%n redaction mark(s). Choose Annotate > Apply Redactions to remove the "
           "content",
           nullptr, count));
  }
}

void MainWindow::on_clear_redaction_marks() {
  if (view_->redaction_marks().empty()) return;
  view_->clear_redaction_marks();
  show_transient(tr("Redaction marks cleared"));
}

void MainWindow::on_apply_redactions() {
  if (apply_redactions_action_ == nullptr || !apply_redactions_action_->isEnabled()) return;
  if (!session_->has_document() || tab_->redaction_preview_pending ||
      tab_->last_redaction_command)
    return;
  if (!settle_form_edits()) return;
  std::vector<engine::RedactionMark> marks = view_->redaction_marks();
  if (marks.empty()) return;
  engine::RedactionOptions options;
  options.cover = settings_->redaction_color();
  options.remove_images = settings_->redaction_remove_images();
  tab_->redaction_preview_pending = true;
  tab_->redaction_preview_generation = view_->redaction_marks_generation();
  show_transient(tr("Checking redaction marks…"));
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  const std::uint64_t generation = tab_->document_generation;
  const TabId id = tab_->id;
  session_->handle().preview_redaction(
      marks, options, engine::Priority::kHigh,
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, generation, id, marks,
       options](Result<engine::RedactionPreview> preview) {
        auto shared = std::make_shared<Result<engine::RedactionPreview>>(std::move(preview));
        dispatcher->post_to(self, [generation, id, marks, options, shared](MainWindow* window) {
          Tab* tab = window->find_tab(id);
          if (tab == nullptr) return;  // 닫은 탭 (#483)
          // 그 탭을 볼 때 대화상자를 연다
          window->run_for_tab(*tab, [window, generation, marks, options, shared] {
            window->on_redaction_preview(generation, marks, options, std::move(*shared));
          });
        });
      });
}

void MainWindow::on_redaction_preview(std::uint64_t generation,
                                      std::vector<engine::RedactionMark> marks,
                                      engine::RedactionOptions options,
                                      Result<engine::RedactionPreview> preview) {
  tab_->redaction_preview_pending = false;
  if (generation != tab_->document_generation || !session_->has_document()) return;
  if (!preview) {
    show_transient(tr("Could not redact: %1").arg(QString::fromStdString(preview.error().message)));
    return;
  }
  // 그 사이(워커 왕복·모달 대화상자 동안) 표시가 바뀌었으면 — 지우기·추가·쪽 구조 편집·문서 교체 —
  // 옛 사각형을 적용하지 않고 다시 요청하게 한다
  const auto marks_unchanged = [this, generation] {
    return session_->has_document() && generation == tab_->document_generation &&
           view_->redaction_marks_generation() == tab_->redaction_preview_generation;
  };
  if (!marks_unchanged()) {
    show_transient(tr("Redaction marks changed. Choose Apply Redactions again"));
    return;
  }
  RedactionDialog dialog(*preview, marks, options, this);
  if (dialog.exec() != QDialog::Accepted) {
    show_transient(QString());
    return;
  }
  if (!marks_unchanged()) {
    show_transient(tr("Redaction marks changed. Choose Apply Redactions again"));
    return;
  }
  const engine::RedactionOptions chosen = dialog.options();
  settings_->set_redaction_color(chosen.cover);
  settings_->set_redaction_remove_images(chosen.remove_images);
  std::vector<engine::RedactionMark> apply;
  std::vector<bool> applied(marks.size(), false);
  for (int index : dialog.apply_indices()) {
    if (index < 0 || index >= static_cast<int>(marks.size())) continue;
    apply.push_back(marks[static_cast<std::size_t>(index)]);
    applied[static_cast<std::size_t>(index)] = true;
  }
  if (apply.empty()) return;
  if (!content_edits_allowed_ || edit_->busy() || tab_->saving) {
    show_transient(tr("Cannot redact right now. Try again in a moment"));
    return;
  }
  tab_->redaction_remaining.clear();
  for (std::size_t i = 0; i < marks.size(); ++i) {
    if (!applied[i]) tab_->redaction_remaining.push_back(marks[i]);
  }
  tab_->last_redaction_command =
      std::make_shared<edit::ApplyRedactionsCommand>(std::move(apply), chosen);
  show_transient(tr("Redacting…"));
  if (!edit_->run(tab_->last_redaction_command)) {
    tab_->last_redaction_command.reset();
    tab_->redaction_remaining.clear();
    show_transient(tr("Cannot redact right now. Try again in a moment"));
  }
}

bool MainWindow::confirm_discard_redaction_marks() {
  const int count = static_cast<int>(view_->redaction_marks().size());
  if (count == 0) return true;
  QMessageBox box(QMessageBox::Warning, tr("Redaction Marks"),
                  tr("%n redaction mark(s) have not been applied. Choose Annotate > Apply "
                     "Redactions first to remove the content.",
                     nullptr, count),
                  QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("redaction_pending"));
  QPushButton* discard = box.addButton(tr("Discard Marks"), QMessageBox::DestructiveRole);
  QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
  box.setDefaultButton(cancel);
  box.setEscapeButton(cancel);
  box.exec();
  return box.clickedButton() == discard;
}

bool MainWindow::print_with(QPrinter& printer) {
  if (!session_->has_document() || !session_->handle().valid()) return false;
  return print_with(printer, make_print_request(printer, session_->handle().info(),
                                                std::max(0, view_->current_page())));
}

bool MainWindow::print_with(QPrinter& printer, PrintJob::Request request) {
  if (!session_->has_document() || !session_->handle().valid()) return false;
  if (tab_->print_job && tab_->print_job->active()) return false;
  if (!settle_form_edits()) return false;  // 입력 중인 칸 값으로 인쇄한다 (#51)
  if (edit_->busy()) {  // 편집 결과(쪽 크기)가 반영되기 전의 배치로 인쇄하지 않는다 (리뷰 I6)
    show_transient(tr("Applying edits. Try printing again in a moment"));
    return false;
  }
  const engine::DocumentHandle handle = session_->handle();
  if (!handle.info().print.allowed) {
    show_transient(tr("This document does not allow printing"));
    return false;
  }
  if (request.steps.empty()) {
    show_transient(tr("There are no pages to print"));
    return false;
  }
  tab_->print_job = std::make_unique<PrintJob>(handle, dispatcher_, printer, std::move(request));
  PrintJob* job = tab_->print_job.get();

  delete tab_->print_progress;
  tab_->print_progress =
      new QProgressDialog(tr("Printing…"), tr("Cancel"), 0, job->total_sheets(), this);
  tab_->print_progress->setWindowTitle(tr("Print"));
  // 비모달: 모달 진행 대화상자는 setValue 마다 이벤트를 안에서 처리해 인쇄 처리에 재진입을
  // 일으키고, macOS 에서는 시트 애니메이션이 메인 스레드를 수백 ms 붙잡는다. 문서 교체·창 닫기는
  // 인쇄를 취소한다
  tab_->print_progress->setWindowModality(Qt::NonModal);
  tab_->print_progress->setMinimumDuration(300);
  tab_->print_progress->setAutoClose(false);
  tab_->print_progress->setAutoReset(false);
  auto* bar = new QProgressBar(tab_->print_progress);
  bar->setFormat(tr("%v / %m sheets"));  // 레이블을 매 장 바꾸면 대화상자 크기를 다시 계산한다
  bar->setTextVisible(true);
  tab_->print_progress->setBar(bar);
  QProgressDialog* progress = tab_->print_progress;
  // 다음 이벤트 턴에 갱신: 그리기 처리 시간에 UI 갱신이 섞이지 않게
  connect(
      job, &PrintJob::progress, progress, [progress](int done, int) { progress->setValue(done); },
      Qt::QueuedConnection);
  // 진행 창은 비모달이라 다른 탭을 보는 동안에도 남는다 — 인쇄한 탭으로 찾는다 (#483)
  const TabId id = tab_->id;
  connect(progress, &QProgressDialog::canceled, this, [this, id] {
    Tab* tab = find_tab(id);
    if (tab != nullptr && tab->print_job && tab->print_job->active()) tab->print_job->cancel();
  });
  connect(job, &PrintJob::finished, this, [this, id](PrintJob::Outcome outcome) {
    if (Tab* tab = find_tab(id)) on_print_finished(*tab, outcome);
  });
  const bool started = job->start();
  update_print_action();  // 시작한 뒤에야 active 라 인쇄 중 비활성이 반영된다
  return started;
}

bool MainWindow::confirm_cancel_print_for(const QString& path, bool closing) {
  const QString name = QFileInfo(path).fileName();
  const QString text =
      closing ? tr("%1 is being printed. Cancel printing and close it?").arg(name)
              : tr("A document is being printed. Cancel printing and open %1?").arg(name);
  QMessageBox box(QMessageBox::Question, tr("Printing"), text, QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("print_busy_question"));
  QPushButton* cancel_and_open = box.addButton(
      closing ? tr("Cancel Printing and Close") : tr("Cancel Printing and Open"),
      QMessageBox::AcceptRole);
  QPushButton* keep = box.addButton(tr("Keep Printing"), QMessageBox::RejectRole);
  box.setDefaultButton(keep);  // 실수로 Enter 를 눌러도 인쇄가 끊기지 않게
  box.exec();
  if (box.clickedButton() != cancel_and_open) return false;
  cancel_print();  // finished(kCancelled) → "인쇄를 취소했습니다"
  return true;
}

void MainWindow::discard_print_job() {
  if (!tab_->print_job) return;
  const bool was_active = tab_->print_job->active();
  tab_->print_job.reset();  // 소멸자가 신호 없이 취소 → on_print_finished 가 오지 않으므로 진행 창은
                       // 여기서 닫는다
  if (tab_->print_progress != nullptr) {
    tab_->print_progress->hide();
    tab_->print_progress->deleteLater();
    tab_->print_progress = nullptr;
  }
  if (was_active) show_transient(tr("Printing was cancelled to open a new document"));
}

bool MainWindow::document_in_use() const noexcept {
  return (tab_->print_job && tab_->print_job->active()) || exporting_page_images();
}

void MainWindow::cancel_print() {
  if (tab_->print_job && tab_->print_job->active()) tab_->print_job->cancel();
}

void MainWindow::on_print_finished(Tab& tab, PrintJob::Outcome outcome) {
  if (tab.print_progress != nullptr) {
    tab.print_progress->hide();
    tab.print_progress->deleteLater();
    tab.print_progress = nullptr;
  }
  if (&tab == tab_) update_print_action();  // 다른 탭이면 볼 때 activate_tab 이 고친다
  const PrintJob* job = tab.print_job.get();
  switch (outcome) {
    case PrintJob::Outcome::kCompleted: {
      show_transient(tr("Printed %n sheet(s)", nullptr,
                        static_cast<int>(job != nullptr ? job->printed_sheets() : 0)));
      if (job != nullptr && !job->failed_pages().empty()) {
        QStringList pages;
        for (int page : job->failed_pages()) pages << QString::number(page + 1);
        // 경고는 그 탭을 볼 때 (어느 문서의 쪽인지 보이게)
        run_for_tab(tab, [this, list = pages.join(QStringLiteral(", "))] {
          QMessageBox::warning(this, tr("Some pages could not be printed"),
                               tr("These pages were printed blank: %1").arg(list));
        });
      }
      break;
    }
    case PrintJob::Outcome::kCancelled:
      show_transient(tr("Printing cancelled"));
      break;
    case PrintJob::Outcome::kFailed:
      run_for_tab(tab, [this] {
        QMessageBox::warning(
            this, tr("Could not print"),
            tr("The printer cannot be opened or the document can no longer be read."));
      });
      break;
  }
}

// ---------------------------------------------------------------- 사이드바

void MainWindow::load_outline(bool switch_tab) {
  tab_->outline_task.cancel();  // 이전 문서의 목차 순회가 아직 대기 중이면 워커를 점유하지 않게
  const std::uint64_t generation = tab_->outline_generation = ++generation_counter_;
  const TabId id = tab_->id;
  // 편집 뒤 재로드(#256)는 옛 트리를 둔 채 바꿔 끼운다 — 펼침·선택·스크롤을 이어 받는다
  if (switch_tab) {
    tab_->outline.reset();
    outline_panel_->set_outline(nullptr);
  }
  // 주석 탭은 사용자가 고른 탭이라 문서를 바꿔도 그대로 둔다 (UX 3단계)
  // 주석 목록·검색 탭을 보고 있었으면 그대로 둔다
  const bool keep_annotations =
      sidebar_->currentWidget() == annotation_panel_ || sidebar_->currentWidget() == search_panel_;
  if (switch_tab && !keep_annotations) sidebar_->setCurrentWidget(thumbnail_panel_);
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  tab_->outline_task = session_->handle().load_outline(
      engine::Priority::kNormal,
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, id, generation, switch_tab](onpdf::Result<view::Outline> result) {
        auto shared = std::make_shared<onpdf::Result<view::Outline>>(std::move(result));
        dispatcher->post_to(self, [id, generation, shared, switch_tab](MainWindow* window) {
          Tab* tab = window->find_tab(id);
          // 그 사이 탭을 닫았거나 다른 문서를 열었다
          if (tab == nullptr || generation != tab->outline_generation) return;
          std::shared_ptr<const view::Outline> outline;
          if (*shared) {
            outline = std::make_shared<const view::Outline>(std::move(**shared));
          } else if (shared->error().code != ErrorCode::kCancelled) {
            if (tab == window->tab_)
              window->show_transient(MainWindow::tr("Could not read the outline"));
          }
          tab->outline = outline;
          if (tab != window->tab_) {  // 안 보는 탭 (#483): 볼 때 패널에. 트리 상태는 그때 것
            if (switch_tab) tab->outline_view = {};
            return;
          }
          window->outline_panel_->set_outline(outline, !switch_tab);
          window->update_outline_editing();
          // 문서를 열 때: 목차가 있으면 목차 탭, 없으면 썸네일 탭. 편집 뒤 재로드는 탭을 그대로
          // 둔다
          // 목차를 읽는 사이 사용자가 주석 탭을 골랐으면 그대로 둔다
          if (switch_tab && window->sidebar_->currentWidget() != window->annotation_panel_ &&
              window->sidebar_->currentWidget() != window->search_panel_) {
            window->sidebar_->setCurrentWidget(
                outline && !outline->empty() ? static_cast<QWidget*>(window->outline_panel_)
                                             : static_cast<QWidget*>(window->thumbnail_panel_));
          }
          window->update_outline_highlight();
        });
      });
}

// ---------------------------------------------------------------- 쪽 꾸밈 (#260)

// 쪽 구조 편집 뒤 (#264): 쪽 번호가 든 꾸밈이 있으면 번호가 어긋났을 수 있다고 알린다 (고정 글)
void MainWindow::warn_if_numbers_stale() {
  const std::uint64_t generation = tab_->document_generation;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  (void)session_->handle().load_page_decorations(
      engine::Priority::kLow,
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, generation](onpdf::Result<engine::PageDecorationsInfo> result) {
        if (!result || result->config.empty()) return;
        auto spec = edit::parse_decorations(result->config);
        if (!spec) return;
        bool numbered = spec->number;
        for (const auto& text : spec->texts)
          numbered = numbered || text.find("{page") != std::string::npos;
        if (!numbered) return;
        dispatcher->post_to(self, [generation](MainWindow* window) {
          if (generation != window->tab_->document_generation) return;
          window->statusBar()->showMessage(
              MainWindow::tr("Page numbers may no longer match the page order — apply page "
                             "decorations again to renumber"),
              8000);
        });
      });
}

QString MainWindow::decoration_font_family() {
  if (decoration_font_family_.isEmpty() && !text_font_path_.isEmpty()) {
    const int id = QFontDatabase::addApplicationFont(text_font_path_);
    const QStringList families =
        id >= 0 ? QFontDatabase::applicationFontFamilies(id) : QStringList();
    if (!families.isEmpty()) decoration_font_family_ = families.front();
  }
  return decoration_font_family_;
}

void MainWindow::open_page_decorations() {
  if (!page_decorations_action_->isEnabled()) return;
  if (tab_->decoration_images_generation !=
      tab_->document_generation) {  // (#268) 다른 문서의 이미지는 버린다
    tab_->decoration_images.clear();
    tab_->decoration_images_generation = tab_->document_generation;
  }
  if (tab_->decorations_absent_for == tab_->document_generation) {  // (#264) 꾸밈이 없다고 이미 확인했다
    show_page_decorations_dialog(engine::PageDecorationsInfo{});
    return;
  }
  statusBar()->showMessage(tr("Reading page decorations..."));
  const std::uint64_t generation = tab_->document_generation;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  (void)session_->handle().load_page_decorations(
      engine::Priority::kHigh,
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, generation](onpdf::Result<engine::PageDecorationsInfo> result) {
        auto shared =
            std::make_shared<onpdf::Result<engine::PageDecorationsInfo>>(std::move(result));
        dispatcher->post_to(self, [generation, shared](MainWindow* window) {
          if (generation != window->tab_->document_generation) return;  // 그 사이 다른 문서를 열었다
          window->show_page_decorations_dialog(*shared);
        });
      },
      std::max(0, view_->current_page()));  // 지금 쪽 묶음의 설정을 먼저 (#268)
}

void MainWindow::show_page_decorations_dialog(
    const onpdf::Result<engine::PageDecorationsInfo>& info) {
  statusBar()->clearMessage();
  if (!page_decorations_action_->isEnabled() || text_font_ == nullptr) return;
  edit::PageDecorationSpec initial;
  int decorated = 0;
  if (info) {
    decorated = info->pages;
    if (decorated == 0) tab_->decorations_absent_for = tab_->document_generation;
    if (!info->config.empty()) {
      if (auto parsed = edit::parse_decorations(info->config)) initial = *parsed;
    }
  }
  const auto& doc_info = session_->handle().info();
  const int page = std::clamp(view_->current_page(), 0, std::max(0, doc_info.page_count - 1));
  const engine::PageSize size = doc_info.page_sizes.at(static_cast<std::size_t>(page));
  edit::DecorationContext context;
  context.date = QLocale().toString(QDate::currentDate(), QLocale::ShortFormat).toStdString();
  context.file = QFileInfo(session_->path()).fileName().toStdString();
  std::shared_ptr<const edit::DecorationImageSource> cached;
  if (initial.image) {
    if (auto it = tab_->decoration_images.find(initial.image->fingerprint);
        it != tab_->decoration_images.end())
      cached = it->second;
  }
  PageDecorationsDialog dialog(initial, decorated, doc_info.page_count, page, size, text_font_,
                               decoration_font_family(), context, cached, this);
  // 미리보기용 현재 쪽 그림 (늦게 오면 그때 넣는다)
  QPointer<PageDecorationsDialog> target(&dialog);
  UiDispatcher* dispatcher = &dispatcher_;
  engine::RenderOptions options;
  options.scale =
      static_cast<float>(280.0 / std::max(size.width, size.height) * devicePixelRatioF());
  const qreal dpr = devicePixelRatioF();
  (void)session_->handle().render_page(page, options, engine::Priority::kHigh,
                                      [dispatcher, target, dpr](onpdf::Result<Bitmap> bitmap) {
                                        if (!bitmap) return;
                                        auto shared = std::make_shared<Bitmap>(std::move(*bitmap));
                                        dispatcher->post_to(
                                            target, [shared, dpr](PageDecorationsDialog* d) {
                                              d->set_page_image(to_qimage(std::move(*shared), dpr));
                                            });
                                      });
  if (dialog.exec() != QDialog::Accepted) return;
  std::optional<edit::PageDecorationSpec> spec;
  edit::DecorationApplyOptions apply_options;
  if (dialog.outcome() == PageDecorationsDialog::Outcome::kApply) {
    spec = dialog.spec();
    apply_options.replace_only_targets = dialog.only_targets();  // (#268)
    // 이미지 원본: 바뀐 이미지면 넘기고 이 세션에 기억한다. 문서에 있던 그대로면 넘기지 않아 문서
    // 안 이미지를 둔다 (다시 만들지 않는다)
    if (spec->image && dialog.image_source() && spec->image != initial.image) {
      apply_options.image_source = dialog.image_source();
      tab_->decoration_images[spec->image->fingerprint] = dialog.image_source();
    }
  }
  auto command =
      std::make_shared<edit::ApplyPageDecorationsCommand>(spec, text_font_, context, apply_options);
  tab_->last_decoration_command = command;
  statusBar()->showMessage(tr("Applying page decorations..."));
  if (!edit_->run(command)) tab_->last_decoration_command.reset();
}

// ---------------------------------------------------------------- 목차 편집 (#256)

QString MainWindow::outline_block_text(const std::string& block) const {
  if (block == "signed") return tr("Bookmarks cannot be edited in a signed document");
  if (block == "damaged") return tr("The outline is damaged, so bookmarks cannot be edited");
  if (block == "unwritable")
    return tr("This file's structure cannot be rewritten, so bookmarks cannot be edited");
  if (block == "permission") return tr("This document does not allow editing bookmarks");
  return {};
}

void MainWindow::update_outline_editing() {
  const bool has_pages = session_->has_document() && session_->handle().valid() &&
                         session_->handle().info().page_count > 0;
  const bool printing = document_in_use();
  const bool idle = has_pages && !edit_->busy() && !tab_->saving && !printing;
  const view::Outline* outline = outline_panel_->outline();
  const bool editable = idle && outline != nullptr && outline->editable;
  const QString reason = outline != nullptr ? outline_block_text(outline->edit_block) : QString();
  outline_panel_->set_editable(editable, reason);
  add_bookmark_action_->setEnabled(editable);
  add_bookmark_action_->setStatusTip(reason);
}

std::optional<engine::OutlineTarget> MainWindow::bookmark_target() const {
  const auto position = view_->reading_position();
  if (!position) return std::nullopt;
  // 화면 맨 위가 앞 쪽이어도(문서 끝·짧은 쪽에서 쪽으로 이동하면 스크롤할 수 없다) 현재 쪽 표시가
  // 다른 쪽이면 그 쪽 맨 위로 — 사용자는 쪽 번호 칸의 쪽을 보고 있다고 여긴다
  if (const int current = view_->current_page(); current >= 0 && current != position->first)
    return engine::OutlineTarget{current, {0.0, 0.0}};
  return engine::OutlineTarget{position->first, position->second};
}

void MainWindow::add_bookmark(const QString& parent_id, int index) {
  if (!add_bookmark_action_->isEnabled()) return;
  const auto target = bookmark_target();
  if (!target) return;
  engine::OutlineInsert spec;
  spec.parent_id = parent_id.toStdString();
  spec.index = index;
  spec.title = tr("Untitled").toStdString();
  spec.target = *target;
  auto command = std::make_shared<edit::AddOutlineItemCommand>(std::move(spec));
  tab_->last_bookmark_add = command;
  // 사이드바가 닫혀 있거나 다른 탭이면 목차를 보여 준다 (바로 이름을 입력하게)
  if (!sidebar_->isVisible()) sidebar_action_->trigger();
  sidebar_->setCurrentWidget(outline_panel_);
  if (!edit_->run(command)) tab_->last_bookmark_add.reset();
}

void MainWindow::remove_bookmarks(const QStringList& ids) {
  if (ids.isEmpty() || !add_bookmark_action_->isEnabled()) return;
  std::vector<std::string> list;
  for (const QString& id : ids) list.push_back(id.toStdString());
  edit_->run(std::make_shared<edit::RemoveOutlineItemsCommand>(std::move(list)));
}

void MainWindow::rename_bookmark(const QString& id, const QString& title) {
  // 이름 편집기는 다른 편집이 도는 동안에도 확정될 수 있다 (#264): 문서가 목차 편집을 허용하면
  // 바쁜 동안은 모아 두었다가 편집이 끝나면 실행한다 (예전에는 조용히 버렸다)
  const view::Outline* outline = outline_panel_->outline();
  if (outline == nullptr || !outline->editable) return;
  const bool printing = document_in_use();
  if (edit_->busy() || tab_->saving || printing) {
    tab_->pending_bookmark_renames.emplace_back(id, title);
    return;
  }
  edit_->run(std::make_shared<edit::RenameOutlineItemCommand>(
      id.toStdString(), title.normalized(QString::NormalizationForm_C).toStdString()));
}

void MainWindow::flush_bookmark_renames() {
  const bool printing = document_in_use();
  if (tab_->pending_bookmark_renames.empty() || edit_->busy() || tab_->saving || printing) return;
  auto [id, title] = std::move(tab_->pending_bookmark_renames.front());
  tab_->pending_bookmark_renames.pop_front();
  rename_bookmark(id, title);
}

void MainWindow::move_bookmarks(const QStringList& ids, const QString& parent_id, int index) {
  if (ids.isEmpty() || !add_bookmark_action_->isEnabled()) return;
  std::vector<std::string> list;
  for (const QString& id : ids) list.push_back(id.toStdString());
  edit_->run(std::make_shared<edit::MoveOutlineItemsCommand>(std::move(list),
                                                             parent_id.toStdString(), index));
}

void MainWindow::retarget_bookmark(const QString& id) {
  if (!add_bookmark_action_->isEnabled()) return;
  const auto target = bookmark_target();
  if (!target) return;
  edit_->run(std::make_shared<edit::SetOutlineTargetCommand>(id.toStdString(), *target));
}

void MainWindow::on_outline_item(const onpdf::view::Link& target) {
  if (!view_->has_document()) return;
  if (target.kind == view::LinkKind::kUri) {
    on_link_activated(target);  // is_safe_uri + 사용자 확인
    return;
  }
  navigate_to(target);
}

void MainWindow::navigate_to(const onpdf::view::Link& target) {
  if (!view_->has_document() || target.kind != view::LinkKind::kPage) return;
  if (target.page < 0 || target.page >= view_->page_count()) return;
  if (target.location) {  // 링크: 추출 때 변환된 쪽 포인트 → 바로 이동
    view_->scroll_to_page_point(target.page, *target.location);
    return;
  }
  if (!target.user_location) {
    view_->go_to_page(target.page);
    return;
  }
  // 목차: /XYZ 위치는 쪽을 열어야 쪽 포인트로 바꿀 수 있다 → 워커에서 변환 후 이동
  const std::uint64_t generation = tab_->document_generation;
  const int page = target.page;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  session_->handle().resolve_location(
      page, *target.user_location, engine::Priority::kHigh,
      [dispatcher, self, generation, page](onpdf::Result<onpdf::Point> result) {
        auto shared = std::make_shared<onpdf::Result<onpdf::Point>>(std::move(result));
        dispatcher->post_to(self, [generation, page, shared](MainWindow* window) {
          // 그 사이 다른 문서를 열었으면 버린다 (document_generation_ 은 문서를 열 때마다 증가)
          if (generation != window->tab_->document_generation || !window->view_->has_document())
            return;
          if (*shared) {
            window->view_->scroll_to_page_point(page, **shared);
          } else {
            window->view_->go_to_page(page);
          }
        });
      });
}

void MainWindow::update_outline_highlight() {
  if (!view_->has_document() || !sidebar_->isVisible() ||
      sidebar_->currentWidget() != outline_panel_)
    return;
  if (auto pos = view_->reading_position())
    outline_panel_->highlight_for(pos->first, pos->second.y);
}

// ---------------------------------------------------------------- 검색

void MainWindow::reset_search() {
  view_->set_search(nullptr);
  // 결과 목록은 세션을 비소유로 본다 — 세션을 없애기 전에 먼저 비운다 (#326)
  search_results_timer_->stop();
  search_panel_->set_results(nullptr);
  tab_->search.reset();  // 진행 중 작업 취소, 늦은 콜백은 세션 수명 확인으로 무시
  if (!session_->has_document()) {
    update_search_status();
    return;
  }
  engine::DocumentHandle handle = session_->handle();
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  tab_->search = std::make_unique<view::SearchSession>(
      [handle, dispatcher, self](int page, const std::string& query, view::SearchOptions options,
                                 view::SearchSession::PageCallback on_done) {
        // kLow: 같은 우선순위 FIFO 라 텍스트 인덱스·프리페치 타일과 번갈아 처리된다 (굶기지 않음)
        return handle.search_page(
            page, query, options, engine::Priority::kLow,
            // 워커 스레드: 메인으로 넘기기만
            [dispatcher, self,
             on_done = std::move(on_done)](onpdf::Result<view::PageSearchResult> result) {
              auto shared =
                  std::make_shared<onpdf::Result<view::PageSearchResult>>(std::move(result));
              dispatcher->post_to(self,
                                  [on_done, shared](MainWindow*) { on_done(std::move(*shared)); });
            });
      });
  Tab* const tp = tab_;  // 안 보는 탭의 결과는 그 탭을 볼 때 패널이 다시 읽는다 (#483)
  tab_->search->on_changed = [this, tp] {
    if (tp != tab_) return;
    update_search_status();
    view_->viewport()->update();
  };
  tab_->search->on_current_changed = [this, tp] {
    if (tp != tab_) return;
    if (auto hit = tab_->search->current()) {
      // 자동 선택된 첫 결과는 사용자가 검색 시작 후 스크롤하지 않았을 때만 따라간다
      const bool user_moved = view_->verticalScrollBar()->value() != tab_->search_scroll_anchor;
      if (!tab_->search->current_is_automatic() || !user_moved) {
        view_->reveal(hit->page, tab_->search->current_rects());
        tab_->search_scroll_anchor = view_->verticalScrollBar()->value();
      }
    }
    update_search_status();
    view_->viewport()->update();
  };
  view_->set_search(tab_->search.get());
  update_search_status();
}

CommandPalette* MainWindow::open_command_palette() {
  // 열 때마다 새로 모은다: 최근 문서·활성 상태가 바뀌어 있다. 팔레트 자신은 뺀다
  QList<PaletteCommand> commands = collect_commands(*menuBar(), {});
  commands.removeIf(
      [this](const PaletteCommand& c) { return c.action == command_palette_action_; });
  auto* palette = new CommandPalette(std::move(commands), settings_->recent_commands(), this);
  // 최근 사용 (#328): 이름 있는 고정 명령만 — 최근 파일 항목은 이름이 없어 남지 않는다
  connect(palette, &CommandPalette::command_run, this, [this](const QString& id) {
    if (!id.isEmpty())
      settings_->set_recent_commands(push_recent(settings_->recent_commands(), id));
  });
  palette->setAttribute(Qt::WA_DeleteOnClose);
  palette->open();
  palette->line_edit()->setFocus();
  return palette;
}

void MainWindow::open_find() {
  QString initial;
  // 선택이 한 쪽 안이고 그 쪽 인덱스가 이미 있을 때만 (미로드 쪽을 동기 로드하지 않도록)
  const auto& sel = view_->selection();
  if (view_->has_selection() && sel.start().page == sel.end().page &&
      view_->text_index(sel.start().page) != nullptr) {
    const QString selected = view_->selected_text();
    if (!selected.contains(QLatin1Char('\n')) && selected.size() <= 100)
      initial = selected.trimmed();
  }
  // 검색은 왼쪽 패널의 검색 탭 (#326). 쪽 정리 화면이면 문서 탭으로 돌아가고, 접힌 패널이면 연다
  // (그때는 Esc 로 다시 접는다)
  if (work_tab_ == WorkTab::kPages) set_work_tab(last_document_tab_);
  if (sidebar_->currentWidget() != search_panel_ || !sidebar_->isVisible()) {
    const QScopedValueRollback<bool> guard(applying_panel_state_, true);  // 기억하지 않는다
    if (!search_restore_) {  // Esc 로 돌아갈 모습 (접힘 또는 보던 탭)
      search_restore_ = PanelState{sidebar_->isVisible(), sidebar_->currentIndex()};
      if (sidebar_->currentWidget() == search_panel_) search_restore_->panel = 0;
    }
    show_sidebar(true);
    sidebar_->setCurrentWidget(search_panel_);
  }
  search_panel_->open_with(initial);
  // 다시 열었는데 입력이 그대로라 textChanged 가 오지 않는 경우: 비활성 세션이면 바로 검색
  if (tab_->search && !tab_->search->active() && !search_panel_->query().trimmed().isEmpty()) {
    on_search_query(search_panel_->query(), search_panel_->options());
  }
}

void MainWindow::on_search_query(const QString& query, view::SearchOptions options) {
  if (!tab_->search) return;
  if (query.trimmed().isEmpty()) {
    tab_->search->clear();
    return;
  }
  const QByteArray utf8 = query.toUtf8();
  tab_->search_scroll_anchor = view_->verticalScrollBar()->value();
  tab_->search->start(std::string(utf8.constData(), static_cast<std::size_t>(utf8.size())), options,
                 view_->page_count(), std::max(0, view_->current_page()));
}

void MainWindow::on_find_next() {
  if (!tab_->search || !tab_->search->active()) {
    open_find();  // 입력이 있으면 검색을 시작한다
    return;
  }
  if (tab_->search->next()) {
    if (tab_->search->wrapped()) show_transient(tr("Searching again from the beginning"));
  } else if (tab_->search->searching()) {
    show_transient(tr("Searching…"));
  }
}

void MainWindow::on_find_previous() {
  if (!tab_->search || !tab_->search->active()) {
    open_find();
    return;
  }
  if (tab_->search->previous()) {
    if (tab_->search->wrapped()) show_transient(tr("Searching again from the end"));
  } else if (tab_->search->searching()) {
    show_transient(tr("Searching…"));
  }
}

void MainWindow::on_search_closed() {
  if (tab_->search) tab_->search->clear();
  // Ctrl/⌘+F 로 열었으면 그 전 모습(접힘 또는 보던 탭)으로 돌아간다. 검색 탭을 직접 골랐으면 머문다
  if (search_restore_) {
    const QScopedValueRollback<bool> guard(applying_panel_state_, true);
    sidebar_->setCurrentIndex(search_restore_->panel);
    show_sidebar(search_restore_->visible);
  }
  search_restore_.reset();
  view_->setFocus();
}

void MainWindow::update_search_status() {
  if (!tab_->search) {
    search_panel_->set_status(0, 0, false, false, false);
    refresh_search_results();
    update_replace_state();
    return;
  }
  if (tab_->replace_next && !tab_->search->searching()) select_after_replace();  // (#467)
  update_replace_state();
  search_panel_->set_status(tab_->search->current_ordinal(), tab_->search->total(),
                            tab_->search->searching(), tab_->search->truncated(),
                            tab_->search->no_text());
  // 결과 목록: 검색 중에는 쪽마다 다시 채우지 않게 모아서, 비었거나 끝났으면 바로
  if (tab_->search->total() == 0 || !tab_->search->searching()) {
    refresh_search_results();
  } else if (!search_results_timer_->isActive()) {
    search_results_timer_->start();
  }
}

void MainWindow::refresh_search_results() {
  search_results_timer_->stop();
  search_panel_->set_results(tab_->search.get());
  const auto hit = tab_->search ? tab_->search->current() : std::nullopt;
  if (!hit) {
    search_panel_->set_current(-1, 0);
    return;
  }
  const auto* hits = tab_->search->hits_on(hit->page);
  const auto it = hits != nullptr ? std::find(hits->begin(), hits->end(), hit->range)
                                  : decltype(hits->begin()){};
  if (hits == nullptr || it == hits->end()) {  // 잘려 나간 결과 등: 다른 줄을 고르지 않는다
    search_panel_->set_current(-1, 0);
    return;
  }
  search_panel_->set_current(hit->page, static_cast<std::size_t>(it - hits->begin()));
}

void MainWindow::on_password_required(Tab& tab, const QString& path) {
  if (!screenshot_path_.isEmpty()) {
    fail_screenshot(QStringLiteral("password required"));
    return;
  }
  if (tab.print_unlock) {  // 권한 암호가 틀렸다 — 기존 문서는 그대로다 (#23). 그 탭이 지금 탭이다
    const UnlockKind kind = tab.print_unlock->kind;  // (#181·#207)
    tab.print_unlock.reset();
    prompt_print_unlock_password(tr("Wrong password."), kind);
    return;
  }
  QInputDialog dialog(this);  // 이름을 붙여 테스트가 찾는다 (#181)
  dialog.setObjectName(QStringLiteral("password_prompt"));
  dialog.setWindowTitle(tr("Password Required"));
  dialog.setLabelText(tr("Enter the password for %1:").arg(QFileInfo(path).fileName()));
  dialog.setTextEchoMode(QLineEdit::Password);
  const TabId id = tab.id;
  const bool ok = dialog.exec() == QDialog::Accepted;
  const QString password = dialog.textValue();
  // 묻는 동안 다른 파일을 열면(macOS 파일 열기 이벤트) 여는 탭이 지워졌다 (리뷰 C2)
  Tab* const asked = find_tab(id);
  if (asked == nullptr) {
    schedule_next_open();  // 여는 일이 끝났다 — 대기열이 돌면 다음 것 (#484)
    return;
  }
  if (!ok) {
    show_transient(tr("Cancel Opening"));
    end_opening_marker(*asked, path);  // (#131) 그 칸만 (#484)
    asked->opening_path.clear();
    asked->replacing_path.clear();  // (#486) 옛 문서가 그대로다
    asked->replacing_position.reset();
    asked->opening_position.reset();
    asked->pending_access.reset();
    asked->opening_recovery.reset();
    if (asked == opening_tab_.get()) discard_opening_tab();  // 보던 탭은 그대로 (#483)
    schedule_next_open();
    return;
  }
  asked->session.open(path, password);
}

void MainWindow::on_open_failed(Tab& tab, const QString& path, const QString& message) {
  end_opening_marker(tab, path);  // (#131) 그 칸만 (#484)
  tab.replacing_path.clear();     // (#486) 옛 문서가 그대로다
  tab.replacing_position.reset();
  tab.opening_position.reset();
  tab.pending_access.reset();         // (#360)
  tab.opening_recovery.reset();       // (#379) 파일은 남긴다 — 다음 시작 때 다시 묻는다
  tab.opening_path.clear();
  tab.print_unlock.reset();
  if (&tab == opening_tab_.get()) discard_opening_tab();  // 보던 탭은 그대로 (#483)
  if (!screenshot_path_.isEmpty()) {
    fail_screenshot(message);
    return;
  }
  show_transient(tr("Could not open: %1").arg(QFileInfo(path).fileName()));
  QMessageBox::warning(this, tr("This file cannot be opened"),
                       tr("%1\n\n%2").arg(QFileInfo(path).fileName(), message));
  schedule_next_open();  // (#484)
}

void MainWindow::on_first_view_rendered() {
  refresh_status();  // 타일이 도착한 뒤의 캐시·렌더 시간을 보여 준다
  if (screenshot_path_.isEmpty()) return;
  const QString path = screenshot_path_;
  screenshot_path_.clear();
  // 이번 paint 가 끝난 뒤 캡처
  QTimer::singleShot(0, this, [this, path] {
    if (!grab().save(path)) {
      fail_screenshot(path);
      return;
    }
    // --self-test: 렌더가 자식 프로세스에서 왔는지 (#137). 자식을 못 띄워 워커로 돌아갔으면 코드 4
    if (screenshot_requires_render_process_) {
      const auto process = session_->render_process();
      if (!process || process->stats().rendered == 0) {
        std::fprintf(stderr, "self-test: the render child process did not render the page\n");
        QApplication::exit(4);
        return;
      }
    }
    QApplication::exit(0);
  });
}

void MainWindow::on_copy() {
  if (session_->has_document() && !session_->handle().info().permissions.extract) {  // (#395)
    show_transient(tr("This document does not allow copying its content"));
    return;
  }
  bool truncated = false;
  QString text = view_->selected_text(&truncated);
  if (text.isEmpty()) {  // 고른 텍스트 상자의 글 (#328)
    if (const auto box = view_->selected_text_box()) text = QString::fromStdString(box->text);
  }
  if (text.isEmpty()) return;
  QGuiApplication::clipboard()->setText(text);
  const auto count = text.toUcs4().size();
  show_transient(
      truncated ? tr("Copied %n character(s) (the selection was too long, so only part was copied)",
                     nullptr, static_cast<int>(count))
                : tr("Copied %n character(s)", nullptr, static_cast<int>(count)));
}

void MainWindow::on_select_all() {
  view_->select_all_on_current_page();
}

void MainWindow::on_link_activated(const onpdf::view::Link& link) {
  if (link.kind == onpdf::view::LinkKind::kPage) {
    navigate_to(link);  // 링크는 location 이 이미 변환되어 있어 바로 이동한다
    return;
  }
  const QString uri = QString::fromUtf8(link.uri.data(), static_cast<qsizetype>(link.uri.size()));
  const QUrl url(uri);
  const bool well_formed =
      url.isValid() &&
      (url.scheme() == QStringLiteral("mailto") ? !url.path().isEmpty() : !url.host().isEmpty());
  if (!onpdf::view::is_safe_uri(link.uri) || !well_formed) {
    show_transient(tr("Blocked link: %1").arg(uri.left(80)));
    return;
  }
  const QString shown = uri.size() > 200 ? uri.left(200) + QStringLiteral("…") : uri;
  const auto answer = QMessageBox::question(
      this, tr("Open External Link"), tr("Open this external link?\n%1").arg(shown),
      QMessageBox::Open | QMessageBox::Cancel, QMessageBox::Cancel);
  if (answer == QMessageBox::Open && !QDesktopServices::openUrl(url))
    show_transient(tr("Could not open the link"));
}

void MainWindow::on_link_hovered(const QString& target) {
  link_label_->setText(target.isEmpty() ? QString() : tr("Link: %1").arg(target.left(80)));
}

void MainWindow::on_current_page_changed(int page) {
  if (right_panel_ != nullptr && right_panel_->isVisible() &&
      right_panel_->properties()->page() == PropertiesPanel::Page::kDocument)
    update_document_info();  // 현재 쪽 크기 (#334)
  if (page >= 0 && page_spin_->value() != page + 1) {
    const QSignalBlocker blocker(page_spin_);
    page_spin_->setValue(page + 1);
  }
  thumbnail_panel_->set_current_page(page);
  page_grid_->set_current_page(page);
  if (!outline_highlight_timer_->isActive()) outline_highlight_timer_->start();
  refresh_status();
}

void MainWindow::on_zoom_changed(double) {
  if (view_->has_document()) {  // "마지막 값" 시작 배율용 (#129)
    const ZoomMode mode = view_->zoom_mode();
    settings_->set_last_zoom(mode == ZoomMode::kFitPage  ? ZoomKind::kFitPage
                             : mode == ZoomMode::kCustom ? ZoomKind::kCustom
                                                         : ZoomKind::kFitWidth,
                             view_->zoom());
  }
  update_view_controls();
  refresh_status();
}

void MainWindow::update_view_controls() {
  if (view_bar_ == nullptr) return;
  const bool has = session_->has_document() && view_->has_document();
  if (status_strip_ != nullptr) status_strip_->set_zoom(view_->zoom(), has);
  for (QAction* action : {zoom_in_action_, zoom_out_action_, fit_width_action_, fit_page_action_})
    action->setEnabled(has);
  fit_width_action_->setChecked(has && view_->zoom_mode() == ZoomMode::kFitWidth);
  fit_page_action_->setChecked(has && view_->zoom_mode() == ZoomMode::kFitPage);
  view_bar_->set_zoom(view_->zoom(), has);
  place_view_bar();
  place_tool_strip();
}

void MainWindow::set_full_screen(bool on) {
  if (on == isFullScreen()) return;
  if (on) {
    maximized_before_full_screen_ = isMaximized();
    showFullScreen();
  } else if (maximized_before_full_screen_) {
    showMaximized();
  } else {
    showNormal();
  }
}

// ---------------------------------------------------------------- 메뉴 막대 숨김 (#323)

void MainWindow::set_compact_menu(bool on) {
  if (compact_menu_ == on) return;
  compact_menu_ = on;
  top_bar_->set_compact_menu(on);
  menuBar()->setVisible(!on);
  alt_pending_ = false;
  if (on) {
    // Qt 는 보이지 않는 메뉴 막대 아래 동작의 단축키를 맞추지 않는다 → 창에 붙인다
    for (QAction* top : menuBar()->actions())
      if (QMenu* menu = top->menu()) attach_menu_actions(menu);
    qApp->installEventFilter(this);  // Alt 단독 누름 감지
  } else {
    qApp->removeEventFilter(this);
  }
}

void MainWindow::attach_menu_actions(QMenu* menu) {
  for (QAction* a : menu->actions()) {
    if (a->isSeparator()) continue;
    if (QMenu* sub = a->menu()) {
      attach_menu_actions(sub);
      continue;
    }
    if (!a->shortcut().isEmpty() && !actions().contains(a)) addAction(a);
  }
}

void MainWindow::show_more_menu(const QPoint& global_pos) {
  if (more_menu_ != nullptr) return;
  // 최상위 메뉴들을 하위 메뉴로 (니모닉이 그대로 듣는다). 동적 메뉴(최근 파일)도 원래 QMenu 다
  auto* more = new QMenu(this);
  more->setObjectName(QStringLiteral("more_menu"));
  more->setAttribute(Qt::WA_DeleteOnClose);
  more->addActions(menuBar()->actions());
  more_menu_ = more;
  more->popup(global_pos);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  // 상태 바의 글꼴 대체 칩을 누르면 편집 탭 오른쪽 자리의 카드를 연다 (#334)
  if (watched == font_notice_label_ && event->type() == QEvent::MouseButtonRelease) {
    if (work_tab_ != WorkTab::kEdit) set_work_tab(WorkTab::kEdit);
    if (!right_visible_[static_cast<int>(WorkTab::kEdit)] && properties_action_->isEnabled())
      properties_action_->trigger();
    return true;
  }
  // 보기 플로팅 바는 viewport 크기를 따라간다 (#326)
  if (view_ != nullptr && watched == view_->viewport() &&
      (event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
    place_view_bar();
    place_tool_strip();
    schedule_selection_toolbar();
  }
  // 고른 것을 끌어 옮기는 동안에는 선택 막대를 숨긴다 — 버튼을 놓으면 타이머가 다시 띄운다 (#330)
  if (selection_toolbar_ != nullptr && selection_toolbar_->isVisible() &&
      event->type() == QEvent::MouseMove && watched == view_->viewport() &&
      static_cast<QMouseEvent*>(event)->buttons() != Qt::NoButton)
    schedule_selection_toolbar();
  // 읽기 모드: 문서에서 Esc — 도구·선택이 Esc 를 쓸 일이 없을 때만 읽기 모드를 끝낸다
  if (reading_mode_ && watched == view_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Escape && key->modifiers() == Qt::NoModifier &&
        view_->tool() == AnnotationTool::kSelect && !view_->has_selection() &&
        !view_->selected_annotation()) {
      set_reading_mode(false);
      return true;
    }
  }
  // Alt 만 눌렀다 떼면 "⋯" 메뉴 (숨긴 메뉴 막대는 Alt 를 받지 못한다). 이 창의 위젯에서만
  if (compact_menu_) {
    switch (event->type()) {
      case QEvent::KeyPress:
      case QEvent::KeyRelease: {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (widget == nullptr || widget->window() != this) break;
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->isAutoRepeat()) break;
        const bool alt_only =
            key->key() == Qt::Key_Alt &&
            (key->modifiers() & ~(Qt::AltModifier | Qt::KeypadModifier)) == Qt::NoModifier;
        if (event->type() == QEvent::KeyPress) {
          alt_pending_ = alt_only;
        } else if (alt_pending_ && key->key() == Qt::Key_Alt) {
          alt_pending_ = false;
          design::ShellButton* button = top_bar_->menu_button();
          show_more_menu(button->mapToGlobal(QPoint(0, button->height())));
        } else {
          alt_pending_ = false;
        }
        break;
      }
      case QEvent::MouseButtonPress:
      case QEvent::Wheel:
      case QEvent::WindowDeactivate:
      case QEvent::FocusOut:
        alt_pending_ = false;  // Alt+끌기·Alt+Tab 은 메뉴가 아니다
        break;
      default:
        break;
    }
  }
  return QMainWindow::eventFilter(watched, event);
}

void MainWindow::changeEvent(QEvent* event) {
  QMainWindow::changeEvent(event);
  // macOS 초록 단추·Esc 처럼 메뉴 밖에서 전체 화면을 나가도 체크가 따라간다
  if (event->type() == QEvent::WindowStateChange && full_screen_action_ != nullptr)
    full_screen_action_->setChecked(isFullScreen());
}

// ---------------------------------------------------------------- 설정 (#129)

void MainWindow::apply_settings() {
  if (!settings_->writable() && !settings_write_warned_) {
    settings_write_warned_ = true;
    show_transient(tr("Settings cannot be saved"));
  }
  // 색 모양 (디자인 시스템): 바뀔 때만 Qt 에 넘긴다 — 팔레트 교체가 모든 위젯을 다시 그린다
  if (const AppearanceChoice a = settings_->appearance(); a != applied_appearance_) {
    applied_appearance_ = a;
    (void)design::apply_preference(a == AppearanceChoice::kLight ? design::ThemePreference::kLight
                                   : a == AppearanceChoice::kDark
                                       ? design::ThemePreference::kDark
                                       : design::ThemePreference::kSystem);
  }
  right_panel_->cards()->set_author(settings_->author());  // "내 주석" 기준 (#334)
  // 편집 기본값 — 값이 같으면 건드리지 않는다 (툴바 setter 가 설정에 쓴 뒤 돌아오는 changed)
  bool properties_changed = false;
  if (const double w = settings_->border_width(); w != shape_border_width_) {
    shape_border_width_ = w;
    properties_changed = true;
  }
  if (const std::uint8_t a = settings_->opacity_alpha(); a != shape_alpha_) {
    shape_alpha_ = a;
    properties_changed = true;
  }
  if (const engine::Color c = settings_->annotation_color(); c != annotation_color_) {
    annotation_color_ = c;
  }
  text_color_ = settings_->text_color();
  update_color_icon();
  if (const double size = settings_->text_size(); size != text_size_) {
    text_size_ = size;
    properties_changed = true;
  }
  {  // 텍스트 상자 기본값 (#390)
    engine::FreeTextStyle style = freetext_style_;
    style.font_size = settings_->freetext_size();
    style.text_color = settings_->freetext_text_color();
    style.text_color.a = 255;
    style.border_width = settings_->freetext_border_width();
    style.fill = settings_->freetext_fill();
    if (style.fill) style.fill->a = 255;
    style.opacity = static_cast<std::uint8_t>((settings_->freetext_opacity_percent() * 255 + 50) /
                                              100);
    if (style != freetext_style_) {
      freetext_style_ = style;
      properties_changed = true;
    }
  }
  {  // 도장 기본값 (#392)
    const auto alpha =
        static_cast<std::uint8_t>((settings_->stamp_opacity_percent() * 255 + 50) / 100);
    if (alpha != stamp_alpha_) {
      stamp_alpha_ = alpha;
      properties_changed = true;
    }
    stamp_with_author_ = settings_->stamp_with_author();
    if (stamp_with_author_action_ != nullptr &&
        stamp_with_author_action_->isChecked() != stamp_with_author_) {
      const QSignalBlocker blocker(stamp_with_author_action_);
      stamp_with_author_action_->setChecked(stamp_with_author_);
    }
  }
  {  // 선·화살표 기본값 (#391)
    const engine::LineEnding end = settings_->arrow_end();
    const bool dashed = settings_->line_dashed();
    if (end != arrow_end_ || dashed != line_dashed_) {
      arrow_end_ = end;
      line_dashed_ = dashed;
      sync_line_menus();
    }
  }
  if (properties_changed) {
    sync_text_size_combo();
    update_property_buttons();
  }
  if (const int seconds = settings_->stall_seconds(); seconds != applied_stall_seconds_) {
    applied_stall_seconds_ = seconds;
    stall_threshold_ = std::chrono::seconds(seconds);
  }
  for (const auto& tab : tabs_)  // 탭마다의 뷰 (#483)
    if (tab->view != nullptr)
      tab->view->set_cache_limit(static_cast<std::size_t>(settings_->cache_mb()) << 20);
}

void MainWindow::sync_text_size_combo() {
  if (text_size_combo_ == nullptr) return;
  show_text_size(text_size_);
}

// 콤보에 크기를 비춘다 (#141): 목록에 있으면 그 항목, 없으면 입력칸에 정확한 값("10.5 pt")
void MainWindow::show_text_size(double size) {
  if (text_size_combo_ == nullptr) return;
  QScopedValueRollback<bool> guard(syncing_text_size_, true);
  int index = -1;
  for (int i = 0; i < text_size_combo_->count(); ++i) {
    if (std::abs(text_size_combo_->itemData(i).toDouble() - size) < 0.05) {
      index = i;
      break;
    }
  }
  if (index >= 0) {
    if (index != text_size_combo_->currentIndex()) text_size_combo_->setCurrentIndex(index);
    text_size_combo_->setEditText(text_size_combo_->itemText(index));
    return;
  }
  text_size_combo_->setCurrentIndex(-1);
  text_size_combo_->setEditText(tr("%1 pt").arg(QString::number(size, 'g', 4)));
}

std::optional<double> MainWindow::parse_text_size(QString text) {
  text = text.trimmed();
  if (text.endsWith(QStringLiteral("pt"), Qt::CaseInsensitive)) text.chop(2);
  text = text.trimmed();
  text.replace(QLatin1Char(','), QLatin1Char('.'));  // 로캘 소수점
  bool ok = false;
  const double value = text.toDouble(&ok);
  if (!ok || !std::isfinite(value) || value < kMinTextSize || value > kMaxTextSize)
    return std::nullopt;
  return value;
}

void MainWindow::apply_start_zoom(StartZoom start, ZoomKind last_kind, double last_zoom) {
  // 직접 배율은 화면 위 가운데를 기준으로 — 가운데 기준이면 처음 깔린 맞춤 배율에서 바꿀 때
  // 스크롤이 생겨 첫 쪽 윗부분이 가려졌다 (#353, 기본이 100% 가 되며 드러남)
  const auto set_start_zoom = [this](double zoom) {
    view_->set_zoom(zoom, QPointF(view_->viewport()->width() / 2.0, 0.0));
  };
  switch (start) {
    case StartZoom::kFitWidth:
      view_->set_zoom_mode(ZoomMode::kFitWidth);
      break;
    case StartZoom::kFitPage:
      view_->set_zoom_mode(ZoomMode::kFitPage);
      break;
    case StartZoom::kActualSize:
      set_start_zoom(1.0);
      break;
    case StartZoom::kLast:
      switch (last_kind) {
        case ZoomKind::kFitWidth:
          view_->set_zoom_mode(ZoomMode::kFitWidth);
          break;
        case ZoomKind::kFitPage:
          view_->set_zoom_mode(ZoomMode::kFitPage);
          break;
        case ZoomKind::kCustom:
          set_start_zoom(last_zoom);
          break;
      }
      break;
  }
}

void MainWindow::restore_window_state() {
  const QByteArray geometry = settings_->window_geometry();
  if (geometry.isEmpty() || !restoreGeometry(geometry)) resize(900, 1000);
  const QByteArray splitter = settings_->splitter_state();
  if (!splitter.isEmpty()) splitter_->restoreState(splitter);
  // 왼쪽 패널 (#326): 탭마다 기억한다. "시작할 때 사이드바" 설정이 보임·숨김이면 시작 탭만 덮는다
  load_panel_states();
  const QString start_tab = settings_->work_tab();
  const int start_index = start_tab == QLatin1String("annotate") ? 1
                          : start_tab == QLatin1String("edit")   ? 2
                                                                 : 0;
  switch (settings_->sidebar_start()) {
    case SidebarStart::kVisible:
      panel_state_[start_index].visible = true;
      break;
    case SidebarStart::kHidden:
      panel_state_[start_index].visible = false;
      break;
    case SidebarStart::kLast:
      break;
  }
  // 보기 설정 (UX 계획 2단계)
  const bool two_page = settings_->two_page();
  const bool dark = settings_->dark_paper();
  if (two_page_action_ != nullptr) two_page_action_->setChecked(two_page);
  if (status_strip_ != nullptr) status_strip_->set_two_page(two_page);
  if (dark_paper_action_ != nullptr) dark_paper_action_->setChecked(dark);
  view_->set_two_page(two_page);
  view_->set_dark_paper(dark);
  right_visible_[static_cast<int>(WorkTab::kAnnotate)] =
      settings_->right_panel(QStringLiteral("annotate"));
  right_visible_[static_cast<int>(WorkTab::kEdit)] = settings_->right_panel(QStringLiteral("edit"));

  // 작업 탭 (#323): 마지막 탭. 페이지 탭은 문서가 있어야 하므로 보기로 시작한다
  const QString tab = settings_->work_tab();
  set_work_tab(tab == QLatin1String("annotate") ? WorkTab::kAnnotate
               : tab == QLatin1String("edit")   ? WorkTab::kEdit
                                                : WorkTab::kView);
  set_compact_menu(design::current().platform == design::Platform::kWindows);
}

void MainWindow::save_window_state() {
  settings_->set_window_geometry(saveGeometry());
  settings_->set_splitter_state(splitter_->saveState());
  settings_->sync();
}

void MainWindow::rebuild_recent_menu() {
  if (recent_menu_ == nullptr) return;
  recent_menu_->clear();
  const QStringList files = settings_->recent_files();
  for (const QString& path : files) {
    QAction* action = recent_menu_->addAction(QFileInfo(path).fileName());
    action->setToolTip(path);
    action->setData(path);
    connect(action, &QAction::triggered, this, [this, path] { open_remembered(path); });
  }
  if (files.isEmpty()) {
    QAction* none = recent_menu_->addAction(tr("(none)"));
    none->setEnabled(false);
  }
  recent_menu_->addSeparator();
  QAction* clear = recent_menu_->addAction(tr("&Clear List"), this, [this] {
    settings_->clear_recent();
    rebuild_recent_menu();
  });
  clear->setObjectName(QStringLiteral("recent_clear"));
  clear->setEnabled(!files.isEmpty());
  // 시작 화면 목록도 같이 — 문서가 열려 있으면 숨어 있으니 썸네일을 다시 읽지 않는다(update_title
  // 이 문서가 사라질 때 채운다)
  if (!session_->has_document()) refresh_start_page();
}

QString MainWindow::start_dir(DirKind kind, const QString& preferred) const {
  if (!preferred.isEmpty() && QFileInfo(preferred).isDir()) return preferred;
  const QString last = settings_->last_dir(kind);
  return last.isEmpty() ? QDir::homePath() : last;
}

void MainWindow::remember_dir(DirKind kind, const QString& file_or_dir) {
  if (file_or_dir.isEmpty()) return;
  const QFileInfo info(file_or_dir);
  settings_->set_last_dir(kind, info.isDir() ? info.absoluteFilePath() : info.absolutePath());
}

void MainWindow::open_preferences() {
  SettingsDialog dialog(*settings_, this);
  connect(&dialog, &SettingsDialog::language_changed, this, [this] {
    auto* box = new QMessageBox(QMessageBox::Information, tr("Language"),
                                tr("The language will change the next time OnPdf starts."),
                                QMessageBox::Ok, this);
    box->setObjectName(QStringLiteral("language_restart_notice"));
    box->setWindowModality(Qt::NonModal);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->show();
  });
  dialog.exec();
}

// ---------------------------------------------------------------- 충돌 보고 (#131)

void MainWindow::set_action(const QString& action) {
  // 지금 탭 문서의 칸 (#484). 핸들러 버퍼는 하나라 지금 탭의 동작
  const QString path = session_->has_document() ? marker_path(session_->path()) : QString();
  if (action == last_action_ && path == last_action_path_) return;
  last_action_ = action;
  last_action_path_ = path;
  if (!path.isEmpty()) settings_->set_session_last_action(path, action);
  crash::set_last_action(action.toUtf8().constData());
}

void MainWindow::open_report_folder() {
  QDir dir = report_dir();
  if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
    show_transient(tr("Cannot create the report folder: %1").arg(dir.absolutePath()));
    return;
  }
  if (!QDesktopServices::openUrl(QUrl::fromLocalFile(dir.absolutePath()))) {
    show_transient(tr("Cannot open the folder: %1").arg(dir.absolutePath()));
  }
}

bool MainWindow::maybe_show_crash_notice(const QString& cli_file) {
  const QList<SessionMarker> all = settings_->session_markers();
  const QString cli = marker_path(cli_file);
  // 안내를 꺼 두었어도 묻는다 — 잃은 편집은 그것과 다른 일이다 (#379)
  if (const QStringList restored = offer_recovery(); !restored.isEmpty()) {
    settings_->clear_session_marker();
    // 되살린 파일은 이미 연다. 다른 명령줄 파일은 다른 탭에 (#484)
    return !cli.isEmpty() && std::none_of(restored.begin(), restored.end(), [&](const QString& p) {
      return marker_path(p) == cli;
    });
  }
  QList<SessionMarker> markers;  // 탭마다 한 칸 (#484), 연 순서
  for (const SessionMarker& m : all)
    if (m.valid()) markers.append(m);
  if (markers.isEmpty()) {
    if (!all.isEmpty()) settings_->clear_session_marker();  // 반쪽 표식
    return true;
  }
  settings_->clear_session_marker();  // 안내는 한 번만
  const bool many = markers.size() > 1;
  const SessionMarker& latest = markers.back();  // 이슈 본문·기록 찾기의 기준
  QDateTime earliest = markers.front().since;
  for (const SessionMarker& m : markers) earliest = std::min(earliest, m.since);
  const auto name_of = [](const SessionMarker& m) { return QFileInfo(m.path).fileName(); };
  const bool cli_listed =
      !cli.isEmpty() && std::any_of(markers.begin(), markers.end(),
                                    [&](const SessionMarker& m) { return m.path == cli; });
  if (!settings_->crash_notice()) {
    QStringList names;
    for (const SessionMarker& m : markers) names.append(name_of(m));
    show_transient(
        tr("OnPdf did not exit normally last time (%1)").arg(names.join(QStringLiteral(", "))));
    return true;
  }
  const std::optional<CrashRecord> record = latest_record_since(report_dir(), earliest);
  const auto when_of = [](const SessionMarker& m) {
    return QLocale().toString(m.since, QLocale::ShortFormat);
  };
  QString text;
  if (many) {
    text = tr("Last time, OnPdf quit unexpectedly while these documents were open:");
    for (const SessionMarker& m : markers)
      text += QLatin1Char('\n') + QStringLiteral("• %1 — %2 (%3)")
                                      .arg(name_of(m), stage_text(m.stage), when_of(m));
  } else {
    text = tr("Last time, OnPdf quit unexpectedly while %1 '%2' (%3).")
               .arg(stage_text(latest.stage), name_of(latest), when_of(latest));
  }
  if (record) text += QLatin1Char('\n') + tr("Signal: %1").arg(record->signal_text);
  if (!latest.version.isEmpty() && latest.version != app_version())
    text += QLatin1Char('\n') + tr("That was version %1.").arg(latest.version);

  QString details;
  if (many) {
    for (const SessionMarker& m : markers) {
      if (!details.isEmpty()) details += QLatin1Char('\n');
      details += tr("Last action in '%1': %2").arg(name_of(m), m.last_action);
    }
    if (record && !record->last_action.isEmpty())
      details += QLatin1Char('\n') + tr("Last action: %1").arg(record->last_action);
  } else {
    details = tr("Last action: %1")
                  .arg(record && !record->last_action.isEmpty() ? record->last_action
                                                                : latest.last_action);
  }
  details += QLatin1Char('\n') + tr("Report folder: %1").arg(report_dir().absolutePath());
  details += QLatin1Char('\n') +
             tr("OnPdf %1 · PDFium %2 · Qt %3")
                 .arg(app_version(), pdfium_version(), QString::fromLatin1(qVersion()));

  QStringList reopenable;  // 있거나 북마크가 있는 파일
  for (const SessionMarker& m : markers) {
    if (!m.path.isEmpty() && (QFileInfo::exists(m.path) || settings_->has_bookmark(m.path)))
      reopenable.append(m.path);
  }
  bool open_again = false;
  bool dont_show = false;
  for (;;) {  // ActionRole 버튼은 상자를 닫으므로 폴더·URL 을 연 뒤 다시 띄운다
    QMessageBox box(QMessageBox::Warning, tr("OnPdf did not exit normally"), text,
                    QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("crash_notice"));
    box.setInformativeText(
        many ? tr("One of the files may contain content PDFium cannot handle. You can open them "
                  "again or leave them closed. The report folder holds what you can attach to a "
                  "bug report.")
             : tr("The file may contain content PDFium cannot handle. You can open it again or "
                  "leave it closed. The report folder holds what you can attach to a bug report."));
    box.setDetailedText(details);
    auto* check = new QCheckBox(tr("Do not show this again"), &box);
    check->setObjectName(QStringLiteral("crash_notice_dont_show"));
    check->setChecked(dont_show);
    box.setCheckBox(check);
    QPushButton* reopen =
        reopenable.isEmpty()
            ? nullptr
            : box.addButton(many ? tr("Open Them Again") : tr("Open It Again"),
                            QMessageBox::AcceptRole);
    if (reopen != nullptr) reopen->setObjectName(QStringLiteral("crash_notice_open"));
    QPushButton* leave = box.addButton(many ? tr("Leave Them Closed") : tr("Leave It Closed"),
                                       QMessageBox::RejectRole);
    leave->setObjectName(QStringLiteral("crash_notice_leave"));
    QPushButton* folder = box.addButton(tr("Open Report Folder"), QMessageBox::ActionRole);
    folder->setObjectName(QStringLiteral("crash_notice_folder"));
    QPushButton* issue = box.addButton(tr("Report an Issue..."), QMessageBox::ActionRole);
    issue->setObjectName(QStringLiteral("crash_notice_issue"));
    box.setDefaultButton(leave);
    box.setEscapeButton(leave);
    box.exec();
    dont_show = check->isChecked();
    QAbstractButton* clicked = box.clickedButton();
    if (clicked == folder) {
      open_report_folder();
      continue;
    }
    if (clicked == issue) {
      const QUrl url = issue_url(latest, record);  // 파일 이름은 넣지 않는다
      if (!QDesktopServices::openUrl(url)) {
        QApplication::clipboard()->setText(url.toString());
        show_transient(tr("Cannot open the browser; the issue link was copied to the clipboard"));
      }
      continue;
    }
    open_again = reopen != nullptr && clicked == reopen;
    break;
  }
  if (dont_show) settings_->set_crash_notice(false);
  if (open_again) {
    QTimer::singleShot(0, this, [this, reopenable] {
      std::vector<OpenRequest> requests;  // 차례로 (대기열) — 못 여는 것은 안내 뒤 건너뛴다
      for (const QString& path : reopenable) {
        if (std::optional<OpenRequest> request = remembered_request(path))
          requests.push_back(std::move(*request));
      }
      open_many(std::move(requests));
    });
  }
  // 목록의 파일: "다시 열기" 면 이미 예약했고, "열지 않기" 면 열지 않는다
  return !cli_listed;
}

// ---------------------------------------------------------------- 저장하지 않은 편집 복구 (#379)

bool MainWindow::recovery_allowed(Tab& tab) {
  if (!tab.session.has_document() || !screenshot_path_.isEmpty()) return false;
  // 암호 문서, 이번에 암호를 정한 문서(메모리의 바이트는 평문이다)
  if (tab.session.handle().info().security.encrypted || tab.output_security) return false;
  // 리댁션 전 내용이 디스크에 남으면 안 된다. 실행 취소로 이력에서 사라져도 이 문서에서는 계속
  // 막는다
  if (!tab.recovery_redacted) {
    const EditController::History history = tab.edit->history();
    for (std::size_t i = 0; i < history.position; ++i)
      tab.recovery_redacted = tab.recovery_redacted || history.entries[i].id == "redact";
  }
  return !tab.recovery_redacted;
}

void MainWindow::schedule_recovery(Tab& tab) {
  if (!recovery_allowed(tab)) {
    discard_recovery(tab);
    return;
  }
  if (tab.recovery_timer->isActive()) return;  // 이어지는 편집은 한 번에
  constexpr std::chrono::milliseconds kLongest{60000};
  // 무거운 문서는 워커를 쓰기에 10% 넘게 쓰지 않는다
  tab.recovery_timer->start(std::max(recovery_delay_, std::min(tab.recovery_cost * 10, kLongest)));
}

void MainWindow::update_recovery(Tab& tab) {
  if (tab.edit->busy() || tab.saving) return;  // 끝나면 다시 온다
  if (!tab_modified(tab) || !recovery_allowed(tab)) discard_recovery(tab);
}

void MainWindow::discard_recovery(Tab& tab) {
  tab.recovery_timer->stop();
  ++tab.recovery_ticket;
  tab.recovery_slot.discard();
}

void MainWindow::write_recovery(Tab& tab) {
  if (tab.saving || tab.edit->busy()) {
    tab.recovery_timer->start(std::chrono::milliseconds(500));
    return;
  }
  if (!tab.edit->is_modified() || !recovery_allowed(tab)) return;
  const QString file = tab.recovery_slot.prepare(tab.session.path());
  if (file.isEmpty()) return;  // 폴더를 못 만들었거나 다른 OnPdf 가 같은 파일을 편집 중이다
  const int ticket = ++tab.recovery_ticket;
  const TabId id = tab.id;
  engine::SaveOptions options;
  options.form_appearances = form_appearance_builder_;
  options.untouched_verify_budget = std::chrono::milliseconds(0);  // 건드린 쪽만 확인 (#376)
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  const auto started = std::chrono::steady_clock::now();
  // 저장과 같은 길로 쓴다: 목차 편집이 들어가고, 서명 문서는 증분이라 되살려도 서명이 유지된다
  tab.session.handle().save(
      onpdf::path_from_utf8(file.toUtf8().toStdString()), std::move(options),
      // 워커 스레드: 메인으로 넘기기만
      [dispatcher, self, id, ticket, file, started](onpdf::Result<engine::SaveResult> result) {
        const auto cost = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        const bool ok = result.has_value();
        dispatcher->post_to(self, [id, ticket, file, cost, ok](MainWindow* window) {
          Tab* tab = window->find_tab(id);
          if (tab == nullptr) {  // 쓰는 사이에 탭을 닫았다 (#483): 남은 파일을 지운다
            recovery::remove({.file = file});
            return;
          }
          if (ticket != tab->recovery_ticket) {
            // 쓰는 사이에 저장했거나 버렸다. 같은 자리를 다시 맡지 않았으면 남은 파일을 지운다
            if (!tab->recovery_slot.active()) recovery::remove({.file = file});
            return;
          }
          tab->recovery_cost = cost;
          if (ok) tab->recovery_slot.commit();  // 실패하면 이전 복구 파일이 그대로 남는다
        });
      });
}

QString MainWindow::recovery_note(const recovery::Entry& entry) const {
  QString note = tr("Changes up to %1 were kept. The file itself does not change until you save.")
                     .arg(QLocale().toString(entry.saved_at.toLocalTime(), QLocale::ShortFormat));
  if (!QFileInfo::exists(entry.original)) {
    note += QLatin1String("\n\n") + tr("The original file could not be found.");
  } else if (entry.original_changed()) {
    note += QLatin1String("\n\n") +
            tr("The original file has changed since then. Saving will replace that newer version.");
  }
  return note;
}

void MainWindow::restore_recoveries(const std::vector<recovery::Entry>& entries) {
  QTimer::singleShot(0, this, [this, entries] {
    std::vector<OpenRequest> requests;  // 항목마다 탭 하나, 차례로 (#484)
    for (const recovery::Entry& entry : entries) {
      // 샌드박스에서 원래 자리에 저장할 권한 (#360). 없으면 저장할 때 다른 이름을 안내한다
      OpenRequest request{entry.original, {}, nullptr, entry};
      if (auto reopened = file_access_->reopen(request.path)) {
        request.access = std::move(reopened->lease);
        request.path = reopened->path;
      }
      requests.push_back(std::move(request));
    }
    open_many(std::move(requests));
  });
}

QStringList MainWindow::offer_recovery() {
  const std::vector<recovery::Entry> entries = recovery::pending();
  if (entries.empty()) return {};
  if (entries.size() == 1) {
    const recovery::Entry& entry = entries.front();
    const QString name = QFileInfo(entry.original).fileName();
    QMessageBox box(
        QMessageBox::Question, tr("Restore Unsaved Changes"),
        tr("OnPdf closed before your changes to '%1' were saved. Restore them?").arg(name),
        QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("recovery_question"));
    box.setInformativeText(recovery_note(entry));
    QPushButton* restore = box.addButton(tr("Restore"), QMessageBox::AcceptRole);
    restore->setObjectName(QStringLiteral("recovery_restore"));
    QPushButton* discard = box.addButton(tr("Discard Changes"), QMessageBox::DestructiveRole);
    discard->setObjectName(QStringLiteral("recovery_discard"));
    QPushButton* later = box.addButton(tr("Not Now"), QMessageBox::RejectRole);
    later->setObjectName(QStringLiteral("recovery_later"));
    box.setDefaultButton(restore);
    box.setEscapeButton(later);
    box.exec();
    if (box.clickedButton() == discard) recovery::remove(entry);
    if (box.clickedButton() != restore) return {};
    restore_recoveries(entries);
    return {entry.original};
  }
  // 둘 이상 (#484): 체크 목록 — 고른 것만 되살리거나 버린다. 고르지 않은 것은 다음 시작 때
  QDialog dialog(this);
  dialog.setObjectName(QStringLiteral("recovery_list"));
  dialog.setWindowTitle(tr("Restore Unsaved Changes"));
  auto* layout = new QVBoxLayout(&dialog);
  auto* label = new QLabel(
      tr("OnPdf closed before changes to %n document(s) were saved.", nullptr,
         int(entries.size())) +
          QLatin1Char('\n') +
          tr("Choose the ones to restore. The files themselves do not change until you save."),
      &dialog);
  label->setWordWrap(true);
  layout->addWidget(label);
  auto* list = new QListWidget(&dialog);
  list->setObjectName(QStringLiteral("recovery_items"));
  for (const recovery::Entry& entry : entries) {
    auto* item = new QListWidgetItem(
        tr("%1 — %2")
            .arg(QFileInfo(entry.original).fileName(),
                 QLocale().toString(entry.saved_at.toLocalTime(), QLocale::ShortFormat)),
        list);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(Qt::Checked);
    item->setToolTip(entry.original + QLatin1String("\n\n") + recovery_note(entry));
  }
  layout->addWidget(list);
  auto* buttons = new QDialogButtonBox(&dialog);
  QPushButton* restore = buttons->addButton(tr("Restore"), QDialogButtonBox::AcceptRole);
  restore->setObjectName(QStringLiteral("recovery_restore"));
  QPushButton* discard =
      buttons->addButton(tr("Discard Changes"), QDialogButtonBox::DestructiveRole);
  discard->setObjectName(QStringLiteral("recovery_discard"));
  QPushButton* later = buttons->addButton(tr("Not Now"), QDialogButtonBox::RejectRole);
  later->setObjectName(QStringLiteral("recovery_later"));
  restore->setDefault(true);
  layout->addWidget(buttons);
  const auto checked = [list, &entries] {
    std::vector<recovery::Entry> out;
    for (int i = 0; i < list->count(); ++i)
      if (list->item(i)->checkState() == Qt::Checked) out.push_back(entries[std::size_t(i)]);
    return out;
  };
  connect(list, &QListWidget::itemChanged, &dialog, [&] {
    const bool any = !checked().empty();
    restore->setEnabled(any);
    discard->setEnabled(any);
  });
  QAbstractButton* clicked = nullptr;
  connect(buttons, &QDialogButtonBox::clicked, &dialog, [&](QAbstractButton* button) {
    clicked = button;
    if (button == later) {
      dialog.reject();
    } else {
      dialog.accept();
    }
  });
  dialog.exec();  // Esc = 나중에
  const std::vector<recovery::Entry> chosen = checked();
  if (clicked == discard) {
    for (const recovery::Entry& entry : chosen) recovery::remove(entry);
    return {};
  }
  if (clicked != restore || chosen.empty()) return {};
  restore_recoveries(chosen);
  QStringList originals;
  for (const recovery::Entry& entry : chosen) originals.append(entry.original);
  return originals;
}

// ---------------------------------------------------------------- 렌더 자식 프로세스 (#137)

namespace {
bool& default_render_child_fonts_flag() {
  static bool flag = true;
  return flag;
}
}  // namespace

void MainWindow::set_default_render_child_system_fonts(bool on) {
  default_render_child_fonts_flag() = on;
}

bool MainWindow::default_render_child_system_fonts() {
  return default_render_child_fonts_flag();
}

std::optional<std::chrono::milliseconds> MainWindow::render_process_timeout() const {
  if (!settings_->render_process() && !render_process_forced_) return std::nullopt;
  if (render_timeout_override_) return *render_timeout_override_;
  return std::chrono::seconds(settings_->render_timeout_seconds());
}

std::shared_ptr<engine::RenderProcess> MainWindow::make_render_process(
    std::chrono::milliseconds timeout) const {
  engine::RenderProcess::Options options;
  options.exe =
      render_child_exe_.empty()
          ? onpdf::path_from_utf8(QCoreApplication::applicationFilePath().toUtf8().toStdString())
          : render_child_exe_;
  options.use_system_fonts = render_child_system_fonts_;
  options.timeout = timeout;
  options.report_dir = onpdf::path_from_utf8(report_dir().absolutePath().toUtf8().toStdString());
  return std::make_shared<engine::RenderProcess>(std::move(options));
}

void MainWindow::ensure_render_process(Tab& tab) {
  const std::optional<std::chrono::milliseconds> timeout = render_process_timeout();
  if (!timeout) {
    // 워커 렌더 (다음 문서부터). 쥐고 있던 자식은 메인에서 지우지 않는다 (#485)
    release_render_processes(tab);
    tab.render_process_timeout_applied = std::chrono::milliseconds{-1};
    return;
  }
  const auto existing = tab.session.render_process();
  if (existing && !existing->unavailable() && tab.render_process_timeout_applied == *timeout)
    return;
  // 같은 탭 다시 열기(되돌리기)면 지금 문서는 열기가 끝날 때까지 워커로 그리고, 열기가 실패해 그 문서가
  // 남으면 세션이 새 자식을 붙인다 (DocumentSession::resume_render_process, 리뷰 W1)
  release_render_processes(tab);
  tab.session.set_render_process(make_render_process(*timeout));
  tab.render_process_timeout_applied = *timeout;
}

void MainWindow::release_render_processes(Tab& tab) {
  for (auto& process : tab.session.release_render_process()) render_reaper_.release(process);
}

void MainWindow::ensure_tab_render_process(Tab& tab) {
  if (!tab.session.has_document() || tab.session.render_process()) return;
  const std::optional<std::chrono::milliseconds> timeout = render_process_timeout();
  if (!timeout) return;  // 설정이 꺼졌다: 워커 렌더 그대로
  tab.session.reattach_render_process(make_render_process(*timeout));
  tab.render_process_timeout_applied = *timeout;
}

bool MainWindow::tab_in_use(const Tab& tab) noexcept {
  return (tab.print_job && tab.print_job->active()) ||
         (tab.page_image_job && tab.page_image_job->active());
}

void MainWindow::keep_recent_render_processes() {
  for (;;) {
    Tab* oldest = nullptr;
    int live = 0;
    for (const auto& t : tabs_) {
      if (!t->session.render_process()) continue;
      ++live;
      // 렌더를 많이 하는 작업 중인 탭은 떼지 않는다 — 자식 격리가 중요하다 (한도를 잠깐 넘는다)
      if (t.get() == tab_ || tab_in_use(*t)) continue;
      if (oldest == nullptr || t->last_active < oldest->last_active) oldest = t.get();
    }
    if (live <= render_process_limit_ || oldest == nullptr) return;
    release_render_processes(*oldest);
    oldest->render_process_timeout_applied = std::chrono::milliseconds{-1};
  }
}

int MainWindow::live_render_processes() const {
  return static_cast<int>(std::ranges::count_if(
      tabs_, [](const auto& t) { return t->session.render_process() != nullptr; }));
}

int MainWindow::document_tab_count() const {
  return static_cast<int>(
      std::ranges::count_if(tabs_, [](const auto& t) { return t->session.has_document(); }));
}

void MainWindow::show_tab_limit_notice(int refused) {
  auto* box = new QMessageBox(QMessageBox::Information, tr("Too Many Tabs"),
                              tr("A window can hold up to %1 documents.").arg(tab_limit_),
                              QMessageBox::Ok, this);
  box->setObjectName(QStringLiteral("tab_limit_notice"));
  box->setAttribute(Qt::WA_DeleteOnClose);
  QString detail = tr("Close a tab, then open the file again.");
  if (refused > 1)
    detail += QLatin1Char('\n') + tr("%n file(s) were not opened.", nullptr, refused);
  box->setInformativeText(detail);
  box->open();  // 비모달 — 대기열·드롭 처리 중에 중첩 이벤트 루프를 만들지 않는다
}

void MainWindow::on_render_process_restarted(Tab& tab, int page, const QString& reason) {
  const QString why = reason == QLatin1String("timeout")   ? tr("it took too long")
                      : reason == QLatin1String("crashed") ? tr("it crashed")
                                                           : reason;
  if (&tab != tab_) {  // 안 보는 탭: 쪽 번호 대신 파일 이름 (리뷰 I2)
    const QString name = QFileInfo(tab.session.has_document() ? tab.session.path()
                                                              : tab.opening_path)
                             .fileName();
    show_transient(tr("The render process for '%1' was restarted because %2").arg(name, why));
    return;
  }
  show_transient(
      page >= 0 ? tr("The render process was restarted because %1 (page %2)").arg(why).arg(page + 1)
                : tr("The render process was restarted because %1").arg(why));
}

void MainWindow::on_render_process_unavailable(const QString& reason) {
  show_transient(
      tr("The separate render process could not be started (%1); rendering in the main process")
          .arg(reason));
  settings_->set_render_process(false);  // 사용자가 다시 켤 때까지
}

// ---------------------------------------------------------------- 워커 멈춤 감시 (#121)

bool MainWindow::worker_stalled() const {
  const auto running = worker_.running_task();
  if (!running || running->kind != engine::TaskKind::kRender) return false;
  return std::chrono::steady_clock::now() - running->since >= stall_threshold_;
}

void MainWindow::check_worker_stall() {
  const auto running = worker_.running_task();
  if (!running || running->kind != engine::TaskKind::kRender ||
      std::chrono::steady_clock::now() - running->since < stall_threshold_) {
    // 작업이 끝났거나 바뀌었다: 경고 상태를 풀고 상자가 떠 있으면 닫는다 (복구)
    if (warned_since_ && (!running || running->since != *warned_since_)) {
      warned_since_.reset();
      if (stall_box_) stall_box_->close();
    }
    return;
  }
  if (warned_since_ && *warned_since_ == running->since) return;  // 같은 작업은 한 번만
  show_stall_warning();
}

void MainWindow::show_stall_warning() {
  const auto running = worker_.running_task();
  if (!running) return;
  warned_since_ = running->since;
  if (stall_box_) {
    stall_box_->raise();
    stall_box_->activateWindow();
    return;
  }
  const auto seconds = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(
                                            std::chrono::steady_clock::now() - running->since)
                                            .count());
  // 멈춘 작업의 문서를 연 탭 (#484) — 지금 탭이 아닐 수 있다
  const Tab* const stalled = stalled_tab();
  const QString stalled_path =
      stalled->session.has_document() ? stalled->session.path() : stalled->opening_path;
  const QString file = QFileInfo(stalled_path).fileName();
  const QString where =
      running->page >= 0 ? tr("page %1 of '%2'").arg(running->page + 1).arg(file) : file;
  auto* box = new QMessageBox(
      QMessageBox::Warning, tr("Not responding"),
      tr("Rendering %1 has not finished for %n second(s). The document may contain hostile "
         "content.\nIf you force quit, unsaved changes are lost.",
         nullptr, seconds)
          .arg(where),
      QMessageBox::NoButton, this);
  box->setObjectName(QStringLiteral("worker_stalled"));
  box->setWindowModality(Qt::WindowModal);  // 선택할 때까지 다른 조작을 막는다
  box->setAttribute(Qt::WA_DeleteOnClose);
  QPushButton* quit = box->addButton(tr("Force quit"), QMessageBox::DestructiveRole);
  box->addButton(tr("Keep waiting"), QMessageBox::RejectRole);
  const QString key = marker_path(stalled_path);
  connect(box, &QMessageBox::buttonClicked, this, [this, quit, key](QAbstractButton* clicked) {
    if (clicked != quit) return;
    // 다음 실행이 "강제 종료" 로 안내하게 그 문서의 칸에 남긴다 (#131·#484). 핸들러는 _Exit 를
    // 거치지 않는다
    if (const auto running = worker_.running_task(); running && running->page >= 0)
      settings_->set_session_last_action(key,
                                         QStringLiteral("render p.%1").arg(running->page + 1));
    settings_->set_session_stage(key, QStringLiteral("forced-quit"));
    force_exit_(3);  // 워커가 join 되지 않으므로 소멸자 없이 끝낸다
  });
  stall_box_ = box;
  box->show();
}

void MainWindow::on_page_refused(int page, const QString& reason) {
  show_transient(tr("Page %1 cannot be displayed: %2").arg(page + 1).arg(reason));
}

void MainWindow::on_tool_blocked(int page) {
  show_transient(tr("Page %1 cannot be displayed, so annotations, text and images cannot be added")
                     .arg(page + 1));
}

void MainWindow::show_hazard_notice() {
  const auto& hazards = session_->handle().info().hazards;
  if (hazards.empty()) return;
  if (!settings_->hazard_notice()) {  // 설정에서 껐으면 상태 표시줄 한 줄만 (#129)
    show_transient(tr("%n page(s) cannot be displayed (hazardous pattern)", nullptr,
                      static_cast<int>(hazards.size())));
    return;
  }
  QStringList pages;
  for (const auto& h : hazards) pages << QString::number(h.page + 1);
  auto* box = new QMessageBox(
      QMessageBox::Information, tr("Pages that cannot be displayed"),
      tr("%n page(s) of this document contain a pattern that cannot be rendered safely and "
         "will stay blank: %1.\nOther pages, search, editing and saving work as usual.",
         nullptr, static_cast<int>(hazards.size()))
          .arg(pages.join(QStringLiteral(", "))),
      QMessageBox::Ok, this);
  box->setObjectName(QStringLiteral("render_hazards_notice"));
  box->setWindowModality(Qt::NonModal);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->show();
}

void MainWindow::show_repair_notice() {
  const engine::DocumentInfo& info = session_->handle().info();
  if (info.qpdf_health == engine::QpdfHealth::kOk) return;
  if (!settings_->repair_notice()) {  // 설정에서 껐으면 상태 표시줄 한 줄만 (hazard 와 같다)
    show_transient(tr("This document has structural damage — File > Save a Repaired Copy…"));
    return;
  }
  const QString body =
      info.qpdf_health == engine::QpdfHealth::kUnreadable
          ? tr("This document is damaged in a way that may not be repairable. You can still try "
               "File > Save a Repaired Copy… — the original file is never changed.")
          : tr("This document has structural damage that was repaired while opening (%n "
               "issue(s)). Other programs may fail to open it.\nSave a repaired copy? The "
               "original file is not changed.",
               nullptr, static_cast<int>(info.qpdf_warnings.size()));
  auto* box = new QMessageBox(QMessageBox::Information, tr("Damaged document"), body,
                              QMessageBox::NoButton, this);
  box->setObjectName(QStringLiteral("repair_notice"));
  box->setWindowModality(Qt::NonModal);
  box->setAttribute(Qt::WA_DeleteOnClose);
  QPushButton* repair = box->addButton(tr("Save a Repaired Copy…"), QMessageBox::AcceptRole);
  box->addButton(tr("Close"), QMessageBox::RejectRole);
  connect(box, &QMessageBox::buttonClicked, this, [this, repair](QAbstractButton* clicked) {
    if (clicked == repair) on_repair_action();
  });
  box->show();
}

void MainWindow::refresh_status() {
  if (!session_->has_document() || !view_->has_document()) return;
  const auto cache = view_->cache_stats();
  const auto sched = view_->scheduler_stats();
  set_document_status(tr("%1 · %2% · cache %3 MB · tile %4 ms")
                          .arg(QFileInfo(session_->path()).fileName())
                          .arg(static_cast<int>(view_->zoom() * 100.0 + 0.5))
                          .arg(static_cast<double>(cache.bytes) / (1024.0 * 1024.0), 0, 'f', 1)
                          .arg(sched.avg_render_ms, 0, 'f', 1));
}

void MainWindow::set_document_status(const QString& text) {
  status_label_->setText(text);
}

void MainWindow::show_transient(const QString& text) {
  statusBar()->showMessage(text, 5000);
  selection_status_shown_ = false;
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
  if (event->mimeData()->hasUrls()) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event) {
  const QList<QUrl> urls = event->mimeData()->urls();
  if (urls.isEmpty()) return;
  const QString path = urls.first().toLocalFile();
  if (!view_->has_document()) {  // 문서가 없을 때 이미지만 놓으면 그 이미지로 새 PDF (#351)
    QStringList files;
    for (const QUrl& url : urls) files << url.toLocalFile();
    if (std::all_of(files.begin(), files.end(), looks_like_image_file)) {
      event->acceptProposedAction();
      QTimer::singleShot(0, this, [this, files] { on_new_document(files); });
      return;
    }
  }
  if (looks_like_image_file(path) && view_->has_document()) {
    // 이미지 파일: 드롭한 자리에 놓는다 (#49). PDF 는 기존대로 연다
    const QPointF at = view_->viewport()->mapFrom(this, event->position().toPoint());
    if (auto hit = view_->page_point_at(at)) {
      event->acceptProposedAction();
      const auto [page, pt] = *hit;
      QTimer::singleShot(0, this, [this, path, page, pt] { add_image_file(path, page, pt, true); });
      return;
    }
  }
  if (!path.toLower().endsWith(QStringLiteral(".pdf"))) {
    show_transient(tr("Only PDF files can be opened"));
    return;
  }
  event->acceptProposedAction();
  open_dropped_path(path);
}

void MainWindow::open_dropped_path(const QString& path) {
  // 열기는 다음 이벤트 턴에: open_file 은 인쇄 중이면 모달 확인을 띄우는데, drop 처리 안에서 중첩
  // 이벤트 루프를 돌리면 끌기 원본(macOS Finder·Windows OLE)이 drop 완료를 기다리며 멈춘다 (#27)
  QTimer::singleShot(0, this, [this, path] { open_file(path); });
}

// ---------------------------------------------------------------- 최근 문서 (#338)

void MainWindow::refresh_start_page() {
  if (start_page_ == nullptr) return;
  std::vector<RecentDocument> docs;
  QStringList keep;
  for (RecentEntry& entry : settings_->recent_documents()) {
    keep << entry.path;
    RecentDocument doc;
    doc.thumb = entry.locked ? QImage() : recent_thumbs::load(entry.path);
    doc.entry = std::move(entry);
    docs.push_back(std::move(doc));
  }
  recent_thumbs::prune(keep);
  start_page_->set_documents(std::move(docs));
}

void MainWindow::open_remembered(const QString& path) {
  if (std::optional<OpenRequest> request = remembered_request(path))
    open_request(std::move(*request));
}

std::optional<MainWindow::OpenRequest> MainWindow::remembered_request(const QString& path) {
  BookmarkProvider::Failure failure = BookmarkProvider::Failure::kMissing;
  auto reopened = file_access_->reopen(path, &failure);
  if (reopened) {
    rebuild_recent_menu();  // 옮긴 파일이면 경로가 바뀌었다
    return OpenRequest{reopened->path, {}, std::move(reopened->lease), std::nullopt};
  }
  QMessageBox box(
      QMessageBox::Information, tr("Cannot Open the File"),
      failure == BookmarkProvider::Failure::kDenied
          ? tr("OnPdf no longer has permission to open '%1'.").arg(QFileInfo(path).fileName())
          : tr("'%1' could not be found. It may have been moved, renamed or deleted.")
                .arg(QFileInfo(path).fileName()),
      QMessageBox::NoButton, this);
  box.setObjectName(QStringLiteral("remembered_unavailable"));
  box.setInformativeText(tr("Open it again with File > Open."));
  QPushButton* remove = box.addButton(tr("Remove from List"), QMessageBox::DestructiveRole);
  remove->setObjectName(QStringLiteral("remembered_remove"));
  QPushButton* close = box.addButton(QMessageBox::Close);
  box.setDefaultButton(close);
  box.exec();
  if (box.clickedButton() == remove) {
    settings_->remove_recent(path);
    rebuild_recent_menu();
  }
  return std::nullopt;
}

void MainWindow::record_recent(Tab& tab, const QString& path, bool locked) {
  if (!tab.session.has_document() || path.isEmpty()) return;
  file_access_->remember(path);  // 다른 이름으로 저장한 새 파일도 (#360)
  const engine::DocumentInfo& info = tab.session.handle().info();
  settings_->set_recent_info(path, info.page_count, locked);
  // 열기 암호가 있는 문서는 첫 쪽 그림을 디스크에 남기지 않는다
  if (locked || info.page_sizes.empty()) {
    recent_thumbs::remove(path);
    return;
  }
  const engine::PageSize size = info.page_sizes.front();
  if (size.width <= 0 || size.height <= 0) return;
  // 폭 248px, 아주 긴 쪽은 높이 2배까지
  const double scale =
      std::min(recent_thumbs::kWidth / size.width, 2.0 * recent_thumbs::kWidth / size.height);
  engine::RenderOptions options;
  options.scale = static_cast<float>(scale);
  const std::uint64_t generation = tab.document_generation;
  const TabId id = tab.id;
  UiDispatcher* dispatcher = &dispatcher_;
  QPointer<MainWindow> self(this);
  // 렌더 거절(위험 쪽 #121)·실패·취소는 썸네일 없이 둔다 (자리표시). 결과를 기다리지 않는다
  (void)tab.session.handle().render_page(
      0, options, engine::Priority::kLow,
      [dispatcher, self, generation, id, path](onpdf::Result<onpdf::Bitmap> result) {
        if (!result) return;
        auto shared = std::make_shared<onpdf::Bitmap>(std::move(*result));
        dispatcher->post_to(self, [generation, id, path, shared](MainWindow* window) {
          const Tab* tab = window->find_tab(id);  // 닫았거나 다른 문서를 열었다 (#483)
          if (tab == nullptr || generation != tab->document_generation) return;
          recent_thumbs::save(path, to_qimage(std::move(*shared)));
          if (window->start_page_ != nullptr && window->start_page_->isVisible())
            window->refresh_start_page();
        });
      });
}

}  // namespace onpdf::app

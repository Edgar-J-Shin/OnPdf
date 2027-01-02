#pragma once

// 상단 바 (#323, Figma "메인 편집 화면" ①): 52px 한 줄.
//   [■ OnPdf] [파일 이름]      ⟨ 보기 | 주석 | 편집 | 페이지 ⟩      [● 저장 상태] [기능 검색 ⌘K]
//   [저장] [⋯]
// 신호만 낸다 — MainWindow 를 모른다. 문서가 없으면 작업 탭·저장 상태·저장 버튼을 숨기고
// 오른쪽에 "설정" 을 보인다 (#338).
// "⋯" (메뉴 더 보기)는 메뉴 막대를 숨기는 형태(Windows)에서만 보인다.

#include "design/shell_widgets.h"
#include <QString>
#include <QWidget>

namespace onpdf::app {

// 작업 탭: 화면 구성을 하는 일에 맞춘다 (옛 작업 공간 #301 을 대체)
class DocumentTabBar;

enum class WorkTab { kView, kAnnotate, kEdit, kPages };
inline constexpr int kWorkTabCount = 4;

class TopBar : public QWidget {
  Q_OBJECT
 public:
  explicit TopBar(QWidget* parent = nullptr);

  void set_document(const QString& file_name, const QString& full_path);
  void clear_document();
  [[nodiscard]] bool has_document() const noexcept { return has_document_; }
  void set_save_state(const QString& text, design::StatusChip::Tone tone);
  [[nodiscard]] QString save_state_text() const;
  void set_current_tab(WorkTab tab);
  [[nodiscard]] WorkTab current_tab() const;
  void set_tab_enabled(WorkTab tab, bool enabled);
  void set_compact_menu(bool on);  // "⋯" 버튼 보이기
  void set_save_enabled(bool enabled);
  void set_save_busy(bool busy);
  void set_search_keys(const QString& keys);

  [[nodiscard]] design::TabStrip* work_tabs() const noexcept { return tabs_; }
  [[nodiscard]] design::StatusChip* save_chip() const noexcept { return chip_; }
  [[nodiscard]] design::SearchField* search_field() const noexcept { return search_; }
  [[nodiscard]] design::ShellButton* save_button() const noexcept { return save_; }
  [[nodiscard]] design::ShellButton* menu_button() const noexcept { return menu_; }
  // 문서가 없을 때만 보인다 (#338)
  [[nodiscard]] design::ShellButton* settings_button() const noexcept { return settings_; }
  [[nodiscard]] DocumentTabBar* document_tabs() const noexcept { return document_tabs_; }
  // 지금 탭의 파일 이름 (문서가 없으면 빈 글)
  [[nodiscard]] QString document_title() const;

  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 signals:
  void work_tab_requested(onpdf::app::WorkTab tab);
  void command_search_requested();
  void save_requested();
  void menu_requested(const QPoint& global_pos);
  void settings_requested();  // 버튼 왼쪽 아래 (메뉴를 띄울 자리)

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  bool event(QEvent* event) override;

 private:
  class Logo;
  void update_visibility();
  [[nodiscard]] int required_width(int level) const;
  [[nodiscard]] int right_width(int level, int search_width) const;
  void arrange();  // 폭에 맞춰 저장 상태·로고를 접고 자식을 직접 놓는다 (레이아웃 없음)

  Logo* logo_ = nullptr;
  DocumentTabBar* document_tabs_ = nullptr;
  design::TabStrip* tabs_ = nullptr;
  design::StatusChip* chip_ = nullptr;
  design::SearchField* search_ = nullptr;
  design::ShellButton* save_ = nullptr;
  design::ShellButton* menu_ = nullptr;
  design::ShellButton* settings_ = nullptr;
  bool has_document_ = false;
  bool compact_menu_ = false;
  bool arranging_ = false;
};

}  // namespace onpdf::app

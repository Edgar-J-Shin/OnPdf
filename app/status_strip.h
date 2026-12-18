#pragma once

// 상태 바 내용 (#326, Figma 시안): QStatusBar 는 그대로 두고(임시 메시지 showMessage 유지) 그 안에
// 넣을 두 묶음을 만든다.
//   left()  "페이지 [3] / 12" · 배율 − 100% + · "연속 스크롤" · 문서 통계
//   right() 링크 미리보기 · 현재 도구("… · Esc 선택 도구로") + 작업 탭별 묶음
//     보기: [패널 열기 F4] [전체 화면 F11]      주석: (도구 표시만)
//     편집: 글꼴 대체 경고 · [전후 비교 Ctrl D] · "원본 백업됨"   페이지: "12쪽 · 2쪽 선택됨"
// 쪽 번호 스핀·통계·링크·글꼴 경고·도구 표시는 MainWindow 가 만든 기존 위젯을 받아 자리만 잡는다
// (objectName·동작 그대로).

#include "design/shell_widgets.h"
#include "top_bar.h"
#include <QLabel>
#include <QObject>
#include <QPointer>
#include <QString>
#include <utility>
#include <vector>

class QAction;
class QLabel;
class QSpinBox;
class QWidget;

namespace onpdf::app {

struct StatusStripParts {
  QSpinBox* page_spin = nullptr;
  QLabel* page_total = nullptr;
  QLabel* status = nullptr;
  QLabel* link = nullptr;
  QLabel* font_notice = nullptr;
  QLabel* tool = nullptr;
  QAction* zoom_out = nullptr;
  QAction* zoom_in = nullptr;
  QAction* sidebar = nullptr;
  QAction* full_screen = nullptr;
  QAction* compare = nullptr;
  QAction* thumb_smaller = nullptr;  // 페이지 탭 썸네일 크기 (#336)
  QAction* thumb_larger = nullptr;
};

// 셸 색 역할 하나를 가리킨다. 별칭으로 둔다 — MSVC 는 템플릿 인자 안의 멤버 포인터 표기를
// 해석하지 못한다 (C3083·C2059)
using ShellRoleField = design::Rgba design::ShellRoles::*;

class StatusStrip : public QObject {
  Q_OBJECT
 public:
  StatusStrip(const StatusStripParts& parts, QWidget* parent);

  [[nodiscard]] QWidget* left() const noexcept { return left_; }
  [[nodiscard]] QWidget* right() const noexcept { return right_; }

  void set_work_tab(WorkTab tab);
  [[nodiscard]] WorkTab work_tab() const noexcept { return tab_; }
  void set_zoom(double zoom, bool has_document);
  [[nodiscard]] QString zoom_text() const;
  void set_two_page(bool two_page);  // 배치 글: "연속 스크롤" / "두 쪽 보기"
  [[nodiscard]] QString layout_text() const;
  void set_backup(bool has_backup);                  // 편집 탭 "원본 백업됨"
  void set_page_selection(int pages, int selected);  // 페이지 탭
  [[nodiscard]] QString page_selection_text() const;

  // 탭별 묶음 (테스트용). kPages 까지 4개
  [[nodiscard]] QWidget* group(WorkTab tab) const;
  [[nodiscard]] design::ShellButton* sidebar_button() const noexcept { return sidebar_button_; }

  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void sync_sidebar_text();
  void style_label(QLabel* label, ShellRoleField role);
  void restyle();

  std::vector<std::pair<QPointer<QLabel>, ShellRoleField>> styled_;

  QWidget* left_ = nullptr;
  QWidget* right_ = nullptr;
  QWidget* groups_[kWorkTabCount] = {};
  QLabel* zoom_label_ = nullptr;
  QLabel* layout_label_ = nullptr;
  QLabel* backup_label_ = nullptr;
  QLabel* selection_label_ = nullptr;
  design::ShellButton* sidebar_button_ = nullptr;
  QAction* sidebar_action_ = nullptr;
  WorkTab tab_ = WorkTab::kView;
  bool has_backup_ = false;
};

}  // namespace onpdf::app

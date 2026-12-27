#pragma once

// 보기 플로팅 바 (#326, Figma 시안 보기 탭): 문서 아래 가운데에 뜨는 다크 막대 —
// 축소 · 배율(누르면 배율 목록) · 확대 │ 너비 맞춤 · 한 쪽 · 두 쪽 │ 읽기 모드 · 어두운 종이.
// 문서 보기 viewport 의 자식이라 포커스를 빼앗지 않는다(자리 잡기는 MainWindow). 버튼은 보기
// 메뉴의 QAction 을 그대로 따라가므로(ShellButton::set_action) 활성·체크가 메뉴와 늘 같다.
// 좁으면 1단계에서 읽기 모드·어두운 종이를 뺀다(메뉴에 있으므로 "⋯" 는 두지 않는다).

#include "floating_bar.h"
#include <QList>

class QAction;
class QMenu;

namespace onpdf::app {

struct ViewControlActions {
  QAction* zoom_out = nullptr;
  QAction* zoom_in = nullptr;
  QAction* fit_width = nullptr;
  QAction* one_page = nullptr;
  QAction* two_page = nullptr;
  QAction* reading_mode = nullptr;
  QAction* dark_paper = nullptr;
  QAction* snapshot = nullptr;  // 영역을 그림으로 복사 (#395, 도구 동작)
};

class ViewControlBar : public FloatingBar {
  Q_OBJECT
 public:
  explicit ViewControlBar(const ViewControlActions& actions, QWidget* parent = nullptr);

  // 배율 표시 ("125%"). has_document 가 거짓이면 배율 버튼을 끄고 "—" 를 보인다
  void set_zoom(double zoom, bool has_document);
  [[nodiscard]] QString zoom_text() const;
  [[nodiscard]] design::ShellButton* zoom_button() const noexcept { return zoom_button_; }
  [[nodiscard]] QMenu* zoom_menu() const noexcept { return zoom_menu_; }
  // 동작에 묶인 버튼 (없으면 nullptr)
  [[nodiscard]] design::ShellButton* button_for(const QAction* action) const;

  [[nodiscard]] int required_width(int level) const { return size_at(level).width(); }

  // 배율 목록 (1.0 = 100%)
  [[nodiscard]] static const QList<double>& presets();

 signals:
  void zoom_requested(double zoom);

 private:
  design::ShellButton* add(QAction* action, const QString& label, int group, int hide_from = 0);

  QList<design::ShellButton*> buttons_;
  design::ShellButton* zoom_button_ = nullptr;
  QMenu* zoom_menu_ = nullptr;
};

}  // namespace onpdf::app

#pragma once

// 보기 조절 막대 (UX 개선 계획 2단계, docs/ux-improvement-plan.md). 상태 막대 오른쪽에 축소·배율·
// 확대·폭 맞춤·쪽 맞춤·전체 화면 버튼을 둔다. 버튼은 보기 메뉴의 QAction 을 그대로 쓰므로
// (setDefaultAction) 단축키·활성 상태·체크 상태가 메뉴와 늘 같다. 배율 버튼은 누르면 자주 쓰는
// 배율 목록을 펼친다. 네이티브 QToolButton 만 쓴다 (stylesheet 없음).

#include <QWidget>

class QAction;
class QToolButton;

namespace onpdf::app {

struct ViewControlActions {
  QAction* zoom_out = nullptr;
  QAction* zoom_in = nullptr;
  QAction* fit_width = nullptr;
  QAction* fit_page = nullptr;
  QAction* full_screen = nullptr;
};

class ViewControlBar : public QWidget {
  Q_OBJECT

 public:
  explicit ViewControlBar(const ViewControlActions& actions, QWidget* parent = nullptr);

  // 배율 표시 ("125%"). has_document 가 거짓이면 배율 버튼을 끄고 "—" 를 보인다
  void set_zoom(double zoom, bool has_document);

  [[nodiscard]] QString zoom_text() const;
  [[nodiscard]] QToolButton* zoom_button() const noexcept { return zoom_button_; }

  // 배율 목록 (1.0 = 100%)
  [[nodiscard]] static const QList<double>& presets();

 signals:
  void zoom_requested(double zoom);

 private:
  QToolButton* add_action_button(QAction* action);

  QToolButton* zoom_button_ = nullptr;
};

}  // namespace onpdf::app

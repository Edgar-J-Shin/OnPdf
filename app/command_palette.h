#pragma once

// 명령 팔레트 (UX 개선 계획 1번, docs/ux-improvement-plan.md). Ctrl+K / ⌘K 로 열어 메뉴 막대와 도구
// 막대의 동작을 이름으로 찾아 실행한다. 한글 초성·띄어쓰기 무시·부분 연속 일치(command_match.h).
// 네이티브 QDialog·QLineEdit·QTreeWidget 만 쓴다 (stylesheet 없음).
//
// 입력창에서 위·아래로 고르고 Enter 로 실행, Esc 로 닫는다. 비활성 동작은 흐리게 보이고 실행하지
// 않는다. 동작은 창이 닫힌 뒤 다음 이벤트 루프에서 trigger 한다 — 동작이 대화상자를 열어도 팔레트와
// 겹치지 않는다.

#include <QDialog>
#include <QList>
#include <QPointer>
#include <QString>

class QAction;
class QLabel;
class QLineEdit;
class QMenuBar;
class QToolBar;
class QTreeWidget;

namespace onpdf::app {

struct PaletteCommand {
  QPointer<QAction> action;
  QString label;  // 니모닉 '&' 를 뺀 이름
  QString path;   // 메뉴 경로 ("Page › Rotate Right" 의 "Page"), 도구 막대면 그 제목
};

// 메뉴 막대(하위 메뉴 포함)와 도구 막대의 동작을 화면 순서대로 모은다. 분리선·하위 메뉴 자체·
// 보이지 않는 동작·이름 없는 동작은 빼고, 같은 QAction 은 처음 나온 자리 하나만 둔다.
[[nodiscard]] QList<PaletteCommand> collect_commands(const QMenuBar& menu_bar,
                                                     const QList<QToolBar*>& toolbars);

// "Rotate &Right" → "Rotate Right", "Headers && Watermark" → "Headers & Watermark"
[[nodiscard]] QString strip_mnemonic(const QString& text);

class CommandPalette : public QDialog {
  Q_OBJECT
 public:
  explicit CommandPalette(QList<PaletteCommand> commands, QWidget* parent = nullptr);

  [[nodiscard]] QLineEdit* line_edit() const noexcept { return edit_; }
  [[nodiscard]] QTreeWidget* list() const noexcept { return list_; }

  // 지금 고른 줄의 동작을 실행하고 닫는다. 고른 줄이 없거나 비활성이면 false (창은 그대로)
  bool run_current();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void refilter(const QString& query);
  void move_selection(int delta);

  QList<PaletteCommand> commands_;
  QLineEdit* edit_ = nullptr;
  QTreeWidget* list_ = nullptr;
  QLabel* empty_ = nullptr;
};

}  // namespace onpdf::app

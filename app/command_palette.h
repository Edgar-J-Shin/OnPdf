#pragma once

// 명령 팔레트 (UX 개선 계획 1번, 시안 모양은 #328). Ctrl+K / ⌘K 로 열어 메뉴 막대와 도구 막대의
// 동작을 이름으로 찾아 실행한다. 한글 초성·띄어쓰기 무시·부분 연속 일치(command_match.h).
//
// 위: 입력칸 + "초성 검색" 표시, 가운데: 구역("최근 사용"·"명령")으로 나눈 두 줄 항목, 아래: 키
// 안내. 바탕·선·항목은 design::current().shell 로 그리고 stylesheet 는 쓰지 않는다. 창 틀은
// 네이티브다.
//
// 입력창에서 위·아래로 고르고 Enter 로 실행, Esc 로 닫는다. 비활성 동작은 흐리게 보이고 실행하지
// 않는다. 동작은 창이 닫힌 뒤 다음 이벤트 루프에서 trigger 한다 — 동작이 대화상자를 열어도 팔레트와
// 겹치지 않는다. 최근 사용은 **이 팔레트에서 실행한** 고정 명령(objectName 이 있는 것)만이다.

#include <QDialog>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>

class QAction;
class QLabel;
class QLineEdit;
class QListView;
class QMenuBar;
class QToolBar;

namespace onpdf::app {

struct PaletteCommand {
  QPointer<QAction> action;
  QString id;     // objectName — 최근 사용의 열쇠. 비면(최근 파일 등) 기억하지 않는다
  QString label;  // 니모닉 '&' 를 뺀 이름
  QString path;   // 메뉴 경로 ("Page › Rotate Right" 의 "Page"), 도구 막대면 그 제목
  QString hint;  // 둘째 줄: 비활성이면 그 이유(statusTip), 아니면 kPaletteHintProperty, 없으면 경로
};

// 동작의 팔레트 설명 (QAction 동적 속성). statusTip 은 권한이 없을 때 이유로 덮이므로 따로 둔다
inline constexpr const char* kPaletteHintProperty = "palette_hint";

// 메뉴 막대(하위 메뉴 포함)와 도구 막대의 동작을 화면 순서대로 모은다. 분리선·하위 메뉴 자체·
// 보이지 않는 동작·이름 없는 동작은 빼고, 같은 QAction 은 처음 나온 자리 하나만 둔다.
[[nodiscard]] QList<PaletteCommand> collect_commands(const QMenuBar& menu_bar,
                                                     const QList<QToolBar*>& toolbars);

// "Rotate &Right" → "Rotate Right", "Headers && Watermark" → "Headers & Watermark",
// "열기(&O)..." → "열기..."
[[nodiscard]] QString strip_mnemonic(const QString& text);

class PaletteModel;

class CommandPalette : public QDialog {
  Q_OBJECT
 public:
  // 목록 행의 역할 (테스트용). DisplayRole 은 이름 또는 구역 제목
  enum Role {
    kIsCommandRole = Qt::UserRole + 1,  // bool — false 면 구역 제목
    kHintRole,
    kShortcutRole,
  };
  static constexpr int kMaxShownRecent = 5;

  explicit CommandPalette(QList<PaletteCommand> commands, const QStringList& recent_ids = {},
                          QWidget* parent = nullptr);

  [[nodiscard]] QLineEdit* line_edit() const noexcept { return edit_; }
  [[nodiscard]] QListView* list() const noexcept { return list_; }
  [[nodiscard]] QLabel* initials_badge() const noexcept { return badge_; }

  // 지금 고른 줄의 동작을 실행하고 닫는다. 고른 줄이 없거나 비활성이면 false (창은 그대로)
  bool run_current();

 signals:
  void command_run(const QString& id);  // 실행하기로 했다 (id 는 objectName, 비었을 수 있다)

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void showEvent(QShowEvent* event) override;

 private:
  void refilter(const QString& query);
  void move_selection(int delta);
  void show_from_top();

  QList<PaletteCommand> commands_;
  QList<int> recent_;  // commands_ 의 인덱스, 최근이 앞
  QLineEdit* edit_ = nullptr;
  QLabel* badge_ = nullptr;
  QListView* list_ = nullptr;
  PaletteModel* model_ = nullptr;
  QLabel* empty_ = nullptr;
  QWidget* header_ = nullptr;
  QLabel* footer_ = nullptr;
};

}  // namespace onpdf::app

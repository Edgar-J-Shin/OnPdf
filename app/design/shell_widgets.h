#pragma once

// 셸 위젯 (#323): Figma 시안 "OnPDF UI/UX 제안" 대로 앱이 QPainter 로 직접 그리는 창 틀 조각.
// 색·치수·상태는 전부 design::current() 의 shell 토큰과 resolve_button 결정표에서 온다 —
// stylesheet 를 쓰지 않는다. 대화상자·메뉴·입력칸 같은 네이티브 컨트롤은 여기서 다시 만들지 않는다
// (docs/design-system.md "셸 위젯").
//
//   TabStrip      세그먼트(작업 탭)·알약(패널 탭) 묶음. 항목은 QAbstractButton 이라 테스트·
//                 스크린리더·포커스가 표준 경로를 탄다. 좌우 화살표로 이동
//   ShellButton   주요·고스트·다크·도구 버튼 (글자 또는 글리프)
//   SearchField   입력칸처럼 보이는 버튼 (안내 글 + 단축키 배지) — 실제 입력은 명령 팔레트
//   StatusChip    점 + 글 (저장 안 됨 = 경고, 저장됨 = 좋음)

#include "design/components.h"
#include "design/theme.h"
#include <QAbstractButton>
#include <QList>
#include <QMenu>
#include <QPointer>
#include <QString>
#include <QWidget>
#include <optional>

class QAction;
class QHBoxLayout;

namespace onpdf::app::design {

// 마우스 올림을 직접 기억하는 버튼 바탕 (offscreen 테스트에서 underMouse 는 결정적이지 않다)
class ShellButtonBase : public QAbstractButton {
  Q_OBJECT
 public:
  explicit ShellButtonBase(QWidget* parent = nullptr);
  [[nodiscard]] bool hovered() const noexcept { return hovered_; }
  // 지금 상태 (테스트가 resolve_button 결과와 맞춰 본다)
  [[nodiscard]] ButtonState button_state() const;

 protected:
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void changeEvent(QEvent* event) override;
  [[nodiscard]] virtual bool busy() const { return false; }

 private:
  bool hovered_ = false;
};

class TabStripItem : public ShellButtonBase {
  Q_OBJECT
 public:
  TabStripItem(const QString& text, ShellVariant variant, QWidget* parent);
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void nextCheckState() override {}  // 선택은 TabStrip 이 정한다
  void keyPressEvent(QKeyEvent* event) override;

 private:
  ShellVariant variant_;
};

class TabStrip : public QWidget {
  Q_OBJECT
 public:
  enum class Style { kSegment, kPill };
  explicit TabStrip(Style style, QWidget* parent = nullptr);

  // 항목을 끝에 더한다. object_name 은 항목 버튼의 objectName
  int add_tab(const QString& text, const QString& object_name);
  [[nodiscard]] int count() const noexcept { return static_cast<int>(items_.size()); }
  [[nodiscard]] int current() const noexcept { return current_; }
  [[nodiscard]] TabStripItem* item(int index) const { return items_.value(index); }
  // 신호 없이 고른다 (-1 = 선택 없음)
  void set_current(int index);
  void set_tab_enabled(int index, bool enabled);
  // 키보드: 선택 항목에서 delta 만큼 옆의 켜진 항목으로 (사용자 조작 — current_changed)
  void step(int delta);

 signals:
  void current_changed(int index);  // 사용자가 다른 항목을 골랐다
  void reselected(int index);       // 이미 고른 항목을 다시 눌렀다 (패널 접기)

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  void activate(int index);
  void sync_focus_policy();

  Style style_;
  QHBoxLayout* row_ = nullptr;
  QList<TabStripItem*> items_;
  int current_ = -1;
};

class ShellButton : public ShellButtonBase {
  Q_OBJECT
 public:
  enum class Variant { kPrimary, kGhost, kDark, kTool };
  explicit ShellButton(Variant variant, const QString& text = {}, QWidget* parent = nullptr);

  void set_glyph(std::optional<Glyph> glyph);
  // 처리 중 (주요 버튼): 옅은 색으로 그리고 누름을 무시한다
  void set_busy(bool busy);
  [[nodiscard]] bool is_busy() const noexcept { return busy_; }
  // QAction 을 따라간다 (#326): 글(니모닉 & 제거 — text 를 주면 그 글)·툴팁·활성·체크가 동작과 늘
  // 같고, 누르면 동작을 실행한다. 체크 상태는 버튼이 스스로 바꾸지 않는다
  void set_action(QAction* action, const QString& text = {});
  [[nodiscard]] QAction* action() const { return action_; }
  // 켜져 있을 때 누르면 action() 대신 이것을 실행한다 — 켜진 도구를 다시 누르면 선택 도구로 (#330)
  void set_off_action(QAction* action) { off_action_ = action; }
  // 펼침 목록 (#330): 글 뒤에 화살표를 그리고, 누르면 목록을 버튼 아래에 편다. 동작이 하위 메뉴를
  // 가졌으면 set_action 이 그 메뉴를 쓴다. 메뉴는 소유하지 않는다
  void set_menu(QMenu* menu);
  [[nodiscard]] QMenu* menu() const { return menu_; }
  // 글 앞(글이 없으면 가운데)의 색 동그라미 — 지금 색. 글 없는 색 버튼은 켜지면 테두리로 감싼다
  void set_swatch(std::optional<engine::Color> color);
  [[nodiscard]] std::optional<engine::Color> swatch() const { return swatch_; }
  // 글 대신 글리프만 (좁은 도구 줄). 글리프가 없으면 그대로 글을 그린다
  void set_icon_only(bool on);
  [[nodiscard]] bool icon_only() const noexcept { return icon_only_; }
  void set_danger(bool on);  // 되돌리기 어려운 동작 (다크 막대의 삭제)
  void set_raised(bool on);  // 값을 고르는 칸처럼 바탕을 깐다 (다크 막대의 크기)
  // 글 뒤에 흐리게 붙는 단축키 ("패널 열기  F4")
  void set_key_text(const QString& keys);
  [[nodiscard]] QString key_text() const { return key_text_; }
  // 작은 크기 (상태 바): 칩 글꼴·칩 여백
  void set_small(bool small);
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void paintEvent(QPaintEvent* event) override;
  [[nodiscard]] bool hitButton(const QPoint& pos) const override;
  void keyPressEvent(QKeyEvent* event) override;
  [[nodiscard]] bool busy() const override { return busy_; }
  void nextCheckState() override;

 private:
  [[nodiscard]] ShellVariant shell_variant() const;
  [[nodiscard]] QFont label_font() const;
  void sync_action();
  void popup_menu();
  [[nodiscard]] QString label() const;  // 그릴 글 (icon_only 면 비어 있다)
  Variant variant_;
  std::optional<Glyph> glyph_;
  QPointer<QAction> action_;
  QPointer<QAction> off_action_;
  QPointer<QMenu> menu_;
  std::optional<engine::Color> swatch_;
  QString action_text_;  // 비어 있으면 동작의 글
  QString key_text_;
  bool busy_ = false;
  bool small_ = false;
  bool icon_only_ = false;
  bool danger_ = false;
  bool raised_ = false;
};

class SearchField : public ShellButtonBase {
  Q_OBJECT
 public:
  explicit SearchField(QWidget* parent = nullptr);
  void set_placeholder(const QString& text);
  void set_key_text(const QString& keys);  // 배지 ("Ctrl+K" / "⌘K")
  [[nodiscard]] QString key_text() const { return keys_; }
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  [[nodiscard]] QSize badge_size() const;
  QString keys_;
};

class StatusChip : public QWidget {
  Q_OBJECT
 public:
  enum class Tone { kNeutral, kWarn, kGood };
  explicit StatusChip(QWidget* parent = nullptr);
  void set(const QString& text, Tone tone);
  // 좁은 창: 점만 그리고 글은 툴팁으로 (kNeutral 은 점이 없어 접지 않는다)
  void set_compact(bool compact);
  [[nodiscard]] bool compact() const noexcept { return compact_; }
  // 접었을 때·폈을 때의 폭 (상단 바가 어느 쪽이 들어가는지 잰다)
  [[nodiscard]] int width_for(bool compact) const;
  [[nodiscard]] QString text() const { return text_; }
  [[nodiscard]] Tone tone() const noexcept { return tone_; }
  [[nodiscard]] QSize sizeHint() const override;
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  QString text_;
  Tone tone_ = Tone::kNeutral;
  bool compact_ = false;
};

}  // namespace onpdf::app::design

#include "top_bar.h"

#include "design/platform.h"
#include <QEvent>
#include <QFontMetrics>
#include <QPainter>
#include <algorithm>

namespace onpdf::app {

// 로고: brand 색 둥근 사각형 + "OnPdf" (이미지 자산 없음)
class TopBar::Logo : public QWidget {
 public:
  explicit Logo(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("top_bar_logo"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setAccessibleName(name());
  }
  // 좁은 창: 사각형만
  void set_compact(bool compact) {
    if (compact_ == compact) return;
    compact_ = compact;
    updateGeometry();
    update();
  }
  [[nodiscard]] int width_for(bool compact) const {
    const design::Theme& t = design::current();
    const design::ShellMetrics& m = t.shell_metrics;
    if (compact) return m.logo_mark;
    const QFontMetrics fm(design::shell_font(t.shell_type.logo, font()));
    return m.logo_mark + m.logo_gap + fm.horizontalAdvance(name());
  }
  [[nodiscard]] QSize sizeHint() const override {
    const design::Theme& t = design::current();
    const QFontMetrics fm(design::shell_font(t.shell_type.logo, font()));
    return {width_for(compact_), std::max(t.shell_metrics.logo_mark, fm.height())};
  }
  [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  void paintEvent(QPaintEvent*) override {
    const design::Theme& t = design::current();
    const design::ShellMetrics& m = t.shell_metrics;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(design::to_qcolor(t.shell.brand));
    const QRectF mark(0, (height() - m.logo_mark) / 2.0, m.logo_mark, m.logo_mark);
    p.drawRoundedRect(mark, m.logo_mark_radius, m.logo_mark_radius);
    if (compact_) return;
    p.setFont(design::shell_font(t.shell_type.logo, font()));
    p.setPen(design::to_qcolor(t.shell.text));
    p.drawText(QRectF(m.logo_mark + m.logo_gap, 0, width(), height()),
               Qt::AlignVCenter | Qt::AlignLeft, name());
  }

 private:
  static QString name() {
    return QString::fromUtf8(design::kAppName.data(),
                             static_cast<qsizetype>(design::kAppName.size()));
  }
  bool compact_ = false;
};

// 파일 이름: 좁으면 가운데 말줄임 (확장자가 남는다). 툴팁 = 전체 경로
class TopBar::Title : public QWidget {
 public:
  explicit Title(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("document_title"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  }
  void set_text(const QString& text) {
    text_ = text;
    setAccessibleName(text);
    updateGeometry();
    update();
  }
  [[nodiscard]] const QString& text() const noexcept { return text_; }
  [[nodiscard]] QSize sizeHint() const override {
    const QFontMetrics fm(text_font());
    return {fm.horizontalAdvance(text_), fm.height()};
  }
  [[nodiscard]] QSize minimumSizeHint() const override {
    return {0, QFontMetrics(text_font()).height()};  // 좁으면 말줄임되다 사라진다
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (text_.isEmpty()) return;
    QPainter p(this);
    const QFont f = text_font();
    p.setFont(f);
    p.setPen(design::to_qcolor(design::current().shell.text));
    p.drawText(rect(), Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(f).elidedText(text_, Qt::ElideMiddle, width()));
  }

 private:
  [[nodiscard]] QFont text_font() const {
    return design::shell_font(design::current().shell_type.tab, font());
  }
  QString text_;
};

TopBar::TopBar(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("top_bar"));
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

  // 자식은 레이아웃 없이 arrange() 가 직접 놓는다 — 가운데 탭 + 양쪽 묶음을 중첩 레이아웃으로 짜면
  // 실제 최소 폭이 선언한 최소 폭보다 커져, 좁은 창에서 검색 칸이 최소 폭 아래로 눌렸다 (#324)
  logo_ = new Logo(this);
  title_ = new Title(this);

  tabs_ = new design::TabStrip(design::TabStrip::Style::kSegment, this);
  tabs_->setObjectName(QStringLiteral("work_tabs"));
  tabs_->setAccessibleName(tr("Work tabs"));
  tabs_->add_tab(tr("View"), QStringLiteral("work_tab_view"));
  tabs_->add_tab(tr("Annotate"), QStringLiteral("work_tab_annotate"));
  tabs_->add_tab(tr("Edit"), QStringLiteral("work_tab_edit"));
  tabs_->add_tab(tr("Pages"), QStringLiteral("work_tab_pages"));
  tabs_->set_current(0);
  connect(tabs_, &design::TabStrip::current_changed, this,
          [this](int index) { emit work_tab_requested(static_cast<WorkTab>(index)); });

  chip_ = new design::StatusChip(this);
  chip_->setObjectName(QStringLiteral("save_state"));
  search_ = new design::SearchField(this);
  search_->setObjectName(QStringLiteral("command_search"));
  search_->set_placeholder(tr("What do you want to do? Search features"));
  search_->set_key_text(design::shortcut_text(design::shortcut(design::Shortcut::kCommandPalette)));
  connect(search_, &QAbstractButton::clicked, this, &TopBar::command_search_requested);
  save_ = new design::ShellButton(design::ShellButton::Variant::kPrimary, tr("Save"), this);
  save_->setObjectName(QStringLiteral("top_save"));
  connect(save_, &QAbstractButton::clicked, this, &TopBar::save_requested);
  menu_ = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), this);
  menu_->setObjectName(QStringLiteral("menu_button"));
  menu_->set_glyph(design::Glyph::kMore);
  menu_->setAccessibleName(tr("More menus"));
  menu_->setToolTip(tr("More menus"));
  connect(menu_, &QAbstractButton::clicked, this,
          [this] { emit menu_requested(menu_->mapToGlobal(QPoint(0, menu_->height()))); });
  // 문서가 없을 때 오른쪽 위 "설정" (시작 화면 시안 8:320, #338)
  settings_ = new design::ShellButton(design::ShellButton::Variant::kGhost, tr("Settings"), this);
  settings_->setObjectName(QStringLiteral("top_settings"));
  connect(settings_, &QAbstractButton::clicked, this, &TopBar::settings_requested);
  update_visibility();
}

void TopBar::set_document(const QString& file_name, const QString& full_path) {
  has_document_ = true;
  title_->set_text(file_name);
  title_->setToolTip(full_path);
  update_visibility();
}

void TopBar::clear_document() {
  has_document_ = false;
  title_->set_text(QString());
  title_->setToolTip(QString());
  chip_->set(QString(), design::StatusChip::Tone::kNeutral);
  update_visibility();
}

void TopBar::set_save_state(const QString& text, design::StatusChip::Tone tone) {
  chip_->set(text, tone);
  update_visibility();
}

QString TopBar::save_state_text() const {
  return chip_->text();
}

void TopBar::set_current_tab(WorkTab tab) {
  tabs_->set_current(static_cast<int>(tab));
}

WorkTab TopBar::current_tab() const {
  return static_cast<WorkTab>(std::max(0, tabs_->current()));
}

void TopBar::set_tab_enabled(WorkTab tab, bool enabled) {
  tabs_->set_tab_enabled(static_cast<int>(tab), enabled);
}

void TopBar::set_compact_menu(bool on) {
  compact_menu_ = on;
  update_visibility();
}

void TopBar::set_save_enabled(bool enabled) {
  save_->setEnabled(enabled);
}

void TopBar::set_save_busy(bool busy) {
  save_->set_busy(busy);
}

void TopBar::set_search_keys(const QString& keys) {
  search_->set_key_text(keys);
}

QString TopBar::document_title() const {
  return title_->text();
}

QSize TopBar::sizeHint() const {
  return {required_width(0) + title_->sizeHint().width() +
              (search_->sizeHint().width() - search_->minimumSizeHint().width()),
          design::current().shell_metrics.top_bar_height};
}

QSize TopBar::minimumSizeHint() const {
  // 가장 접힌 모습의 폭 — 상단 바가 창 최소 폭을 밀어내지 않게
  return {required_width(2), design::current().shell_metrics.top_bar_height};
}

// 오른쪽 묶음(저장 상태·검색·저장·메뉴)의 폭. 검색 칸은 search_width 로
int TopBar::right_width(int level, int search_width) const {
  const int gap = design::current().shell_metrics.top_bar_gap;
  int w = search_width;
  if (has_document_ && !chip_->text().isEmpty()) w += chip_->width_for(level >= 1) + gap;
  if (has_document_) w += gap + save_->sizeHint().width();
  // "설정" 은 가장 접힌 단계(2)에서 숨긴다 — 창 최소 폭을 밀어내지 않게 (메뉴 > 환경설정)
  if (!has_document_ && level < 2) w += gap + settings_->sizeHint().width();
  if (compact_menu_) w += gap + menu_->sizeHint().width();
  return w;
}

// level 0 = 전부, 1 = 저장 상태는 점만, 2 = 로고도 사각형만. 파일 이름·검색 글은 그 전에 줄어든다
int TopBar::required_width(int level) const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = 2 * m.top_bar_padding + logo_->width_for(level >= 2) + m.top_bar_gap;  // + 파일 이름(0)
  if (has_document_) w += tabs_->sizeHint().width() + m.top_bar_gap;
  return w + right_width(level, search_->minimumSizeHint().width());
}

// 폭에 맞춰 저장 상태·로고를 접고 자식을 놓는다: 로고·파일 이름 | 탭(창 가운데, 밀리면 옆으로) |
// 오른쪽 묶음
void TopBar::arrange() {
  if (arranging_) return;
  arranging_ = true;
  const design::ShellMetrics& m = design::current().shell_metrics;
  int level = 0;
  while (level < 2 && required_width(level) > width()) ++level;
  chip_->set_compact(level >= 1);
  logo_->set_compact(level >= 2);

  const int gap = m.top_bar_gap;
  const auto place = [this](QWidget* w, int x, int wd) {
    const int h = std::min(height(), w->sizeHint().height());
    w->setGeometry(x, (height() - h) / 2, std::max(0, wd), h);
  };
  const int logo_w = logo_->width_for(level >= 2);
  place(logo_, m.top_bar_padding, logo_w);
  const int content_left = m.top_bar_padding + logo_w + gap;
  const int content_right = width() - m.top_bar_padding;
  const int search_min = search_->minimumSizeHint().width();

  int right_space = content_right - content_left;  // 오른쪽 묶음이 쓸 수 있는 폭
  if (has_document_) {
    const int tabs_w = tabs_->sizeHint().width();
    const int lo = content_left;
    const int hi = content_right - right_width(level, search_min) - gap - tabs_w;
    const int tabs_x = std::max(lo, std::min((width() - tabs_w) / 2, hi));
    place(tabs_, tabs_x, tabs_w);
    place(title_, content_left, std::min(title_->sizeHint().width(), tabs_x - gap - content_left));
    right_space = content_right - (tabs_x + tabs_w + gap);
  } else {
    place(title_, content_left, 0);
  }
  const int search_w = std::clamp(right_space - right_width(level, 0), search_min,
                                  std::max(search_min, search_->sizeHint().width()));
  int x = content_right;  // 오른쪽 끝부터
  if (compact_menu_) {
    x -= menu_->sizeHint().width();
    place(menu_, x, menu_->sizeHint().width());
    x -= gap;
  }
  if (has_document_) {
    x -= save_->sizeHint().width();
    place(save_, x, save_->sizeHint().width());
    x -= gap;
  } else if (level < 2) {
    x -= settings_->sizeHint().width();
    place(settings_, x, settings_->sizeHint().width());
    x -= gap;
  }
  settings_->setVisible(!has_document_ && level < 2);
  x -= search_w;
  place(search_, x, search_w);
  if (has_document_ && !chip_->text().isEmpty()) {
    const int chip_w = chip_->width_for(level >= 1);
    place(chip_, x - gap - chip_w, chip_w);
  }
  arranging_ = false;
}

void TopBar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  arrange();
}

// 자식의 updateGeometry(글·글꼴·접힘 변화)는 레이아웃이 없는 부모에 LayoutRequest 로 온다
bool TopBar::event(QEvent* event) {
  if (event->type() == QEvent::LayoutRequest || event->type() == QEvent::FontChange ||
      event->type() == QEvent::StyleChange) {
    updateGeometry();
    arrange();
  }
  return QWidget::event(event);
}

void TopBar::update_visibility() {
  tabs_->setVisible(has_document_);
  title_->setVisible(has_document_);
  chip_->setVisible(has_document_ && !chip_->text().isEmpty());
  save_->setVisible(has_document_);
  menu_->setVisible(compact_menu_);
  updateGeometry();
  arrange();
}

void TopBar::paintEvent(QPaintEvent*) {
  const design::Theme& t = design::current();
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(t.shell.surface));
  p.fillRect(QRect(0, height() - 1, width(), 1), design::to_qcolor(t.shell.line));
}

}  // namespace onpdf::app

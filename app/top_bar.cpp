#include "top_bar.h"

#include "design/platform.h"
#include <QFontMetrics>
#include <QHBoxLayout>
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
  const design::ShellMetrics& m = design::current().shell_metrics;

  auto* row = new QHBoxLayout(this);
  row->setContentsMargins(m.top_bar_padding, 0, m.top_bar_padding, 0);
  row->setSpacing(m.top_bar_gap);

  // 왼쪽·오른쪽 묶음에 같은 늘임을 줘 작업 탭이 창 가운데에 온다
  auto* left = new QWidget(this);
  auto* left_row = new QHBoxLayout(left);
  left_row->setContentsMargins(0, 0, 0, 0);
  left_row->setSpacing(m.top_bar_gap);
  logo_ = new Logo(left);
  title_ = new Title(left);
  left_row->addWidget(logo_);
  left_row->addWidget(title_, 1);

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

  auto* right = new QWidget(this);
  auto* right_row = new QHBoxLayout(right);
  right_row->setContentsMargins(0, 0, 0, 0);
  right_row->setSpacing(m.top_bar_gap);
  chip_ = new design::StatusChip(right);
  chip_->setObjectName(QStringLiteral("save_state"));
  search_ = new design::SearchField(right);
  search_->setObjectName(QStringLiteral("command_search"));
  search_->set_placeholder(tr("What do you want to do? Search features"));
  search_->set_key_text(design::shortcut_text(design::shortcut(design::Shortcut::kCommandPalette)));
  connect(search_, &QAbstractButton::clicked, this, &TopBar::command_search_requested);
  save_ = new design::ShellButton(design::ShellButton::Variant::kPrimary, tr("Save"), right);
  save_->setObjectName(QStringLiteral("top_save"));
  connect(save_, &QAbstractButton::clicked, this, &TopBar::save_requested);
  menu_ = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), right);
  menu_->setObjectName(QStringLiteral("menu_button"));
  menu_->set_glyph(design::Glyph::kMore);
  menu_->setAccessibleName(tr("More menus"));
  menu_->setToolTip(tr("More menus"));
  connect(menu_, &QAbstractButton::clicked, this,
          [this] { emit menu_requested(menu_->mapToGlobal(QPoint(0, menu_->height()))); });
  right_row->addStretch(1);
  right_row->addWidget(chip_);
  right_row->addWidget(search_);
  right_row->addWidget(save_);
  right_row->addWidget(menu_);

  row->addWidget(left, 1);
  row->addWidget(tabs_, 0, Qt::AlignVCenter);
  row->addWidget(right, 1);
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
  return {QWidget::sizeHint().width(), design::current().shell_metrics.top_bar_height};
}

QSize TopBar::minimumSizeHint() const {
  // 가장 접힌 모습의 폭 — 상단 바가 창 최소 폭을 밀어내지 않게
  return {required_width(2), design::current().shell_metrics.top_bar_height};
}

// level 0 = 전부, 1 = 저장 상태는 점만, 2 = 로고도 사각형만. 파일 이름·검색 글은 그 전에 줄어든다
int TopBar::required_width(int level) const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = 2 * m.top_bar_padding + logo_->width_for(level >= 2) + m.top_bar_gap;  // + 파일 이름(0)
  if (has_document_) w += m.top_bar_gap + tabs_->sizeHint().width();
  w += m.top_bar_gap + search_->minimumSizeHint().width();
  if (has_document_ && !chip_->text().isEmpty()) w += chip_->width_for(level >= 1) + m.top_bar_gap;
  if (has_document_) w += m.top_bar_gap + save_->sizeHint().width();
  if (compact_menu_) w += m.top_bar_gap + menu_->sizeHint().width();
  return w;
}

void TopBar::fit_to_width() {
  int level = 0;
  while (level < 2 && required_width(level) > width()) ++level;
  chip_->set_compact(level >= 1);
  logo_->set_compact(level >= 2);
}

void TopBar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  fit_to_width();
}

void TopBar::update_visibility() {
  tabs_->setVisible(has_document_);
  chip_->setVisible(has_document_ && !chip_->text().isEmpty());
  save_->setVisible(has_document_);
  menu_->setVisible(compact_menu_);
  updateGeometry();
  fit_to_width();
}

void TopBar::paintEvent(QPaintEvent*) {
  const design::Theme& t = design::current();
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(t.shell.surface));
  p.fillRect(QRect(0, height() - 1, width(), 1), design::to_qcolor(t.shell.line));
}

}  // namespace onpdf::app

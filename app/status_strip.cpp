#include "status_strip.h"

#include "design/platform.h"
#include "design/theme.h"
#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QSpinBox>
#include <QWidget>
#include <cmath>

namespace onpdf::app {

namespace {

void color_label(QLabel* label, const design::Rgba& color) {
  QPalette pal = label->palette();
  pal.setColor(QPalette::WindowText, design::to_qcolor(color));
  label->setPalette(pal);
}

QHBoxLayout* row_of(QWidget* host) {
  auto* row = new QHBoxLayout(host);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(design::space::kM);
  return row;
}

design::ShellButton* action_button(QAction* action, const QString& label, QWidget* parent) {
  auto* button = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), parent);
  button->set_small(true);
  button->setFocusPolicy(Qt::TabFocus);
  if (action != nullptr) {
    button->set_action(action, label);
    button->setObjectName(QStringLiteral("status_") + action->objectName());
    if (!action->shortcut().isEmpty())
      button->set_key_text(design::shortcut_text(action->shortcut()));
  }
  return button;
}

}  // namespace

// 상태 바 글: 칩 글꼴, 글자색은 셸 역할 (stylesheet 없이 팔레트로). 역할을 기억해 두었다가
// 모양(라이트·다크·고대비)이 바뀌면 다시 칠한다
void StatusStrip::style_label(QLabel* label, ShellRoleField role) {
  const design::Theme& t = design::current();
  label->setFont(design::shell_font(t.shell_type.chip, label->font()));
  color_label(label, t.shell.*role);
  styled_.push_back({label, role});
}

void StatusStrip::restyle() {
  const design::Theme& t = design::current();
  for (const auto& [label, role] : styled_)
    if (label != nullptr) color_label(label, t.shell.*role);
}

// 앱 팔레트가 바뀌면(모양 전환) 다시 칠한다. 묶음 위젯(left_)은 자기 팔레트를 정하지 않으므로
// 그 PaletteChange 는 물려받은 팔레트가 바뀌었다는 뜻이다 — 라벨 자신의 PaletteChange 는
// setPalette 가 다시 내므로 보지 않는다 (무한 반복 방지)
bool StatusStrip::eventFilter(QObject* watched, QEvent* event) {
  if (watched == left_ &&
      (event->type() == QEvent::PaletteChange ||
       event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::StyleChange))
    restyle();
  return QObject::eventFilter(watched, event);
}

StatusStrip::StatusStrip(const StatusStripParts& parts, QWidget* parent)
    : QObject(parent), sidebar_action_(parts.sidebar) {
  using Roles = design::ShellRoles;

  // ---- 왼쪽
  left_ = new QWidget(parent);
  left_->setObjectName(QStringLiteral("status_left"));
  left_->installEventFilter(this);
  QHBoxLayout* left = row_of(left_);
  auto* page_row = new QHBoxLayout;
  page_row->setSpacing(design::space::kXs);
  auto* page_label = new QLabel(tr("Page"), left_);
  style_label(page_label, &Roles::text_muted);
  page_row->addWidget(page_label);
  if (parts.page_spin != nullptr) page_row->addWidget(parts.page_spin);
  if (parts.page_total != nullptr) {
    style_label(parts.page_total, &Roles::text_muted);
    page_row->addWidget(parts.page_total);
  }
  left->addLayout(page_row);

  auto* zoom_row = new QHBoxLayout;
  zoom_row->setSpacing(0);
  zoom_label_ = new QLabel(left_);
  zoom_label_->setObjectName(QStringLiteral("status_zoom"));
  style_label(zoom_label_, &Roles::text_muted);
  zoom_row->addWidget(zoom_label_);
  zoom_row->addSpacing(design::space::kXs);
  design::ShellButton* out = action_button(parts.zoom_out, QStringLiteral("−"), left_);
  out->set_key_text(QString());
  design::ShellButton* in = action_button(parts.zoom_in, QStringLiteral("+"), left_);
  in->set_key_text(QString());
  zoom_row->addWidget(out);
  zoom_row->addWidget(in);
  left->addLayout(zoom_row);

  layout_label_ = new QLabel(left_);
  layout_label_->setObjectName(QStringLiteral("status_layout"));
  style_label(layout_label_, &Roles::text_muted);
  left->addWidget(layout_label_);
  if (parts.status != nullptr) {
    style_label(parts.status, &Roles::text_muted);
    left->addWidget(parts.status, 1);
  } else {
    left->addStretch(1);
  }

  // ---- 오른쪽
  right_ = new QWidget(parent);
  right_->setObjectName(QStringLiteral("status_right"));
  QHBoxLayout* right = row_of(right_);
  if (parts.link != nullptr) {
    style_label(parts.link, &Roles::text_muted);
    right->addWidget(parts.link);
  }
  // 현재 도구는 탭과 무관하게 보인다 (도구는 메뉴·단축키로 어느 탭에서든 켤 수 있다)
  if (parts.tool != nullptr) right->addWidget(parts.tool);
  static const char* const names[kWorkTabCount] = {"status_group_view", "status_group_annotate",
                                                   "status_group_edit", "status_group_pages"};
  QHBoxLayout* rows[kWorkTabCount] = {};
  for (int i = 0; i < kWorkTabCount; ++i) {
    groups_[i] = new QWidget(right_);
    groups_[i]->setObjectName(QLatin1String(names[i]));
    rows[i] = row_of(groups_[i]);
    right->addWidget(groups_[i]);
  }
  // 보기
  sidebar_button_ = action_button(parts.sidebar, tr("Open panel"), groups_[0]);
  rows[0]->addWidget(sidebar_button_);
  rows[0]->addWidget(action_button(parts.full_screen, tr("Full screen"), groups_[0]));
  if (sidebar_action_ != nullptr)
    connect(sidebar_action_, &QAction::toggled, this, [this] { sync_sidebar_text(); });
  sync_sidebar_text();
  // 편집
  if (parts.font_notice != nullptr) rows[2]->addWidget(parts.font_notice);
  rows[2]->addWidget(action_button(parts.compare, tr("Before/after"), groups_[2]));
  backup_label_ = new QLabel(tr("Original backed up"), groups_[2]);
  backup_label_->setObjectName(QStringLiteral("backup_state"));
  style_label(backup_label_, &Roles::good_text);
  backup_label_->hide();
  rows[2]->addWidget(backup_label_);
  // 페이지
  selection_label_ = new QLabel(groups_[3]);
  selection_label_->setObjectName(QStringLiteral("page_selection_state"));
  style_label(selection_label_, &Roles::text_muted);
  rows[3]->addWidget(selection_label_);
  if (parts.thumb_smaller != nullptr && parts.thumb_larger != nullptr) {  // (#336)
    auto* size_label = new QLabel(tr("Thumbnail size"), groups_[3]);
    size_label->setObjectName(QStringLiteral("page_thumb_label"));
    style_label(size_label, &Roles::text_muted);
    rows[3]->addWidget(size_label);
    design::ShellButton* smaller =
        action_button(parts.thumb_smaller, QStringLiteral("−"), groups_[3]);
    smaller->set_key_text(QString());
    design::ShellButton* larger =
        action_button(parts.thumb_larger, QStringLiteral("+"), groups_[3]);
    larger->set_key_text(QString());
    rows[3]->addWidget(smaller);
    rows[3]->addWidget(larger);
  }

  set_zoom(1.0, false);
  set_two_page(false);
  set_work_tab(WorkTab::kView);
}

void StatusStrip::sync_sidebar_text() {
  if (sidebar_button_ == nullptr || sidebar_action_ == nullptr) return;
  sidebar_button_->set_action(sidebar_action_,
                              sidebar_action_->isChecked() ? tr("Close panel") : tr("Open panel"));
}

void StatusStrip::set_work_tab(WorkTab tab) {
  tab_ = tab;
  for (int i = 0; i < kWorkTabCount; ++i) groups_[i]->setVisible(i == static_cast<int>(tab));
}

QWidget* StatusStrip::group(WorkTab tab) const {
  return groups_[static_cast<int>(tab)];
}

void StatusStrip::set_zoom(double zoom, bool has_document) {
  zoom_label_->setText(has_document ? QStringLiteral("%1%").arg(std::lround(zoom * 100.0))
                                    : QStringLiteral("—"));
}

QString StatusStrip::zoom_text() const {
  return zoom_label_->text();
}

void StatusStrip::set_two_page(bool two_page) {
  layout_label_->setText(two_page ? tr("Two-page view") : tr("Continuous scroll"));
}

QString StatusStrip::layout_text() const {
  return layout_label_->text();
}

void StatusStrip::set_backup(bool has_backup) {
  has_backup_ = has_backup;
  backup_label_->setVisible(has_backup);
}

void StatusStrip::set_page_selection(int pages, int selected) {
  QString text = tr("%n page(s)", nullptr, pages);
  if (selected > 0) text += QStringLiteral(" · ") + tr("%n selected", nullptr, selected);
  selection_label_->setText(pages > 0 ? text : QString());
}

QString StatusStrip::page_selection_text() const {
  return selection_label_->text();
}

}  // namespace onpdf::app

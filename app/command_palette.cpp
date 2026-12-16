#include "command_palette.h"

#include "command_match.h"
#include "design/components.h"
#include "design/theme.h"
#include <QAbstractListModel>
#include <QAction>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QSet>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

namespace onpdf::app {

namespace {

constexpr int kPathPenalty = 4;  // 메뉴 경로까지 써서 맞은 경우는 이름만으로 맞은 것보다 뒤

// 비활성이면 이유, 아니면 설명, 없으면 메뉴 경로
QString hint_for(const QAction& action, const QString& path) {
  if (!action.isEnabled() && !action.statusTip().isEmpty()) return action.statusTip();
  const QString hint = action.property(kPaletteHintProperty).toString();
  return hint.isEmpty() ? path : hint;
}

PaletteCommand make_command(QAction* action, const QString& label, const QString& path) {
  return {action, action->objectName(), label, path, hint_for(*action, path)};
}

void collect_menu(const QMenu& menu, const QString& path, QSet<const QAction*>& seen,
                  QList<PaletteCommand>& out) {
  const QString here = strip_mnemonic(menu.title());
  const QString sub_path = path.isEmpty() ? here : path + QStringLiteral(" › ") + here;
  for (QAction* action : menu.actions()) {
    if (action->isSeparator() || !action->isVisible()) continue;
    if (QMenu* sub = action->menu()) {
      collect_menu(*sub, sub_path, seen, out);
      continue;
    }
    const QString label = strip_mnemonic(action->text());
    if (label.isEmpty() || seen.contains(action)) continue;
    seen.insert(action);
    out.append(make_command(action, label, sub_path));
  }
}

std::optional<int> score(const QString& query, const PaletteCommand& command) {
  const std::u32string q = query.toStdU32String();
  std::optional<int> best = match_command(q, command.label.toStdU32String());
  if (!command.path.isEmpty()) {
    const QString full = command.path + QLatin1Char(' ') + command.label;
    if (auto with_path = match_command(q, full.toStdU32String())) {
      const int s = *with_path - kPathPenalty;
      if (!best || s > *best) best = s;
    }
  }
  return best;
}

}  // namespace

// 목록: 구역 제목과 명령 행. 명령은 CommandPalette 의 목록을 빌려 본다
class PaletteModel : public QAbstractListModel {
 public:
  struct Row {
    QString section;   // 비어 있지 않으면 구역 제목
    int command = -1;  // commands 의 인덱스
  };
  PaletteModel(const QList<PaletteCommand>& commands, QObject* parent)
      : QAbstractListModel(parent), commands_(commands) {}

  void set_rows(QList<Row> rows) {
    beginResetModel();
    rows_ = std::move(rows);
    endResetModel();
  }
  [[nodiscard]] QAction* action_at(const QModelIndex& index) const {
    if (!index.isValid() || index.row() >= rows_.size()) return nullptr;
    const int command = rows_[index.row()].command;
    return command < 0 ? nullptr : commands_[command].action.data();
  }
  [[nodiscard]] QString id_at(const QModelIndex& index) const {
    if (action_at(index) == nullptr) return {};
    return commands_[rows_[index.row()].command].id;
  }

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
  }
  [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override {
    const QAction* action = action_at(index);
    return action != nullptr && action->isEnabled() ? Qt::ItemIsEnabled | Qt::ItemIsSelectable
                                                    : Qt::NoItemFlags;
  }
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    if (!index.isValid() || index.row() >= rows_.size()) return {};
    const Row& row = rows_[index.row()];
    if (row.command < 0) {
      if (role == CommandPalette::kIsCommandRole) return false;
      return role == Qt::DisplayRole || role == Qt::AccessibleTextRole ? QVariant(row.section)
                                                                       : QVariant();
    }
    const PaletteCommand& c = commands_[row.command];
    if (c.action.isNull()) return {};
    const QString shortcut = c.action->shortcut().toString(QKeySequence::NativeText);
    switch (role) {
      case Qt::DisplayRole:
        return c.label;
      case Qt::DecorationRole:
        return c.action->icon();
      case Qt::ToolTipRole:
        return c.path;
      case CommandPalette::kIsCommandRole:
        return true;
      case CommandPalette::kHintRole:
        return c.hint;
      case CommandPalette::kShortcutRole:
        return shortcut;
      case Qt::AccessibleTextRole: {
        QStringList parts{c.label};
        if (!c.hint.isEmpty()) parts << c.hint;
        if (!shortcut.isEmpty()) parts << shortcut;
        return parts.join(QStringLiteral(", "));
      }
      default:
        return {};
    }
  }

 private:
  const QList<PaletteCommand>& commands_;
  QList<Row> rows_;
};

namespace {

class PaletteDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex& index) const override {
    const design::Theme& t = design::current();
    const design::ShellMetrics& m = t.shell_metrics;
    const int small = QFontMetrics(design::shell_font(t.shell_type.chip, option.font)).height();
    if (!index.data(CommandPalette::kIsCommandRole).toBool())
      return {0, small + 2 * design::space::kXs};
    const int name = QFontMetrics(design::shell_font(t.shell_type.button, option.font)).height();
    return {0, std::max(m.palette_row_icon, name + small) + 2 * m.palette_row_pad_y};
  }

  void paint(QPainter* p, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    const design::Theme& t = design::current();
    const design::ShellMetrics& m = t.shell_metrics;
    const QFont small = design::shell_font(t.shell_type.chip, option.font);
    const QFontMetrics small_fm(small);
    const QRect row = option.rect;
    const int pad = m.palette_row_pad;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    if (!index.data(CommandPalette::kIsCommandRole).toBool()) {  // 구역 제목
      QFont bold = small;
      bold.setWeight(QFont::DemiBold);
      p->setFont(bold);
      p->setPen(design::to_qcolor(t.shell.text_muted));
      p->drawText(row.adjusted(pad, 0, -pad, 0), Qt::AlignLeft | Qt::AlignVCenter,
                  index.data().toString());
      p->restore();
      return;
    }
    const bool enabled = option.state & QStyle::State_Enabled;
    const bool selected = enabled && (option.state & QStyle::State_Selected);
    const bool hovered = enabled && (option.state & QStyle::State_MouseOver);
    if (selected || hovered) {
      p->setPen(Qt::NoPen);
      p->setBrush(design::to_qcolor(selected ? t.shell.brand_soft : t.shell.track));
      p->drawRoundedRect(row, m.field_radius, m.field_radius);
    }
    if (!enabled) p->setOpacity(t.shell.disabled_opacity_tab);

    // 왼쪽: 동작 아이콘 칸 (아이콘이 없으면 빈 칸)
    const QRect box(row.left() + pad, row.center().y() - m.palette_row_icon / 2 + 1,
                    m.palette_row_icon, m.palette_row_icon);
    p->setPen(Qt::NoPen);
    p->setBrush(design::to_qcolor(selected || hovered ? t.shell.surface : t.shell.track));
    p->drawRoundedRect(box, m.logo_mark_radius, m.logo_mark_radius);
    const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>();
    if (!icon.isNull()) {
      const int inset = design::space::kXs + design::space::kXxs / 2;
      icon.paint(p, box.adjusted(inset, inset, -inset, -inset));
    }

    // 오른쪽: 단축키 배지
    int right = row.right() - pad;
    const QString keys = index.data(CommandPalette::kShortcutRole).toString();
    if (!keys.isEmpty()) {
      const QFont badge = design::shell_font(t.shell_type.badge, option.font);
      const QFontMetrics fm(badge);
      const int w = fm.horizontalAdvance(keys) + 2 * m.badge_pad_x;
      const int h = fm.height() + 2 * m.badge_pad_y;
      p->setFont(badge);
      design::paint_key_badge(*p, QRectF(right - w, row.center().y() - h / 2, w, h), keys, t);
      right -= w + design::space::kS;
    }

    // 이름(고르면 파랑 + 굵게)과 설명
    QFont name = design::shell_font(t.shell_type.button, option.font);
    if (selected) name.setWeight(QFont::Bold);
    const QFontMetrics name_fm(name);
    const int left = box.right() + 1 + pad;
    const int top = row.center().y() - (name_fm.height() + small_fm.height()) / 2 + 1;
    const int room = std::max(0, right - left);
    p->setFont(name);
    p->setPen(design::to_qcolor(selected ? t.shell.brand_text : t.shell.text));
    p->drawText(QRect(left, top, room, name_fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
                name_fm.elidedText(index.data().toString(), Qt::ElideRight, room));
    p->setFont(small);
    // 고른 줄의 옅은 파랑 위에서는 보조 글자색 대비가 모자란다
    p->setPen(design::to_qcolor(selected ? t.shell.text : t.shell.text_muted));
    p->drawText(QRect(left, top + name_fm.height(), room, small_fm.height()),
                Qt::AlignLeft | Qt::AlignVCenter,
                small_fm.elidedText(index.data(CommandPalette::kHintRole).toString(),
                                    Qt::ElideRight, room));
    p->restore();
  }
};

// 셸 색으로 그리는 글 — 팔레트를 바꾸지 않으므로 모양(라이트·다크)을 바꿔도 그대로 따라온다
class ShellText : public QLabel {
 public:
  ShellText(const QString& text, bool pill, QWidget* parent) : QLabel(text, parent), pill_(pill) {
    const design::Theme& t = design::current();
    setFont(design::shell_font(pill ? t.shell_type.badge : t.shell_type.chip, font()));
    if (pill)
      setContentsMargins(t.shell_metrics.palette_list_pad, design::space::kXxs,
                         t.shell_metrics.palette_list_pad, design::space::kXxs);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const design::ShellRoles& s = design::current().shell;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (pill_) {
      p.setPen(Qt::NoPen);
      p.setBrush(design::to_qcolor(s.brand_soft));
      p.drawRoundedRect(rect(), height() / 2.0, height() / 2.0);
    }
    p.setFont(font());
    p.setPen(design::to_qcolor(pill_ ? s.brand_text : s.text_muted));
    p.drawText(contentsRect(), static_cast<int>(alignment()), text());
  }

 private:
  bool pill_;
};

}  // namespace

QString strip_mnemonic(const QString& text) {
  QString out;
  out.reserve(text.size());
  for (qsizetype i = 0; i < text.size(); ++i) {
    // 한국어 메뉴의 "열기(&O)" 는 괄호째 니모닉이다
    if (text[i] == QLatin1Char('(') && i + 3 < text.size() && text[i + 1] == QLatin1Char('&') &&
        text[i + 2] != QLatin1Char('&') && text[i + 3] == QLatin1Char(')')) {
      i += 3;
      continue;
    }
    if (text[i] == QLatin1Char('&')) {
      if (i + 1 < text.size() && text[i + 1] == QLatin1Char('&')) {
        out.append(QLatin1Char('&'));
        ++i;
      }
      continue;
    }
    out.append(text[i]);
  }
  return out;
}

QList<PaletteCommand> collect_commands(const QMenuBar& menu_bar, const QList<QToolBar*>& toolbars) {
  QList<PaletteCommand> out;
  QSet<const QAction*> seen;
  for (QAction* top : menu_bar.actions()) {
    if (QMenu* menu = top->menu(); menu != nullptr && top->isVisible())
      collect_menu(*menu, QString(), seen, out);
  }
  for (const QToolBar* toolbar : toolbars) {
    if (toolbar == nullptr) continue;
    const QString path = toolbar->windowTitle();
    for (QAction* action : toolbar->actions()) {
      if (action->isSeparator() || !action->isVisible() || seen.contains(action)) continue;
      // 도구 막대에만 있는 아이콘 버튼은 이름이 툴팁에만 있기도 하다
      QString label = strip_mnemonic(action->text());
      if (label.isEmpty()) label = action->toolTip();
      if (label.isEmpty()) continue;
      seen.insert(action);
      out.append(make_command(action, label, path));
    }
  }
  return out;
}

CommandPalette::CommandPalette(QList<PaletteCommand> commands, const QStringList& recent_ids,
                               QWidget* parent)
    : QDialog(parent), commands_(std::move(commands)) {
  setWindowTitle(tr("Commands"));
  setObjectName(QStringLiteral("command_palette"));
  // 지금 없는 명령(옛 판의 이름·설정이 깨진 값)은 건너뛴다
  for (const QString& id : recent_ids) {
    for (int i = 0; i < commands_.size() && !id.isEmpty(); ++i) {
      if (commands_[i].id != id || recent_.contains(i)) continue;
      recent_.append(i);
      break;
    }
  }
  const design::Theme& t = design::current();
  const design::ShellMetrics& m = t.shell_metrics;

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  header_ = new QWidget(this);
  header_->setFixedHeight(m.palette_input_height);
  auto* top = new QHBoxLayout(header_);
  top->setContentsMargins(m.palette_row_pad + m.palette_list_pad, 0, m.palette_row_pad, 0);
  top->setSpacing(design::space::kS);
  edit_ = new QLineEdit(header_);
  edit_->setObjectName(QStringLiteral("palette_edit"));
  edit_->setPlaceholderText(tr("Type a command"));
  edit_->setAccessibleName(tr("Type a command"));
  edit_->setFrame(false);
  edit_->setClearButtonEnabled(true);
  edit_->setFont(design::shell_font(t.shell_type.tab, font()));
  {
    QPalette clear = edit_->palette();  // 바탕은 대화상자가 그린다
    clear.setBrush(QPalette::Base, Qt::NoBrush);
    edit_->setPalette(clear);
  }
  edit_->installEventFilter(this);
  top->addWidget(edit_, 1);
  badge_ = new ShellText(tr("Initial consonants"), true, header_);
  badge_->setObjectName(QStringLiteral("palette_initials"));
  badge_->setToolTip(tr("Searching by the first consonant of each Korean syllable"));
  badge_->setAlignment(Qt::AlignCenter);
  badge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  badge_->hide();
  top->addWidget(badge_);
  layout->addWidget(header_);

  model_ = new PaletteModel(commands_, this);
  list_ = new QListView(this);
  list_->setObjectName(QStringLiteral("palette_list"));
  list_->setAccessibleName(tr("Commands"));
  list_->setModel(model_);
  list_->setItemDelegate(new PaletteDelegate(list_));
  list_->setSelectionMode(QAbstractItemView::SingleSelection);
  list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  list_->setFocusPolicy(Qt::NoFocus);  // 입력은 늘 입력창에, 위·아래는 eventFilter 가 옮긴다
  list_->setFrameShape(QFrame::NoFrame);
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  list_->setMouseTracking(true);
  list_->viewport()->setAutoFillBackground(false);
  auto* middle = new QVBoxLayout;
  middle->setContentsMargins(m.palette_list_pad, m.palette_list_pad, m.palette_list_pad,
                             design::space::kXs);
  middle->addWidget(list_, 1);
  empty_ = new ShellText(tr("No matching commands"), false, this);
  empty_->setAlignment(Qt::AlignCenter);
  empty_->hide();
  middle->addWidget(empty_, 1);
  layout->addLayout(middle, 1);

  footer_ = new ShellText(tr("↑↓ Move    Enter Run    Esc Close"), false, this);
  footer_->setFixedHeight(m.palette_footer_height);
  footer_->setContentsMargins(m.palette_row_pad + m.palette_list_pad, 0, m.palette_row_pad, 0);
  footer_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  layout->addWidget(footer_);

  connect(edit_, &QLineEdit::textChanged, this, &CommandPalette::refilter);
  connect(list_, &QListView::clicked, this, [this] { run_current(); });

  QSize size(m.palette_width, m.palette_height);
  if (parent != nullptr)
    size = size.boundedTo(parent->window()->size() -
                          QSize(2 * design::space::kL, 2 * design::space::kL));
  resize(size.expandedTo(minimumSizeHint()));
  refilter(QString());
}

void CommandPalette::paintEvent(QPaintEvent*) {
  const design::ShellRoles& s = design::current().shell;
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(s.surface));
  p.fillRect(QRect(0, header_->geometry().bottom(), width(), 1), design::to_qcolor(s.line));
  p.fillRect(QRect(0, footer_->geometry().top(), width(), 1), design::to_qcolor(s.line));
}

void CommandPalette::refilter(const QString& query) {
  badge_->setVisible(is_initials_query(query.toStdU32String()));
  QList<PaletteModel::Row> rows;
  const auto add_section = [&rows](const QString& title) {
    rows.append(PaletteModel::Row{title, -1});
  };
  const auto add_command = [&rows](int index) { rows.append(PaletteModel::Row{QString(), index}); };
  if (query.trimmed().isEmpty()) {
    // 최근 사용을 위에, 나머지는 메뉴 순서로
    QList<int> shown;
    for (int index : recent_) {
      if (shown.size() >= kMaxShownRecent) break;
      if (!commands_[index].action.isNull()) shown.append(index);
    }
    if (!shown.isEmpty()) {
      add_section(tr("Recently used"));
      for (int index : shown) add_command(index);
    }
    add_section(tr("Commands"));
    for (int i = 0; i < commands_.size(); ++i)
      if (!commands_[i].action.isNull() && !shown.contains(i)) add_command(i);
  } else {
    struct Ranked {
      int score;
      bool recent;
      int index;
    };
    std::vector<Ranked> ranked;
    for (int i = 0; i < commands_.size(); ++i) {
      if (commands_[i].action.isNull()) continue;
      if (auto s = score(query, commands_[i])) ranked.push_back({*s, recent_.contains(i), i});
    }
    // 점수가 같으면 최근에 쓴 것 먼저, 그다음 메뉴 순서
    std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
      return a.score != b.score ? a.score > b.score : a.recent && !b.recent;
    });
    if (!ranked.empty()) add_section(tr("Commands"));
    for (const Ranked& r : ranked) add_command(r.index);
  }
  const bool any =
      std::any_of(rows.begin(), rows.end(), [](const auto& r) { return r.command >= 0; });
  model_->set_rows(any ? std::move(rows) : QList<PaletteModel::Row>());
  empty_->setVisible(!any);
  list_->setVisible(any);
  list_->setCurrentIndex({});
  move_selection(+1);
  show_from_top();
}

void CommandPalette::show_from_top() {
  // 구역 제목부터 보이게 하되, 고른 줄(첫 활성 명령)이 더 아래면 거기까지만 내린다
  list_->scrollToTop();
  if (list_->currentIndex().isValid()) list_->scrollTo(list_->currentIndex());
}

void CommandPalette::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  show_from_top();  // 생성자에서는 목록 크기가 아직 정해지지 않았다
}

void CommandPalette::move_selection(int delta) {
  // 구역 제목과 비활성 동작을 건너뛴다. 끝에서 멈춘다 (돌아가지 않음)
  const int step = delta > 0 ? 1 : -1;
  int left = std::abs(delta);
  int target = -1;
  for (int row = list_->currentIndex().isValid() ? list_->currentIndex().row() + step
                                                 : (step > 0 ? 0 : -1);
       row >= 0 && row < model_->rowCount() && left > 0; row += step) {
    if (!model_->flags(model_->index(row)).testFlag(Qt::ItemIsEnabled)) continue;
    target = row;
    --left;
  }
  if (target < 0) return;
  list_->setCurrentIndex(model_->index(target));
  // 첫 명령이면 구역 제목까지 보이게
  if (target == 1) {
    list_->scrollToTop();
  } else {
    list_->scrollTo(model_->index(target));
  }
}

bool CommandPalette::run_current() {
  const QModelIndex current = list_->currentIndex();
  QPointer<QAction> action = model_->action_at(current);
  if (action.isNull() || !action->isEnabled()) return false;
  const QString id = model_->id_at(current);
  accept();
  emit command_run(id);
  QTimer::singleShot(0, action.data(), [action] {
    if (!action.isNull() && action->isEnabled()) action->trigger();
  });
  return true;
}

bool CommandPalette::eventFilter(QObject* watched, QEvent* event) {
  if (watched == edit_ && event->type() == QEvent::KeyPress) {
    const auto* key = static_cast<QKeyEvent*>(event);
    switch (key->key()) {
      case Qt::Key_Down:
        move_selection(+1);
        return true;
      case Qt::Key_Up:
        move_selection(-1);
        return true;
      case Qt::Key_PageDown:
        move_selection(+6);
        return true;
      case Qt::Key_PageUp:
        move_selection(-6);
        return true;
      case Qt::Key_Return:
      case Qt::Key_Enter:
        run_current();
        return true;  // QDialog 의 기본 버튼 처리로 넘기지 않는다
      default:
        break;
    }
  }
  return QDialog::eventFilter(watched, event);
}

}  // namespace onpdf::app

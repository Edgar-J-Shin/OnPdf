#include "command_palette.h"

#include "command_match.h"
#include "design/components.h"
#include <QAction>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QSet>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace onpdf::app {

namespace {

constexpr int kCommandRole = Qt::UserRole;  // commands_ 의 인덱스
constexpr int kPathPenalty = 4;  // 메뉴 경로까지 써서 맞은 경우는 이름만으로 맞은 것보다 뒤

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
    out.append(PaletteCommand{action, label, sub_path});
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

QString strip_mnemonic(const QString& text) {
  QString out;
  out.reserve(text.size());
  for (qsizetype i = 0; i < text.size(); ++i) {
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
      out.append(PaletteCommand{action, label, path});
    }
  }
  return out;
}

CommandPalette::CommandPalette(QList<PaletteCommand> commands, QWidget* parent)
    : QDialog(parent), commands_(std::move(commands)) {
  setWindowTitle(tr("Commands"));
  setObjectName(QStringLiteral("command_palette"));

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(design::space::kS, design::space::kS, design::space::kS,
                             design::space::kS);
  layout->setSpacing(design::space::kXs);

  edit_ = new QLineEdit(this);
  edit_->setPlaceholderText(tr("Type a command"));
  edit_->setClearButtonEnabled(true);
  edit_->installEventFilter(this);
  layout->addWidget(edit_);

  list_ = new QTreeWidget(this);
  list_->setColumnCount(3);
  list_->setHeaderHidden(true);
  list_->setRootIsDecorated(false);
  list_->setUniformRowHeights(true);
  list_->setSelectionMode(QAbstractItemView::SingleSelection);
  list_->setFocusPolicy(Qt::NoFocus);  // 입력은 늘 입력창에, 위·아래는 eventFilter 가 옮긴다
  list_->header()->setStretchLastSection(false);
  list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  list_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  list_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  layout->addWidget(list_, 1);

  empty_ = new QLabel(tr("No matching commands"), this);
  empty_->setAlignment(Qt::AlignCenter);
  empty_->hide();
  layout->addWidget(empty_);

  connect(edit_, &QLineEdit::textChanged, this, &CommandPalette::refilter);
  connect(list_, &QTreeWidget::itemActivated, this, [this] { run_current(); });

  resize(560, 420);
  refilter(QString());
}

void CommandPalette::refilter(const QString& query) {
  std::vector<std::pair<int, int>> ranked;  // (점수, 인덱스)
  for (int i = 0; i < commands_.size(); ++i) {
    if (commands_[i].action.isNull()) continue;
    if (auto s = score(query, commands_[i])) ranked.emplace_back(*s, i);
  }
  // 점수가 같으면 메뉴 순서
  std::stable_sort(ranked.begin(), ranked.end(),
                   [](const auto& a, const auto& b) { return a.first > b.first; });

  list_->clear();
  QTreeWidgetItem* first_enabled = nullptr;
  for (const auto& [s, index] : ranked) {
    const PaletteCommand& command = commands_[index];
    auto* item = new QTreeWidgetItem(list_);
    item->setText(0, command.label);
    item->setText(1, command.path);
    item->setText(2, command.action->shortcut().toString(QKeySequence::NativeText));
    item->setData(0, kCommandRole, index);
    if (!command.action->isEnabled()) {
      item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
    } else if (first_enabled == nullptr) {
      first_enabled = item;
    }
  }
  list_->setCurrentItem(first_enabled);
  empty_->setVisible(ranked.empty());
  list_->setVisible(!ranked.empty());
}

void CommandPalette::move_selection(int delta) {
  const int count = list_->topLevelItemCount();
  if (count == 0) return;
  int row = list_->currentItem() ? list_->indexOfTopLevelItem(list_->currentItem()) : -1;
  for (int step = 0; step < count; ++step) {
    row += delta;
    if (row < 0 || row >= count) return;  // 끝에서 멈춘다 (돌아가지 않음)
    QTreeWidgetItem* item = list_->topLevelItem(row);
    if (item->flags().testFlag(Qt::ItemIsEnabled)) {
      list_->setCurrentItem(item);
      list_->scrollToItem(item);
      return;
    }
  }
}

bool CommandPalette::run_current() {
  QTreeWidgetItem* item = list_->currentItem();
  if (item == nullptr || !item->flags().testFlag(Qt::ItemIsEnabled)) return false;
  const int index = item->data(0, kCommandRole).toInt();
  QPointer<QAction> action = commands_.value(index).action;
  if (action.isNull() || !action->isEnabled()) return false;
  accept();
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
        move_selection(+8);
        return true;
      case Qt::Key_PageUp:
        move_selection(-8);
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

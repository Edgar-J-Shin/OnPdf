#include "font_popup.h"

#include "design/tokens.h"
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <utility>

namespace onpdf::app {
namespace {
constexpr int kWidth = 240;
constexpr int kListHeight = 260;
constexpr int kFamilyRole = Qt::UserRole;

// "noto sans" 로 "NotoSans" 도 찾는다
QString folded(QString text) {
  return text.remove(QLatin1Char(' ')).toCaseFolded();
}
}  // namespace

FontPopup::FontPopup(QWidget* parent) : QMenu(parent) {
  setObjectName(QStringLiteral("font_popup"));
  auto* body = new QWidget(this);
  auto* layout = new QVBoxLayout(body);
  layout->setContentsMargins(design::space::kS, design::space::kS, design::space::kS,
                             design::space::kS);
  layout->setSpacing(design::space::kXs);
  search_ = new QLineEdit(body);
  search_->setObjectName(QStringLiteral("font_search"));
  search_->setPlaceholderText(tr("Search fonts"));
  search_->setClearButtonEnabled(true);
  list_ = new QListWidget(body);
  list_->setObjectName(QStringLiteral("font_list"));
  list_->setAccessibleName(tr("Fonts"));
  list_->setUniformItemSizes(true);
  list_->setFixedSize(kWidth, kListHeight);
  list_->setFocusPolicy(Qt::NoFocus);  // 키는 검색칸이 받아 넘긴다
  state_ = new QLabel(body);
  state_->setObjectName(QStringLiteral("font_state"));
  layout->addWidget(search_);
  layout->addWidget(list_);
  layout->addWidget(state_);
  auto* holder = new QWidgetAction(this);
  holder->setDefaultWidget(body);
  addAction(holder);
  connect(search_, &QLineEdit::textChanged, this, &FontPopup::apply_filter);
  connect(list_, &QListWidget::itemClicked, this, &FontPopup::pick);
  search_->installEventFilter(this);
}

void FontPopup::set_fonts(const QString& default_name, const QStringList& families, bool loading) {
  list_->clear();
  loading_ = loading;
  if (!default_name.isEmpty()) {
    auto* item = new QListWidgetItem(tr("%1 (default)").arg(default_name), list_);
    item->setData(kFamilyRole, QStringLiteral(""));
  }
  for (const QString& family : families) {
    auto* item = new QListWidgetItem(family, list_);
    item->setData(kFamilyRole, family);
  }
  apply_filter(search_->text());
}

void FontPopup::set_current(const QString& family) {
  current_ = family;
  select_current();
}

void FontPopup::select_current() {
  list_->setCurrentRow(-1);
  if (current_.isNull()) return;
  for (int row = 0; row < list_->count(); ++row) {
    QListWidgetItem* item = list_->item(row);
    if (item->isHidden() || item->data(kFamilyRole).toString() != current_) continue;
    list_->setCurrentItem(item);
    list_->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    return;
  }
}

QStringList FontPopup::visible_fonts() const {
  QStringList out;
  for (int row = 0; row < list_->count(); ++row)
    if (!list_->item(row)->isHidden()) out << list_->item(row)->text();
  return out;
}

void FontPopup::apply_filter(const QString& text) {
  const QString want = folded(text);
  QListWidgetItem* first = nullptr;
  for (int row = 0; row < list_->count(); ++row) {
    QListWidgetItem* item = list_->item(row);
    const bool shown = want.isEmpty() || folded(item->text()).contains(want);
    item->setHidden(!shown);
    if (shown && first == nullptr) first = item;
  }
  if (want.isEmpty()) {
    select_current();
  } else {
    list_->setCurrentItem(first);  // Enter 로 바로 고른다
  }
  state_->setText(loading_           ? tr("Finding fonts on this computer…")
                  : first == nullptr ? tr("No matching fonts")
                                     : QString());
  state_->setVisible(!state_->text().isEmpty());
}

void FontPopup::pick(QListWidgetItem* item) {
  if (item == nullptr || item->isHidden()) return;
  const QString family = item->data(kFamilyRole).toString();
  close();
  emit font_picked(family);
}

bool FontPopup::eventFilter(QObject* watched, QEvent* event) {
  if (watched == search_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    switch (key->key()) {
      case Qt::Key_Return:
      case Qt::Key_Enter:
        pick(list_->currentItem());
        return true;
      case Qt::Key_Escape:
        close();
        return true;
      case Qt::Key_Down:
      case Qt::Key_Up: {
        const int step = key->key() == Qt::Key_Down ? 1 : -1;
        const int from = list_->currentRow();
        for (int row = from < 0 && step < 0 ? list_->count() - 1 : from + step;
             row >= 0 && row < list_->count(); row += step) {
          if (list_->item(row)->isHidden()) continue;
          list_->setCurrentRow(row);
          list_->scrollToItem(list_->item(row));
          break;
        }
        return true;
      }
      default:
        break;
    }
  }
  return QMenu::eventFilter(watched, event);
}

void FontPopup::set_query(const QString& query) {
  next_query_ = query;
}

void FontPopup::showEvent(QShowEvent* event) {
  QMenu::showEvent(event);
  // 미리 넣은 검색어 (#334 비슷한 글꼴 찾기)는 이번 한 번만
  const QString query = std::exchange(next_query_, QString());
  search_->setText(query);
  apply_filter(query);
  search_->setFocus(Qt::PopupFocusReason);
}

}  // namespace onpdf::app

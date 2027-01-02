#include "outline_panel.h"

#include "design/components.h"
#include <QAction>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>
#include <cstddef>
#include <utility>

namespace onpdf::app {
namespace {

constexpr int kItemRole = Qt::UserRole + 1;  // Outline::items 인덱스
constexpr int kIdRole = Qt::UserRole + 2;    // 항목 id (#256)
constexpr int kTitleRole =
    Qt::UserRole + 3;  // 원래 제목 (빈 제목은 빈 값 — 이름 편집기·비교, #264)
const char* const kMime = "application/x-onpdf-outline-ids";

std::size_t to_size(int value) {
  return static_cast<std::size_t>(value);
}

}  // namespace

// 이름 편집기는 표시 글("(제목 없음)")이 아니라 원래 제목으로 시작한다 (#264)
class OutlineTitleDelegate final : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;
  void setEditorData(QWidget* editor, const QModelIndex& index) const override {
    if (auto* line = qobject_cast<QLineEdit*>(editor)) {
      line->setText(index.data(kTitleRole).toString());
      return;
    }
    QStyledItemDelegate::setEditorData(editor, index);
  }
};

// 끌어 놓기 (#256): 행을 옮기지 않고 요청만 낸다 (dropMimeData 는 항상 false)
class OutlineModel final : public QStandardItemModel {
 public:
  explicit OutlineModel(OutlinePanel* panel) : QStandardItemModel(panel), panel_(panel) {}

  [[nodiscard]] Qt::DropActions supportedDropActions() const override { return Qt::MoveAction; }
  [[nodiscard]] QStringList mimeTypes() const override { return {QString::fromLatin1(kMime)}; }
  [[nodiscard]] QMimeData* mimeData(const QModelIndexList& indexes) const override {
    (void)indexes;
    auto* data = new QMimeData;  // Qt 가 소유한다
    data->setData(QString::fromLatin1(kMime),
                  panel_->selected_ids().join(QLatin1Char('\n')).toUtf8());
    return data;
  }
  [[nodiscard]] bool canDropMimeData(const QMimeData* data, Qt::DropAction, int, int,
                                     const QModelIndex& parent) const override {
    if (!panel_->editable() || data == nullptr || !data->hasFormat(QString::fromLatin1(kMime)))
      return false;
    // 자기 자신·하위로 놓지 않는다
    const QStringList ids =
        QString::fromUtf8(data->data(QString::fromLatin1(kMime))).split(QLatin1Char('\n'));
    for (QModelIndex at = parent; at.isValid(); at = at.parent())
      if (ids.contains(at.data(kIdRole).toString())) return false;
    return true;
  }
  bool dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                    const QModelIndex& parent) override {
    if (!canDropMimeData(data, action, row, column, parent)) return false;
    const QStringList ids =
        QString::fromUtf8(data->data(QString::fromLatin1(kMime))).split(QLatin1Char('\n'));
    emit panel_->move_requested(ids, parent.data(kIdRole).toString(), row);
    return false;
  }

 private:
  OutlinePanel* panel_;
};

OutlinePanel::OutlinePanel(QWidget* parent) : QWidget(parent) {
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  // 도구 줄 (#256): 책갈피 추가·삭제
  auto* tools = new QHBoxLayout;
  tools->setContentsMargins(design::space::kXs, design::space::kXs, design::space::kXs,
                            design::space::kXs);
  tools->setSpacing(design::space::kXs);
  const int icon = design::current().metrics.toolbar_icon;
  add_button_ = new QToolButton(this);
  add_button_->setObjectName(QStringLiteral("outline_add"));
  add_button_->setIcon(design::glyph_icon(design::Glyph::kAdd));
  add_button_->setIconSize(QSize(icon, icon));
  add_button_->setAutoRaise(true);
  add_button_->setToolTip(tr("Add Bookmark"));
  remove_button_ = new QToolButton(this);
  remove_button_->setObjectName(QStringLiteral("outline_remove"));
  remove_button_->setIcon(design::glyph_icon(design::Glyph::kDelete));
  remove_button_->setIconSize(QSize(icon, icon));
  remove_button_->setAutoRaise(true);
  remove_button_->setToolTip(tr("Delete Bookmark"));
  tools->addWidget(add_button_);
  tools->addWidget(remove_button_);
  tools->addStretch(1);
  connect(add_button_, &QToolButton::clicked, this, [this] { request_add(false); });
  connect(remove_button_, &QToolButton::clicked, this, [this] {
    if (const QStringList ids = selected_ids(); editable_ && !ids.isEmpty())
      emit remove_requested(ids);
  });

  stack_ = new QStackedWidget(this);
  tree_ = new QTreeView(stack_);
  model_ = new OutlineModel(this);
  tree_->setModel(model_);
  tree_->setItemDelegate(new OutlineTitleDelegate(tree_));
  tree_->setHeaderHidden(true);
  tree_->setIndentation(
      16);  // 기본 20px 보다 좁혀 폭 200px 사이드바에서 더 깊은 단계까지 제목이 보이게
  tree_->setUniformRowHeights(true);
  tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  tree_->setTextElideMode(Qt::ElideRight);
  tree_->header()->setStretchLastSection(true);
  tree_->setDragDropMode(QAbstractItemView::InternalMove);
  tree_->setDropIndicatorShown(true);
  tree_->setDragEnabled(false);
  tree_->setContextMenuPolicy(Qt::CustomContextMenu);
  tree_->installEventFilter(this);

  empty_label_ = new QLabel(stack_);
  empty_label_->setAlignment(Qt::AlignCenter);
  empty_label_->setWordWrap(true);
  empty_label_->setEnabled(false);  // 흐린 글씨
  empty_label_->setContextMenuPolicy(Qt::CustomContextMenu);

  stack_->addWidget(tree_);
  stack_->addWidget(empty_label_);
  stack_->setCurrentWidget(empty_label_);

  notice_label_ =
      new QLabel(tr("The outline is damaged or too large, so only part of it is shown"), this);
  notice_label_->setWordWrap(true);
  design::style_notice_banner(*notice_label_);
  notice_label_->hide();

  column->addLayout(tools);
  column->addWidget(stack_, 1);
  column->addWidget(notice_label_);

  connect(tree_, &QTreeView::clicked, this, &OutlinePanel::on_index_activated);
  connect(tree_, &QTreeView::activated, this, &OutlinePanel::on_index_activated);
  connect(tree_, &QWidget::customContextMenuRequested, this, &OutlinePanel::show_context_menu);
  connect(empty_label_, &QWidget::customContextMenuRequested, this,
          [this](const QPoint& pos) { show_context_menu(tree_->mapFrom(empty_label_, pos)); });
  connect(model_, &QStandardItemModel::itemChanged, this, &OutlinePanel::on_item_changed);
  set_editable(false);
}

OutlinePanel::~OutlinePanel() = default;

void OutlinePanel::set_editable(bool editable, const QString& reason) {
  editable_ = editable;
  block_reason_ = reason;
  add_button_->setEnabled(editable);
  remove_button_->setEnabled(editable);
  add_button_->setToolTip(editable || reason.isEmpty() ? tr("Add Bookmark") : reason);
  remove_button_->setToolTip(editable || reason.isEmpty() ? tr("Delete Bookmark") : reason);
  tree_->setDragEnabled(editable);
  tree_->setEditTriggers(editable ? QAbstractItemView::EditKeyPressed
                                  : QAbstractItemView::NoEditTriggers);
  update_empty_text();
}

void OutlinePanel::update_empty_text() {
  empty_label_->setText(editable_
                            ? tr("No bookmarks yet. Click + to bookmark the current position.")
                            : tr("No outline"));
}

void OutlinePanel::select_after_reload(const QString& id, bool edit) {
  pending_select_ = std::pair{id, edit};
}

OutlineViewState OutlinePanel::view_state() const {
  OutlineViewState state;
  if (!outline_ || rows_.empty()) return state;
  for (QStandardItem* row : rows_)
    if (row != nullptr && tree_->isExpanded(row->index()))
      state.expanded.insert(row->data(kIdRole).toString());
  state.selected = selected_ids();
  state.scroll = tree_->verticalScrollBar()->value();
  state.valid = true;
  return state;
}

void OutlinePanel::set_outline(std::shared_ptr<const view::Outline> outline, bool keep_view_state) {
  // 같은 문서의 편집 뒤: 펼침·선택·스크롤을 id 로 기억해 둔다
  set_outline(std::move(outline), keep_view_state ? view_state() : OutlineViewState{});
}

void OutlinePanel::set_outline(std::shared_ptr<const view::Outline> outline,
                               const OutlineViewState& restore) {
  const bool keep = restore.valid;
  const QSet<QString>& expanded = restore.expanded;
  outline_ = std::move(outline);
  highlighted_ = -1;
  rows_.clear();
  // 모델 신호는 막지 않는다 (뷰가 modelReset·rowsInserted 를 받아야 옛 색인을 버린다). 다시 채우는
  // 동안의 itemChanged 는 rebuilding_ 으로 거른다
  const QScopedValueRollback rebuilding(rebuilding_, true);
  model_->clear();

  const bool has_items = outline_ && !outline_->empty();
  notice_label_->setVisible(outline_ && (outline_->truncated || outline_->cycle_detected));
  if (!has_items) {
    stack_->setCurrentWidget(empty_label_);
    pending_select_.reset();
    return;
  }

  rows_.assign(outline_->items.size(), nullptr);
  {
    QStandardItem* root = model_->invisibleRootItem();
    // 전위 순서라 부모가 항상 먼저 만들어진다
    for (int i = 0; i < outline_->size(); ++i) {
      const auto& item = outline_->items[to_size(i)];
      const QString raw =
          QString::fromUtf8(item.title.data(), static_cast<qsizetype>(item.title.size()));
      const QString plain = raw.simplified();
      const QString title = plain.isEmpty() ? tr("(Untitled)") : plain;
      auto* row = new QStandardItem(title);
      row->setData(i, kItemRole);
      row->setData(QString::fromStdString(item.id), kIdRole);
      row->setData(plain, kTitleRole);
      row->setToolTip(title);
      row->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable |
                    Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
      if (!item.target) row->setForeground(palette().brush(QPalette::Disabled, QPalette::Text));
      QStandardItem* parent =
          item.parent >= 0 && item.parent < i ? rows_[to_size(item.parent)] : root;
      if (parent == nullptr) parent = root;
      parent->appendRow(row);
      rows_[to_size(i)] = row;
    }
  }
  // 처음에는 /Count > 0 인 항목만 펼친다 (문서 작성자가 의도한 초기 상태). 편집 뒤에는 이전 상태
  for (int i = 0; i < outline_->size(); ++i) {
    const QString id = rows_[to_size(i)]->data(kIdRole).toString();
    const bool open = keep ? expanded.contains(id) : outline_->items[to_size(i)].open;
    if (open) tree_->setExpanded(rows_[to_size(i)]->index(), true);
  }
  stack_->setCurrentWidget(tree_);
  if (keep) {
    select_items(restore.selected);
    tree_->verticalScrollBar()->setValue(restore.scroll);
  }
  if (pending_select_) {
    const auto [id, edit] = *pending_select_;
    pending_select_.reset();
    const QModelIndex index = index_of(id);
    if (index.isValid()) {
      tree_->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
      tree_->scrollTo(index, QAbstractItemView::EnsureVisible);
      if (edit && editable_) {
        tree_->setFocus();
        tree_->edit(index);
      }
    }
  }
}

QModelIndex OutlinePanel::index_of(const QString& id) const {
  for (QStandardItem* row : rows_)
    if (row != nullptr && row->data(kIdRole).toString() == id) return row->index();
  return {};
}

QString OutlinePanel::id_at(const QModelIndex& index) const {
  return index.isValid() ? index.data(kIdRole).toString() : QString();
}

void OutlinePanel::select_items(const QStringList& ids) {
  QItemSelection selection;
  QModelIndex current;
  for (const QString& id : ids) {
    const QModelIndex index = index_of(id);
    if (!index.isValid()) continue;
    selection.select(index, index);
    if (!current.isValid()) current = index;
  }
  tree_->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
  if (current.isValid())
    tree_->selectionModel()->setCurrentIndex(current, QItemSelectionModel::NoUpdate);
}

QStringList OutlinePanel::selected_ids() const {
  QSet<QString> picked;
  for (const QModelIndex& index : tree_->selectionModel()->selectedIndexes())
    picked.insert(id_at(index));
  QStringList out;
  // 문서(전위) 순서로, 조상이 함께 골라진 항목은 뺀다
  for (QStandardItem* row : rows_) {
    if (row == nullptr) continue;
    const QString id = row->data(kIdRole).toString();
    if (!picked.contains(id)) continue;
    bool covered = false;
    for (QModelIndex at = row->index().parent(); at.isValid() && !covered; at = at.parent())
      covered = picked.contains(id_at(at));
    if (!covered) out.push_back(id);
  }
  return out;
}

bool OutlinePanel::drop_ids(const QStringList& ids, const QModelIndex& parent, int row) {
  auto* data = new QMimeData;
  data->setData(QString::fromLatin1(kMime), ids.join(QLatin1Char('\n')).toUtf8());
  const bool can = model_->canDropMimeData(data, Qt::MoveAction, row, 0, parent);
  if (can) model_->dropMimeData(data, Qt::MoveAction, row, 0, parent);
  delete data;
  return can;
}

void OutlinePanel::request_add(bool as_child) {
  if (!editable_) return;
  const QModelIndex current = tree_->currentIndex();
  if (as_child && current.isValid()) {
    emit add_requested(id_at(current), -1);
    return;
  }
  if (current.isValid() && stack_->currentWidget() == tree_) {
    // 고른 항목의 다음 형제로
    emit add_requested(id_at(current.parent()), current.row() + 1);
    return;
  }
  emit add_requested(QString(), -1);
}

void OutlinePanel::show_context_menu(const QPoint& pos) {
  const QModelIndex at = tree_->indexAt(pos);
  if (at.isValid() && !tree_->selectionModel()->isSelected(at))
    tree_->selectionModel()->setCurrentIndex(at, QItemSelectionModel::ClearAndSelect);
  QMenu menu(this);
  QAction* add = menu.addAction(tr("Add Bookmark"), this, [this] { request_add(false); });
  QAction* child = menu.addAction(tr("Add Child Bookmark"), this, [this] { request_add(true); });
  menu.addSeparator();
  QAction* rename = menu.addAction(tr("Rename"), this, [this] {
    if (tree_->currentIndex().isValid()) tree_->edit(tree_->currentIndex());
  });
  QAction* retarget = menu.addAction(tr("Set Destination to Current Position"), this, [this] {
    if (const QString id = id_at(tree_->currentIndex()); !id.isEmpty()) emit retarget_requested(id);
  });
  menu.addSeparator();
  const int count = static_cast<int>(selected_ids().size());
  QAction* remove =
      menu.addAction(tr("Delete %n Bookmark(s)", nullptr, std::max(count, 1)), this, [this] {
        if (const QStringList ids = selected_ids(); !ids.isEmpty()) emit remove_requested(ids);
      });
  const bool on_item = at.isValid() && stack_->currentWidget() == tree_;
  add->setEnabled(editable_);
  child->setEnabled(editable_ && on_item);
  rename->setEnabled(editable_ && on_item);
  retarget->setEnabled(editable_ && on_item);
  remove->setEnabled(editable_ && count > 0);
  if (!editable_ && !block_reason_.isEmpty()) {
    menu.addSeparator();
    menu.addAction(block_reason_)->setEnabled(false);
  }
  menu.exec(tree_->viewport()->mapToGlobal(pos));
}

void OutlinePanel::on_item_changed(QStandardItem* item) {
  // 이름 편집기가 확정했다: 요청만 내고 표시는 원래 제목으로 (결과는 다음 스냅샷으로 온다)
  if (rebuilding_) return;
  const QString original = item->data(kTitleRole).toString();  // 빈 제목은 빈 값
  const QString edited = item->text();
  {
    const QScopedValueRollback guard(rebuilding_, true);
    item->setText(original.isEmpty() ? tr("(Untitled)") : original);
  }
  // 바쁜 동안(editable_ 이 잠시 꺼짐) 확정한 이름도 보낸다 — MainWindow 가 모았다가 실행한다 (#264)
  if (edited == original) return;
  const QString id = item->data(kIdRole).toString();
  if (!id.isEmpty()) emit rename_requested(id, edited);
}

bool OutlinePanel::eventFilter(QObject* watched, QEvent* event) {
  // 이름 편집기가 열려 있으면 키는 편집기로 가므로 여기서는 트리의 키만 본다
  if (watched == tree_ && event->type() == QEvent::KeyPress && editable_) {
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) {
      if (const QStringList ids = selected_ids(); !ids.isEmpty()) {
        emit remove_requested(ids);
        return true;
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}

int OutlinePanel::row_count() const noexcept {
  return static_cast<int>(rows_.size());
}

void OutlinePanel::highlight_for(int page, double y_pt) {
  if (!outline_ || outline_->empty() || page < 0) return;
  int index = outline_->item_at(page, y_pt);
  // 같은 위치를 가리키는 항목이 여럿이면(예: 장과 첫 절이 같은 쪽 맨 위) 사용자가 고른 항목을
  // 유지한다
  if (index >= 0 && highlighted_ >= 0 && highlighted_ != index) {
    const auto& now = outline_->items[to_size(highlighted_)];
    const auto& found = outline_->items[to_size(index)];
    if (now.target && found.target && now.target->kind == view::LinkKind::kPage &&
        found.target->kind == view::LinkKind::kPage && now.target->page == found.target->page &&
        now.approx_y == found.approx_y) {
      index = highlighted_;
    }
  }
  if (index == highlighted_) return;
  // 사용자가 트리를 만지는 중(포인터가 위에 있음)이면 선택만 바꾸고 스크롤로 끌고 가지 않는다
  select_item(index, !tree_->underMouse());
}

void OutlinePanel::select_item(int item_index, bool scroll) {
  highlighted_ = item_index;
  const QSignalBlocker blocker(tree_->selectionModel());
  if (item_index < 0 || to_size(item_index) >= rows_.size()) {
    tree_->selectionModel()->clearSelection();
    tree_->viewport()->update();
    return;
  }
  const QModelIndex index = rows_[to_size(item_index)]->index();
  tree_->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
  // QTreeView::scrollTo 는 접힌 조상을 펼쳐 항목을 보이게 한다
  if (scroll) tree_->scrollTo(index, QAbstractItemView::EnsureVisible);
  tree_->viewport()->update();
}

void OutlinePanel::activate_item(int item_index) {
  if (item_index < 0 || to_size(item_index) >= rows_.size()) return;
  on_index_activated(rows_[to_size(item_index)]->index());
}

void OutlinePanel::on_index_activated(const QModelIndex& index) {
  if (!outline_ || !index.isValid()) return;
  const int item_index = index.data(kItemRole).toInt();
  if (item_index < 0 || item_index >= outline_->size()) return;
  highlighted_ = item_index;
  const auto& item = outline_->items[to_size(item_index)];
  if (item.target) emit item_activated(*item.target);
}

}  // namespace onpdf::app

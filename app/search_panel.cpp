#include "search_panel.h"

#include "design/components.h"
#include "design/theme.h"
#include <QAbstractListModel>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>
#include <vector>

namespace onpdf::app {

// 결과 목록: 행 = 쪽 순서로 편 결과. 행마다 글을 미리 만들지 않고 세션의 문맥을 그때 읽는다
// (결과 10만 개). 세션 내용이 바뀌면 SearchPanel::set_results 가 reload 를 부른다
class SearchResultsModel : public QAbstractListModel {
 public:
  enum Role { kPageRole = Qt::UserRole + 1, kIndexRole, kMatchStartRole, kMatchSizeRole };
  using QAbstractListModel::QAbstractListModel;

  void reload(const view::SearchSession* session) {
    std::vector<int> pages;
    std::vector<int> first_row;
    int total = 0;
    if (session != nullptr) {
      for (const int page : session->pages_with_hits()) {
        const auto* hits = session->hits_on(page);
        if (hits == nullptr || hits->empty()) continue;
        pages.push_back(page);
        first_row.push_back(total);
        total += static_cast<int>(hits->size());
      }
    }
    // 행 구성이 같으면(다음·이전 결과로 옮겼을 뿐) 목록을 초기화하지 않는다 — 스크롤·hover 유지
    if (session == session_ && pages == pages_ && first_row == first_row_ && total == total_) {
      if (total_ > 0) emit dataChanged(index(0, 0), index(total_ - 1, 0));
      return;
    }
    beginResetModel();
    session_ = session;
    pages_ = std::move(pages);
    first_row_ = std::move(first_row);
    total_ = total;
    endResetModel();
  }
  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override {
    return parent.isValid() ? 0 : total_;
  }
  // row → (쪽, 쪽 안 순번). 없으면 false
  [[nodiscard]] bool locate(int row, int& page, std::size_t& index) const {
    if (row < 0 || row >= total_) return false;
    const auto it = std::upper_bound(first_row_.begin(), first_row_.end(), row);
    const auto slot = static_cast<std::size_t>(it - first_row_.begin()) - 1;
    page = pages_[slot];
    index = static_cast<std::size_t>(row - first_row_[slot]);
    return true;
  }
  [[nodiscard]] int row_of(int page, std::size_t index) const {
    const auto it = std::lower_bound(pages_.begin(), pages_.end(), page);
    if (it == pages_.end() || *it != page) return -1;
    const auto slot = static_cast<std::size_t>(it - pages_.begin());
    const int end = slot + 1 < first_row_.size() ? first_row_[slot + 1] : total_;
    const int row = first_row_[slot] + static_cast<int>(index);
    return index < static_cast<std::size_t>(end - first_row_[slot]) ? row : -1;  // 그 쪽 안에서만
  }
  [[nodiscard]] const view::HitContext* context(int row) const {
    int page = -1;
    std::size_t index = 0;
    if (session_ == nullptr || !locate(row, page, index)) return nullptr;
    const auto* contexts = session_->contexts_on(page);
    return contexts != nullptr && index < contexts->size() ? &(*contexts)[index] : nullptr;
  }
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    int page = -1;
    std::size_t at = 0;
    if (!index.isValid() || !locate(index.row(), page, at)) return {};
    const view::HitContext* c = context(index.row());
    switch (role) {
      case Qt::DisplayRole:
      case Qt::ToolTipRole:
        return c != nullptr ? QString::fromStdString(c->text) : QString();
      case Qt::AccessibleTextRole:
        return SearchPanel::tr("Page %1: %2")
            .arg(page + 1)
            .arg(c != nullptr ? QString::fromStdString(c->text) : QString());
      case kPageRole:
        return page;
      case kIndexRole:
        return static_cast<qulonglong>(at);
      case kMatchStartRole:  // UTF-16 위치로 바꿔 준다
        return c != nullptr ? QString::fromUtf8(c->text.data(), c->match_start).size() : 0;
      case kMatchSizeRole:
        return c != nullptr
                   ? QString::fromUtf8(c->text.data() + c->match_start, c->match_size).size()
                   : 0;
      default:
        return {};
    }
  }

 private:
  const view::SearchSession* session_ = nullptr;
  std::vector<int> pages_;      // 결과가 있는 쪽 (오름차순)
  std::vector<int> first_row_;  // pages_[i] 의 첫 행
  int total_ = 0;
};

namespace {

// 두 줄 행: "N쪽" (흐리게) / 문맥 (일치 부분 굵게·강조색, 넘치면 말줄임)
class ResultDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex&) const override {
    const int line = QFontMetrics(option.font).height();
    return {0, 2 * line + 2 * design::space::kXs + design::space::kXxs};
  }
  void paint(QPainter* p, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    const design::Theme& t = design::current();
    const bool selected = option.state & QStyle::State_Selected;
    p->save();
    if (selected) {
      p->fillRect(option.rect, design::to_qcolor(t.shell.brand_soft));
    } else if (option.state & QStyle::State_MouseOver) {
      p->fillRect(option.rect, design::to_qcolor(t.shell.tab_hover));
    }
    const QFontMetrics fm(option.font);
    const QRect box = option.rect.adjusted(design::space::kS, design::space::kXs,
                                           -design::space::kS, -design::space::kXs);
    p->setFont(option.font);
    p->setPen(design::to_qcolor(selected ? t.shell.text : t.shell.text_muted));
    p->drawText(
        QRect(box.left(), box.top(), box.width(), fm.height()), Qt::AlignLeft | Qt::AlignVCenter,
        SearchPanel::tr("Page %1").arg(index.data(SearchResultsModel::kPageRole).toInt() + 1));

    const QString text = index.data(Qt::DisplayRole).toString();
    const int start = index.data(SearchResultsModel::kMatchStartRole).toInt();
    const int size = index.data(SearchResultsModel::kMatchSizeRole).toInt();
    QFont bold = option.font;
    bold.setWeight(QFont::Bold);
    const QFontMetrics bold_fm(bold);
    // 일치 부분이 보이도록: 앞 문맥이 길면 앞을 잘라 일치가 폭의 1/3 안쪽에서 시작하게 한다
    QString before = text.left(start);
    const QString match = text.mid(start, size);
    const QString after = text.mid(start + size);
    const int room = box.width();
    const int before_room =
        std::max(0, std::min(room / 3, room - bold_fm.horizontalAdvance(match)));
    before = fm.elidedText(before, Qt::ElideLeft, before_room);
    int x = box.left();
    const int y = box.top() + fm.height() + design::space::kXxs;
    const auto draw = [&](const QString& piece, const QFont& font, const QFontMetrics& metrics,
                          const design::Rgba& color, Qt::TextElideMode elide) {
      const int left = box.right() - x + 1;
      if (left <= 0 || piece.isEmpty()) return;
      const QString shown = metrics.elidedText(piece, elide, left);
      p->setFont(font);
      p->setPen(design::to_qcolor(color));
      p->drawText(QRect(x, y, left, metrics.height()), Qt::AlignLeft | Qt::AlignVCenter, shown);
      x += metrics.horizontalAdvance(shown);
    };
    draw(before, option.font, fm, t.shell.text, Qt::ElideNone);
    draw(match, bold, bold_fm, t.shell.brand_text, Qt::ElideRight);
    draw(after, option.font, fm, t.shell.text, Qt::ElideRight);
    p->restore();
  }
};

}  // namespace

SearchPanel::SearchPanel(QWidget* parent) : QWidget(parent) {
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(design::space::kS, design::space::kXs, design::space::kS,
                             design::space::kXs);
  layout->setSpacing(design::space::kXs);

  edit_ = new QLineEdit(this);
  edit_->setPlaceholderText(tr("Find in document"));
  edit_->setClearButtonEnabled(true);
  edit_->setObjectName(QStringLiteral("search_edit"));
  edit_->installEventFilter(this);
  status_ = new QLabel(this);
  auto make_button = [this](const QString& text, const QString& tip, bool checkable = false) {
    auto* b = new QToolButton(this);
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    return b;
  };
  prev_ = make_button(QStringLiteral("‹"), tr("Previous result (Shift+Enter)"));
  next_ = make_button(QStringLiteral("›"), tr("Next result (Enter)"));
  case_ = make_button(QStringLiteral("Aa"), tr("Match case"), true);
  word_ = make_button(tr("Word"), tr("Match whole words"), true);
  replace_toggle_ = make_button(QStringLiteral("⇄"), tr("Show replace"), true);
  replace_toggle_->setObjectName(QStringLiteral("replace_toggle"));
  close_ = make_button(QStringLiteral("✕"), tr("Close (Esc)"));

  auto* find_row = new QHBoxLayout;
  find_row->setContentsMargins(0, 0, 0, 0);
  find_row->setSpacing(design::space::kXs);
  find_row->addWidget(edit_, 1);
  find_row->addWidget(replace_toggle_);
  layout->addLayout(find_row);
  auto* tools = new QHBoxLayout;
  tools->setContentsMargins(0, 0, 0, 0);
  tools->setSpacing(design::space::kXs);
  tools->addWidget(status_, 1);
  tools->addWidget(prev_);
  tools->addWidget(next_);
  tools->addWidget(case_);
  tools->addWidget(word_);
  tools->addWidget(close_);
  layout->addLayout(tools);

  // 바꾸기 (#467)
  replace_row_ = new QWidget(this);
  auto* replace_layout = new QVBoxLayout(replace_row_);
  replace_layout->setContentsMargins(0, 0, 0, 0);
  replace_layout->setSpacing(design::space::kXs);
  replace_edit_ = new QLineEdit(replace_row_);
  replace_edit_->setPlaceholderText(tr("Replace with"));
  replace_edit_->setClearButtonEnabled(true);
  replace_edit_->setObjectName(QStringLiteral("replace_edit"));
  replace_edit_->installEventFilter(this);
  replace_layout->addWidget(replace_edit_);
  auto* replace_buttons = new QHBoxLayout;
  replace_buttons->setSpacing(design::space::kXs);
  replace_one_ = new QPushButton(tr("Replace"), replace_row_);
  replace_one_->setObjectName(QStringLiteral("replace_one"));
  replace_one_->setToolTip(tr("Replace this result and go to the next (Enter)"));
  replace_all_ = new QPushButton(tr("Replace All..."), replace_row_);
  replace_all_->setObjectName(QStringLiteral("replace_all"));
  replace_all_->setToolTip(tr("Preview and replace every result"));
  replace_buttons->addWidget(replace_one_, 1);
  replace_buttons->addWidget(replace_all_, 1);
  replace_layout->addLayout(replace_buttons);
  layout->addWidget(replace_row_);
  replace_row_->hide();
  set_replace_state(false, false, false);
  connect(replace_toggle_, &QToolButton::toggled, replace_row_, &QWidget::setVisible);
  connect(replace_one_, &QPushButton::clicked, this, &SearchPanel::replace_requested);
  connect(replace_all_, &QPushButton::clicked, this, [this] {
    if (replace_running_)
      emit stop_requested();
    else
      emit replace_all_requested();
  });

  model_ = new SearchResultsModel(this);
  results_ = new QListView(this);
  results_->setObjectName(QStringLiteral("search_results"));
  results_->setAccessibleName(tr("Search results"));
  results_->setModel(model_);
  results_->setItemDelegate(new ResultDelegate(results_));
  results_->setUniformItemSizes(true);
  results_->setFrameShape(QFrame::NoFrame);
  results_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  results_->setMouseTracking(true);
  results_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  layout->addWidget(results_, 1);
  const auto activate = [this](const QModelIndex& index) {
    int page = -1;
    std::size_t at = 0;
    if (model_->locate(index.row(), page, at)) emit result_activated(page, at);
  };
  connect(results_, &QListView::clicked, this, activate);
  connect(results_, &QListView::activated, this, activate);

  debounce_.setSingleShot(true);
  debounce_.setInterval(kDebounceMs);
  connect(&debounce_, &QTimer::timeout, this, &SearchPanel::emit_query);
  // 확정 텍스트만 쓴다: IME 조합 중인 글자는 QLineEdit::text() 에 들어오지 않는다
  connect(edit_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
  connect(case_, &QToolButton::toggled, this, &SearchPanel::emit_query);
  connect(word_, &QToolButton::toggled, this, &SearchPanel::emit_query);
  connect(prev_, &QToolButton::clicked, this, &SearchPanel::previous_requested);
  connect(next_, &QToolButton::clicked, this, &SearchPanel::next_requested);
  connect(close_, &QToolButton::clicked, this, &SearchPanel::close_bar);
}

void SearchPanel::open_with(const QString& initial) {
  if (!initial.isEmpty() && initial != edit_->text()) {
    edit_->setText(initial);  // 디바운스 후 검색
  }
  edit_->setFocus(Qt::ShortcutFocusReason);
  edit_->selectAll();
}

void SearchPanel::show_replace(bool shown) {
  replace_toggle_->setChecked(shown);
  if (shown && !edit_->text().isEmpty()) replace_edit_->setFocus(Qt::ShortcutFocusReason);
}

bool SearchPanel::replace_shown() const {
  return replace_toggle_->isChecked();
}

QString SearchPanel::replacement() const {
  return replace_edit_->text();
}

void SearchPanel::set_replace_state(bool one, bool all, bool running) {
  replace_running_ = running;
  replace_one_->setEnabled(one && !running);
  replace_all_->setEnabled(all || running);
  replace_all_->setText(running ? tr("Stop") : tr("Replace All..."));
}

QString SearchPanel::query() const {
  return edit_->text();
}

view::SearchOptions SearchPanel::options() const {
  view::SearchOptions o;
  o.match_case = case_->isChecked();
  o.whole_word = word_->isChecked();
  return o;
}

QString SearchPanel::status_text() const {
  return status_->text();
}

void SearchPanel::emit_query() {
  debounce_.stop();
  emit query_changed(edit_->text(), options());
}

void SearchPanel::close_bar() {
  debounce_.stop();  // 닫은 뒤에 대기 중이던 검색이 실행되지 않도록
  emit closed();
}

void SearchPanel::set_results(const view::SearchSession* session) {
  model_->reload(session);
}

void SearchPanel::set_current(int page, std::size_t index_on_page) {
  const int row = page < 0 ? -1 : model_->row_of(page, index_on_page);
  if (row < 0) {
    results_->clearSelection();
    results_->setCurrentIndex({});
    return;
  }
  const QModelIndex index = model_->index(row, 0);
  results_->setCurrentIndex(index);
  results_->scrollTo(index);
}

int SearchPanel::result_count() const {
  return model_->rowCount();
}

SearchPanel::Row SearchPanel::result_row(int row) const {
  Row out;
  int page = -1;
  if (!model_->locate(row, page, out.index)) return out;
  out.page = page;
  out.text = model_->index(row, 0).data(Qt::DisplayRole).toString();
  return out;
}

void SearchPanel::set_no_match(bool no_match) {
  design::set_field_state(*edit_,
                          no_match ? design::FieldState::kError : design::FieldState::kNormal);
}

void SearchPanel::set_status(std::size_t ordinal, std::size_t total, bool searching, bool truncated,
                             bool no_text) {
  if (edit_->text().trimmed().isEmpty()) {
    status_->clear();
    set_no_match(false);
    return;
  }
  if (no_text) {
    status_->setText(tr("No text"));
    status_->setToolTip(tr("This document has no searchable text (it may be a scan)"));
    set_no_match(true);
    return;
  }
  status_->setToolTip({});
  if (total == 0) {
    status_->setText(searching ? tr("Searching…") : tr("No results"));
    set_no_match(!searching);
    return;
  }
  set_no_match(false);
  // 시작 쪽이 아직 검색 중이면 현재 결과가 정해지지 않았다
  QString text = ordinal == 0 ? QStringLiteral("– / %1").arg(total)
                              : QStringLiteral("%1 / %2").arg(ordinal).arg(total);
  if (truncated) {
    text += tr("+ (too many)");
  } else if (searching) {
    text += QStringLiteral("+");
  }
  status_->setText(text);
}

bool SearchPanel::eventFilter(QObject* watched, QEvent* event) {
  if (watched == replace_edit_ && event->type() == QEvent::KeyPress) {  // (#467)
    const int key = static_cast<QKeyEvent*>(event)->key();
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
      if (replace_one_->isEnabled()) emit replace_requested();
      return true;
    }
    if (key == Qt::Key_Escape) {
      close_bar();
      return true;
    }
  }
  if (watched == edit_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
      if (debounce_.isActive()) emit_query();  // 디바운스 대기 중이면 먼저 검색
      if (key->modifiers() & Qt::ShiftModifier) {
        emit previous_requested();
      } else {
        emit next_requested();
      }
      return true;
    }
    if (key->key() == Qt::Key_Escape) {
      close_bar();
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

}  // namespace onpdf::app

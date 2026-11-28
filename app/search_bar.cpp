#include "search_bar.h"

#include "design/components.h"
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QToolButton>

namespace onpdf::app {

SearchBar::SearchBar(QWidget* parent) : QWidget(parent) {
  auto* layout = new QHBoxLayout(this);
  layout->setContentsMargins(design::space::kS, design::space::kXs, design::space::kS,
                             design::space::kXs);
  layout->setSpacing(design::space::kXs);

  edit_ = new QLineEdit(this);
  edit_->setPlaceholderText(tr("Find in document"));
  edit_->setClearButtonEnabled(true);
  edit_->setMinimumWidth(220);
  edit_->installEventFilter(this);
  status_ = new QLabel(this);
  status_->setMinimumWidth(110);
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
  close_ = make_button(QStringLiteral("✕"), tr("Close (Esc)"));

  layout->addWidget(new QLabel(tr("Find"), this));
  layout->addWidget(edit_, 1);
  layout->addWidget(status_);
  layout->addWidget(prev_);
  layout->addWidget(next_);
  layout->addWidget(case_);
  layout->addWidget(word_);
  layout->addWidget(close_);

  debounce_.setSingleShot(true);
  debounce_.setInterval(kDebounceMs);
  connect(&debounce_, &QTimer::timeout, this, &SearchBar::emit_query);
  // 확정 텍스트만 쓴다: IME 조합 중인 글자는 QLineEdit::text() 에 들어오지 않는다
  connect(edit_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
  connect(case_, &QToolButton::toggled, this, &SearchBar::emit_query);
  connect(word_, &QToolButton::toggled, this, &SearchBar::emit_query);
  connect(prev_, &QToolButton::clicked, this, &SearchBar::previous_requested);
  connect(next_, &QToolButton::clicked, this, &SearchBar::next_requested);
  connect(close_, &QToolButton::clicked, this, &SearchBar::close_bar);
  hide();
}

void SearchBar::open_with(const QString& initial) {
  show();
  if (!initial.isEmpty() && initial != edit_->text()) {
    edit_->setText(initial);  // 디바운스 후 검색
  }
  edit_->setFocus(Qt::ShortcutFocusReason);
  edit_->selectAll();
}

QString SearchBar::query() const {
  return edit_->text();
}

view::SearchOptions SearchBar::options() const {
  view::SearchOptions o;
  o.match_case = case_->isChecked();
  o.whole_word = word_->isChecked();
  return o;
}

QString SearchBar::status_text() const {
  return status_->text();
}

void SearchBar::emit_query() {
  debounce_.stop();
  emit query_changed(edit_->text(), options());
}

void SearchBar::close_bar() {
  debounce_.stop();  // 닫은 뒤에 대기 중이던 검색이 실행되지 않도록
  hide();
  emit closed();
}

void SearchBar::set_no_match(bool no_match) {
  design::set_field_state(*edit_,
                          no_match ? design::FieldState::kError : design::FieldState::kNormal);
}

void SearchBar::set_status(std::size_t ordinal, std::size_t total, bool searching, bool truncated,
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

bool SearchBar::eventFilter(QObject* watched, QEvent* event) {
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

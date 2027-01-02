#include "annotation_cards.h"

#include "annotation_index.h"
#include "annotation_panel.h"
#include "annotation_threads.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "properties_panel.h"
#include <QAbstractListModel>
#include <QAction>
#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QVBoxLayout>
#include <vector>

namespace onpdf::app {

namespace {

constexpr int kCardPad = design::space::kS;   // 카드 안쪽 여백
constexpr int kCardGap = design::space::kXs;  // 카드 사이
constexpr int kDot = 8;                       // 색 점
constexpr int kRadius = 8;
constexpr int kMaxBodyLines = 2;
constexpr int kReplyIndent = design::space::kM;  // 답글 깊이마다
constexpr int kBadgePad = 6;
constexpr int kComposerLines = 3;

enum Role {
  kHeaderRole = Qt::UserRole + 1,
  kBodyRole,
  kFooterRole,
  kColorRole,
  kSelectedRole,
  kRowKindRole,     // int(AnnotationCards::RowKind)
  kReplyCountRole,  // 뿌리 행: 답글 수
  kStateRole,       // 뿌리 행: 상태 배지 글 (없으면 빈 값)
  kStateToneRole,   // 0 없음 · 1 좋음(승인) · 2 경고(거절) · 3 흐림(취소·완료)
  kDepthRole,       // 답글 행: 들여쓰기 깊이
};

QString card_body(const engine::AnnotationInfo& a) {
  const QString marked = QString::fromStdString(a.marked_text).simplified();
  if (!marked.isEmpty()) return QStringLiteral("“%1”").arg(marked);
  return QString::fromStdString(a.contents).simplified();
}

int state_tone(engine::ReviewState state) {
  switch (state) {
    case engine::ReviewState::kAccepted:
      return 1;
    case engine::ReviewState::kRejected:
      return 2;
    case engine::ReviewState::kCancelled:
    case engine::ReviewState::kCompleted:
      return 3;
    case engine::ReviewState::kNone:
      break;
  }
  return 0;
}

}  // namespace

QString review_state_text(engine::ReviewState state) {
  switch (state) {
    case engine::ReviewState::kAccepted:
      return AnnotationCards::tr("Accepted");
    case engine::ReviewState::kRejected:
      return AnnotationCards::tr("Rejected");
    case engine::ReviewState::kCancelled:
      return AnnotationCards::tr("Cancelled");
    case engine::ReviewState::kCompleted:
      return AnnotationCards::tr("Completed");
    case engine::ReviewState::kNone:
      break;
  }
  return AnnotationCards::tr("No status");
}

// 한 행: 스레드 뿌리(카드) 또는 고른 스레드의 답글
struct AnnotationCard {
  AnnotationCards::RowKind kind = AnnotationCards::RowKind::kRoot;
  int page = -1;
  const engine::AnnotationInfo* info = nullptr;
  std::string root_id;  // 답글 행이 속한 스레드
  int depth = 0;
  int reply_count = 0;  // 뿌리 행
  engine::ReviewState state = engine::ReviewState::kNone;
};
using Card = AnnotationCard;

// AnnotationIndex 의 목록을 스레드로 묶고 필터로 걸러 보인다. 포인터는 index 의 목록을 가리키므로
// index 가 changed 를 보내면 바로 rebuild 한다
class AnnotationCardModel : public QAbstractListModel {
 public:
  using QAbstractListModel::QAbstractListModel;

  void rebuild(const AnnotationIndex* index, AnnotationCards::Filter filter, const QString& author,
               int selected_page, const QString& selected_id) {
    beginResetModel();
    cards_.clear();
    thread_count_ = 0;
    root_rows_ = 0;
    selected_page_ = selected_page;
    selected_id_ = selected_id.toStdString();
    selected_state_ = engine::ReviewState::kNone;
    selected_found_ = false;
    now_ = QDateTime::currentDateTime();
    if (index != nullptr) {
      const std::string me = author.toStdString();
      for (const auto& [page, list] : index->lists()) {
        for (const AnnotationThread& t : build_threads(list)) {
          ++thread_count_;
          const bool selected = page == selected_page_ && t.root->id == selected_id_;
          if (selected) {
            selected_found_ = true;
            selected_state_ = t.state;
          }
          if (!accepts(t, filter, me)) continue;
          cards_.push_back({AnnotationCards::RowKind::kRoot, page, t.root, t.root->id, 0,
                            t.reply_count(), t.state});
          ++root_rows_;
          if (!selected) continue;
          for (const ThreadReply& r : t.replies)
            cards_.push_back(
                {AnnotationCards::RowKind::kReply, page, r.info, t.root->id, r.depth, 0});
        }
      }
    }
    endResetModel();
  }

  [[nodiscard]] const Card* card(int row) const {
    return row >= 0 && row < static_cast<int>(cards_.size())
               ? &cards_[static_cast<std::size_t>(row)]
               : nullptr;
  }
  [[nodiscard]] int thread_count() const noexcept { return thread_count_; }
  [[nodiscard]] int root_rows() const noexcept { return root_rows_; }
  [[nodiscard]] bool selected_found() const noexcept { return selected_found_; }
  [[nodiscard]] engine::ReviewState selected_state() const noexcept { return selected_state_; }

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override {
    return parent.isValid() ? 0 : static_cast<int>(cards_.size());
  }

  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    const Card* c = card(index.row());
    if (c == nullptr) return {};
    const engine::AnnotationInfo& a = *c->info;
    const bool reply = c->kind == AnnotationCards::RowKind::kReply;
    switch (role) {
      case Qt::DisplayRole:
      case Qt::AccessibleTextRole: {
        QString text =
            QStringLiteral("%1, %2. %3")
                .arg(data(index, kHeaderRole).toString(), data(index, kBodyRole).toString(),
                     data(index, kFooterRole).toString());
        if (const QString state = data(index, kStateRole).toString(); !state.isEmpty())
          text += QStringLiteral(" (%1)").arg(state);
        return text;
      }
      case kHeaderRole: {
        if (reply) {
          QStringList parts;
          parts << (a.author.empty() ? AnnotationCards::tr("Reply")
                                     : QString::fromStdString(a.author));
          const std::string& when = a.modified.empty() ? a.creation_date : a.modified;
          if (!when.empty()) parts << relative_time(when, now_);
          return parts.join(QStringLiteral(" · "));
        }
        return AnnotationCards::tr("%1 · p.%2").arg(annotation_kind_text(a.kind)).arg(c->page + 1);
      }
      case kBodyRole:
        return reply ? QString::fromStdString(a.contents).simplified() : card_body(a);
      case kFooterRole: {
        if (reply) return QString();
        QStringList parts;
        if (!a.author.empty()) parts << QString::fromStdString(a.author);
        if (!a.modified.empty()) parts << relative_time(a.modified, now_);
        if (c->reply_count > 0)
          parts << AnnotationCards::tr("%n reply(ies)", nullptr, c->reply_count);
        return parts.join(QStringLiteral(" · "));
      }
      case kColorRole:
        return !reply && a.has_color ? QColor(a.color.r, a.color.g, a.color.b) : QVariant();
      case kSelectedRole:
        return !reply && c->page == selected_page_ && a.id == selected_id_;
      case kRowKindRole:
        return static_cast<int>(c->kind);
      case kReplyCountRole:
        return c->reply_count;
      case kStateRole:
        return !reply && c->state != engine::ReviewState::kNone ? review_state_text(c->state)
                                                                : QString();
      case kStateToneRole:
        return reply ? 0 : state_tone(c->state);
      case kDepthRole:
        return c->depth;
      case Qt::ToolTipRole:
        return QString::fromStdString(a.contents);
      default:
        return {};
    }
  }

 private:
  static bool accepts(const AnnotationThread& t, AnnotationCards::Filter filter,
                      const std::string& me) {
    const engine::AnnotationInfo& a = *t.root;
    switch (filter) {
      case AnnotationCards::Filter::kAll:
        return true;
      case AnnotationCards::Filter::kHighlight:
        return a.kind == engine::AnnotationKind::kHighlight;
      case AnnotationCards::Filter::kNote:
        return a.kind == engine::AnnotationKind::kText;
      case AnnotationCards::Filter::kMine: {
        if (me.empty()) return false;
        if (a.author == me) return true;
        for (const ThreadReply& r : t.replies)
          if (r.info->author == me) return true;
        return false;
      }
    }
    return true;
  }

  std::vector<Card> cards_;
  int thread_count_ = 0;
  int root_rows_ = 0;
  int selected_page_ = -1;
  std::string selected_id_;
  bool selected_found_ = false;
  engine::ReviewState selected_state_ = engine::ReviewState::kNone;
  QDateTime now_;
};

namespace {

// 카드 그리기: 둥근 사각형 + 색 점 · 머리 [상태 배지] / 본문(두 줄 말줄임) / 꼬리(작성자 · 시각 ·
// 답글 N). 답글 행: 깊이만큼 들여쓰고 왼쪽 세로선 + 작성자 · 시각 / 내용
class CardDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex& index) const override {
    const bool reply =
        index.data(kRowKindRole).toInt() == static_cast<int>(AnnotationCards::RowKind::kReply);
    const QFontMetrics fm(option.font);
    const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
    const QFontMetrics fs(strong);
    const int indent = reply ? index.data(kDepthRole).toInt() * kReplyIndent : 0;
    const int width = std::max(80, option.rect.width() - 2 * kCardPad - indent);
    const QString body = index.data(kBodyRole).toString();
    int body_lines = 0;
    if (!body.isEmpty()) {
      const QRect r = fm.boundingRect(QRect(0, 0, width, 10000), Qt::TextWordWrap, body);
      body_lines = std::min(kMaxBodyLines, std::max(1, r.height() / std::max(1, fm.lineSpacing())));
    }
    const bool footer = !index.data(kFooterRole).toString().isEmpty();
    const int h = 2 * kCardPad + fs.height() + body_lines * fm.lineSpacing() +
                  (footer ? fm.height() + design::space::kXs : 0) + kCardGap;
    return {option.rect.width(), h};
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    const design::ShellRoles& shell = design::current().shell;
    const bool reply =
        index.data(kRowKindRole).toInt() == static_cast<int>(AnnotationCards::RowKind::kReply);
    const bool selected = index.data(kSelectedRole).toBool();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const int indent = reply ? index.data(kDepthRole).toInt() * kReplyIndent : 0;
    const QRectF card = QRectF(option.rect).adjusted(0.5 + indent, 0.5, -0.5, -kCardGap - 0.5);
    QPainterPath path;
    path.addRoundedRect(card, kRadius, kRadius);
    painter->fillPath(path, design::to_qcolor(selected ? shell.brand_soft : shell.surface));
    painter->setPen(
        QPen(design::to_qcolor(selected ? shell.brand : shell.line), selected ? 1.5 : 1.0));
    if (option.state & QStyle::State_HasFocus && !selected)
      painter->setPen(QPen(design::to_qcolor(shell.brand), 1.0, Qt::DashLine));
    painter->drawPath(path);
    if (reply) {  // 스레드 세로선
      painter->setPen(QPen(design::to_qcolor(shell.brand_soft), 2.0));
      painter->drawLine(QPointF(card.left() + 1, card.top() + kCardPad),
                        QPointF(card.left() + 1, card.bottom() - kCardPad));
    }

    const QRect inner =
        option.rect.adjusted(kCardPad + indent, kCardPad, -kCardPad, -kCardPad - kCardGap);
    const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
    const QFontMetrics fs(strong);
    const QFontMetrics fm(option.font);
    int x = inner.left();
    int y = inner.top();
    int header_right = inner.right();
    if (const QString state = index.data(kStateRole).toString(); !state.isEmpty()) {
      // 상태 배지: 점 + 글, 머리 오른쪽 (#389)
      const int tone = index.data(kStateToneRole).toInt();
      const design::Rgba mark = tone == 1   ? shell.good_mark
                                : tone == 2 ? shell.warn_mark
                                            : shell.text_muted;
      const design::Rgba text = tone == 1   ? shell.good_text
                                : tone == 2 ? shell.warn_text
                                            : shell.text_muted;
      const int text_w = fm.horizontalAdvance(state);
      const int badge_w = text_w + kDot + design::space::kXs + 2 * kBadgePad;
      const QRectF badge(inner.right() - badge_w, y, badge_w, fs.height());
      QPainterPath badge_path;
      badge_path.addRoundedRect(badge, badge.height() / 2.0, badge.height() / 2.0);
      painter->setPen(QPen(design::to_qcolor(shell.line), 1.0));
      painter->setBrush(design::to_qcolor(shell.surface));
      painter->drawPath(badge_path);
      painter->setPen(Qt::NoPen);
      painter->setBrush(design::to_qcolor(mark));
      painter->drawEllipse(
          QRectF(badge.left() + kBadgePad, badge.center().y() - kDot / 2.0, kDot, kDot));
      painter->setFont(option.font);
      painter->setPen(design::to_qcolor(text));
      painter->drawText(QRectF(badge.left() + kBadgePad + kDot + design::space::kXs, badge.top(),
                               text_w, badge.height()),
                        Qt::AlignLeft | Qt::AlignVCenter, state);
      header_right = static_cast<int>(badge.left()) - design::space::kXs;
    }
    if (const QVariant c = index.data(kColorRole); c.isValid()) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(c.value<QColor>());
      painter->drawEllipse(QRectF(x, y + (fs.height() - kDot) / 2.0, kDot, kDot));
      x += kDot + design::space::kXs;
    }
    painter->setFont(reply ? option.font : strong);
    painter->setPen(design::to_qcolor(reply ? shell.text_muted : shell.text));
    painter->drawText(
        QRect(x, y, header_right - x, fs.height()), Qt::AlignLeft | Qt::AlignVCenter,
        fs.elidedText(index.data(kHeaderRole).toString(), Qt::ElideRight, header_right - x));
    y += fs.height();
    painter->setFont(option.font);
    const QString body = index.data(kBodyRole).toString();
    if (!body.isEmpty()) {
      // 두 줄까지: 첫 줄은 줄바꿈, 둘째 줄은 나머지를 말줄임
      QStringList lines;
      QString rest = body;
      for (int i = 0; i < kMaxBodyLines && !rest.isEmpty(); ++i) {
        if (i == kMaxBodyLines - 1) {
          lines << fm.elidedText(rest, Qt::ElideRight, inner.width());
          break;
        }
        auto cut = static_cast<int>(rest.size());
        while (cut > 1 && fm.horizontalAdvance(rest.left(cut)) > inner.width()) --cut;
        if (cut < rest.size()) {
          const qsizetype space = rest.left(cut).lastIndexOf(QLatin1Char(' '));
          if (space > 0) cut = static_cast<int>(space) + 1;
        }
        lines << rest.left(cut).trimmed();
        rest = rest.mid(cut).trimmed();
      }
      painter->setPen(design::to_qcolor(shell.text));
      for (const QString& line : lines) {
        painter->drawText(QRect(inner.left(), y, inner.width(), fm.lineSpacing()),
                          Qt::AlignLeft | Qt::AlignVCenter, line);
        y += fm.lineSpacing();
      }
    }
    if (const QString footer = index.data(kFooterRole).toString(); !footer.isEmpty()) {
      y += design::space::kXs;
      painter->setPen(design::to_qcolor(shell.text_muted));
      painter->drawText(QRect(inner.left(), y, inner.width(), fm.height()),
                        Qt::AlignLeft | Qt::AlignVCenter,
                        fm.elidedText(footer, Qt::ElideRight, inner.width()));
    }
    painter->restore();
  }
};

}  // namespace

AnnotationCards::AnnotationCards(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("annotation_cards_panel"));
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(design::space::kM, design::space::kM, design::space::kM,
                             design::space::kM);
  column->setSpacing(design::space::kS);
  title_ = new QLabel(this);
  title_->setObjectName(QStringLiteral("annotation_cards_title"));
  title_->setFont(design::font(design::TextRole::kSubtitle, title_->font()));
  column->addWidget(title_);
  filters_ = new design::TabStrip(design::TabStrip::Style::kPill, this);
  filters_->setObjectName(QStringLiteral("annotation_filter"));
  filters_->add_tab(tr("All"), QStringLiteral("annotation_filter_all"));
  filters_->add_tab(tr("Highlights"), QStringLiteral("annotation_filter_highlight"));
  filters_->add_tab(tr("Notes"), QStringLiteral("annotation_filter_note"));
  filters_->add_tab(tr("Mine"), QStringLiteral("annotation_filter_mine"));
  filters_->set_current(0);
  connect(filters_, &design::TabStrip::current_changed, this,
          [this](int i) { set_filter(static_cast<Filter>(i)); });
  column->addWidget(filters_);
  empty_ = new QLabel(this);
  empty_->setObjectName(QStringLiteral("annotation_cards_empty"));
  empty_->setWordWrap(true);
  empty_->setEnabled(false);
  column->addWidget(empty_);
  model_ = new AnnotationCardModel(this);
  list_ = new QListView(this);
  list_->setObjectName(QStringLiteral("annotation_cards"));
  list_->setModel(model_);
  list_->setItemDelegate(new CardDelegate(list_));
  list_->setFrameShape(QFrame::NoFrame);
  list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setSelectionMode(QAbstractItemView::NoSelection);  // 선택은 문서 쪽 (kSelectedRole)
  list_->setUniformItemSizes(false);
  list_->setResizeMode(QListView::Adjust);
  list_->setAccessibleName(tr("Annotations"));
  list_->viewport()->setAutoFillBackground(false);
  list_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(list_, &QListView::clicked, this, &AnnotationCards::activate);
  connect(list_, &QListView::activated, this, &AnnotationCards::activate);
  connect(list_, &QListView::customContextMenuRequested, this, &AnnotationCards::show_row_menu);
  column->addWidget(list_, 1);
  // 작성칸 (#389): 검토 상태 콤보 · 답글 입력 · [답글]
  reply_box_ = new QWidget(this);
  reply_box_->setObjectName(QStringLiteral("reply_composer"));
  auto* composer = new QVBoxLayout(reply_box_);
  composer->setContentsMargins(0, 0, 0, 0);
  composer->setSpacing(design::space::kXs);
  auto* state_row = new QHBoxLayout();
  state_row->setContentsMargins(0, 0, 0, 0);
  state_row->setSpacing(design::space::kXs);
  auto* state_label = new QLabel(tr("Review state"), reply_box_);
  review_state_ = new QComboBox(reply_box_);
  review_state_->setObjectName(QStringLiteral("review_state"));
  for (engine::ReviewState s :
       {engine::ReviewState::kNone, engine::ReviewState::kAccepted, engine::ReviewState::kRejected,
        engine::ReviewState::kCancelled, engine::ReviewState::kCompleted})
    review_state_->addItem(review_state_text(s), static_cast<int>(s));
  review_state_->setAccessibleName(tr("Review state"));
  state_label->setBuddy(review_state_);
  state_row->addWidget(state_label);
  state_row->addWidget(review_state_, 1);
  composer->addLayout(state_row);
  connect(review_state_, &QComboBox::activated, this, [this](int index) {
    if (syncing_state_ || selected_page_ < 0 || !reply_enabled_) return;
    const auto state = static_cast<engine::ReviewState>(review_state_->itemData(index).toInt());
    if (state == model_->selected_state()) return;
    emit review_state_requested(selected_page_, selected_id_, state);
  });
  reply_edit_ = new QPlainTextEdit(reply_box_);
  reply_edit_->setObjectName(QStringLiteral("reply_edit"));
  reply_edit_->setPlaceholderText(tr("Write a reply…"));
  reply_edit_->setAccessibleName(tr("Reply"));
  reply_edit_->setTabChangesFocus(true);
  reply_edit_->setFixedHeight(QFontMetrics(reply_edit_->font()).lineSpacing() * kComposerLines +
                              2 * design::space::kS);
  reply_edit_->installEventFilter(this);
  connect(reply_edit_, &QPlainTextEdit::textChanged, this, &AnnotationCards::update_composer);
  composer->addWidget(reply_edit_);
  auto* send_row = new QHBoxLayout();
  send_row->setContentsMargins(0, 0, 0, 0);
  send_row->addStretch(1);
  reply_send_ = new QPushButton(tr("Reply"), reply_box_);
  reply_send_->setObjectName(QStringLiteral("reply_send"));
  reply_send_->setToolTip(tr("Add the reply (Ctrl+Enter)"));
  connect(reply_send_, &QPushButton::clicked, this, &AnnotationCards::send_reply);
  send_row->addWidget(reply_send_);
  composer->addLayout(send_row);
  column->addWidget(reply_box_);
  reply_box_->hide();
  buttons_box_ = new QWidget(this);
  buttons_ = new QVBoxLayout(buttons_box_);
  buttons_->setContentsMargins(0, 0, 0, 0);
  buttons_->setSpacing(design::space::kXs);
  column->addWidget(buttons_box_);
  buttons_box_->hide();
  set_author(QString());
  rebuild();
}

void AnnotationCards::set_index(AnnotationIndex* index) {
  if (index == index_) return;
  if (index_ != nullptr) {  // 다른 탭의 색인 (#483): 옛 색인의 changed 가 다시 그리지 않게
    disconnect(index_, nullptr, this, nullptr);
    index_->remove_viewer(this);
  }
  index_ = index;
  if (index_ != nullptr) {
    index_->add_viewer(this);
    connect(index_, &AnnotationIndex::changed, this, &AnnotationCards::rebuild);
  }
  rebuild();
}

void AnnotationCards::set_author(const QString& author) {
  author_ = author;
  const bool ok = !author.isEmpty();
  filters_->set_tab_enabled(3, ok);
  if (design::TabStripItem* mine = filters_->item(3))
    mine->setToolTip(ok ? tr("Annotations by %1").arg(author)
                        : tr("Set your author name in Settings > Editing to use this"));
  if (!ok && filter_ == Filter::kMine)
    set_filter(Filter::kAll);
  else
    rebuild();
}

void AnnotationCards::set_actions(const QList<QAction*>& actions) {
  while (QLayoutItem* item = buttons_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  for (QAction* action : actions) {
    auto* button = new QToolButton(buttons_box_);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setAutoRaise(true);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (action->menu() != nullptr) button->setPopupMode(QToolButton::InstantPopup);
    if (!action->objectName().isEmpty())
      button->setObjectName(action->objectName() + QStringLiteral("_cards"));
    buttons_->addWidget(button);
  }
}

void AnnotationCards::set_selected(int page, const QString& id) {
  // 답글 id 면 그 스레드의 뿌리로 (뷰는 답글을 고르지 않지만 메뉴·테스트가 넘길 수 있다)
  QString root = id;
  if (index_ != nullptr && page >= 0) {
    if (const auto it = index_->lists().find(page); it != index_->lists().end()) {
      for (const AnnotationThread& t : build_threads(it->second))
        for (const ThreadReply& r : t.replies)
          if (r.info->id == id.toStdString()) root = QString::fromStdString(t.root->id);
    }
  }
  if (page == selected_page_ && root == selected_id_) return;
  selected_page_ = page;
  selected_id_ = root;
  reply_edit_->clear();  // 초안은 같은 스레드를 고르고 있는 동안만
  buttons_box_->setVisible(page >= 0);
  rebuild();
}

void AnnotationCards::set_reply_enabled(bool enabled, const QString& reason) {
  reply_enabled_ = enabled;
  reply_block_reason_ = reason;
  update_composer();
}

void AnnotationCards::focus_composer(int page, const QString& id) {
  set_selected(page, id);
  // isVisible() 은 오른쪽 자리를 막 켠 직후·창이 보이기 전에는 거짓이라 setVisible 의 결과를 본다
  if (!reply_box_->isHidden()) reply_edit_->setFocus(Qt::OtherFocusReason);
}

void AnnotationCards::set_filter(Filter filter) {
  filter_ = filter;
  if (filters_->current() != static_cast<int>(filter))
    filters_->set_current(static_cast<int>(filter));
  rebuild();
}

int AnnotationCards::shown_count() const {
  return model_->root_rows();
}

int AnnotationCards::reply_row_count() const {
  return model_->rowCount() - model_->root_rows();
}

QString AnnotationCards::title_text() const {
  return title_->text();
}

AnnotationCards::RowKind AnnotationCards::row_kind(int row) const {
  const Card* c = model_->card(row);
  return c != nullptr ? c->kind : RowKind::kRoot;
}

QString AnnotationCards::row_state_text(int row) const {
  return model_->data(model_->index(row, 0), kStateRole).toString();
}

int AnnotationCards::row_reply_count(int row) const {
  const Card* c = model_->card(row);
  return c != nullptr ? c->reply_count : 0;
}

void AnnotationCards::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  if (index_ != nullptr) index_->request();
}

bool AnnotationCards::eventFilter(QObject* watched, QEvent* event) {
  if (watched == reply_edit_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
        (key->modifiers() & Qt::ControlModifier)) {
      send_reply();
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

void AnnotationCards::rebuild() {
  const int scroll =
      list_->verticalScrollBar() != nullptr ? list_->verticalScrollBar()->value() : 0;
  model_->rebuild(index_, filter_, author_, selected_page_, selected_id_);
  list_->verticalScrollBar()->setValue(scroll);
  const int total = model_->thread_count();
  title_->setText(tr("%n annotation(s)", nullptr, total));
  const bool has_document = index_ != nullptr && index_->has_document();
  QString empty;
  if (!has_document)
    empty = tr("Open a document to see its annotations.");
  else if (total == 0 && index_->loading())
    empty = tr("Reading annotations...");
  else if (total == 0)
    empty = tr("This document has no annotations.");
  else if (model_->rowCount() == 0)
    empty = tr("No annotations match this filter.");
  empty_->setText(empty);
  empty_->setVisible(!empty.isEmpty());
  list_->setVisible(model_->rowCount() > 0);
  update_composer();
}

void AnnotationCards::update_composer() {
  // 고른 스레드가 목록에 있을 때만 (읽는 중이거나 지워졌으면 숨김)
  const bool show = selected_page_ >= 0 && model_->selected_found();
  reply_box_->setVisible(show);
  if (!show) return;
  {
    const QScopedValueRollback guard(syncing_state_, true);
    review_state_->setCurrentIndex(
        review_state_->findData(static_cast<int>(model_->selected_state())));
  }
  review_state_->setEnabled(reply_enabled_);
  reply_edit_->setEnabled(reply_enabled_);
  reply_send_->setEnabled(reply_enabled_ && !reply_edit_->toPlainText().trimmed().isEmpty());
  const QString tip = reply_enabled_ ? QString() : reply_block_reason_;
  review_state_->setToolTip(tip);
  reply_edit_->setToolTip(tip);
  reply_edit_->setPlaceholderText(reply_enabled_ || tip.isEmpty() ? tr("Write a reply…") : tip);
}

void AnnotationCards::send_reply() {
  if (!reply_enabled_ || selected_page_ < 0 || !model_->selected_found()) return;
  const QString text = reply_edit_->toPlainText().trimmed();
  if (text.isEmpty()) return;
  reply_edit_->clear();
  emit reply_requested(selected_page_, selected_id_, text);
}

void AnnotationCards::activate(const QModelIndex& index) {
  const Card* c = model_->card(index.row());
  if (c == nullptr) return;
  if (c->kind == RowKind::kReply) {  // 답글 행 = 그 스레드의 뿌리를 고른 것
    if (index_ == nullptr) return;
    const auto it = index_->lists().find(c->page);
    if (it == index_->lists().end()) return;
    for (const engine::AnnotationInfo& a : it->second)
      if (a.id == c->root_id) {
        emit annotation_activated(c->page, QString::fromStdString(a.id), a.rect);
        return;
      }
    return;
  }
  emit annotation_activated(c->page, QString::fromStdString(c->info->id), c->info->rect);
}

void AnnotationCards::show_row_menu(const QPoint& at) {
  const QModelIndex index = list_->indexAt(at);
  const Card* c = model_->card(index.row());
  if (c == nullptr || c->kind != RowKind::kReply) return;
  const int page = c->page;
  const QString id = QString::fromStdString(c->info->id);
  QMenu menu(this);
  QAction* edit = menu.addAction(tr("Edit Reply…"));
  edit->setObjectName(QStringLiteral("reply_edit_action"));
  edit->setEnabled(reply_enabled_);
  QAction* remove = menu.addAction(tr("Delete Reply"));
  remove->setObjectName(QStringLiteral("reply_delete_action"));
  remove->setEnabled(reply_enabled_);
  if (!reply_enabled_) {
    edit->setToolTip(reply_block_reason_);
    remove->setToolTip(reply_block_reason_);
  }
  QAction* chosen = menu.exec(list_->viewport()->mapToGlobal(at));
  if (chosen == edit)
    emit reply_edit_requested(page, id);
  else if (chosen == remove)
    emit reply_delete_requested(page, id);
}

}  // namespace onpdf::app

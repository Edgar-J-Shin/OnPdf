#include "annotation_cards.h"

#include "annotation_index.h"
#include "annotation_panel.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "properties_panel.h"
#include <QAbstractListModel>
#include <QAction>
#include <QDateTime>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QPainterPath>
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

enum Role { kHeaderRole = Qt::UserRole + 1, kBodyRole, kFooterRole, kColorRole, kSelectedRole };

QString card_body(const engine::AnnotationInfo& a) {
  const QString marked = QString::fromStdString(a.marked_text).simplified();
  if (!marked.isEmpty()) return QStringLiteral("“%1”").arg(marked);
  return QString::fromStdString(a.contents).simplified();
}

}  // namespace

struct AnnotationCard {
  int page = -1;
  const engine::AnnotationInfo* info = nullptr;
};
using Card = AnnotationCard;

// AnnotationIndex 의 목록을 필터로 걸러 보인다. 포인터는 index 의 목록을 가리키므로 index 가
// changed 를 보내면 바로 rebuild 한다
class AnnotationCardModel : public QAbstractListModel {
 public:
  using QAbstractListModel::QAbstractListModel;

  void rebuild(const AnnotationIndex* index, AnnotationCards::Filter filter, const QString& author,
               int selected_page, const QString& selected_id) {
    beginResetModel();
    cards_.clear();
    selected_page_ = selected_page;
    selected_id_ = selected_id.toStdString();
    now_ = QDateTime::currentDateTime();
    if (index != nullptr) {
      const std::string me = author.toStdString();
      for (const auto& [page, list] : index->lists())
        for (const engine::AnnotationInfo& a : list)
          if (accepts(a, filter, me)) cards_.push_back({page, &a});
    }
    endResetModel();
  }

  [[nodiscard]] const Card* card(int row) const {
    return row >= 0 && row < static_cast<int>(cards_.size())
               ? &cards_[static_cast<std::size_t>(row)]
               : nullptr;
  }

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override {
    return parent.isValid() ? 0 : static_cast<int>(cards_.size());
  }

  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    const Card* c = card(index.row());
    if (c == nullptr) return {};
    const engine::AnnotationInfo& a = *c->info;
    switch (role) {
      case Qt::DisplayRole:
      case Qt::AccessibleTextRole:
        return QStringLiteral("%1, %2. %3")
            .arg(data(index, kHeaderRole).toString(), data(index, kBodyRole).toString(),
                 data(index, kFooterRole).toString());
      case kHeaderRole:
        return AnnotationCards::tr("%1 · p.%2").arg(annotation_kind_text(a.kind)).arg(c->page + 1);
      case kBodyRole:
        return card_body(a);
      case kFooterRole: {
        QStringList parts;
        if (!a.author.empty()) parts << QString::fromStdString(a.author);
        if (!a.modified.empty()) parts << relative_time(a.modified, now_);
        return parts.join(QStringLiteral(" · "));
      }
      case kColorRole:
        return a.has_color ? QColor(a.color.r, a.color.g, a.color.b) : QVariant();
      case kSelectedRole:
        return c->page == selected_page_ && a.id == selected_id_;
      case Qt::ToolTipRole:
        return QString::fromStdString(a.contents);
      default:
        return {};
    }
  }

 private:
  static bool accepts(const engine::AnnotationInfo& a, AnnotationCards::Filter filter,
                      const std::string& me) {
    switch (filter) {
      case AnnotationCards::Filter::kAll:
        return true;
      case AnnotationCards::Filter::kHighlight:
        return a.kind == engine::AnnotationKind::kHighlight;
      case AnnotationCards::Filter::kNote:
        return a.kind == engine::AnnotationKind::kText;
      case AnnotationCards::Filter::kMine:
        return !me.empty() && a.author == me;
    }
    return true;
  }

  std::vector<Card> cards_;
  int selected_page_ = -1;
  std::string selected_id_;
  QDateTime now_;
};

namespace {

// 카드 그리기: 둥근 사각형 + 색 점 · 머리 / 본문(두 줄 말줄임) / 꼬리(작성자 · 시각)
class CardDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex& index) const override {
    const QFontMetrics fm(option.font);
    const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
    const QFontMetrics fs(strong);
    const int width = std::max(80, option.rect.width() - 2 * kCardPad);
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
    const bool selected = index.data(kSelectedRole).toBool();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    const QRectF card = QRectF(option.rect).adjusted(0.5, 0.5, -0.5, -kCardGap - 0.5);
    QPainterPath path;
    path.addRoundedRect(card, kRadius, kRadius);
    painter->fillPath(path, design::to_qcolor(selected ? shell.brand_soft : shell.surface));
    painter->setPen(
        QPen(design::to_qcolor(selected ? shell.brand : shell.line), selected ? 1.5 : 1.0));
    if (option.state & QStyle::State_HasFocus && !selected)
      painter->setPen(QPen(design::to_qcolor(shell.brand), 1.0, Qt::DashLine));
    painter->drawPath(path);

    const QRect inner = option.rect.adjusted(kCardPad, kCardPad, -kCardPad, -kCardPad - kCardGap);
    const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
    const QFontMetrics fs(strong);
    const QFontMetrics fm(option.font);
    int x = inner.left();
    int y = inner.top();
    if (const QVariant c = index.data(kColorRole); c.isValid()) {
      painter->setPen(Qt::NoPen);
      painter->setBrush(c.value<QColor>());
      painter->drawEllipse(QRectF(x, y + (fs.height() - kDot) / 2.0, kDot, kDot));
      x += kDot + design::space::kXs;
    }
    painter->setFont(strong);
    painter->setPen(design::to_qcolor(shell.text));
    painter->drawText(
        QRect(x, y, inner.right() - x, fs.height()), Qt::AlignLeft | Qt::AlignVCenter,
        fs.elidedText(index.data(kHeaderRole).toString(), Qt::ElideRight, inner.right() - x));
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
  connect(list_, &QListView::clicked, this, &AnnotationCards::activate);
  connect(list_, &QListView::activated, this, &AnnotationCards::activate);
  column->addWidget(list_, 1);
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
  if (page == selected_page_ && id == selected_id_) return;
  selected_page_ = page;
  selected_id_ = id;
  buttons_box_->setVisible(page >= 0);
  rebuild();
}

void AnnotationCards::set_filter(Filter filter) {
  filter_ = filter;
  if (filters_->current() != static_cast<int>(filter))
    filters_->set_current(static_cast<int>(filter));
  rebuild();
}

int AnnotationCards::shown_count() const {
  return model_->rowCount();
}

QString AnnotationCards::title_text() const {
  return title_->text();
}

void AnnotationCards::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  if (index_ != nullptr) index_->request();
}

void AnnotationCards::rebuild() {
  const int scroll =
      list_->verticalScrollBar() != nullptr ? list_->verticalScrollBar()->value() : 0;
  model_->rebuild(index_, filter_, author_, selected_page_, selected_id_);
  list_->verticalScrollBar()->setValue(scroll);
  const int total = index_ != nullptr ? index_->count() : 0;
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
}

void AnnotationCards::activate(const QModelIndex& index) {
  const Card* c = model_->card(index.row());
  if (c == nullptr) return;
  emit annotation_activated(c->page, QString::fromStdString(c->info->id), c->info->rect);
}

}  // namespace onpdf::app

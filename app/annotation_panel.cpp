#include "annotation_panel.h"

#include "annotation_cards.h"
#include "annotation_index.h"
#include "annotation_threads.h"
#include "design/components.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "properties_panel.h"
#include <QCoreApplication>
#include <QHeaderView>
#include <QLabel>
#include <QShortcut>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <map>
#include <set>
#include <vector>

namespace onpdf::app {

namespace {

constexpr int kPageRole = Qt::UserRole;
constexpr int kIdRole = Qt::UserRole + 1;
constexpr int kIndexRole = Qt::UserRole + 2;
constexpr int kReplyIdRole = Qt::UserRole + 3;  // 답글 항목 (#389)

// 종류 이름은 주석 메뉴와 같은 번역을 쓴다
QString kind_text(engine::AnnotationKind kind) {
  const char* source = "Annotation";
  switch (kind) {
    case engine::AnnotationKind::kHighlight:
      source = "Highlight";
      break;
    case engine::AnnotationKind::kUnderline:
      source = "Underline";
      break;
    case engine::AnnotationKind::kStrikeOut:
      source = "Strikeout";
      break;
    case engine::AnnotationKind::kSquiggly:
      source = "Squiggly";
      break;
    case engine::AnnotationKind::kText:
      source = "Note";
      break;
    case engine::AnnotationKind::kInk:
      source = "Pen";
      break;
    case engine::AnnotationKind::kSquare:
      source = "Rectangle";
      break;
    case engine::AnnotationKind::kCircle:
      source = "Ellipse";
      break;
    case engine::AnnotationKind::kFreeText:
      source = "Text Box";
      break;
    case engine::AnnotationKind::kLine:
      source = "Line";
      break;
    case engine::AnnotationKind::kPolyLine:
      source = "Polyline";
      break;
    case engine::AnnotationKind::kStamp:  // (#392)
      source = "Stamp";
      break;
    case engine::AnnotationKind::kLink:
    case engine::AnnotationKind::kOther:
      break;
  }
  return QCoreApplication::translate("onpdf::app::MainWindow", source);
}

// 끝 모양 이름 (#391). lupdate 가 찾도록 MainWindow 문맥의 QT_TRANSLATE_NOOP
const char* ending_source(engine::LineEnding ending) {
  switch (ending) {
    case engine::LineEnding::kSquare:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Square");
    case engine::LineEnding::kCircle:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Circle");
    case engine::LineEnding::kDiamond:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Diamond");
    case engine::LineEnding::kOpenArrow:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Open Arrow");
    case engine::LineEnding::kClosedArrow:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Closed Arrow");
    case engine::LineEnding::kButt:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Butt");
    case engine::LineEnding::kROpenArrow:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Reverse Open Arrow");
    case engine::LineEnding::kRClosedArrow:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Reverse Closed Arrow");
    case engine::LineEnding::kSlash:
      return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "Slash");
    case engine::LineEnding::kNone:
      break;
  }
  return QT_TRANSLATE_NOOP("onpdf::app::MainWindow", "None");
}

QString item_text(const engine::AnnotationInfo& a) {
  QString text = kind_text(a.kind);
  QString contents = QString::fromStdString(a.contents).simplified();
  if (contents.size() > 60) contents = contents.left(59) + QChar(0x2026);
  if (!contents.isEmpty()) text += QStringLiteral(" · ") + contents;
  return text;
}

}  // namespace

QString annotation_kind_text(engine::AnnotationKind kind) {
  return kind_text(kind);
}

QString line_ending_text(engine::LineEnding ending) {
  return QCoreApplication::translate("onpdf::app::MainWindow", ending_source(ending));
}

AnnotationPanel::AnnotationPanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("annotation_panel"));
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(design::space::kS, design::space::kS, design::space::kS,
                             design::space::kS);
  layout->setSpacing(design::space::kS);
  summary_ = new QLabel(this);
  summary_->setObjectName(QStringLiteral("annotation_summary"));
  summary_->setWordWrap(true);
  layout->addWidget(summary_);
  tree_ = new QTreeWidget(this);
  tree_->setObjectName(QStringLiteral("annotation_tree"));
  tree_->setHeaderHidden(true);
  tree_->setRootIsDecorated(true);
  tree_->setUniformRowHeights(true);
  tree_->setAccessibleName(tr("Annotations"));
  layout->addWidget(tree_, 1);
  connect(tree_, &QTreeWidget::itemClicked, this, &AnnotationPanel::activate);
  for (const QKeySequence& key : {QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)}) {
    auto* enter = new QShortcut(key, tree_);
    enter->setContext(Qt::WidgetShortcut);
    connect(enter, &QShortcut::activated, this, [this] { activate(tree_->currentItem()); });
  }
  rebuild();
}

void AnnotationPanel::set_index(AnnotationIndex* index) {
  if (index == index_) return;
  if (index_ != nullptr) {  // 다른 탭의 색인 (#483): 옛 색인의 changed 가 다시 그리지 않게
    disconnect(index_, nullptr, this, nullptr);
    index_->remove_viewer(this);
  }
  index_ = index;
  if (index_ != nullptr) {
    index_->add_viewer(this);
    connect(index_, &AnnotationIndex::changed, this, &AnnotationPanel::rebuild);
  }
  rebuild();
}

void AnnotationPanel::tab_shown() {
  if (index_ != nullptr) index_->request();
}

int AnnotationPanel::annotation_count() const noexcept {
  return index_ != nullptr ? index_->count() : 0;
}

bool AnnotationPanel::loading() const noexcept {
  return index_ != nullptr && index_->loading();
}

void AnnotationPanel::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  tab_shown();
}

void AnnotationPanel::rebuild() {
  // 펼침·현재 항목을 (쪽, id) 로 되살린다
  std::set<int> collapsed;
  int current_page = -1;
  QString current_id;
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
    QTreeWidgetItem* top = tree_->topLevelItem(i);
    if (!top->isExpanded()) collapsed.insert(top->data(0, kPageRole).toInt());
  }
  if (QTreeWidgetItem* cur = tree_->currentItem()) {
    current_page = cur->data(0, kPageRole).toInt();
    current_id = cur->data(0, kIdRole).toString();
  }
  tree_->clear();
  QTreeWidgetItem* restore = nullptr;
  static const std::map<int, std::vector<engine::AnnotationInfo>> kEmpty;
  const auto& lists = index_ != nullptr ? index_->lists() : kEmpty;
  for (const auto& [page, list] : lists) {
    auto* top = new QTreeWidgetItem(tree_);
    // 스레드(#389): 쪽 묶음의 수는 스레드 수. 뿌리 항목 아래 답글 항목 — 둘 다 뿌리 id 를 가리켜
    // 누르면 뿌리를 고른다
    const std::vector<AnnotationThread> threads = build_threads(list);
    top->setText(0, tr("Page %1 (%2)").arg(page + 1).arg(threads.size()));
    top->setData(0, kPageRole, page);
    top->setFont(0, design::font(design::TextRole::kBodyStrong, top->font(0)));
    for (const AnnotationThread& t : threads) {
      const engine::AnnotationInfo& a = *t.root;
      const auto root_index = static_cast<int>(t.root - list.data());
      auto* child = new QTreeWidgetItem(top);
      QString text = item_text(a);
      if (t.state != engine::ReviewState::kNone)
        text += QStringLiteral(" [%1]").arg(review_state_text(t.state));
      child->setText(0, text);
      QString tip = kind_text(a.kind);
      if (!a.author.empty()) tip += QStringLiteral(" — ") + QString::fromStdString(a.author);
      if (!a.contents.empty()) tip += QLatin1Char('\n') + QString::fromStdString(a.contents);
      if (t.state != engine::ReviewState::kNone) {
        tip += QLatin1Char('\n') + tr("Review state: %1").arg(review_state_text(t.state));
        if (!t.state_author.empty())
          tip += QStringLiteral(" (%1)").arg(QString::fromStdString(t.state_author));
      }
      child->setToolTip(0, tip);
      child->setData(0, kPageRole, page);
      child->setData(0, kIdRole, QString::fromStdString(a.id));
      child->setData(0, kIndexRole, root_index);
      if (a.has_color) child->setIcon(0, design::color_swatch_icon(a.color));
      if (page == current_page && QString::fromStdString(a.id) == current_id) restore = child;
      for (const ThreadReply& r : t.replies) {
        auto* reply = new QTreeWidgetItem(child);
        QString contents = QString::fromStdString(r.info->contents).simplified();
        if (contents.size() > 60) contents = contents.left(59) + QChar(0x2026);
        reply->setText(
            0, tr("Reply") + (contents.isEmpty() ? QString() : QStringLiteral(" · ") + contents));
        QString reply_tip = tr("Reply");
        if (!r.info->author.empty())
          reply_tip += QStringLiteral(" — ") + QString::fromStdString(r.info->author);
        const std::string& when =
            r.info->modified.empty() ? r.info->creation_date : r.info->modified;
        if (!when.empty()) reply_tip += QStringLiteral(" · ") + format_pdf_date(when);
        if (!r.info->contents.empty())
          reply_tip += QLatin1Char('\n') + QString::fromStdString(r.info->contents);
        reply->setToolTip(0, reply_tip);
        reply->setData(0, kPageRole, page);
        reply->setData(0, kIdRole, QString::fromStdString(a.id));
        reply->setData(0, kIndexRole, root_index);
        reply->setData(0, kReplyIdRole, QString::fromStdString(r.info->id));
      }
      child->setExpanded(true);
    }
    top->setExpanded(!collapsed.contains(page));
  }
  if (restore != nullptr) tree_->setCurrentItem(restore);

  const int count = annotation_count();
  if (index_ == nullptr || !index_->has_document())
    summary_->setText(tr("Open a document to see its annotations."));
  else if (count == 0 && loading())
    summary_->setText(tr("Reading annotations..."));
  else if (count == 0)
    summary_->setText(tr("This document has no annotations."));
  else
    summary_->setText(tr("%n annotation(s)", nullptr, count));
  tree_->setVisible(count > 0);
}

void AnnotationPanel::activate(QTreeWidgetItem* item) {
  if (item == nullptr || item->parent() == nullptr) return;  // 쪽 묶음 줄은 펼침만
  // 답글 항목도 kIdRole·kIndexRole 이 뿌리를 가리킨다 (#389)
  const int page = item->data(0, kPageRole).toInt();
  const int index = item->data(0, kIndexRole).toInt();
  if (index_ == nullptr) return;
  const auto it = index_->lists().find(page);
  if (it == index_->lists().end() || index < 0 || index >= static_cast<int>(it->second.size()))
    return;
  const engine::AnnotationInfo& a = it->second[static_cast<std::size_t>(index)];
  emit annotation_activated(page, QString::fromStdString(a.id), a.rect);
}

}  // namespace onpdf::app

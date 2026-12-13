#include "annotation_panel.h"

#include "design/components.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "ui_dispatcher.h"
#include <QCoreApplication>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QShortcut>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace onpdf::app {

namespace {

constexpr int kMaxInFlight = 4;
constexpr int kPageRole = Qt::UserRole;
constexpr int kIdRole = Qt::UserRole + 1;
constexpr int kIndexRole = Qt::UserRole + 2;

// 링크·폼 칸·팝업·숨긴 주석은 사람이 단 주석이 아니라 목록에서 뺀다
bool listed(const engine::AnnotationInfo& a) {
  return a.kind != engine::AnnotationKind::kLink && a.kind != engine::AnnotationKind::kOther &&
         (a.flags & engine::kAnnotFlagHidden) == 0;
}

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
    case engine::AnnotationKind::kLink:
    case engine::AnnotationKind::kOther:
      break;
  }
  return QCoreApplication::translate("onpdf::app::MainWindow", source);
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

AnnotationPanel::~AnnotationPanel() {
  cancel_all();
}

void AnnotationPanel::set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher) {
  cancel_all();
  handle_ = handle;
  dispatcher_ = &dispatcher;
  ++generation_;
  lists_.clear();
  page_count_ = handle_.valid() ? handle_.info().page_count : 0;
  stale_.clear();
  for (int p = 0; p < page_count_; ++p) stale_.insert(p);
  rebuild();
  request_more();
}

void AnnotationPanel::clear_document() {
  cancel_all();
  handle_ = {};
  ++generation_;
  page_count_ = 0;
  stale_.clear();
  lists_.clear();
  rebuild();
}

void AnnotationPanel::invalidate_pages(const std::vector<int>& pages) {
  if (!handle_.valid()) return;
  for (const int p : pages) {
    if (p < 0 || p >= page_count_) continue;
    if (const auto it = in_flight_.find(p); it != in_flight_.end()) {
      it->second.handle.cancel();
      in_flight_.erase(it);
    }
    stale_.insert(p);
  }
  request_more();
}

void AnnotationPanel::reset_pages() {
  if (!handle_.valid()) return;
  set_document(handle_, *dispatcher_);
}

int AnnotationPanel::annotation_count() const noexcept {
  int n = 0;
  for (const auto& [page, list] : lists_) n += static_cast<int>(list.size());
  return n;
}

void AnnotationPanel::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  request_more();
}

void AnnotationPanel::cancel_all() {
  for (auto& [page, task] : in_flight_) task.handle.cancel();
  in_flight_.clear();
  queue_.clear();
}

void AnnotationPanel::request_more() {
  // 탭이 앞에 있을 때만 읽는다. 창이 아직 화면에 안 나왔어도(isVisible 이 거짓) 탭이 앞이면 읽고,
  // 읽은 결과는 보이든 말든 목록에 반영한다
  const bool wanted =
      handle_.valid() && dispatcher_ != nullptr && window() != nullptr && isVisibleTo(window());
  if (!wanted) {
    rebuild();
    return;
  }
  // 쪽 순서대로 읽는다 (앞쪽 주석이 먼저 보이게)
  for (const int p : stale_) queue_.push_back(p);
  stale_.clear();
  while (static_cast<int>(in_flight_.size()) < kMaxInFlight && !queue_.empty()) {
    const int page = queue_.front();
    queue_.pop_front();
    if (in_flight_.contains(page)) continue;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<AnnotationPanel> self(this);
    const int generation = generation_;
    const std::uint64_t serial = ++serial_;
    in_flight_[page].serial = serial;
    in_flight_[page].handle = handle_.load_annotations(
        page, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page, generation,
         serial](onpdf::Result<std::vector<engine::AnnotationInfo>> result) {
          List list;
          if (result)
            list = std::make_shared<const std::vector<engine::AnnotationInfo>>(std::move(*result));
          dispatcher->post_to(self, [page, generation, serial, list](AnnotationPanel* panel) {
            panel->on_loaded(page, generation, serial, list);
          });
        });
  }
  rebuild();
}

void AnnotationPanel::on_loaded(int page, int generation, std::uint64_t serial, List list) {
  if (generation != generation_) return;
  // 다시 읽기를 요청한 뒤 도착한 옛 결과(취소 포함)는 버린다
  const auto it = in_flight_.find(page);
  if (it == in_flight_.end() || it->second.serial != serial) return;
  in_flight_.erase(it);
  if (list != nullptr) {
    std::vector<engine::AnnotationInfo> kept;
    for (const engine::AnnotationInfo& a : *list)
      if (listed(a)) kept.push_back(a);
    if (kept.empty())
      lists_.erase(page);
    else
      lists_[page] = std::move(kept);
  }
  request_more();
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
  for (const auto& [page, list] : lists_) {
    auto* top = new QTreeWidgetItem(tree_);
    top->setText(0, tr("Page %1 (%2)").arg(page + 1).arg(list.size()));
    top->setData(0, kPageRole, page);
    top->setFont(0, design::font(design::TextRole::kBodyStrong, top->font(0)));
    for (std::size_t i = 0; i < list.size(); ++i) {
      const engine::AnnotationInfo& a = list[i];
      auto* child = new QTreeWidgetItem(top);
      child->setText(0, item_text(a));
      QString tip = kind_text(a.kind);
      if (!a.author.empty()) tip += QStringLiteral(" — ") + QString::fromStdString(a.author);
      if (!a.contents.empty()) tip += QLatin1Char('\n') + QString::fromStdString(a.contents);
      child->setToolTip(0, tip);
      child->setData(0, kPageRole, page);
      child->setData(0, kIdRole, QString::fromStdString(a.id));
      child->setData(0, kIndexRole, static_cast<int>(i));
      if (a.has_color) child->setIcon(0, design::color_swatch_icon(a.color));
      if (page == current_page && QString::fromStdString(a.id) == current_id) restore = child;
    }
    top->setExpanded(!collapsed.contains(page));
  }
  if (restore != nullptr) tree_->setCurrentItem(restore);

  const int count = annotation_count();
  if (!handle_.valid())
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
  const int page = item->data(0, kPageRole).toInt();
  const int index = item->data(0, kIndexRole).toInt();
  const auto it = lists_.find(page);
  if (it == lists_.end() || index < 0 || index >= static_cast<int>(it->second.size())) return;
  const engine::AnnotationInfo& a = it->second[static_cast<std::size_t>(index)];
  emit annotation_activated(page, QString::fromStdString(a.id), a.rect);
}

}  // namespace onpdf::app

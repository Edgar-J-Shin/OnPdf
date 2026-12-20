#include "start_page.h"

#include "design/platform.h"
#include "design/shell_widgets.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "image_import.h"
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {

namespace {

constexpr int kMaxColumnWidth = 1120;

QStringList local_files(const QMimeData* mime) {
  QStringList out;
  if (mime == nullptr || !mime->hasUrls()) return out;
  for (const QUrl& url : mime->urls()) {
    if (url.isLocalFile()) out.push_back(url.toLocalFile());
  }
  return out;
}

QString first_local_file(const QMimeData* mime) {
  const QStringList files = local_files(mime);
  return files.isEmpty() ? QString() : files.front();
}

}  // namespace

// 점선 드롭 영역 (시안: 연한 파란 점선, 둥근 8). 끌어 올리면 진하게 + 옅은 칠
class StartPage::DropZone : public QWidget {
 public:
  explicit DropZone(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("start_drop_zone"));
  }
  void set_highlight(bool on) {
    if (highlight_ == on) return;
    highlight_ = on;
    setProperty("highlighted", on);
    update();
  }
  [[nodiscard]] bool highlighted() const { return highlight_; }

 protected:
  void paintEvent(QPaintEvent*) override {
    const design::ShellRoles& shell = design::current().shell;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF box = QRectF(rect()).adjusted(1, 1, -1, -1);
    QColor line = design::to_qcolor(shell.brand);
    if (!highlight_) line.setAlphaF(0.45f);
    if (highlight_) {
      QPainterPath path;
      path.addRoundedRect(box, 8, 8);
      p.fillPath(path, design::to_qcolor(shell.brand_soft));
    }
    QPen pen(line, highlight_ ? 2.0 : 1.5, Qt::DashLine);
    pen.setDashPattern({4, 3});
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(box, 8, 8);
  }

 private:
  bool highlight_ = false;
};

StartPage::StartPage(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("start_page"));
  setAcceptDrops(true);
  setAutoFillBackground(false);

  // 가운데 열 (최대 1120): 드롭 영역 · 최근 문서 머리 · 카드
  auto* outer = new QHBoxLayout(this);
  outer->setContentsMargins(design::space::kXl, design::space::kXl, design::space::kXl,
                            design::space::kL);
  outer->addStretch(1);
  auto* column_host = new QWidget(this);
  column_host->setMaximumWidth(kMaxColumnWidth);
  // 열의 최소 폭(드롭 영역 제목·버튼 줄)이 창 최소 폭을 밀지 않게 — Windows 글꼴에서는 문서 없는
  // 창이 758px 아래로 줄지 않았다. 아주 좁으면 글이 줄바꿈되거나 잘린다
  column_host->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  outer->addWidget(column_host, 100);
  outer->addStretch(1);
  auto* column = new QVBoxLayout(column_host);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(design::space::kL);

  drop_zone_ = new DropZone(column_host);
  auto* zone = new QVBoxLayout(drop_zone_);
  zone->setContentsMargins(design::space::kXl, design::space::kXl, design::space::kXl,
                           design::space::kXl);
  zone->setSpacing(design::space::kS);
  title_ = new QLabel(tr("Drop PDF files here"), drop_zone_);
  title_->setObjectName(QStringLiteral("start_title"));
  title_->setAlignment(Qt::AlignCenter);
  title_->setWordWrap(true);
  zone->addWidget(title_);
  hint_ = new QLabel(tr("Drop image files to make a new PDF from them. No sign-in needed."),
                     drop_zone_);
  hint_->setAlignment(Qt::AlignCenter);
  hint_->setWordWrap(true);
  zone->addWidget(hint_);
  zone->addSpacing(design::space::kS);
  auto* buttons = new QHBoxLayout;
  buttons->setSpacing(design::space::kS);
  buttons->addStretch(1);
  open_button_ =
      new design::ShellButton(design::ShellButton::Variant::kPrimary, tr("Open File"), drop_zone_);
  open_button_->setObjectName(QStringLiteral("start_open"));
  open_button_->set_key_text(design::shortcut_text(QKeySequence(QKeySequence::Open)));
  new_button_ =
      new design::ShellButton(design::ShellButton::Variant::kGhost, tr("New PDF"), drop_zone_);
  new_button_->setObjectName(QStringLiteral("start_new"));
  new_button_->set_key_text(
      design::shortcut_text(design::shortcut(design::Shortcut::kNewDocument)));
  merge_button_ =
      new design::ShellButton(design::ShellButton::Variant::kGhost, tr("Merge PDFs"), drop_zone_);
  merge_button_->setObjectName(QStringLiteral("start_merge"));
  buttons->addWidget(open_button_);
  buttons->addWidget(new_button_);
  buttons->addWidget(merge_button_);
  buttons->addStretch(1);
  zone->addLayout(buttons);
  column->addWidget(drop_zone_);

  auto* header = new QHBoxLayout;
  recent_title_ = new QLabel(tr("Recent documents"), column_host);
  header->addWidget(recent_title_);
  header->addStretch(1);
  view_toggle_ =
      new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), column_host);
  view_toggle_->setObjectName(QStringLiteral("start_view_toggle"));
  view_toggle_->set_small(true);
  header->addWidget(view_toggle_);
  column->addLayout(header);

  model_ = new RecentModel(this);
  delegate_ = new RecentDelegate(this);
  recent_view_ = new QListView(column_host);
  recent_view_->setObjectName(QStringLiteral("start_recent"));
  recent_view_->setModel(model_);
  recent_view_->setItemDelegate(delegate_);
  recent_view_->setFrameShape(QFrame::NoFrame);
  recent_view_->setMouseTracking(true);  // 카드 hover 테두리
  recent_view_->viewport()->setAttribute(Qt::WA_Hover);
  recent_view_->setSelectionMode(QAbstractItemView::SingleSelection);
  recent_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  recent_view_->setUniformItemSizes(true);
  recent_view_->setContextMenuPolicy(Qt::CustomContextMenu);
  recent_view_->viewport()->setAutoFillBackground(false);
  recent_view_->setAttribute(Qt::WA_TranslucentBackground);
  recent_view_->installEventFilter(this);
  column->addWidget(recent_view_, 1);
  empty_label_ = new QLabel(tr("No recent documents"), column_host);
  empty_label_->setObjectName(QStringLiteral("start_recent_empty"));
  column->addWidget(empty_label_);
  column->addStretch(0);

  connect(open_button_, &QAbstractButton::clicked, this, &StartPage::open_requested);
  connect(new_button_, &QAbstractButton::clicked, this, &StartPage::new_requested);
  connect(merge_button_, &QAbstractButton::clicked, this, &StartPage::merge_requested);
  connect(view_toggle_, &QAbstractButton::clicked, this, [this] {
    set_view_mode(view_ == StartView::kCards ? StartView::kList : StartView::kCards);
    emit view_mode_changed(view_);
  });
  // 시작 화면 관례대로 한 번 누르기로 연다. 키보드는 Enter (activated 는 두 번 누르기에서 한 번
  // 누르기와 겹쳐 같은 파일을 두 번 열므로 쓰지 않는다)
  connect(recent_view_, &QListView::clicked, this, &StartPage::activate);
  connect(recent_view_, &QWidget::customContextMenuRequested, this, &StartPage::show_menu);

  restyle();
  apply_view_mode();
  set_documents({});
}

void StartPage::set_documents(std::vector<RecentDocument> documents) {
  const bool empty = documents.empty();
  model_->set_documents(std::move(documents));
  recent_view_->setVisible(!empty);
  empty_label_->setVisible(empty);
  view_toggle_->setVisible(!empty);
}

void StartPage::set_view_mode(StartView view) {
  if (view_ == view) return;
  view_ = view;
  apply_view_mode();
}

void StartPage::apply_view_mode() {
  const bool list = view_ == StartView::kList;
  delegate_->set_list_mode(list);
  view_toggle_->setText(list ? tr("Show as cards") : tr("Show as list"));
  if (list) {
    recent_view_->setViewMode(QListView::ListMode);
    recent_view_->setFlow(QListView::TopToBottom);
    recent_view_->setWrapping(false);
    recent_view_->setGridSize({});
    recent_view_->setSpacing(0);
  } else {
    recent_view_->setViewMode(QListView::IconMode);
    recent_view_->setFlow(QListView::LeftToRight);
    recent_view_->setWrapping(true);
    recent_view_->setResizeMode(QListView::Adjust);
    recent_view_->setMovement(QListView::Static);
    recent_view_->setGridSize({RecentDelegate::kCardWidth + design::space::kS,
                               RecentDelegate::kCardHeight + design::space::kS});
  }
  recent_view_->doItemsLayout();
  recent_view_->viewport()->update();
}

void StartPage::set_merge_enabled(bool enabled) {
  merge_button_->setEnabled(enabled);
}

QWidget* StartPage::drop_zone() const noexcept {
  return drop_zone_;
}

bool StartPage::drop_highlighted() const {
  return drop_zone_->highlighted();
}

QString StartPage::path_at(const QModelIndex& index) const {
  return index.isValid() ? index.data(RecentModel::kPathRole).toString() : QString();
}

void StartPage::activate(const QModelIndex& index) {
  const QString path = path_at(index);
  if (!path.isEmpty()) emit recent_requested(path);
}

void StartPage::populate_menu(QMenu& menu, const QString& path) {
  if (path.isEmpty()) return;
  bool pinned = false;
  for (const RecentDocument& doc : model_->documents()) {
    if (doc.entry.path == path) pinned = doc.entry.pinned;
  }
#if defined(Q_OS_MACOS)
  const QString reveal_text = tr("Show in Finder");
#elif defined(Q_OS_WIN)
  const QString reveal_text = tr("Show in Explorer");
#else
  const QString reveal_text = tr("Show in Folder");
#endif
  QAction* reveal = menu.addAction(reveal_text);
  reveal->setObjectName(QStringLiteral("start_reveal"));
  connect(reveal, &QAction::triggered, this, [this, path] { emit reveal_requested(path); });
  QAction* pin = menu.addAction(pinned ? tr("Unpin") : tr("Pin"));
  pin->setObjectName(QStringLiteral("start_pin"));
  connect(pin, &QAction::triggered, this,
          [this, path, pinned] { emit pin_requested(path, !pinned); });
  menu.addSeparator();
  QAction* remove = menu.addAction(tr("Remove from List"));
  remove->setObjectName(QStringLiteral("start_remove"));
  remove->setShortcut(QKeySequence::Delete);  // 표시용 — 키는 eventFilter 가 받는다
  connect(remove, &QAction::triggered, this, [this, path] { emit remove_requested(path); });
}

void StartPage::show_menu(const QPoint& pos) {
  QModelIndex index = recent_view_->indexAt(pos);
  QPoint at = pos;
  if (!index.isValid()) {  // 메뉴 키: 현재 항목 자리에
    index = recent_view_->currentIndex();
    if (!index.isValid()) return;
    at = recent_view_->visualRect(index).center();
  }
  recent_view_->setCurrentIndex(index);
  QMenu menu(this);
  menu.setObjectName(QStringLiteral("start_menu"));
  populate_menu(menu, path_at(index));
  if (menu.isEmpty()) return;
  menu.exec(recent_view_->viewport()->mapToGlobal(at));
}

bool StartPage::eventFilter(QObject* watched, QEvent* event) {
  if (watched == recent_view_ && event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    const QString path = path_at(recent_view_->currentIndex());
    if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !path.isEmpty()) {
      emit recent_requested(path);
      return true;
    }
    if ((key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) && !path.isEmpty()) {
      emit remove_requested(path);
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

void StartPage::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(design::current().colors.canvas));
}

void StartPage::changeEvent(QEvent* event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::PaletteChange || event->type() == QEvent::FontChange ||
      event->type() == QEvent::StyleChange)
    restyle();
}

void StartPage::restyle() {
  const design::ShellRoles& shell = design::current().shell;
  title_->setFont(design::font(design::TextRole::kTitle, font()));
  recent_title_->setFont(design::font(design::TextRole::kSubtitle, font()));
  hint_->setFont(design::font(design::TextRole::kBody, font()));
  empty_label_->setFont(design::font(design::TextRole::kBody, font()));
  for (QLabel* label : {title_, recent_title_}) {
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, design::to_qcolor(shell.text));
    label->setPalette(pal);
  }
  for (QLabel* label : {hint_, empty_label_}) {
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, design::to_qcolor(shell.text_muted));
    label->setPalette(pal);
  }
}

// ---------------------------------------------------------------- 끌어 놓기

void StartPage::dragEnterEvent(QDragEnterEvent* event) {
  if (first_local_file(event->mimeData()).isEmpty()) return;
  event->acceptProposedAction();
  drop_zone_->set_highlight(true);
}

void StartPage::dragMoveEvent(QDragMoveEvent* event) {
  if (!first_local_file(event->mimeData()).isEmpty()) event->acceptProposedAction();
}

void StartPage::dragLeaveEvent(QDragLeaveEvent* event) {
  QWidget::dragLeaveEvent(event);
  drop_zone_->set_highlight(false);
}

void StartPage::dropEvent(QDropEvent* event) {
  drop_zone_->set_highlight(false);
  const QStringList files = local_files(event->mimeData());
  if (files.isEmpty()) return;
  event->acceptProposedAction();
  // PDF 가 먼저면 연다. 전부 이미지면 그 이미지로 새 PDF (#351). 그 밖은 거절
  const QString& path = files.front();
  if (QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0) {
    emit pdf_dropped(path);
  } else if (std::all_of(files.begin(), files.end(), looks_like_image_file)) {
    emit images_dropped(files);
  } else {
    emit drop_rejected();
  }
}

}  // namespace onpdf::app

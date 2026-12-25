#include "thumbnail_panel.h"

#include "onpdf/edit/page_ops.h"

#include "design/theme.h"
#include "image_import.h"
#include "qt_image.h"
#include "ui_dispatcher.h"
#include <QAbstractListModel>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QItemSelection>
#include <QKeyEvent>
#include <QListView>
#include <QMimeData>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

namespace onpdf::app {
namespace {

constexpr int kLabelHeight = 20;
constexpr int kPadding = 6;      // 썸네일 위아래 여백
constexpr int kSideMargin = 16;  // 썸네일 좌우 여백 (목록 배경이 보이게)
constexpr int kMinThumb = 48;
constexpr int kMaxThumb = 360;
constexpr double kMaxAspect = 4.0;                      // 아주 긴 쪽은 높이를 폭의 4배로 제한
const char kPagesMime[] = "application/x-onpdf-pages";  // 내부 끌어 놓기: 쪽 번호 목록 "1,3,5"

[[nodiscard]] bool acceptable_drop(const QMimeData* data) {
  return data != nullptr && (data->hasFormat(QString::fromLatin1(kPagesMime)) || data->hasUrls());
}

// 내부 끌기 데이터의 쪽 번호 (rows 밖은 버린다)
std::vector<int> dragged_pages(const QMimeData* data, int rows) {
  std::vector<int> pages;
  if (data == nullptr || !data->hasFormat(QString::fromLatin1(kPagesMime))) return pages;
  for (const QByteArray& part : data->data(QString::fromLatin1(kPagesMime)).split(',')) {
    bool ok = false;
    const int page = part.toInt(&ok);
    if (ok && page >= 0 && page < rows) pages.push_back(page);
  }
  return pages;
}

// 놓은 내용을 패널 요청으로 바꾼다: 내부 쪽 끌기는 이동, 파일은 그 자리에 삽입
void deliver_drop(ThumbnailPanel* panel, const QMimeData* data, int drop_row, int rows) {
  if (data->hasFormat(QString::fromLatin1(kPagesMime))) {
    const std::vector<int> pages = dragged_pages(data, rows);
    if (!pages.empty()) panel->request_move(pages, drop_row);
    return;
  }
  // 바깥 파일: 전부 이미지면 새 쪽으로 (#349), 이미지와 다른 파일이 섞이면 거절, 아니면 첫 파일을
  // 쪽 삽입 (PDF)
  QStringList files;
  QStringList images;
  for (const QUrl& url : data->urls()) {
    if (!url.isLocalFile()) continue;
    const QString path = url.toLocalFile();
    files.push_back(path);
    if (looks_like_image_file(path)) images.push_back(path);
  }
  if (files.isEmpty()) return;
  if (!images.isEmpty() && images.size() == files.size()) {
    panel->request_insert_images(images, drop_row);
  } else if (!images.isEmpty()) {
    panel->request_refuse_drop(ThumbnailPanel::tr("Drop PDF files and images separately"));
  } else {
    panel->request_insert_file(files.front(), drop_row);
  }
}

// 바깥에서 끌어 오는 것이 전부 이미지 파일이면 그 수, 아니면 0 (#349 배지)
int incoming_image_count(const QMimeData* data) {
  if (data == nullptr || data->hasFormat(QString::fromLatin1(kPagesMime))) return 0;
  int images = 0;
  for (const QUrl& url : data->urls()) {
    if (!url.isLocalFile() || !looks_like_image_file(url.toLocalFile())) return 0;
    ++images;
  }
  return images;
}

}  // namespace

QString move_badge_text(const std::vector<int>& pages, int drop_row, int rows) {
  if (pages.empty() || drop_row < 0 || drop_row > rows) return {};
  int dest = drop_row;  // 블록을 뺀 뒤의 삽입 자리 (MainWindow::move_pages 와 같다)
  for (int p : pages) dest -= p < drop_row ? 1 : 0;
  if (!edit::validate_move(rows, pages, dest)) return {};
  const std::vector<int> order = edit::simulate_move(rows, pages, dest);
  bool identity = true;
  for (std::size_t i = 0; i < order.size(); ++i)
    identity = identity && order[i] == static_cast<int>(i);
  if (identity) return {};
  const int n = static_cast<int>(pages.size());
  if (drop_row == 0) {
    return n == 1 ? ThumbnailPanel::tr("p.%1 → before p.1").arg(pages.front() + 1)
                  : ThumbnailPanel::tr("%n page(s) → before p.1", nullptr, n);
  }
  return n == 1 ? ThumbnailPanel::tr("p.%1 → after p.%2").arg(pages.front() + 1).arg(drop_row)
                : ThumbnailPanel::tr("%n page(s) → after p.%1", nullptr, n).arg(drop_row);
}

QString insert_badge_text(int images, int drop_row, int rows) {
  if (images <= 0 || drop_row < 0 || drop_row > rows) return {};
  return drop_row == 0
             ? ThumbnailPanel::tr("%n image(s) → before p.1", nullptr, images)
             : ThumbnailPanel::tr("%n image(s) → after p.%1", nullptr, images).arg(drop_row);
}

// 행 수만 알려 주는 모델. 그림은 델리게이트가 패널에서 직접 가져온다.
class ThumbnailModel : public QAbstractListModel {
 public:
  explicit ThumbnailModel(ThumbnailPanel* panel) : QAbstractListModel(panel), panel_(panel) {}
  void reset_rows(int rows) {
    beginResetModel();
    rows_ = rows;
    endResetModel();
  }
  void relayout() {
    emit layoutAboutToBeChanged();
    emit layoutChanged();
  }
  void page_changed(int page) {
    const QModelIndex i = index(page);
    emit dataChanged(i, i);
  }
  [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override {
    return parent.isValid() ? 0 : rows_;
  }
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override {
    if (!index.isValid()) return {};
    if (role == Qt::DisplayRole || role == Qt::ToolTipRole) return QString::number(index.row() + 1);
    return {};
  }

  // ---- 끌어 놓기: 모델은 행을 옮기지 않는다. 패널에 요청하면 Command 가 문서를 바꾸고 그 뒤 행을
  // 다시 세운다 ----
  [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override {
    if (!index.isValid()) return Qt::ItemIsDropEnabled;  // 행 사이에 놓기
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled;
  }
  [[nodiscard]] Qt::DropActions supportedDropActions() const override {
    return Qt::MoveAction | Qt::CopyAction;
  }
  [[nodiscard]] Qt::DropActions supportedDragActions() const override { return Qt::MoveAction; }
  [[nodiscard]] QStringList mimeTypes() const override {
    return {QString::fromLatin1(kPagesMime), QStringLiteral("text/uri-list")};
  }
  [[nodiscard]] QMimeData* mimeData(const QModelIndexList& indexes) const override {
    std::vector<int> rows;
    for (const QModelIndex& index : indexes) {
      if (index.isValid()) rows.push_back(index.row());
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    QStringList parts;
    for (int row : rows) parts.push_back(QString::number(row));
    auto* data = new QMimeData();
    data->setData(QString::fromLatin1(kPagesMime), parts.join(QLatin1Char(',')).toUtf8());
    return data;
  }
  [[nodiscard]] bool canDropMimeData(const QMimeData* data, Qt::DropAction, int, int,
                                     const QModelIndex&) const override {
    return panel_->editable() && acceptable_drop(data);
  }
  // 항상 false: Qt 가 원래 행을 지우거나 모델을 고치지 않게 한다 (문서 변경은 Command 만)
  bool dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                    const QModelIndex& parent) override {
    if (!canDropMimeData(data, action, row, column, parent)) return false;
    // row ≥ 0: 행 사이. row < 0 이고 parent 유효: 그 행 위에 → 그 행 앞. 둘 다 아니면 맨 끝
    const int drop_row = row >= 0 ? row : (parent.isValid() ? parent.row() : rowCount());
    deliver_drop(panel_, data, drop_row, rowCount());
    return false;
  }

 private:
  ThumbnailPanel* panel_;
  int rows_ = 0;
};

namespace {

// 키보드로 현재 행을 옮길 때만 쪽 이동으로 본다. (포커스·모델 리셋 때 Qt 가 스스로 현재 행을 정하는
// 경우는 무시)
class ThumbnailList : public QListView {
 public:
  explicit ThumbnailList(ThumbnailPanel* panel) : QListView(panel), panel_(panel) {}
  [[nodiscard]] bool keyboard_navigating() const noexcept { return keyboard_; }
  [[nodiscard]] int drop_indicator_row() const noexcept { return indicator_; }

 protected:
  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
      if (panel_->editable()) panel_->request_delete(panel_->selected_pages());
      event->accept();
      return;
    }
    const QScopedValueRollback guard(keyboard_, true);
    QListView::keyPressEvent(event);
  }
  void contextMenuEvent(QContextMenuEvent* event) override {
    const QModelIndex index = indexAt(event->pos());
    panel_->request_context_menu(event->globalPos(), index.isValid() ? index.row() : -1);
    event->accept();
  }

  // ---- 격자(쪽 정리 화면): 놓일 자리는 썸네일의 왼쪽·오른쪽 절반으로 정하고 세로 강조선으로
  // 보인다. Qt 의 위·아래 표시는 가로로 흐르는 격자에 맞지 않는다 ----
  // 바깥 이미지 수는 들어올 때 한 번만 센다 — 형식 판정이 파일을 읽을 수 있어 이동마다 하면
  // 끌기가 끊긴다 (#349 리뷰 W2)
  void dragEnterEvent(QDragEnterEvent* event) override {
    QListView::dragEnterEvent(event);
    panel_->set_incoming_images(panel_->grid_mode() && event->source() != this
                                    ? incoming_image_count(event->mimeData())
                                    : 0);
  }
  void dragMoveEvent(QDragMoveEvent* event) override {
    QListView::dragMoveEvent(event);  // 가장자리 자동 스크롤
    if (!panel_->grid_mode()) return;
    if (!panel_->editable() || !acceptable_drop(event->mimeData())) {
      set_indicator(-1);
      event->ignore();
      return;
    }
    // 이 목록에서 시작한 끌기만 배지·원래 자리 표시 (다른 창의 쪽 목록 MIME 은 번호가 다르다)
    if (event->source() == this)
      panel_->set_dragging_pages(dragged_pages(event->mimeData(), model()->rowCount()));
    set_indicator(panel_->grid_drop_row(event->position().toPoint()));
    event->accept();
  }
  void dragLeaveEvent(QDragLeaveEvent* event) override {
    set_indicator(-1);
    panel_->set_incoming_images(0);
    QListView::dragLeaveEvent(event);
  }
  // 격자 끌기 그림 (#336): 첫 쪽 썸네일을 4° 기울여 반투명으로. 끝나면 원래 자리 표시를 지운다.
  // Qt 기본 startDrag 는 Move 로 끝나면 행을 지우려 한다 — 모델은 지우지 않지만 쓰지 않는다
  void startDrag(Qt::DropActions actions) override {
    if (!panel_->grid_mode()) {
      QListView::startDrag(actions);
      return;
    }
    QModelIndexList indexes = selectedIndexes();
    if (indexes.isEmpty()) return;
    QMimeData* data = model()->mimeData(indexes);
    if (data == nullptr) return;
    std::sort(indexes.begin(), indexes.end(),
              [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
    auto* drag = new QDrag(this);
    drag->setMimeData(data);
    const QPixmap pixmap = drag_pixmap(indexes.front().row());
    drag->setPixmap(pixmap);
    drag->setHotSpot(QPoint(static_cast<int>(pixmap.width() / pixmap.devicePixelRatio() / 2),
                            static_cast<int>(pixmap.height() / pixmap.devicePixelRatio() / 3)));
    drag->exec(actions, Qt::MoveAction);
    panel_->set_dragging_pages({});
    set_indicator(-1);
  }
  void dropEvent(QDropEvent* event) override {
    if (!panel_->grid_mode()) {
      QListView::dropEvent(event);
      return;
    }
    const int row =
        indicator_ >= 0 ? indicator_ : panel_->grid_drop_row(event->position().toPoint());
    set_indicator(-1);
    panel_->set_dragging_pages({});
    panel_->set_incoming_images(0);
    if (panel_->editable() && acceptable_drop(event->mimeData()))
      deliver_drop(panel_, event->mimeData(), row, model()->rowCount());
    // 받지 않은 것으로 끝낸다: Qt 가 끌어 온 행을 모델에서 지우지 않게 (모델 dropMimeData 와 같다)
    event->setDropAction(Qt::IgnoreAction);
    event->ignore();
    stopAutoScroll();
    setState(NoState);
    viewport()->update();
  }
  void paintEvent(QPaintEvent* event) override {
    QListView::paintEvent(event);
    if (!panel_->grid_mode() || indicator_ < 0) return;
    const QRect line = panel_->drop_indicator_rect(indicator_);
    if (line.isEmpty()) return;
    const design::Theme& theme = design::current();
    QPainter painter(viewport());
    painter.fillRect(line, design::to_qcolor(theme.colors.ui_accent));
    // "N쪽 → M쪽 뒤로" 배지: 선 아래 가운데 (viewport 안으로)
    QString text = move_badge_text(panel_->dragging_pages(), indicator_, model()->rowCount());
    if (text.isEmpty())
      text = insert_badge_text(panel_->incoming_images(), indicator_, model()->rowCount());
    if (text.isEmpty()) return;
    painter.setRenderHint(QPainter::Antialiasing);
    QFont badge_font = design::font(design::TextRole::kCaption, font());
    badge_font.setBold(true);
    painter.setFont(badge_font);
    const QFontMetrics metrics(painter.font());
    const int pad = design::space::kS;
    const QSize size(metrics.horizontalAdvance(text) + 2 * pad, metrics.height() + pad);
    QRect badge(QPoint(line.center().x() - size.width() / 2, line.bottom() - size.height() / 2),
                size);
    badge.moveLeft(
        std::clamp(badge.left(), 2, std::max(2, viewport()->width() - size.width() - 2)));
    painter.setPen(Qt::NoPen);
    painter.setBrush(design::to_qcolor(theme.colors.ui_accent));
    painter.drawRoundedRect(badge, size.height() / 2.0, size.height() / 2.0);
    painter.setPen(design::to_qcolor(theme.colors.on_accent));
    painter.drawText(badge, Qt::AlignCenter, text);
  }

 private:
  [[nodiscard]] QPixmap drag_pixmap(int page) const {
    const design::Theme& theme = design::current();
    const qreal dpr = devicePixelRatioF();
    const QSize thumb = panel_->thumb_size(page);
    const QSizeF size(thumb.width() * 0.8, thumb.height() * 0.8);
    const QRectF bounds = QTransform().rotate(4).mapRect(QRectF(QPointF(), size));
    QPixmap pixmap((bounds.size() * dpr + QSizeF(4, 4)).toSize());
    pixmap.setDevicePixelRatio(dpr);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setOpacity(0.85);
    p.translate(bounds.width() / 2 + 1, bounds.height() / 2 + 1);
    p.rotate(4);
    const QRectF box(-size.width() / 2, -size.height() / 2, size.width(), size.height());
    const QImage image = panel_->thumbnail(page);
    if (image.isNull())
      p.fillRect(box, design::to_qcolor(theme.colors.page));
    else
      p.drawImage(box, image);
    p.setPen(QPen(design::to_qcolor(theme.colors.ui_accent), 2));
    p.drawRect(box);
    return pixmap;
  }
  void set_indicator(int row) {
    if (row == indicator_) return;
    indicator_ = row;
    viewport()->update();
  }

  ThumbnailPanel* panel_;
  bool keyboard_ = false;
  int indicator_ = -1;  // 격자에서 놓일 자리 (0..rowCount), 없으면 -1
};

class ThumbnailDelegate : public QStyledItemDelegate {
 public:
  explicit ThumbnailDelegate(ThumbnailPanel* panel) : QStyledItemDelegate(panel), panel_(panel) {}

  QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const override {
    const QSize thumb = panel_->thumb_size(index.row());
    return {panel_->thumb_width() + 2 * kSideMargin, thumb.height() + kLabelHeight + 2 * kPadding};
  }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override {
    const int page = index.row();
    const QSize size = panel_->thumb_size(page);
    const QRect area = option.rect;
    const QRect box(area.left() + (area.width() - size.width()) / 2, area.top() + kPadding,
                    size.width(), size.height());
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    const QImage image = panel_->thumbnail(page);
    const design::Theme& theme = design::current();
    if (image.isNull()) {
      painter->fillRect(box, design::to_qcolor(theme.colors.page));
      if (panel_->is_refused(page)) {  // 렌더 거부 쪽 (#121)
        painter->setPen(design::to_qcolor(theme.colors.page_muted_text));
        painter->setFont(design::font(design::TextRole::kCaption, option.font));
        painter->drawText(box.adjusted(2, 2, -2, -2), Qt::AlignCenter | Qt::TextWordWrap,
                          ThumbnailPanel::tr("Cannot display"));
      }
    } else {
      painter->drawImage(QRectF(box), image);  // 이전 폭의 썸네일은 늘려 그린다
    }
    const bool current = page == panel_->current_page();
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const QColor accent = design::to_qcolor(theme.colors.ui_accent);
    if (panel_->grid_mode()) {
      // 페이지 탭 격자 (#336, 시안 26:138): 선택 = 강조색 3px 테두리 + 오른쪽 위 체크 배지. 끌고
      // 있는 쪽은 원래 자리에 점선 + 흐린 칠. 현재 쪽은 번호만 굵게 (선택과 헷갈리지 않게)
      const auto& dragging = panel_->dragging_pages();
      if (std::binary_search(dragging.begin(), dragging.end(), page)) {
        painter->fillRect(box, design::to_qcolor(theme.colors.canvas.with_alpha(200)));
        QPen dashed(accent, 1, Qt::DashLine);
        painter->setPen(dashed);
        painter->drawRect(box.adjusted(0, 0, -1, -1));
      } else if (selected) {
        painter->setPen(QPen(accent, 3));
        painter->drawRect(box.adjusted(-2, -2, 1, 1));
        paint_check_badge(painter, box, theme);
      } else {
        painter->setPen(QPen(design::to_qcolor(theme.colors.divider), 1));
        painter->drawRect(box.adjusted(0, 0, -1, -1));
      }
    } else {
      if (selected)  // 다중 선택: 연한 강조 배경
        painter->fillRect(area, design::to_qcolor(theme.colors.ui_accent.with_alpha(60)));
      if (current) {  // 현재 쪽: 강조색 3px 링 (Fluent 선택 표시·macOS 미리보기 사이드바와 같은
                      // 모양)
        painter->setPen(QPen(accent, 3));
        painter->drawRect(box.adjusted(-2, -2, 1, 1));
      } else {
        painter->setPen(QPen(design::to_qcolor(theme.colors.divider), 1));
        painter->drawRect(box.adjusted(0, 0, -1, -1));
      }
    }
    const QRect label(area.left(), box.bottom() + 2, area.width(), kLabelHeight);
    const bool strong = current || (panel_->grid_mode() && selected);
    painter->setFont(design::font(
        strong ? design::TextRole::kBodyStrong : design::TextRole::kCaption, option.font));
    painter->setPen(panel_->grid_mode() && selected ? accent
                                                    : option.palette.color(QPalette::Text));
    painter->drawText(label, Qt::AlignHCenter | Qt::AlignVCenter, QString::number(page + 1));
    painter->restore();
  }

 private:
  // 강조색 원 + 체크 (지름 18, 썸네일 오른쪽 위 안쪽)
  static void paint_check_badge(QPainter* painter, const QRect& box, const design::Theme& theme) {
    constexpr int kBadge = 18;
    const QRectF circle(box.right() - kBadge - 5, box.top() + 5, kBadge, kBadge);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(design::to_qcolor(theme.colors.on_accent), 1.5));
    painter->setBrush(design::to_qcolor(theme.colors.ui_accent));
    painter->drawEllipse(circle);
    QPainterPath check;
    check.moveTo(circle.left() + kBadge * 0.28, circle.top() + kBadge * 0.52);
    check.lineTo(circle.left() + kBadge * 0.44, circle.top() + kBadge * 0.68);
    check.lineTo(circle.left() + kBadge * 0.74, circle.top() + kBadge * 0.34);
    painter->setPen(QPen(design::to_qcolor(theme.colors.on_accent), 2, Qt::SolidLine, Qt::RoundCap,
                         Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(check);
  }

  ThumbnailPanel* panel_;
};

}  // namespace

ThumbnailPanel::ThumbnailPanel(QWidget* parent) : QWidget(parent) {
  cache_.setMaxCost(kCacheBytes / 1024);  // 비용 = KB

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  model_ = new ThumbnailModel(this);
  auto* list = new ThumbnailList(this);
  list_ = list;
  list_->setModel(model_);
  list_->setItemDelegate(new ThumbnailDelegate(this));
  list_->setUniformItemSizes(false);
  list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  // 끌어 놓기: 모델이 행을 옮기지 않고 move_requested 를 낸다. 끌기 자체는 set_editable 로 켠다
  list_->setDragDropMode(QAbstractItemView::DragDrop);
  list_->setDefaultDropAction(Qt::MoveAction);
  list_->setDragDropOverwriteMode(false);
  list_->setDropIndicatorShown(true);
  list_->setDragEnabled(false);
  list_->setAcceptDrops(true);
  list_->viewport()->setAcceptDrops(true);
  list_->verticalScrollBar()->setSingleStep(24);
  restyle_list();
  column->addWidget(list_);

  request_timer_ = new QTimer(this);
  request_timer_->setSingleShot(true);
  request_timer_->setInterval(0);
  connect(request_timer_, &QTimer::timeout, this, &ThumbnailPanel::request_visible);
  connect(list_->verticalScrollBar(), &QScrollBar::valueChanged, this,
          &ThumbnailPanel::schedule_request);
  // 스크롤바를 끄는 동안에는 요청하지 않고, 놓으면 그 자리만 요청한다
  connect(list_->verticalScrollBar(), &QScrollBar::sliderReleased, this,
          &ThumbnailPanel::schedule_request);
  connect(list_, &QListView::clicked, this, &ThumbnailPanel::on_user_activated);
  connect(list_, &QListView::activated, this, &ThumbnailPanel::on_user_activated);
  connect(list_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this, list](const QModelIndex& current) {
            if (!syncing_ && list->keyboard_navigating())
              on_user_activated(current);  // 키보드 이동
          });
}

ThumbnailPanel::~ThumbnailPanel() {
  cancel_all();
}

void ThumbnailPanel::set_document(const engine::DocumentHandle& handle, UiDispatcher& dispatcher) {
  cancel_all();
  handle_ = handle;
  dispatcher_ = &dispatcher;
  ++generation_;
  cache_.clear();
  failed_.clear();
  refused_.clear();
  retried_.clear();
  current_page_ = -1;
  update_thumb_width(true);
  {
    const QScopedValueRollback guard(syncing_, true);
    model_->reset_rows(handle_.valid() ? handle_.info().page_count : 0);
  }
  list_->verticalScrollBar()->setValue(0);
  schedule_request();
}

void ThumbnailPanel::clear_document() {
  cancel_all();
  handle_ = engine::DocumentHandle();
  ++generation_;
  cache_.clear();
  failed_.clear();
  refused_.clear();
  retried_.clear();
  current_page_ = -1;
  const QScopedValueRollback guard(syncing_, true);
  model_->reset_rows(0);
}

void ThumbnailPanel::invalidate_pages(const std::vector<int>& pages, bool sizes_changed) {
  for (int page : pages) {
    if (Entry* entry = sizes_changed ? nullptr : cache_.object(page); entry != nullptr) {
      entry->stale = true;  // 새 그림이 올 때까지 옛 그림을 그린다 (#219)
    } else {
      cache_.remove(page);
    }
    failed_.erase(page);
    if (auto it = pending_.find(page); it != pending_.end()) {
      it->second.task.cancel();  // 늦은 결과는 serial 이 맞지 않아 버려진다
      pending_.erase(it);
    }
  }
  if (sizes_changed) {
    model_->relayout();  // 행 높이(쪽 비율)가 바뀌었다
  } else {
    for (int page : pages) model_->page_changed(page);
  }
  schedule_request();
}

void ThumbnailPanel::cancel_all() {
  for (auto& [page, pending] : pending_) pending.task.cancel();
  pending_.clear();
}

void ThumbnailPanel::set_current_page(int page) {
  if (page < 0 || page >= model_->rowCount()) return;
  const int previous = current_page_;
  current_page_ = page;
  const QModelIndex index = model_->index(page);
  const QScopedValueRollback guard(syncing_, true);
  // 사용자가 여러 쪽을 고른 상태면 선택은 건드리지 않고 현재 쪽 강조만 옮긴다
  const bool multi = list_->selectionModel()->selectedIndexes().size() > 1;
  list_->selectionModel()->setCurrentIndex(
      index, multi ? QItemSelectionModel::NoUpdate : QItemSelectionModel::ClearAndSelect);
  list_->scrollTo(index, QAbstractItemView::EnsureVisible);
  if (previous >= 0 && previous < model_->rowCount() && previous != page)
    model_->page_changed(previous);
  model_->page_changed(page);
}

void ThumbnailPanel::on_user_activated(const QModelIndex& index) {
  if (!index.isValid()) return;
  // Ctrl/Shift 클릭은 선택만 바꾼다 (여러 쪽 고르는 중에 화면이 튀지 않게)
  if (QApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) return;
  emit page_activated(index.row());
}

void ThumbnailPanel::reset_pages(int current_page) {
  if (!handle_.valid()) return;
  cancel_all();
  ++generation_;  // 밀린 쪽 번호로 오는 늦은 렌더를 버린다
  cache_.clear();
  failed_.clear();
  refused_.clear();
  retried_.clear();
  const int scroll = list_->verticalScrollBar()->value();
  {
    const QScopedValueRollback guard(syncing_, true);
    model_->reset_rows(handle_.info().page_count);
  }
  list_->verticalScrollBar()->setValue(scroll);
  current_page_ = -1;
  set_current_page(current_page);
  schedule_request();
}

void ThumbnailPanel::set_editable(bool editable) {
  editable_ = editable;
  list_->setDragEnabled(editable);
}

void ThumbnailPanel::set_grid_mode(bool grid) {
  if (grid_ == grid) return;
  grid_ = grid;
  // 목록 모드를 그대로 두고 흐름만 가로 + 줄바꿈으로 바꾼다. 아이콘 모드는 끌기를 칸 이동으로
  // 처리하므로 쓰지 않는다 (끌어 놓기는 모델 → move_requested 로만 간다)
  list_->setViewMode(QListView::ListMode);
  list_->setMovement(QListView::Static);
  list_->setFlow(grid ? QListView::LeftToRight : QListView::TopToBottom);
  list_->setWrapping(grid);
  list_->setResizeMode(grid ? QListView::Adjust : QListView::Fixed);
  list_->setSpacing(grid ? design::space::kM : 0);
  list_->setDragDropMode(QAbstractItemView::DragDrop);
  list_->setDefaultDropAction(Qt::MoveAction);
  list_->setDropIndicatorShown(!grid);  // 격자는 세로 강조선을 직접 그린다
  list_->setDragEnabled(editable_);
  // setMovement(Static) 이 viewport 의 놓기 받기를 끈다 — 그러면 격자에 놓은 쪽·파일이 창으로
  // 넘어가 문서 보기의 드롭(열기·이미지 추가)이 된다 (#349)
  list_->viewport()->setAcceptDrops(true);
  restyle_list();
  update_thumb_width(true);
}

void ThumbnailPanel::restyle_list() {
  // 생성 때 한 번 고정하면 안 된다: MainWindow 는 패널을 만든 뒤 설정의 모양(밝게·어둡게)을
  // 적용하고, 시스템 모양도 실행 중 바뀐다 — 그때 Window 는 새 팔레트를 물려받지만 명시한 Base 는
  // 옛 색으로 남아 사이드바가 검게 보였다 (#398). 그래서 PaletteChange 마다 다시 정한다
  const design::Theme& t = design::current();
  QPalette pal = list_->palette();
  if (grid_) {
    pal.setColor(QPalette::Base, design::to_qcolor(t.colors.canvas));
    pal.setColor(QPalette::Text, design::to_qcolor(t.colors.canvas_text));
  } else {
    // 흰 쪽이 배경과 구분되도록 목록 배경을 창 색으로 (이 패널이 물려받은 현재 팔레트)
    pal.setColor(QPalette::Base, palette().color(QPalette::Window));
    pal.setColor(QPalette::Text, palette().color(QPalette::Text));
  }
  list_->setPalette(pal);
}

int ThumbnailPanel::grid_drop_row(const QPoint& pos) const {
  const int rows = model_->rowCount();
  if (rows == 0) return 0;
  const QModelIndex hit = list_->indexAt(pos);
  if (hit.isValid()) {
    const QRect rect = list_->visualRect(hit);
    return pos.x() < rect.center().x() ? hit.row() : hit.row() + 1;
  }
  // 칸 사이 틈: 같은 줄에서 포인터 오른쪽 첫 칸 앞, 그런 칸이 없으면 그 줄 끝 다음
  int line_last = -1;
  for (int r = 0; r < rows; ++r) {
    const QRect rect = list_->visualRect(model_->index(r));
    if (pos.y() < rect.top() || pos.y() > rect.bottom()) continue;
    if (pos.x() < rect.center().x()) return r;
    line_last = r;
  }
  if (line_last >= 0) return line_last + 1;
  // 어느 줄에도 없다: 첫 칸보다 위면 맨 앞, 아니면 맨 끝
  return pos.y() < list_->visualRect(model_->index(0)).top() ? 0 : rows;
}

QRect ThumbnailPanel::drop_indicator_rect(int row) const {
  const int rows = model_->rowCount();
  if (rows == 0 || row < 0 || row > rows) return {};
  const int half_gap = std::max(1, list_->spacing() / 2);
  constexpr int kLine = 3;
  if (row < rows) {
    const QRect rect = list_->visualRect(model_->index(row));
    return {rect.left() - half_gap - kLine / 2, rect.top(), kLine, rect.height()};
  }
  const QRect rect = list_->visualRect(model_->index(rows - 1));
  return {rect.right() + half_gap - kLine / 2, rect.top(), kLine, rect.height()};
}

int ThumbnailPanel::drop_indicator_row() const {
  return static_cast<const ThumbnailList*>(list_)->drop_indicator_row();
}

void ThumbnailPanel::set_incoming_images(int count) {
  if (count == incoming_images_) return;
  incoming_images_ = count;
  list_->viewport()->update();
}

void ThumbnailPanel::set_dragging_pages(std::vector<int> pages) {
  std::sort(pages.begin(), pages.end());
  if (pages == dragging_) return;
  dragging_ = std::move(pages);
  list_->viewport()->update();
}

int ThumbnailPanel::snap_grid_thumb(int width) {
  int best = kGridThumbSteps[0];
  for (int step : kGridThumbSteps)
    if (std::abs(step - width) < std::abs(best - width)) best = step;
  return best;
}

int ThumbnailPanel::step_grid_thumb(int width, int delta) {
  constexpr int kCount = static_cast<int>(std::size(kGridThumbSteps));
  int index = 0;
  for (int i = 0; i < kCount; ++i)
    if (kGridThumbSteps[i] == snap_grid_thumb(width)) index = i;
  return kGridThumbSteps[std::clamp(index + delta, 0, kCount - 1)];
}

void ThumbnailPanel::set_grid_thumb_width(int width) {
  width = snap_grid_thumb(width);
  if (width == grid_thumb_) return;
  grid_thumb_ = width;
  if (grid_) update_thumb_width(true);
}

std::vector<int> ThumbnailPanel::selected_pages() const {
  std::vector<int> pages;
  for (const QModelIndex& index : list_->selectionModel()->selectedIndexes())
    pages.push_back(index.row());
  std::sort(pages.begin(), pages.end());
  pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
  return pages;
}

bool ThumbnailPanel::list_has_focus() const {
  return list_->hasFocus();
}

void ThumbnailPanel::select_pages(const std::vector<int>& pages) {
  if (pages.empty()) return;
  const QScopedValueRollback guard(syncing_, true);
  QItemSelection selection;
  for (int page : pages) {
    if (page < 0 || page >= model_->rowCount()) continue;
    const QModelIndex index = model_->index(page);
    selection.select(index, index);
  }
  list_->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
}

// 드롭 이벤트 안에서 바로 신호를 내면 수신자의 대화상자(서명 경고 등)가 드롭 안의 중첩 모달이 되어
// Finder/OLE 를 멈춘다 (#27 과 같은 이유) → 다음 이벤트 턴에 낸다
void ThumbnailPanel::request_move(const std::vector<int>& pages, int drop_row) {
  if (!editable_) return;
  QTimer::singleShot(0, this, [this, pages, drop_row] {
    if (editable_) emit move_requested(pages, drop_row);
  });
}

void ThumbnailPanel::request_insert_images(const QStringList& paths, int drop_row) {
  if (!editable_) return;
  QTimer::singleShot(0, this, [this, paths, drop_row] {
    if (editable_) emit insert_images_requested(paths, drop_row);
  });
}

void ThumbnailPanel::request_refuse_drop(const QString& reason) {
  // 다음 턴에: drop 처리 안에서 상태 표시줄 외의 일을 하지 않는다 (#27)
  QTimer::singleShot(0, this, [this, reason] { emit drop_refused(reason); });
}

void ThumbnailPanel::request_insert_file(const QString& path, int drop_row) {
  if (!editable_) return;
  QTimer::singleShot(0, this, [this, path, drop_row] {
    if (editable_) emit insert_file_requested(path, drop_row);
  });
}

void ThumbnailPanel::request_delete(const std::vector<int>& pages) {
  if (editable_ && !pages.empty()) emit delete_requested(pages);
}

void ThumbnailPanel::request_context_menu(const QPoint& global_pos, int row) {
  // 우클릭한 행이 선택 안에 있으면 선택 전체, 아니면 그 행만 대상
  std::vector<int> pages = selected_pages();
  if (row >= 0 && std::find(pages.begin(), pages.end(), row) == pages.end()) pages = {row};
  if (row < 0 && pages.empty()) return;
  emit context_menu_requested(global_pos, pages);
}

QImage ThumbnailPanel::thumbnail(int page) const {
  const Entry* entry = cache_.object(page);
  return entry != nullptr ? entry->image : QImage();
}

QSize ThumbnailPanel::thumb_size(int page) const {
  const int width = std::max(thumb_width_, kMinThumb);
  if (!handle_.valid()) return {width, width};
  const auto& sizes = handle_.info().page_sizes;
  if (page < 0 || static_cast<std::size_t>(page) >= sizes.size() ||
      sizes[static_cast<std::size_t>(page)].width <= 0) {
    return {width, width};
  }
  const auto& size = sizes[static_cast<std::size_t>(page)];
  const double aspect = std::clamp(size.height / size.width, 1.0 / kMaxAspect, kMaxAspect);
  return {width, std::max(1, static_cast<int>(std::lround(width * aspect)))};
}

void ThumbnailPanel::update_thumb_width(bool force) {
  const int available = list_->viewport()->width() - 2 * kSideMargin;
  // 격자는 폭에 맞추지 않고 고정 크기 칸을 줄바꿈한다
  const int width = grid_ ? grid_thumb_ : std::clamp(available, kMinThumb, kMaxThumb);
  if (!force && std::abs(width - thumb_width_) < kWidthStep) return;
  const bool changed = width != thumb_width_;
  thumb_width_ = width;
  if (!changed && !force) return;
  // 대기 중인 이전 폭 요청은 버리고, 캐시된 그림은 새 그림이 올 때까지 늘려 그린다
  cancel_all();
  ++generation_;
  failed_.clear();
  refused_.clear();
  retried_.clear();
  model_->relayout();
  schedule_request();
}

void ThumbnailPanel::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  update_thumb_width(false);
  schedule_request();
}

bool ThumbnailPanel::event(QEvent* event) {
  if (event->type() == QEvent::DevicePixelRatioChange) {
    // 다른 배율의 화면으로 옮겨졌다: 대기 요청은 이전 배율이므로 버리고, 캐시 그림은 새 그림이 올
    // 때까지 늘려 그린다
    cancel_all();
    ++generation_;
    failed_.clear();
    refused_.clear();
    retried_.clear();
    schedule_request();
  } else if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
    // 모양(밝게·어둡게·시스템)이 바뀌어 물려받은 팔레트가 새로 왔다. 목록의 명시한 Base 는
    // 따라오지 않으므로 여기서 다시 정한다 (#398). 자식 list_ 의 setPalette 는 이 패널에
    // PaletteChange 를 다시 보내지 않는다
    restyle_list();
  }
  return QWidget::event(event);
}

void ThumbnailPanel::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  update_thumb_width(false);
  schedule_request();
}

void ThumbnailPanel::schedule_request() {
  if (!request_timer_->isActive()) request_timer_->start();
}

void ThumbnailPanel::request_visible() {
  const int rows = model_->rowCount();
  if (!handle_.valid() || rows == 0 || dispatcher_ == nullptr || !isVisible()) return;
  if (list_->verticalScrollBar()->isSliderDown())
    return;  // 드래그 중: 지나가는 쪽은 요청하지 않는다

  const QRect vp = list_->viewport()->rect();
  int first_row = 0;
  int last_row = std::min(rows - 1, 8);
  if (grid_) {
    // 격자: 가운데 세로선이 칸 사이 틈에 걸릴 수 있어, 보이는 칸을 직접 찾는다
    int lo_seen = -1;
    int hi_seen = -1;
    for (int r = 0; r < rows; ++r) {
      if (!list_->visualRect(model_->index(r)).intersects(vp)) continue;
      if (lo_seen < 0) lo_seen = r;
      hi_seen = r;
    }
    if (lo_seen >= 0) {
      first_row = lo_seen;
      last_row = hi_seen;
    }
  } else {
    const QModelIndex first = list_->indexAt(QPoint(vp.center().x(), vp.top() + 1));
    const QModelIndex last = list_->indexAt(QPoint(vp.center().x(), vp.bottom() - 1));
    first_row = first.isValid() ? first.row() : 0;
    last_row = last.isValid() ? last.row() : std::min(rows - 1, first_row + 8);
  }
  const int lo = std::max(0, first_row - kPrefetchRows);
  const int hi = std::min(rows - 1, last_row + kPrefetchRows);

  // 범위를 벗어난 대기 요청은 취소 (콜백은 serial 이 달라 무시된다)
  for (auto it = pending_.begin(); it != pending_.end();) {
    if (it->first < lo || it->first > hi) {
      it->second.task.cancel();
      it = pending_.erase(it);
    } else {
      ++it;
    }
  }

  // 보이는 행 → 앞뒤 순서로 요청
  std::vector<int> order;
  for (int r = first_row; r <= last_row && r < rows; ++r) order.push_back(r);
  for (int d = 1; d <= kPrefetchRows; ++d) {
    if (last_row + d <= hi) order.push_back(last_row + d);
    if (first_row - d >= lo) order.push_back(first_row - d);
  }

  const auto& sizes = handle_.info().page_sizes;
  const qreal dpr = devicePixelRatioF();
  for (int page : order) {
    if (static_cast<int>(pending_.size()) >= kMaxConcurrent) break;
    if (pending_.contains(page) || failed_.contains(page)) continue;
    const Entry* entry = cache_.object(page);
    if (entry != nullptr && !entry->stale && entry->generation == generation_ && entry->dpr == dpr)
      continue;
    if (static_cast<std::size_t>(page) >= sizes.size()) continue;
    const auto& size = sizes[static_cast<std::size_t>(page)];
    if (size.width <= 0 || size.height <= 0) continue;
    const QSize thumb = thumb_size(page);
    // 쪽 비율을 제한했으면 높이 기준으로 맞춘다
    const double scale = std::min(thumb.width() / size.width, thumb.height() / size.height) * dpr;
    engine::RenderOptions options;
    options.scale = static_cast<float>(scale);
    const int generation = generation_;
    const std::uint64_t serial = ++next_serial_;
    UiDispatcher* dispatcher = dispatcher_;
    QPointer<ThumbnailPanel> self(this);
    engine::TaskHandle task = handle_.render_page(
        page, options, engine::Priority::kLow,
        // 워커 스레드: 메인으로 넘기기만
        [dispatcher, self, page, generation, serial](onpdf::Result<onpdf::Bitmap> result) {
          auto shared = std::make_shared<onpdf::Result<onpdf::Bitmap>>(std::move(result));
          dispatcher->post_to(self, [page, generation, serial, shared](ThumbnailPanel* panel) {
            panel->on_rendered(page, generation, serial, std::move(*shared));
          });
        });
    pending_[page] = Pending{std::move(task), serial};
    ++requested_total_;
  }
}

void ThumbnailPanel::on_rendered(int page, int generation, std::uint64_t serial,
                                 onpdf::Result<onpdf::Bitmap> result) {
  if (generation != generation_) return;  // 다른 문서·이전 폭
  auto it = pending_.find(page);
  if (it == pending_.end() || it->second.serial != serial) return;  // 취소 후 재요청된 쪽
  pending_.erase(it);
  if (!result) {
    // 렌더 자식이 죽거나 멈춰 결과를 잃었다 (#137): 재시작 뒤 한 번 다시 요청한다
    if (result.error().code == ErrorCode::kRenderProcessLost && !retried_.contains(page)) {
      retried_.insert(page);
      schedule_request();
      return;
    }
    if (result.error().code != ErrorCode::kCancelled) failed_.insert(page);  // 다시 시도하지 않는다
    if (result.error().code == ErrorCode::kRenderRefused) {                  // 안내를 그린다 (#121)
      refused_.insert(page);
      model_->page_changed(page);
    }
    schedule_request();
    return;
  }
  auto entry = std::make_unique<Entry>();
  entry->image = to_qimage(std::move(*result), devicePixelRatioF());
  entry->generation = generation;
  entry->dpr = devicePixelRatioF();
  const auto bytes = entry->image.sizeInBytes();
  const int cost = std::max(1, static_cast<int>(bytes / 1024));
  cache_.insert(page, entry.release(), cost);
  model_->page_changed(page);
  schedule_request();
}

}  // namespace onpdf::app

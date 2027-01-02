#include "document_tab_bar.h"

#include "design/components.h"
#include "design/shell_widgets.h"
#include "design/theme.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QEnterEvent>
#include <QFontMetrics>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>

namespace onpdf::app {

namespace {

constexpr int kPadX = 12;      // 탭 안 좌우 여백
constexpr int kSlot = 18;      // 오른쪽 자리 (수정 점 · 닫기 ×)
constexpr int kSlotGap = 4;    // 글과 오른쪽 자리 사이
constexpr double kDot = 6.0;   // 수정 점 지름

}  // namespace

// 탭 하나. 지금 탭 = checked (작업 탭과 같은 결정표). 가운데 단추 = 닫기
class DocumentTabButton final : public design::ShellButtonBase {
 public:
  void disarm() noexcept { press_armed_ = false; }  // 이 누름으로는 더 끌지 않는다
  DocumentTabButton(int index, QWidget* parent) : design::ShellButtonBase(parent), index_(index) {
    setCheckable(true);
    setFocusPolicy(Qt::NoFocus);  // 키보드는 단축키(Ctrl+Tab·Ctrl/⌘+W)로
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    close_ = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), this);
    close_->setObjectName(QStringLiteral("document_tab_close"));
    close_->set_glyph(design::Glyph::kClose);
    close_->set_icon_only(true);
    close_->set_small(true);
    close_->setFocusPolicy(Qt::NoFocus);
    close_->setToolTip(DocumentTabBar::tr("Close Tab"));
    close_->setAccessibleName(DocumentTabBar::tr("Close Tab"));
  }

  void set_item(int index, const DocumentTabItem& item, bool current) {
    index_ = index;
    setObjectName(QStringLiteral("document_tab_%1").arg(index));
    item_ = item;
    setText(item.title);
    setToolTip(item.tooltip);
    setAccessibleName(item.modified ? DocumentTabBar::tr("%1, modified").arg(item.title)
                                    : item.title);
    setChecked(current);
    sync_slot();
    update();
  }
  [[nodiscard]] int index() const noexcept { return index_; }
  [[nodiscard]] design::ShellButton* close_button() const noexcept { return close_; }

  // 글 전체가 들어가는 폭 (굵은 글꼴 기준 — 고를 때 폭이 흔들리지 않는다)
  [[nodiscard]] int natural_width() const {
    const QFont bold = design::shell_font(design::current().shell_type.tab_selected, font());
    return QFontMetrics(bold).horizontalAdvance(item_.title) + 2 * kPadX + kSlotGap + kSlot;
  }
  [[nodiscard]] QSize sizeHint() const override {
    const design::Theme& t = design::current();
    const QFont bold = design::shell_font(t.shell_type.tab_selected, font());
    return {natural_width(), QFontMetrics(bold).height() + 2 * t.shell_metrics.segment_item_pad_y};
  }
  [[nodiscard]] QSize minimumSizeHint() const override {
    return {DocumentTabBar::kMinTabWidth, sizeHint().height()};
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const design::Theme& t = design::current();
    const design::ButtonVisual v =
        design::resolve_button(design::ShellVariant::kWorkTab, button_state(), t.shell);
    const double radius = t.shell_metrics.segment_item_radius;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(v.opacity);
    p.setPen(Qt::NoPen);
    if (v.shadow) {
      p.setBrush(design::to_qcolor(t.shell.tab_shadow));
      p.drawRoundedRect(QRectF(rect()).translated(0, 1), radius, radius);
    }
    if (v.has_fill) {
      p.setBrush(design::to_qcolor(v.fill));
      p.drawRoundedRect(QRectF(rect()), radius, radius);
    }
    if (t.high_contrast && isChecked()) {  // 색 대신 테두리로 지금 탭을 보인다
      p.setPen(QPen(design::to_qcolor(t.shell.text), 2));
      p.setBrush(Qt::NoBrush);
      p.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), radius, radius);
    }
    QFont f = design::shell_font(t.shell_type.tab, font());
    f.setWeight(static_cast<QFont::Weight>(v.weight));
    p.setFont(f);
    p.setPen(design::to_qcolor(v.text));
    const QRect text_rect(kPadX, 0, std::max(0, width() - 2 * kPadX - kSlotGap - kSlot),
                          height());
    p.drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(f).elidedText(item_.title, Qt::ElideMiddle, text_rect.width()));
    if (item_.modified && close_->isHidden()) {
      p.setPen(Qt::NoPen);
      p.setBrush(design::to_qcolor(t.shell.warn_mark));
      p.drawEllipse(slot_rect().center(), kDot / 2, kDot / 2);
    }
  }
  void resizeEvent(QResizeEvent* event) override {
    design::ShellButtonBase::resizeEvent(event);
    close_->setGeometry(slot_rect().toRect());
  }
  void enterEvent(QEnterEvent* event) override {
    design::ShellButtonBase::enterEvent(event);
    sync_slot();
  }
  void leaveEvent(QEvent* event) override {
    design::ShellButtonBase::leaveEvent(event);
    sync_slot();
  }
  void nextCheckState() override {}  // 지금 탭은 막대가 정한다
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      // 놓기를 못 받은 끌기(끄는 동안 모달이 떴다)가 남아 있으면 버린다 (리뷰 W2)
      if (DocumentTabBar* b = bar(); b != nullptr && b->dragging()) b->cancel_drag();
      press_pos_ = event->position().toPoint();
      press_armed_ = true;
    }
    design::ShellButtonBase::mousePressEvent(event);
  }
  // 끌기 (#486): 문턱을 넘으면 누름을 풀어(클릭이 나가지 않는다) 막대에 넘긴다
  void mouseMoveEvent(QMouseEvent* event) override {
    DocumentTabBar* b = bar();
    if (b != nullptr && b->dragging()) {
      b->drag_to(mapToParent(event->position().toPoint()).x());
      event->accept();
      return;
    }
    const QPoint pos = event->position().toPoint();
    if (b != nullptr && press_armed_ && (event->buttons() & Qt::LeftButton) &&
        (pos - press_pos_).manhattanLength() >= QApplication::startDragDistance() &&
        b->can_drag()) {
      setDown(false);
      b->begin_drag(index_, press_pos_.x());
      b->drag_to(mapToParent(pos).x());
      event->accept();
      return;
    }
    design::ShellButtonBase::mouseMoveEvent(event);
  }
  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) press_armed_ = false;
    DocumentTabBar* b = bar();
    if (event->button() == Qt::LeftButton && b != nullptr && b->dragging()) {
      b->end_drag();
      event->accept();
      return;
    }
    if (event->button() == Qt::MiddleButton) {
      if (b != nullptr) emit b->close_requested(index_);
      event->accept();
      return;
    }
    design::ShellButtonBase::mouseReleaseEvent(event);
  }
  void contextMenuEvent(QContextMenuEvent* event) override {
    if (DocumentTabBar* b = bar()) emit b->context_menu_requested(index_, event->globalPos());
    event->accept();
  }

 private:
  [[nodiscard]] DocumentTabBar* bar() const {
    return qobject_cast<DocumentTabBar*>(parentWidget());
  }
  [[nodiscard]] QRectF slot_rect() const {
    return {static_cast<double>(width() - kPadX / 2 - kSlot), (height() - kSlot) / 2.0,
            static_cast<double>(kSlot), static_cast<double>(kSlot)};
  }
  // 오른쪽 자리: 수정된 탭은 마우스를 올리기 전까지 점, 그 밖에는 지금 탭·올린 탭에만 ×
  void sync_slot() {
    const bool show_close = hovered() || (isChecked() && !item_.modified);
    close_->setVisible(show_close);
    update();
  }

  int index_ = 0;
  DocumentTabItem item_;
  design::ShellButton* close_ = nullptr;
  QPoint press_pos_;
  bool press_armed_ = false;  // 왼쪽 단추를 이 탭에서 눌렀다 (끌기 후보)
};

DocumentTabBar::DocumentTabBar(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("document_tabs"));
  setAccessibleName(tr("Documents"));
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  more_ = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), this);
  more_->setObjectName(QStringLiteral("document_tabs_more"));
  more_->set_small(true);
  more_->setFocusPolicy(Qt::NoFocus);
  more_->hide();
  more_menu_ = new QMenu(this);
  more_menu_->setObjectName(QStringLiteral("document_tabs_more_menu"));
  connect(more_, &QAbstractButton::clicked, this, &DocumentTabBar::show_more_menu);
  add_ = new design::ShellButton(design::ShellButton::Variant::kGhost, QString(), this);
  add_->setObjectName(QStringLiteral("document_tab_new"));
  add_->set_glyph(design::Glyph::kAdd);
  add_->set_icon_only(true);
  add_->setFocusPolicy(Qt::NoFocus);
  add_->setToolTip(tr("Open File..."));
  add_->setAccessibleName(tr("Open File..."));
  connect(add_, &QAbstractButton::clicked, this, &DocumentTabBar::new_requested);
}

void DocumentTabBar::set_tabs(const QList<DocumentTabItem>& items, int current) {
  // 끄는 중에 목록이 바뀌었다 (다른 탭이 열림) — 끌기를 버린다. 버튼은 자리 순서로 다시 쓰이므로
  // 누른 채 움직여도 다시 시작하지 않는다 (손 밑 버튼이 다른 탭일 수 있다, 리뷰 W1)
  drag_index_ = -1;
  for (DocumentTabButton* button : buttons_) button->disarm();
  items_ = items;
  current_ = (current >= 0 && current < items_.size()) ? current : -1;
  while (buttons_.size() > items_.size()) buttons_.takeLast()->deleteLater();
  while (buttons_.size() < items_.size()) {
    auto* button = new DocumentTabButton(static_cast<int>(buttons_.size()), this);
    connect(button, &QAbstractButton::clicked, this,
            [this, button] { emit current_requested(button->index()); });
    connect(button->close_button(), &QAbstractButton::clicked, this,
            [this, button] { emit close_requested(button->index()); });
    buttons_.append(button);
  }
  for (int i = 0; i < items_.size(); ++i) buttons_[i]->set_item(i, items_[i], i == current_);
  updateGeometry();
  arrange();
}

QString DocumentTabBar::current_title() const {
  return current_ >= 0 ? items_[current_].title : QString();
}

int DocumentTabBar::natural_width(int index) const {
  return std::clamp(buttons_[index]->natural_width(), kMinTabWidth, kMaxTabWidth);
}

QSize DocumentTabBar::sizeHint() const {
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = 2 * m.segment_track_padding + add_->sizeHint().width();
  for (int i = 0; i < buttons_.size(); ++i) w += natural_width(i) + m.segment_gap;
  const int tab_h = buttons_.isEmpty() ? 0 : buttons_.front()->sizeHint().height();
  return {w, std::max(tab_h + 2 * m.segment_track_padding, add_->sizeHint().height())};
}

QSize DocumentTabBar::minimumSizeHint() const {
  // 탭이 전부 메뉴로 가도 "⋯ N" 과 [+] 는 남는다
  const design::ShellMetrics& m = design::current().shell_metrics;
  int w = add_->sizeHint().width();
  if (!buttons_.isEmpty()) w += more_->sizeHint().width() + m.segment_gap;
  return {w, sizeHint().height()};
}

void DocumentTabBar::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  arrange();
}

bool DocumentTabBar::event(QEvent* event) {
  if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
    updateGeometry();
    arrange();
  }
  return QWidget::event(event);
}

// 폭 나누기: 전부 자연 폭 → 모자라면 같은 폭으로 줄임(최소 96) → 그래도 모자라면 앞에서부터
// 들어가는 만큼만 보이고 나머지는 "⋯ N" 메뉴로 (지금 탭은 보이는 마지막 자리와 바꾼다)
void DocumentTabBar::arrange() {
  if (arranging_) return;
  arranging_ = true;
  const design::ShellMetrics& m = design::current().shell_metrics;
  const int pad = m.segment_track_padding;
  const int gap = m.segment_gap;
  const int n = static_cast<int>(buttons_.size());
  const int add_w = add_->sizeHint().width();
  const int tabs_room = std::max(0, width() - add_w - gap - 2 * pad);

  int natural = 0;
  for (int i = 0; i < n; ++i) natural += natural_width(i) + (i > 0 ? gap : 0);

  QList<int> visible;
  hidden_.clear();
  int uniform = 0;  // 0 = 자연 폭
  if (natural <= tabs_room) {
    for (int i = 0; i < n; ++i) visible.append(i);
  } else if (n > 0 && n * kMinTabWidth + (n - 1) * gap <= tabs_room) {
    for (int i = 0; i < n; ++i) visible.append(i);
    uniform = (tabs_room - (n - 1) * gap) / n;
  } else if (n > 0) {
    const QString sample = QStringLiteral("⋯ %1").arg(n);
    more_->setText(sample);
    const int room = std::max(0, tabs_room - more_->sizeHint().width() - gap);
    // 지금 탭 하나는 자리가 모자라도 남긴다 (최소 폭보다 좁아진다)
    const int k = std::clamp((room + gap) / (kMinTabWidth + gap), 1, n);
    for (int i = 0; i < k; ++i) visible.append(i);
    if (current_ >= k) visible.back() = current_;
    for (int i = 0; i < n; ++i) {
      if (!visible.contains(i)) hidden_.append(i);
    }
    uniform = std::clamp((room - (k - 1) * gap) / k, 1, kMaxTabWidth);
  }

  const int tab_h = n > 0 ? buttons_.front()->sizeHint().height() : 0;
  const int y = (height() - tab_h) / 2;
  int x = pad;
  std::sort(visible.begin(), visible.end());
  visible_ = visible;
  if (drag_index_ >= 0 && !visible_.contains(drag_index_)) drag_index_ = -1;  // 메뉴로 밀려났다
  for (int i = 0; i < n; ++i) buttons_[i]->setVisible(visible.contains(i));
  // 끄는 동안은 나머지 탭이 놓을 자리를 비켜 주고, 끄는 탭은 마우스를 따라간다
  for (int i : drag_index_ >= 0 ? drag_order() : visible) {
    const int w = uniform > 0 ? uniform : natural_width(i);
    if (i == drag_index_) {
      buttons_[i]->setGeometry(drag_x_, y, w, tab_h);
      buttons_[i]->raise();
    } else {
      buttons_[i]->setGeometry(x, y, w, tab_h);
    }
    x += w + gap;
  }
  if (!hidden_.isEmpty()) {
    more_->setText(QStringLiteral("⋯ %1").arg(hidden_.size()));
    more_->setToolTip(tr("%n more tab(s)", nullptr, static_cast<int>(hidden_.size())));
    more_->setAccessibleName(more_->toolTip());
    const QSize s = more_->sizeHint();
    more_->setGeometry(x, (height() - s.height()) / 2, s.width(), s.height());
    more_->show();
    x += s.width() + gap;
  } else {
    more_->hide();
  }
  const QSize a = add_->sizeHint();
  add_->setGeometry(std::min(x, std::max(0, width() - a.width())), (height() - a.height()) / 2,
                    a.width(), a.height());
  arranging_ = false;
}

QList<int> DocumentTabBar::drag_order() const {
  QList<int> order = visible_;
  order.removeOne(drag_index_);
  order.insert(std::clamp(drop_slot_, 0, static_cast<int>(order.size())), drag_index_);
  return order;
}

void DocumentTabBar::begin_drag(int index, int grab_x) {
  if (!visible_.contains(index)) return;
  drag_index_ = index;
  drag_grab_x_ = grab_x;
  drag_x_ = buttons_[index]->x();
  drop_slot_ = static_cast<int>(visible_.indexOf(index));
}

void DocumentTabBar::drag_to(int bar_x) {
  if (drag_index_ < 0) return;
  const design::ShellMetrics& m = design::current().shell_metrics;
  const int w = buttons_[drag_index_]->width();
  // 끌기 전 배치(visible_ 순서)의 칸 가운데로 센다 — 비켜 준 자리로 세면 놓을 자리가 흔들린다
  QList<int> centers;
  int x = m.segment_track_padding;
  for (int i : visible_) {
    const int bw = buttons_[i]->width();
    centers.append(x + bw / 2);
    x += bw + m.segment_gap;
  }
  const int left = m.segment_track_padding;
  const int right = x - m.segment_gap;  // 마지막 칸의 오른쪽 끝
  // 그리기는 막대 안으로 자르되, 놓을 자리는 마우스 자리로 센다 (잘린 자리로는 끝 탭을 못 넘는다)
  drag_x_ = std::clamp(bar_x - drag_grab_x_, left, std::max(left, right - w));
  const int center = bar_x - drag_grab_x_ + w / 2;
  int slot = 0;
  for (int k = 0; k < visible_.size(); ++k) {
    if (visible_[k] != drag_index_ && centers[k] < center) ++slot;
  }
  drop_slot_ = slot;
  arrange();
}

void DocumentTabBar::cancel_drag() {
  if (drag_index_ < 0) return;
  drag_index_ = -1;
  arrange();
}

void DocumentTabBar::end_drag() {
  if (drag_index_ < 0) return;
  const int from = drag_index_;
  const QList<int> order = drag_order();
  const int p = static_cast<int>(order.indexOf(from));
  // 놓은 자리에 원래 있던 탭: from < to 면 그 뒤, 아니면 그 앞이 같은 결과다
  const int to = p >= 0 && p < visible_.size() ? visible_[p] : from;
  drag_index_ = -1;
  arrange();
  if (to != from) emit move_requested(from, to);
}

void DocumentTabBar::show_more_menu() {
  more_menu_->clear();
  for (int i : hidden_) {
    const DocumentTabItem& item = items_[i];
    QAction* action = more_menu_->addAction(
        item.modified ? tr("%1, modified").arg(item.title) : item.title,
        this, [this, i] { emit current_requested(i); });
    action->setObjectName(QStringLiteral("document_tabs_more_%1").arg(i));
    action->setToolTip(item.tooltip);
  }
  more_menu_->popup(more_->mapToGlobal(QPoint(0, more_->height())));
}

}  // namespace onpdf::app

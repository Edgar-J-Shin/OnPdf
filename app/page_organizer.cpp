#include "page_organizer.h"

#include "design/theme.h"
#include "page_toolbar.h"
#include "thumbnail_panel.h"
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QPainter>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {
namespace {

#ifdef Q_OS_MACOS
const QString kSelectKey = QStringLiteral("⌘");
#else
const QString kSelectKey = QStringLiteral("Ctrl");
#endif

// 아래 가운데 둥근 힌트 줄 (시안의 "끌어서 순서 바꾸기 · …"). 글만 있는 라벨에 테두리를 그린다
class TipsLabel final : public QLabel {
 public:
  explicit TipsLabel(QWidget* parent) : QLabel(parent) {
    setAlignment(Qt::AlignCenter);
    const int pad = design::space::kM;
    setContentsMargins(pad, design::space::kS, pad, design::space::kS);
  }

 protected:
  void paintEvent(QPaintEvent* event) override {
    const design::Theme& t = design::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(design::to_qcolor(t.shell.line), 1));
    p.setBrush(design::to_qcolor(t.shell.surface));
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.drawRoundedRect(box, t.shell_metrics.dark_bar_radius, t.shell_metrics.dark_bar_radius);
    p.end();
    QLabel::paintEvent(event);
  }
};

}  // namespace

PageOrganizer::PageOrganizer(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("page_organizer"));
  const design::ShellMetrics& m = design::current().shell_metrics;
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(m.float_bar_margin, design::space::kL, m.float_bar_margin,
                             design::space::kL);
  column->setSpacing(design::space::kM);

  auto* header = new QHBoxLayout();
  header->setSpacing(design::space::kL);
  auto* words = new QVBoxLayout();
  words->setSpacing(2);
  title_ = new QLabel(tr("Organize Pages"), this);
  title_->setObjectName(QStringLiteral("page_organizer_title"));
  hint_ = new QLabel(this);
  hint_->setObjectName(QStringLiteral("page_organizer_hint"));
  words->addWidget(title_);
  words->addWidget(hint_);
  header->addLayout(words);
  header->addStretch(1);
  toolbar_ = new PageToolbar(this);
  header->addWidget(toolbar_, 0, Qt::AlignVCenter);
  column->addLayout(header);

  grid_ = new ThumbnailPanel(this);
  grid_->setObjectName(QStringLiteral("page_grid"));
  grid_->set_grid_mode(true);
  grid_->list()->setFrameShape(QFrame::NoFrame);
  grid_->list()->installEventFilter(this);
  column->addWidget(grid_, 1);

  tips_ = new TipsLabel(this);
  tips_->setObjectName(QStringLiteral("page_organizer_tips"));
  const QString sep = QStringLiteral("    ");
  tips_->setText(tr("Drag to reorder") + sep +
                 tr("%1·Shift+click to select several").arg(kSelectKey) + sep +
                 tr("Del deletes the selected pages") + sep + tr("Right-click for more"));
  auto* tips_row = new QHBoxLayout();
  tips_row->addStretch(1);
  tips_row->addWidget(tips_);
  tips_row->addStretch(1);
  column->addLayout(tips_row);

  set_selection_count(0);
  restyle();
}

void PageOrganizer::set_selection_count(int selected) {
  hint_->setText(selected > 0 ? tr("%n page(s) selected. Drag to reorder or use the tools above to "
                                   "process them at once.",
                                   nullptr, selected)
                              : tr("Click pages to select them. Drag to reorder."));
}

QString PageOrganizer::hint_text() const {
  return hint_->text();
}

void PageOrganizer::restyle() {
  const design::Theme& t = design::current();
  title_->setFont(design::font(design::TextRole::kSubtitle, font()));
  hint_->setFont(design::font(design::TextRole::kCaption, font()));
  tips_->setFont(design::font(design::TextRole::kCaption, font()));
  for (QLabel* label : {hint_, tips_}) {
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, design::to_qcolor(t.shell.text_muted));
    label->setPalette(pal);
  }
  QPalette title_pal = title_->palette();
  title_pal.setColor(QPalette::WindowText, design::to_qcolor(t.shell.text));
  title_->setPalette(title_pal);
  // 격자 바탕 = 캔버스 (문서 뒤 회색 — 시안)
  QPalette grid_pal = grid_->list()->palette();
  grid_pal.setColor(QPalette::Base, design::to_qcolor(t.colors.canvas));
  grid_pal.setColor(QPalette::Text, design::to_qcolor(t.colors.canvas_text));
  grid_->list()->setPalette(grid_pal);
  update();
}

void PageOrganizer::changeEvent(QEvent* event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) restyle();
}

void PageOrganizer::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.fillRect(rect(), design::to_qcolor(design::current().colors.canvas));
}

// 머리 줄에서 글이 차지하고 남은 폭으로 툴바를 맞춘다 (좁으면 추출·빈 쪽 → "⋯")
void PageOrganizer::fit_toolbar() {
  const design::ShellMetrics& m = design::current().shell_metrics;
  const int words = std::max(title_->sizeHint().width(), std::min(hint_->sizeHint().width(), 320));
  toolbar_->fit(width() - 2 * m.float_bar_margin - words - design::space::kL);
}

void PageOrganizer::resizeEvent(QResizeEvent* event) {
  QWidget::resizeEvent(event);
  fit_toolbar();
  tips_->setVisible(height() > 320);  // 낮은 창은 격자에 자리를 준다
}

bool PageOrganizer::eventFilter(QObject* watched, QEvent* event) {
  if (watched == grid_->list() && event->type() == QEvent::KeyPress &&
      static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape &&
      static_cast<QKeyEvent*>(event)->modifiers() == Qt::NoModifier) {
    emit escape_pressed();
    return true;
  }
  return QWidget::eventFilter(watched, event);
}

}  // namespace onpdf::app

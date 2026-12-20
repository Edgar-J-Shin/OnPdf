#include "undo_notice.h"

#include "design/tokens.h"
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <algorithm>

namespace onpdf::app {

UndoNotice::UndoNotice(QWidget* host) : QFrame(host) {
  setObjectName(QStringLiteral("undo_notice"));
  setFrameShape(QFrame::StyledPanel);
  setFrameShadow(QFrame::Raised);
  setAutoFillBackground(true);  // 쪽 그림 위에 뜨므로 창 배경으로 칠한다
  auto* row = new QHBoxLayout(this);
  row->setContentsMargins(design::space::kM, design::space::kS, design::space::kS,
                          design::space::kS);
  row->setSpacing(design::space::kM);
  label_ = new QLabel(this);
  label_->setObjectName(QStringLiteral("undo_notice_text"));
  row->addWidget(label_);
  undo_ = new QPushButton(tr("Undo"), this);
  undo_->setObjectName(QStringLiteral("undo_notice_button"));
  undo_->setFocusPolicy(Qt::NoFocus);  // 누른 뒤에도 문서 보기가 키를 받는다
  row->addWidget(undo_);
  connect(undo_, &QPushButton::clicked, this, [this] {
    hide();
    emit undo_requested();
  });
  timer_.setSingleShot(true);
  timer_.setInterval(kTimeoutMs);
  connect(&timer_, &QTimer::timeout, this, &QWidget::hide);
  host->installEventFilter(this);
  hide();
}

void UndoNotice::show_message(const QString& text) {
  label_->setText(text);
  adjustSize();
  place();
  show();
  raise();
  timer_.start();
}

QString UndoNotice::text() const {
  return label_->text();
}

bool UndoNotice::eventFilter(QObject* watched, QEvent* event) {
  if (watched == parentWidget() && event->type() == QEvent::Resize && isVisible()) place();
  return QFrame::eventFilter(watched, event);
}

void UndoNotice::place() {
  const QWidget* host = parentWidget();
  if (host == nullptr) return;
  const QSize size = sizeHint();
  const int x = std::max(0, (host->width() - size.width()) / 2);
  const int y = std::max(0, host->height() - size.height() - design::space::kL);
  setGeometry(QRect(QPoint(x, y), size));
}

}  // namespace onpdf::app

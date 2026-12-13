#include "compare_dialog.h"

#include "design/tokens.h"
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {

namespace {
constexpr int kSideWidth = 420;  // 한쪽 그림의 논리 폭
}  // namespace

CompareDialog::CompareDialog(engine::PdfiumWorker& worker, UiDispatcher& dispatcher,
                             QWidget* parent)
    : QDialog(parent), before_(worker, dispatcher, this), after_(worker, dispatcher, this) {
  setObjectName(QStringLiteral("compare_dialog"));
  setWindowTitle(tr("Compare with Original"));
  setAttribute(Qt::WA_DeleteOnClose);

  auto* root = new QVBoxLayout(this);
  root->setSpacing(design::space::kM);
  auto* sides = new QHBoxLayout;
  sides->setSpacing(design::space::kL);
  auto make_side = [&](QLabel*& caption, QLabel*& view, const QString& title) {
    auto* column = new QVBoxLayout;
    column->setSpacing(design::space::kS);
    caption = new QLabel(title, this);
    QFont bold = caption->font();
    bold.setBold(true);
    caption->setFont(bold);
    view = new QLabel(tr("Opening…"), this);
    view->setAlignment(Qt::AlignCenter);
    view->setMinimumSize(kSideWidth, kSideWidth * 4 / 3);
    view->setFrameShape(QFrame::StyledPanel);
    column->addWidget(caption);
    column->addWidget(view, 1);
    sides->addLayout(column);
  };
  make_side(before_caption_, before_view_, tr("Original"));
  make_side(after_caption_, after_view_, tr("Current"));
  before_view_->setObjectName(QStringLiteral("compare_before"));
  after_view_->setObjectName(QStringLiteral("compare_after"));
  root->addLayout(sides, 1);

  auto* bar = new QHBoxLayout;
  prev_ = new QPushButton(tr("Previous Page"), this);
  next_ = new QPushButton(tr("Next Page"), this);
  page_label_ = new QLabel(this);
  auto* close = new QPushButton(tr("Close"), this);
  prev_->setObjectName(QStringLiteral("compare_prev"));
  next_->setObjectName(QStringLiteral("compare_next"));
  bar->addWidget(prev_);
  bar->addWidget(page_label_);
  bar->addWidget(next_);
  bar->addStretch(1);
  bar->addWidget(close);
  root->addLayout(bar);
  connect(prev_, &QPushButton::clicked, this, [this] { set_page(page_ - 1); });
  connect(next_, &QPushButton::clicked, this, [this] { set_page(page_ + 1); });
  connect(close, &QPushButton::clicked, this, &QDialog::close);

  auto on_opened = [this](bool before, int count) {
    (before ? before_count_ : after_count_) = count;
    if (before_count_ >= 0 && after_count_ >= 0) {
      page_ = std::clamp(page_, 0, std::max(0, page_count() - 1));
      render();
    }
  };
  connect(&before_, &DocumentSession::opened, this,
          [on_opened](const QString&, int count) { on_opened(true, count); });
  connect(&after_, &DocumentSession::opened, this,
          [on_opened](const QString&, int count) { on_opened(false, count); });
  auto on_failed = [this](QLabel* view, bool before) {
    view->setText(tr("Could not open this version."));
    (before ? before_count_ : after_count_) = 0;
    (before ? before_done_ : after_done_) = true;
    if (before_count_ >= 0 && after_count_ >= 0) render();
  };
  connect(&before_, &DocumentSession::open_failed, this,
          [this, on_failed](const QString&, const QString&) { on_failed(before_view_, true); });
  connect(&before_, &DocumentSession::password_required, this,
          [this, on_failed](const QString&) { on_failed(before_view_, true); });
  connect(&after_, &DocumentSession::open_failed, this,
          [this, on_failed](const QString&, const QString&) { on_failed(after_view_, false); });
  connect(&after_, &DocumentSession::password_required, this,
          [this, on_failed](const QString&) { on_failed(after_view_, false); });
  connect(&before_, &DocumentSession::page_rendered, this,
          [this](int index, const QImage& image, int) {
            if (index != page_) return;
            before_image_ = image;
            before_done_ = true;
            show_side(before_view_, image, {});
          });
  connect(&after_, &DocumentSession::page_rendered, this,
          [this](int index, const QImage& image, int) {
            if (index != page_) return;
            after_image_ = image;
            after_done_ = true;
            show_side(after_view_, image, {});
          });
  connect(&before_, &DocumentSession::render_failed, this, [this](int, const QString&) {
    before_done_ = true;
    before_view_->setText(tr("Could not show this page."));
  });
  connect(&after_, &DocumentSession::render_failed, this, [this](int, const QString&) {
    after_done_ = true;
    after_view_->setText(tr("Could not show this page."));
  });
  update_controls();
}

CompareDialog::~CompareDialog() {
  before_.close();
  after_.close();
}

QString CompareDialog::current_file_path() const {
  return QDir(temp_.path()).filePath(QStringLiteral("current.pdf"));
}

void CompareDialog::start(const QString& before, const QString& before_label,
                          const QString& password, int page) {
  page_ = std::max(0, page);
  before_caption_->setText(before_label);
  before_.open(before, password);
  after_.open(current_file_path(), password);
}

void CompareDialog::fail(const QString& message) {
  after_view_->setText(message);
  before_view_->setText(QString());
  before_done_ = after_done_ = true;
  update_controls();
}

int CompareDialog::page_count() const noexcept {
  return std::max({before_count_, after_count_, 0});
}

void CompareDialog::set_page(int page) {
  if (before_count_ < 0 || after_count_ < 0) return;
  if (page < 0 || page >= page_count() || page == page_) return;
  page_ = page;
  render();
}

float CompareDialog::scale_for(const DocumentSession& session, int page) const {
  const auto& sizes = session.info().page_sizes;
  const double width = page < static_cast<int>(sizes.size()) ? sizes[page].width : 612.0;
  return static_cast<float>(kSideWidth / std::max(width, 1.0));
}

void CompareDialog::render() {
  before_image_ = {};
  after_image_ = {};
  before_done_ = after_done_ = false;
  const qreal dpr = devicePixelRatioF();
  if (page_ < before_count_ && before_.has_document()) {
    before_view_->setText(tr("Rendering…"));
    before_.render_page(page_, scale_for(before_, page_), dpr);
  } else {
    before_done_ = true;
    show_side(before_view_, {}, tr("This page is not in the original."));
  }
  if (page_ < after_count_ && after_.has_document()) {
    after_view_->setText(tr("Rendering…"));
    after_.render_page(page_, scale_for(after_, page_), dpr);
  } else {
    after_done_ = true;
    show_side(after_view_, {}, tr("This page is not in the current document."));
  }
  update_controls();
}

void CompareDialog::show_side(QLabel* label, const QImage& image, const QString& missing) {
  if (image.isNull()) {
    label->setPixmap({});
    label->setText(missing);
  } else {
    QPixmap pixmap = QPixmap::fromImage(image);
    pixmap.setDevicePixelRatio(devicePixelRatioF());
    label->setPixmap(pixmap);
  }
}

void CompareDialog::update_controls() {
  const int count = page_count();
  page_label_->setText(count > 0 ? tr("Page %1 of %2").arg(page_ + 1).arg(count) : QString());
  prev_->setEnabled(count > 0 && page_ > 0);
  next_->setEnabled(count > 0 && page_ + 1 < count);
}

}  // namespace onpdf::app

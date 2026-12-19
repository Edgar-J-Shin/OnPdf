#include "new_document_dialog.h"

#include "design/tokens.h"
#include "image_import.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QMimeData>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {
namespace {

QString paper_name(edit::Paper paper) {
  switch (paper) {
    case edit::Paper::kA4:
      return NewDocumentDialog::tr("A4 (210 × 297 mm)");
    case edit::Paper::kLetter:
      return NewDocumentDialog::tr("Letter (8.5 × 11 in)");
    case edit::Paper::kLegal:
      return NewDocumentDialog::tr("Legal (8.5 × 14 in)");
    case edit::Paper::kA5:
      return NewDocumentDialog::tr("A5 (148 × 210 mm)");
    case edit::Paper::kA3:
      return NewDocumentDialog::tr("A3 (297 × 420 mm)");
  }
  return {};
}

QStringList local_files(const QMimeData* mime) {
  QStringList out;
  if (mime == nullptr) return out;
  for (const QUrl& url : mime->urls())
    if (url.isLocalFile()) out.push_back(url.toLocalFile());
  return out;
}

}  // namespace

NewDocumentDialog::NewDocumentDialog(const NewDocumentDefaults& defaults, QWidget* parent)
    : QDialog(parent) {
  setObjectName(QStringLiteral("new_document_dialog"));
  setWindowTitle(tr("New PDF"));
  setAcceptDrops(true);
  auto* layout = new QVBoxLayout(this);
  layout->setSpacing(design::space::kM);

  auto* kinds = new QHBoxLayout;
  blank_kind_ = new QRadioButton(tr("&Blank pages"), this);
  blank_kind_->setObjectName(QStringLiteral("new_kind_blank"));
  image_kind_ = new QRadioButton(tr("From &images"), this);
  image_kind_->setObjectName(QStringLiteral("new_kind_images"));
  kinds->addWidget(blank_kind_);
  kinds->addWidget(image_kind_);
  kinds->addStretch(1);
  layout->addLayout(kinds);

  // 공통: 용지
  auto* common = new QFormLayout;
  paper_ = new QComboBox(this);
  paper_->setObjectName(QStringLiteral("new_paper"));
  for (edit::Paper paper : edit::kPapers)
    paper_->addItem(paper_name(paper), static_cast<int>(paper));
  paper_->setCurrentIndex(paper_->findData(static_cast<int>(defaults.paper)));
  common->addRow(tr("Paper &size:"), paper_);
  layout->addLayout(common);

  pages_ = new QStackedWidget(this);
  // 빈 쪽
  auto* blank = new QWidget(pages_);
  auto* blank_form = new QFormLayout(blank);
  blank_form->setContentsMargins(0, 0, 0, 0);
  orientation_ = new QComboBox(blank);
  orientation_->setObjectName(QStringLiteral("new_orientation"));
  orientation_->addItem(tr("Portrait"));
  orientation_->addItem(tr("Landscape"));
  orientation_->setCurrentIndex(defaults.landscape ? 1 : 0);
  blank_form->addRow(tr("&Orientation:"), orientation_);
  count_ = new QSpinBox(blank);
  count_->setObjectName(QStringLiteral("new_page_count"));
  count_->setRange(1, engine::kMaxNewPages);
  count_->setValue(1);
  blank_form->addRow(tr("&Pages:"), count_);
  pages_->addWidget(blank);

  // 이미지
  auto* image = new QWidget(pages_);
  auto* image_layout = new QVBoxLayout(image);
  image_layout->setContentsMargins(0, 0, 0, 0);
  images_ = new QListWidget(image);
  images_->setObjectName(QStringLiteral("new_image_list"));
  images_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  images_->setDragDropMode(QAbstractItemView::InternalMove);  // 끌어 순서 바꾸기
  images_->setMinimumHeight(160);
  images_->viewport()->installEventFilter(this);
  image_layout->addWidget(images_);
  auto* image_buttons = new QHBoxLayout;
  auto* add = new QPushButton(tr("&Add Images…"), image);
  add->setObjectName(QStringLiteral("new_image_add"));
  remove_ = new QPushButton(tr("&Remove"), image);
  remove_->setObjectName(QStringLiteral("new_image_remove"));
  up_ = new QPushButton(tr("Move &Up"), image);
  up_->setObjectName(QStringLiteral("new_image_up"));
  down_ = new QPushButton(tr("Move &Down"), image);
  down_->setObjectName(QStringLiteral("new_image_down"));
  image_buttons->addWidget(add);
  image_buttons->addWidget(remove_);
  image_buttons->addStretch(1);
  image_buttons->addWidget(up_);
  image_buttons->addWidget(down_);
  image_layout->addLayout(image_buttons);
  auto* fit_form = new QFormLayout;
  fit_ = new QComboBox(image);
  fit_->setObjectName(QStringLiteral("new_image_fit"));
  fit_->addItem(tr("Fit to paper (turn the page to match each image)"),
                static_cast<int>(edit::ImageFit::kPaper));
  fit_->addItem(tr("Image size (96 dpi)"), static_cast<int>(edit::ImageFit::kNatural));
  fit_->setCurrentIndex(fit_->findData(static_cast<int>(defaults.fit)));
  fit_form->addRow(tr("Page si&ze:"), fit_);
  image_layout->addLayout(fit_form);
  auto* hint = new QLabel(tr("You can also drop image files here."), image);
  hint->setForegroundRole(QPalette::PlaceholderText);
  image_layout->addWidget(hint);
  pages_->addWidget(image);
  layout->addWidget(pages_);

  note_ = new QLabel(this);
  note_->setObjectName(QStringLiteral("new_document_note"));
  note_->setWordWrap(true);
  note_->hide();
  layout->addWidget(note_);
  problem_ = new QLabel(this);
  problem_->setObjectName(QStringLiteral("new_document_problem"));
  problem_->setWordWrap(true);
  layout->addWidget(problem_);

  buttons_ = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
  create_ = buttons_->addButton(tr("&Create…"), QDialogButtonBox::AcceptRole);
  create_->setObjectName(QStringLiteral("new_document_create"));
  create_->setDefault(true);
  layout->addWidget(buttons_);

  connect(buttons_, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(blank_kind_, &QRadioButton::toggled, this, [this] { update_state(); });
  connect(add, &QPushButton::clicked, this, &NewDocumentDialog::choose_images);
  connect(remove_, &QPushButton::clicked, this, [this] {
    qDeleteAll(images_->selectedItems());
    update_state();
  });
  connect(up_, &QPushButton::clicked, this, [this] { move_selected(-1); });
  connect(down_, &QPushButton::clicked, this, [this] { move_selected(+1); });
  connect(images_, &QListWidget::itemSelectionChanged, this, [this] { update_state(); });
  connect(images_->model(), &QAbstractItemModel::rowsMoved, this, [this] { update_state(); });

  (defaults.images ? image_kind_ : blank_kind_)->setChecked(true);
  update_state();
}

void NewDocumentDialog::set_images(const QStringList& paths) {
  images_->clear();
  image_kind_->setChecked(true);
  add_images(paths);
}

void NewDocumentDialog::add_images(const QStringList& paths) {
  int skipped = 0;
  for (const QString& path : paths) {
    if (!looks_like_image_file(path)) {
      ++skipped;
      continue;
    }
    const QSize size = QImageReader(path).size();  // 머리만 읽는다
    const QString name = QFileInfo(path).fileName();
    auto* item = new QListWidgetItem(
        size.isValid() ? tr("%1 — %2 × %3 px").arg(name).arg(size.width()).arg(size.height())
                       : name,
        images_);
    item->setData(Qt::UserRole, path);
    item->setToolTip(QDir::toNativeSeparators(path));
  }
  note_->setText(skipped > 0 ? tr("%n file(s) are not images and were left out.", nullptr, skipped)
                             : QString());
  note_->setVisible(skipped > 0);
  if (!paths.isEmpty()) image_kind_->setChecked(true);
  update_state();
}

NewDocumentRequest NewDocumentDialog::request() const {
  NewDocumentRequest out;
  out.options.images = image_kind_->isChecked();
  out.options.paper = static_cast<edit::Paper>(paper_->currentData().toInt());
  out.options.landscape = orientation_->currentIndex() == 1;
  out.options.fit = static_cast<edit::ImageFit>(fit_->currentData().toInt());
  out.count = count_->value();
  for (int i = 0; i < images_->count(); ++i)
    out.images.push_back(images_->item(i)->data(Qt::UserRole).toString());
  return out;
}

QString NewDocumentDialog::problem() const {
  if (!image_kind_->isChecked()) return {};
  if (images_->count() == 0) return tr("Add at least one image.");
  if (images_->count() > engine::kMaxNewPages)
    return tr("Use at most %n image(s).", nullptr, engine::kMaxNewPages);
  return {};
}

void NewDocumentDialog::dragEnterEvent(QDragEnterEvent* event) {
  if (!local_files(event->mimeData()).isEmpty()) event->acceptProposedAction();
}

void NewDocumentDialog::dropEvent(QDropEvent* event) {
  const QStringList files = local_files(event->mimeData());
  if (files.isEmpty()) return;
  event->acceptProposedAction();
  add_images(files);
}

bool NewDocumentDialog::eventFilter(QObject* watched, QEvent* event) {
  if (watched == images_->viewport()) {
    switch (event->type()) {
      case QEvent::DragEnter:
      case QEvent::DragMove: {
        auto* drag = static_cast<QDragMoveEvent*>(event);  // DragEnter 는 DragMove 의 하위 형
        // 목록 안 순서 바꾸기(source = 목록)는 Qt 기본 처리로
        if (drag->source() == nullptr && !local_files(drag->mimeData()).isEmpty()) {
          drag->setDropAction(Qt::CopyAction);
          drag->accept();
          return true;
        }
        break;
      }
      case QEvent::Drop: {
        auto* drop = static_cast<QDropEvent*>(event);
        if (drop->source() == nullptr) {
          const QStringList files = local_files(drop->mimeData());
          if (!files.isEmpty()) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            add_images(files);
            return true;
          }
        }
        break;
      }
      default:
        break;
    }
  }
  return QDialog::eventFilter(watched, event);
}

void NewDocumentDialog::choose_images() {
  const QStringList paths =
      QFileDialog::getOpenFileNames(this, tr("Add Images"), QString(), image_file_filter());
  if (!paths.isEmpty()) add_images(paths);
}

void NewDocumentDialog::move_selected(int delta) {
  QList<int> rows;
  for (QListWidgetItem* item : images_->selectedItems()) rows.push_back(images_->row(item));
  if (rows.isEmpty()) return;
  std::sort(rows.begin(), rows.end());
  if (delta < 0 && rows.front() == 0) return;
  if (delta > 0 && rows.back() == images_->count() - 1) return;
  if (delta > 0) std::reverse(rows.begin(), rows.end());
  for (int row : rows) {
    QListWidgetItem* item = images_->takeItem(row);
    images_->insertItem(row + delta, item);
    item->setSelected(true);
  }
  update_state();
}

void NewDocumentDialog::update_state() {
  const bool images = image_kind_->isChecked();
  pages_->setCurrentIndex(images ? 1 : 0);
  const int selected = static_cast<int>(images_->selectedItems().size());
  remove_->setEnabled(selected > 0);
  up_->setEnabled(selected > 0);
  down_->setEnabled(selected > 0);
  const QString text = problem();
  problem_->setText(text);
  problem_->setVisible(!text.isEmpty());
  create_->setEnabled(text.isEmpty());
}

}  // namespace onpdf::app

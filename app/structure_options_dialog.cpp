#include "structure_options_dialog.h"

#include "document_security_dialog.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {

StructureOptionsDialog::StructureOptionsDialog(Mode mode, const Context& context, QWidget* parent)
    : QDialog(parent), mode_(mode) {
  const bool split = mode == Mode::kSplit;
  const bool repair = mode == Mode::kRepair;
  const bool compress = mode == Mode::kCompress;
  setObjectName(split      ? QStringLiteral("split_options")
                : repair   ? QStringLiteral("repair_options")
                : compress ? QStringLiteral("compress_options")
                           : QStringLiteral("merge_options"));
  setWindowTitle(split      ? tr("Split")
                 : repair   ? tr("Save a Repaired Copy")
                 : compress ? tr("Reduce File Size")
                            : tr("Merge"));
  auto* layout = new QVBoxLayout(this);
  auto* form = new QFormLayout();
  if (split) {
    every_ = new QSpinBox(this);
    every_->setObjectName(QStringLiteral("split_every"));
    every_->setRange(1, std::max(1, context.page_count));
    every_->setValue(1);
    form->addRow(tr("Split every how many pages? (%1 pages in total)").arg(context.page_count),
                 every_);
  }
  if (compress) {
    level_box_ = new QComboBox(this);
    level_box_->setObjectName(QStringLiteral("compress_level"));
    // 단계 표는 core compress_level_params 와 같다 (#473 설계 0절)
    level_box_->addItem(tr("Lossless — clean up the file structure only"),
                        static_cast<int>(engine::CompressLevel::kLossless));
    level_box_->addItem(tr("Balanced — images above 225 dpi become 150 dpi JPEG"),
                        static_cast<int>(engine::CompressLevel::kBalanced));
    level_box_->addItem(tr("Smallest — images above 144 dpi become 96 dpi JPEG"),
                        static_cast<int>(engine::CompressLevel::kSmall));
    engine::CompressLevel start = context.level;
    if (!context.lossy_allowed) {  // 수정 권한 없이 연 보호 문서: 그림을 다시 부호화하지 않는다
      if (auto* model = qobject_cast<QStandardItemModel*>(level_box_->model())) {
        for (int i = 1; i < level_box_->count(); ++i) {
          model->item(i)->setEnabled(false);
          model->item(i)->setToolTip(tr("This document does not allow changing its content"));
        }
      }
      start = engine::CompressLevel::kLossless;
    }
    level_box_->setCurrentIndex(level_box_->findData(static_cast<int>(start)));
    form->addRow(tr("Level:"), level_box_);
    level_note_ = new QLabel(this);
    level_note_->setObjectName(QStringLiteral("compress_level_note"));
    level_note_->setWordWrap(true);
    level_note_->setText(
        context.lossy_allowed
            ? tr("The original file is not changed. Images are replaced only where the result "
                 "is smaller; masks, JPEG 2000 and scanned black-and-white images are kept.")
            : tr("This document does not allow changing its content, so only the lossless "
                 "level is available. The original file is not changed."));
    form->addRow(level_note_);
  }
  security_box_ = new QComboBox(this);
  security_box_->setObjectName(QStringLiteral("output_security"));
  // 복구(#281)의 "원본과 같게" 는 분할과 같은 규칙: 원본이 암호 문서일 때만 뜻이 있다
  const bool keep_offered = mode == Mode::kMerge || context.source_encrypted;  // 용량도 같다
  if (keep_offered)
    security_box_->addItem(
        mode == Mode::kMerge ? tr("Same as the first file") : tr("Same as the original"),
        static_cast<int>(Choice::kKeep));
  security_box_->addItem(tr("No password"), static_cast<int>(Choice::kPlain));
  security_box_->addItem(tr("New security settings…"), static_cast<int>(Choice::kSet));
  // 소유자 권한 없이 연 암호 원본: 보안을 풀거나 바꾸지 못한다 (#185 — 분할·복구)
  if ((split || repair || compress) && context.source_encrypted && !context.owner_access) {
    if (auto* model = qobject_cast<QStandardItemModel*>(security_box_->model())) {
      for (int i = 0; i < security_box_->count(); ++i) {
        if (security_box_->itemData(i).toInt() == static_cast<int>(Choice::kKeep)) continue;
        model->item(i)->setEnabled(false);
        model->item(i)->setToolTip(tr("Needs the permissions (owner) password"));
      }
    }
  }
  // 기본: 분할은 원본이 암호 문서면 원본과 같게, 아니면 암호 없음. 병합은 첫 파일과 같게(평문이면
  // 평문)
  security_box_->setCurrentIndex(0);
  last_index_ = 0;
  form->addRow(tr("Output security:"), security_box_);
  layout->addLayout(form);
  connect(security_box_, &QComboBox::activated, this, &StructureOptionsDialog::on_choice_changed);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);
}

void StructureOptionsDialog::on_choice_changed(int index) {
  if (security_box_->itemData(index).toInt() != static_cast<int>(Choice::kSet)) {
    last_index_ = index;
    return;
  }
  DocumentSecurityDialog dialog({}, this);
  if (dialog.exec() != QDialog::Accepted) {
    security_box_->setCurrentIndex(last_index_);
    return;
  }
  security_ = dialog.security();
  security_box_->setItemText(index, tr("New security (set)"));
  last_index_ = index;
}

int StructureOptionsDialog::every() const {
  return every_ != nullptr ? every_->value() : 0;
}

engine::CompressLevel StructureOptionsDialog::level() const {
  if (level_box_ == nullptr) return engine::CompressLevel::kBalanced;
  return static_cast<engine::CompressLevel>(level_box_->currentData().toInt());
}

StructureOptionsDialog::Choice StructureOptionsDialog::choice() const {
  return static_cast<Choice>(security_box_->currentData().toInt());
}

}  // namespace onpdf::app

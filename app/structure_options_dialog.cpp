#include "structure_options_dialog.h"

#include "document_security_dialog.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <algorithm>

namespace onpdf::app {

StructureOptionsDialog::StructureOptionsDialog(Mode mode, const Context& context, QWidget* parent)
    : QDialog(parent), mode_(mode) {
  const bool split = mode == Mode::kSplit;
  const bool repair = mode == Mode::kRepair;
  setObjectName(
      split ? QStringLiteral("split_options")
            : (repair ? QStringLiteral("repair_options") : QStringLiteral("merge_options")));
  setWindowTitle(split ? tr("Split") : (repair ? tr("Save a Repaired Copy") : tr("Merge")));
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
  security_box_ = new QComboBox(this);
  security_box_->setObjectName(QStringLiteral("output_security"));
  // 복구(#281)의 "원본과 같게" 는 분할과 같은 규칙: 원본이 암호 문서일 때만 뜻이 있다
  const bool keep_offered = mode == Mode::kMerge || context.source_encrypted;
  if (keep_offered)
    security_box_->addItem(
        mode == Mode::kMerge ? tr("Same as the first file") : tr("Same as the original"),
        static_cast<int>(Choice::kKeep));
  security_box_->addItem(tr("No password"), static_cast<int>(Choice::kPlain));
  security_box_->addItem(tr("New security settings…"), static_cast<int>(Choice::kSet));
  // 소유자 권한 없이 연 암호 원본: 보안을 풀거나 바꾸지 못한다 (#185 — 분할·복구)
  if ((split || repair) && context.source_encrypted && !context.owner_access) {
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

StructureOptionsDialog::Choice StructureOptionsDialog::choice() const {
  return static_cast<Choice>(security_box_->currentData().toInt());
}

}  // namespace onpdf::app

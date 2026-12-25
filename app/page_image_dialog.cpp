#include "page_image_dialog.h"

#include "onpdf/core/page_ranges.h"

#include "design/components.h"
#include "design/tokens.h"
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace onpdf::app {

PageImageDialog::PageImageDialog(Context context, const PageImageOptions& defaults, QWidget* parent)
    : QDialog(parent), context_(std::move(context)) {
  setObjectName(QStringLiteral("page_image_dialog"));
  setWindowTitle(tr("Export Pages as Images"));
  auto* layout = new QVBoxLayout(this);
  layout->setSpacing(design::space::kM);

  current_ = new QRadioButton(tr("&Current page (%1)").arg(context_.current_page + 1), this);
  current_->setObjectName(QStringLiteral("page_image_current"));
  all_ = new QRadioButton(tr("&All pages (%1)").arg(context_.sizes.size()), this);
  all_->setObjectName(QStringLiteral("page_image_all"));
  range_ = new QRadioButton(tr("&Pages:"), this);
  range_->setObjectName(QStringLiteral("page_image_range"));
  ranges_ = new QLineEdit(this);
  ranges_->setObjectName(QStringLiteral("page_image_ranges"));
  ranges_->setPlaceholderText(tr("e.g. 2-10, 12"));
  layout->addWidget(current_);
  layout->addWidget(all_);
  auto* range_row = new QHBoxLayout;
  range_row->addWidget(range_);
  range_row->addWidget(ranges_, 1);
  layout->addLayout(range_row);
  current_->setChecked(true);
  if (context_.selected.size() > 1) {
    QStringList parts;
    for (const PageRange& r : onpdf::ranges_from_pages(context_.selected)) {
      parts << (r.first == r.last ? QString::number(r.first)
                                  : QStringLiteral("%1-%2").arg(r.first).arg(r.last));
    }
    ranges_->setText(parts.join(QStringLiteral(", ")));
    range_->setChecked(true);
  }

  auto* form = new QFormLayout;
  format_ = new QComboBox(this);
  format_->setObjectName(QStringLiteral("page_image_format"));
  format_->addItem(tr("PNG (sharp lines and text)"), static_cast<int>(PageImageFormat::kPng));
  format_->addItem(tr("JPEG (smaller files for photos)"), static_cast<int>(PageImageFormat::kJpeg));
  format_->setCurrentIndex(format_->findData(static_cast<int>(defaults.format)));
  form->addRow(tr("&Format:"), format_);
  dpi_ = new QComboBox(this);
  dpi_->setObjectName(QStringLiteral("page_image_dpi"));
  for (int dpi : kPageImageDpis) dpi_->addItem(tr("%1 dpi").arg(dpi), dpi);
  dpi_->setCurrentIndex(std::max(0, dpi_->findData(defaults.dpi)));
  form->addRow(tr("&Resolution:"), dpi_);
  layout->addLayout(form);

  summary_ = new QLabel(this);
  summary_->setObjectName(QStringLiteral("page_image_summary"));
  summary_->setWordWrap(true);
  layout->addWidget(summary_);
  if (context_.pending_redactions) {  // 표시만 한 자리는 내용이 그대로 그려진다
    auto* notice = new QLabel(tr("Redaction marks are not applied yet. The marked content will be "
                                 "visible in the images."),
                              this);
    notice->setObjectName(QStringLiteral("page_image_redaction_notice"));
    notice->setWordWrap(true);
    design::style_notice_banner(*notice);
    layout->addWidget(notice);
  }

  buttons_ = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons_->button(QDialogButtonBox::Ok)->setText(tr("Export…"));
  connect(buttons_, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons_);

  for (QRadioButton* r : {current_, all_, range_})
    connect(r, &QRadioButton::toggled, this, &PageImageDialog::update_state);
  connect(ranges_, &QLineEdit::textChanged, this, [this] {
    if (!ranges_->text().isEmpty()) range_->setChecked(true);
    update_state();
  });
  connect(dpi_, &QComboBox::currentIndexChanged, this, &PageImageDialog::update_state);
  update_state();
}

std::vector<int> PageImageDialog::pages() const {
  const auto count = static_cast<int>(context_.sizes.size());
  std::vector<int> out;
  if (current_->isChecked()) {
    if (context_.current_page >= 0 && context_.current_page < count)
      out.push_back(context_.current_page);
    return out;
  }
  std::vector<PageRange> ranges{{1, count}};
  if (range_->isChecked()) {
    auto parsed = onpdf::parse_page_ranges(ranges_->text().trimmed().toStdString(), count);
    if (!parsed) return out;
    ranges = std::move(*parsed);
  }
  for (const PageRange& r : ranges)
    for (int p = r.first; p <= r.last; ++p) out.push_back(p - 1);
  // 겹친 범위("1-3, 2")는 같은 파일을 두 번 쓰지 않는다
  std::ranges::sort(out);
  out.erase(std::ranges::unique(out).begin(), out.end());
  return out;
}

PageImageOptions PageImageDialog::options() const {
  return {static_cast<PageImageFormat>(format_->currentData().toInt()),
          dpi_->currentData().toInt()};
}

void PageImageDialog::update_state() {
  const std::vector<int> chosen = pages();
  const bool bad_range = range_->isChecked() && chosen.empty();
  design::set_field_state(*ranges_, bad_range && !ranges_->text().trimmed().isEmpty()
                                        ? design::FieldState::kError
                                        : design::FieldState::kNormal);
  buttons_->button(QDialogButtonBox::Ok)->setEnabled(!chosen.empty());
  if (chosen.empty()) {
    summary_->setText(bad_range ? tr("Enter pages between 1 and %1").arg(context_.sizes.size())
                                : QString());
    return;
  }
  const int dpi = dpi_->currentData().toInt();
  const PageImageSize first =
      page_image_size(context_.sizes[static_cast<std::size_t>(chosen.front())], dpi);
  const QLocale locale;
  QString text =
      chosen.size() == 1
          ? tr("%1 × %2 pixels").arg(locale.toString(first.width), locale.toString(first.height))
          : tr("%n file(s), page %1 is %2 × %3 pixels", nullptr, static_cast<int>(chosen.size()))
                .arg(chosen.front() + 1)
                .arg(locale.toString(first.width), locale.toString(first.height));
  const bool reduced = std::ranges::any_of(chosen, [&](int page) {
    return page_image_size(context_.sizes[static_cast<std::size_t>(page)], dpi).reduced;
  });
  if (reduced) text += QLatin1Char('\n') + tr("Very large pages are saved at a lower resolution.");
  summary_->setText(text);
}

}  // namespace onpdf::app

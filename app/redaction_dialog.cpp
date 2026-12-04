#include "redaction_dialog.h"

#include "design/components.h"
#include "palette.h"
#include <QAbstractItemView>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QRadioButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <set>

namespace onpdf::app {

RedactionDialog::RedactionDialog(const engine::RedactionPreview& preview,
                                 const std::vector<engine::RedactionMark>& marks,
                                 engine::RedactionOptions initial, QWidget* parent)
    : QDialog(parent), preview_(preview), color_(initial.cover) {
  setObjectName(QStringLiteral("redaction_apply"));
  setWindowTitle(tr("Apply Redactions"));
  color_.a = 255;
  std::set<int> pages;
  for (const auto& m : marks) pages.insert(m.page);
  pages_ = static_cast<int>(pages.size());
  for (const auto& mp : preview_.marks) {
    if (mp.skip != engine::RedactionSkip::kNone) ++skipped_;
  }

  auto* layout = new QVBoxLayout(this);
  summary_ = new QLabel(this);
  summary_->setObjectName(QStringLiteral("redaction_summary"));
  summary_->setWordWrap(true);
  layout->addWidget(summary_);

  // 덮개 색: 검정·흰색 + 팔레트 6색
  auto* color_row = new QHBoxLayout();
  color_row->addWidget(new QLabel(tr("Cover color:"), this));
  color_button_ = new QToolButton(this);
  color_button_->setObjectName(QStringLiteral("redaction_color"));
  color_button_->setPopupMode(QToolButton::InstantPopup);
  color_button_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  auto* menu = new QMenu(color_button_);
  struct Named {
    engine::Color color;
    QString name;
  };
  std::vector<Named> named{{engine::Color{0, 0, 0, 255}, tr("Black")},
                           {engine::Color{255, 255, 255, 255}, tr("White")}};
  for (int i = 0; i < kPaletteSize; ++i) {  // 팔레트 이름의 번역 문맥은 MainWindow (palette.h)
    named.push_back(
        {kPalette[i], QCoreApplication::translate("onpdf::app::MainWindow", kPaletteNames[i])});
  }
  auto apply_color = [this, named](engine::Color c) {
    color_ = c;
    color_.a = 255;
    color_button_->setIcon(design::color_swatch_icon(color_));
    QString label = tr("Custom");
    for (const Named& n : named) {
      if (n.color.r == c.r && n.color.g == c.g && n.color.b == c.b) label = n.name;
    }
    color_button_->setText(label);
  };
  for (const Named& n : named) {
    QAction* a = menu->addAction(design::color_swatch_icon(n.color), n.name);
    const engine::Color c = n.color;
    connect(a, &QAction::triggered, this, [apply_color, c] { apply_color(c); });
  }
  color_button_->setMenu(menu);
  apply_color(color_);
  color_row->addWidget(color_button_);
  color_row->addStretch();
  layout->addLayout(color_row);

  remove_images_ = new QCheckBox(tr("Remove images that overlap the marks"), this);
  remove_images_->setObjectName(QStringLiteral("redaction_remove_images"));
  remove_images_->setChecked(initial.remove_images);
  connect(remove_images_, &QCheckBox::toggled, this, [this] { update_summary(); });
  layout->addWidget(remove_images_);
  whole_warning_ = new QLabel(this);
  whole_warning_->setObjectName(QStringLiteral("redaction_whole_warning"));
  whole_warning_->setWordWrap(true);
  design::style_notice_banner(*whole_warning_);
  layout->addWidget(whole_warning_);

  if (skipped_ > 0) {
    auto* skipped_label = new QLabel(tr("These marks cannot be applied:"), this);
    layout->addWidget(skipped_label);
    skipped_list_ = new QListWidget(this);
    skipped_list_->setObjectName(QStringLiteral("redaction_skipped"));
    skipped_list_->setSelectionMode(QAbstractItemView::NoSelection);
    for (const auto& mp : preview_.marks) {
      if (mp.skip == engine::RedactionSkip::kNone) continue;
      const int page = mp.mark >= 0 && mp.mark < static_cast<int>(marks.size())
                           ? marks[static_cast<std::size_t>(mp.mark)].page
                           : -1;
      skipped_list_->addItem(
          tr("Page %1, mark %2: %3").arg(page + 1).arg(mp.mark + 1).arg(skip_text(mp.skip)));
    }
    layout->addWidget(skipped_list_);
    apply_rest_ = new QRadioButton(tr("Apply the remaining marks"), this);
    apply_rest_->setObjectName(QStringLiteral("redaction_apply_rest"));
    apply_rest_->setChecked(true);
    layout->addWidget(apply_rest_);
  }

  auto* note = new QLabel(tr("After the document is saved, redaction cannot be undone."), this);
  note->setWordWrap(true);
  layout->addWidget(note);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  ok_ = buttons->button(QDialogButtonBox::Ok);
  ok_->setText(tr("Apply"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);
  update_summary();
}

void RedactionDialog::update_summary() {
  const bool remove = remove_images_->isChecked();
  int glyphs = 0, images = 0, whole = 0, shared = 0, applicable = 0;
  for (const auto& mp : preview_.marks) {
    if (mp.skip != engine::RedactionSkip::kNone) continue;
    ++applicable;
    glyphs += mp.glyphs;
    if (remove) {
      images += mp.images;
      whole += mp.whole_images;
      shared += mp.shared_images;
    }
  }
  QString text = tr("%n mark(s)", nullptr, static_cast<int>(preview_.marks.size())) +
                 QLatin1Char(' ') + tr("on %n page(s)", nullptr, pages_);
  text += QLatin1Char('\n') + tr("%n glyph(s) will be removed", nullptr, glyphs) +
          QLatin1String(", ") + tr("%n image(s) will be removed", nullptr, images);
  if (shared > 0) {
    text += QLatin1Char('\n') + tr("%n of the image(s) are also used elsewhere in the document "
                                   "and stay in the file",
                                   nullptr, shared);
  }
  summary_->setText(text);
  whole_warning_->setVisible(whole > 0);
  whole_warning_->setText(
      tr("%n image(s) extend beyond the marks and will be removed entirely", nullptr, whole));
  ok_->setEnabled(applicable > 0);
  ok_->setText(skipped_ > 0 ? tr("Apply Remaining") : tr("Apply"));
}

engine::RedactionOptions RedactionDialog::options() const {
  engine::RedactionOptions o;
  o.cover = color_;
  o.remove_images = remove_images_->isChecked();
  return o;
}

std::vector<int> RedactionDialog::apply_indices() const {
  std::vector<int> out;
  for (const auto& mp : preview_.marks) {
    if (mp.skip == engine::RedactionSkip::kNone) out.push_back(mp.mark);
  }
  return out;
}

QString RedactionDialog::skip_text(engine::RedactionSkip skip) {
  switch (skip) {
    case engine::RedactionSkip::kNone:
      return QString();
    case engine::RedactionSkip::kSigned:
      return tr("the document is signed");
    case engine::RedactionSkip::kHazard:
      return tr("the page cannot be displayed");
    case engine::RedactionSkip::kPermission:
      return tr("content changes are not allowed");
    case engine::RedactionSkip::kSharedForm:
      return tr("text inside a form shared by several pages");
    case engine::RedactionSkip::kNestedForm:
      return tr("text inside a nested form");
    case engine::RedactionSkip::kEncoding:
      return tr("the font encoding does not allow splitting the text");
    case engine::RedactionSkip::kVertical:
      return tr("vertical text");
    case engine::RedactionSkip::kGlyphMismatch:
      return tr("the text structure of the page cannot be read");
    case engine::RedactionSkip::kImageMismatch:
      return tr("the image structure of the page cannot be read");
    case engine::RedactionSkip::kBroken:
      return tr("the page content cannot be processed");
    case engine::RedactionSkip::kSharedContent:
      return tr("the page shares its content with other pages");
    case engine::RedactionSkip::kAnnotation:
      return tr("an annotation or form field covers the area (remove it first)");
    case engine::RedactionSkip::kAlternateText:
      return tr("the alternate text attached to the content cannot be removed");
  }
  return QString();
}

}  // namespace onpdf::app

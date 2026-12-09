#include "page_decorations_dialog.h"

#include "design/components.h"
#include "design/tokens.h"
#include "palette.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace onpdf::app {

namespace {

constexpr int kPreviewSize = 280;  // 미리보기 긴 변 (논리 px)

QString anchor_name(int anchor) {
  static const char* const kNames[edit::kDecoAnchorCount] = {
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Top left"),
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Top center"),
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Top right"),
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Bottom left"),
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Bottom center"),
      QT_TRANSLATE_NOOP("onpdf::app::PageDecorationsDialog", "Bottom right"),
  };
  return QCoreApplication::translate("onpdf::app::PageDecorationsDialog", kNames[anchor]);
}

QString from_utf8(const std::string& s) {
  return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size()));
}

}  // namespace

PageDecorationsDialog::PageDecorationsDialog(const edit::PageDecorationSpec& initial,
                                             int decorated_pages, int page_count, int current_page,
                                             engine::PageSize current_size,
                                             std::shared_ptr<const edit::FontFace> face,
                                             QString font_family, edit::DecorationContext context,
                                             QWidget* parent)
    : QDialog(parent),
      face_(std::move(face)),
      font_family_(std::move(font_family)),
      context_(std::move(context)),
      page_count_(page_count),
      current_page_(current_page),
      current_size_(current_size),
      color_(initial.color),
      watermark_color_(initial.watermark_color) {
  setObjectName(QStringLiteral("page_decorations"));
  setWindowTitle(tr("Page Decorations"));
  auto* root = new QHBoxLayout(this);
  auto* left = new QVBoxLayout();
  root->addLayout(left, 1);

  auto* tabs = new QTabWidget(this);
  left->addWidget(tabs);

  // ---- 쪽 번호
  auto* number_page = new QWidget(tabs);
  auto* number_form = new QFormLayout(number_page);
  number_ = new QCheckBox(tr("Add page numbers"), number_page);
  number_->setObjectName(QStringLiteral("page_decorations_number"));
  number_->setChecked(initial.number);
  number_form->addRow(number_);
  number_format_ = new QComboBox(number_page);
  number_format_->setObjectName(QStringLiteral("page_decorations_number_format"));
  number_format_->setEditable(true);
  number_format_->addItems({QStringLiteral("{page}"), QStringLiteral("- {page} -"),
                            QStringLiteral("{page} / {pages}"), tr("Page {page} of {pages}")});
  number_format_->setEditText(from_utf8(initial.number_format));
  number_form->addRow(tr("Format:"), number_format_);
  start_ = new QSpinBox(number_page);
  start_->setRange(-9999, 99999);
  start_->setValue(initial.start);
  number_form->addRow(tr("Start at:"), start_);
  number_anchor_ = new QComboBox(number_page);
  for (int i = 0; i < edit::kDecoAnchorCount; ++i) number_anchor_->addItem(anchor_name(i));
  number_anchor_->setCurrentIndex(static_cast<int>(initial.number_anchor));
  number_form->addRow(tr("Position:"), number_anchor_);
  auto* number_note = new QLabel(
      tr("Page numbers are fixed text — apply again after moving or deleting pages."), number_page);
  number_note->setWordWrap(true);
  number_note->setEnabled(false);
  number_form->addRow(number_note);
  tabs->addTab(number_page, tr("Page Numbers"));

  // ---- 머리말·꼬리말
  auto* header_page = new QWidget(tabs);
  auto* grid = new QGridLayout(header_page);
  grid->addWidget(new QLabel(tr("Left"), header_page), 0, 1);
  grid->addWidget(new QLabel(tr("Center"), header_page), 0, 2);
  grid->addWidget(new QLabel(tr("Right"), header_page), 0, 3);
  grid->addWidget(new QLabel(tr("Header:"), header_page), 1, 0);
  grid->addWidget(new QLabel(tr("Footer:"), header_page), 2, 0);
  for (int i = 0; i < edit::kDecoAnchorCount; ++i) {
    texts_[i] = new QLineEdit(from_utf8(initial.texts[static_cast<std::size_t>(i)]), header_page);
    texts_[i]->setObjectName(QStringLiteral("page_decorations_text%1").arg(i));
    texts_[i]->setPlaceholderText(anchor_name(i));
    grid->addWidget(texts_[i], 1 + i / 3, 1 + i % 3);
  }
  auto* placeholders = new QLabel(
      tr("Placeholders: {page} page number, {pages} last page number, {date} today, {file} file "
         "name"),
      header_page);
  placeholders->setWordWrap(true);
  placeholders->setEnabled(false);
  grid->addWidget(placeholders, 3, 0, 1, 4);
  grid->setRowStretch(4, 1);
  tabs->addTab(header_page, tr("Header && Footer"));

  // ---- 워터마크
  auto* mark_page = new QWidget(tabs);
  auto* mark_form = new QFormLayout(mark_page);
  watermark_ = new QPlainTextEdit(from_utf8(initial.watermark), mark_page);
  watermark_->setObjectName(QStringLiteral("page_decorations_watermark"));
  watermark_->setPlaceholderText(tr("Watermark text (empty = none)"));
  watermark_->setFixedHeight(watermark_->fontMetrics().lineSpacing() * 3 + design::space::kM);
  mark_form->addRow(tr("Text:"), watermark_);
  watermark_size_ = new QDoubleSpinBox(mark_page);
  watermark_size_->setRange(0, 400);
  watermark_size_->setSuffix(QStringLiteral(" pt"));
  watermark_size_->setSpecialValueText(tr("Auto"));
  watermark_size_->setValue(initial.watermark_size);
  mark_form->addRow(tr("Size:"), watermark_size_);
  watermark_angle_ = new QDoubleSpinBox(mark_page);
  watermark_angle_->setRange(-180, 180);
  watermark_angle_->setSuffix(QStringLiteral("°"));
  watermark_angle_->setValue(initial.watermark_angle);
  mark_form->addRow(tr("Angle:"), watermark_angle_);
  mark_form->addRow(tr("Color:"),
                    make_color_button("page_decorations_watermark_color", &watermark_color_, true));
  opacity_ = new QSpinBox(mark_page);
  opacity_->setObjectName(QStringLiteral("page_decorations_opacity"));
  opacity_->setRange(5, 100);
  opacity_->setSuffix(QStringLiteral("%"));
  opacity_->setValue(static_cast<int>(std::lround(initial.watermark_color.a * 100.0 / 255.0)));
  mark_form->addRow(tr("Opacity:"), opacity_);
  tabs->addTab(mark_page, tr("Watermark"));

  // ---- 공통: 글 크기·색·여백, 쪽
  auto* common = new QGroupBox(tr("Text and pages"), this);
  auto* common_form = new QFormLayout(common);
  size_ = new QDoubleSpinBox(common);
  size_->setRange(4, 72);
  size_->setSuffix(QStringLiteral(" pt"));
  size_->setValue(initial.size);
  common_form->addRow(tr("Text size:"), size_);
  common_form->addRow(tr("Text color:"),
                      make_color_button("page_decorations_color", &color_, false));
  margin_ = new QDoubleSpinBox(common);
  margin_->setRange(0, 200);
  margin_->setSuffix(QStringLiteral(" pt"));
  margin_->setValue(initial.margin);
  common_form->addRow(tr("Margin:"), margin_);
  auto* pages_row = new QHBoxLayout();
  all_pages_ = new QRadioButton(tr("All"), common);
  range_pages_ = new QRadioButton(tr("Pages:"), common);
  ranges_ = new QLineEdit(from_utf8(initial.ranges), common);
  ranges_->setObjectName(QStringLiteral("page_decorations_ranges"));
  ranges_->setPlaceholderText(tr("e.g. 2-10, 12"));
  odd_pages_ = new QRadioButton(tr("Odd"), common);
  even_pages_ = new QRadioButton(tr("Even"), common);
  for (QWidget* w : {static_cast<QWidget*>(all_pages_), static_cast<QWidget*>(range_pages_),
                     static_cast<QWidget*>(ranges_), static_cast<QWidget*>(odd_pages_),
                     static_cast<QWidget*>(even_pages_)})
    pages_row->addWidget(w);
  common_form->addRow(tr("Apply to:"), pages_row);
  if (!initial.ranges.empty())
    range_pages_->setChecked(true);
  else if (initial.subset == edit::PageSubset::kOdd)
    odd_pages_->setChecked(true);
  else if (initial.subset == edit::PageSubset::kEven)
    even_pages_->setChecked(true);
  else
    all_pages_->setChecked(true);
  left->addWidget(common);

  problem_ = new QLabel(this);
  problem_->setObjectName(QStringLiteral("page_decorations_problem"));
  problem_->setWordWrap(true);
  design::style_notice_banner(*problem_);
  problem_->hide();
  left->addWidget(problem_);

  auto* buttons = new QDialogButtonBox(this);
  if (decorated_pages > 0) {
    QPushButton* clear = buttons->addButton(tr("Remove All (%n page(s))", nullptr, decorated_pages),
                                            QDialogButtonBox::DestructiveRole);
    clear->setObjectName(QStringLiteral("page_decorations_clear"));
    connect(clear, &QPushButton::clicked, this, [this] {
      outcome_ = Outcome::kClear;
      accept();
    });
  }
  buttons->addButton(QDialogButtonBox::Cancel);
  apply_ = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
  apply_->setObjectName(QStringLiteral("page_decorations_apply"));
  apply_->setDefault(true);
  connect(apply_, &QPushButton::clicked, this, [this] {
    outcome_ = Outcome::kApply;
    accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  left->addWidget(buttons);

  // ---- 미리보기
  auto* right = new QVBoxLayout();
  preview_ = new QLabel(this);
  preview_->setObjectName(QStringLiteral("page_decorations_preview"));
  preview_->setFixedSize(kPreviewSize, kPreviewSize);
  preview_->setAlignment(Qt::AlignCenter);
  right->addWidget(preview_);
  preview_note_ = new QLabel(this);
  preview_note_->setWordWrap(true);
  preview_note_->setEnabled(false);
  right->addWidget(preview_note_);
  right->addStretch(1);
  root->addLayout(right);

  // 바뀌면 다시 검사·미리보기
  auto changed = [this] { update_state(); };
  connect(number_, &QCheckBox::toggled, this, changed);
  connect(number_format_, &QComboBox::editTextChanged, this, changed);
  connect(start_, &QSpinBox::valueChanged, this, changed);
  connect(number_anchor_, &QComboBox::currentIndexChanged, this, changed);
  for (QLineEdit* e : texts_) connect(e, &QLineEdit::textChanged, this, changed);
  connect(watermark_, &QPlainTextEdit::textChanged, this, changed);
  connect(watermark_size_, &QDoubleSpinBox::valueChanged, this, changed);
  connect(watermark_angle_, &QDoubleSpinBox::valueChanged, this, changed);
  connect(opacity_, &QSpinBox::valueChanged, this, changed);
  connect(size_, &QDoubleSpinBox::valueChanged, this, changed);
  connect(margin_, &QDoubleSpinBox::valueChanged, this, changed);
  for (QRadioButton* r : {all_pages_, range_pages_, odd_pages_, even_pages_})
    connect(r, &QRadioButton::toggled, this, changed);
  connect(ranges_, &QLineEdit::textChanged, this, [this] {
    if (!ranges_->text().isEmpty()) range_pages_->setChecked(true);
    update_state();
  });
  update_state();
}

QToolButton* PageDecorationsDialog::make_color_button(const char* name, engine::Color* target,
                                                      bool with_alpha) {
  auto* button = new QToolButton(this);
  button->setObjectName(QString::fromLatin1(name));
  button->setPopupMode(QToolButton::InstantPopup);
  auto* menu = new QMenu(button);
  std::vector<std::pair<engine::Color, QString>> named{
      {engine::Color{0, 0, 0, 255}, tr("Black")}, {engine::Color{128, 128, 128, 255}, tr("Gray")}};
  for (int i = 0; i < kPaletteSize; ++i)
    named.emplace_back(kPalette[i],
                       QCoreApplication::translate("onpdf::app::MainWindow", kPaletteNames[i]));
  auto apply = [this, button, target, with_alpha](engine::Color c) {
    const std::uint8_t alpha = with_alpha ? target->a : 255;
    *target = engine::Color{c.r, c.g, c.b, alpha};
    button->setIcon(design::color_swatch_icon(engine::Color{c.r, c.g, c.b, 255}));
    update_state();
  };
  for (const auto& [color, label] : named) {
    QAction* a = menu->addAction(design::color_swatch_icon(color), label);
    const engine::Color c = color;
    connect(a, &QAction::triggered, this, [apply, c] { apply(c); });
  }
  button->setMenu(menu);
  button->setIcon(design::color_swatch_icon(engine::Color{target->r, target->g, target->b, 255}));
  return button;
}

edit::PageDecorationSpec PageDecorationsDialog::spec() const {
  edit::PageDecorationSpec s;
  s.number = number_->isChecked();
  s.number_format = number_format_->currentText().toStdString();
  s.start = start_->value();
  s.number_anchor = static_cast<edit::DecoAnchor>(number_anchor_->currentIndex());
  for (int i = 0; i < edit::kDecoAnchorCount; ++i)
    s.texts[static_cast<std::size_t>(i)] =
        texts_[i]->text().normalized(QString::NormalizationForm_C).toStdString();
  s.watermark = watermark_->toPlainText().normalized(QString::NormalizationForm_C).toStdString();
  s.watermark_size = watermark_size_->value();
  s.watermark_angle = watermark_angle_->value();
  s.watermark_color = watermark_color_;
  s.watermark_color.a = static_cast<std::uint8_t>(std::lround(opacity_->value() * 255.0 / 100.0));
  s.size = size_->value();
  s.color = color_;
  s.margin = margin_->value();
  if (range_pages_->isChecked()) s.ranges = ranges_->text().trimmed().toStdString();
  if (odd_pages_->isChecked()) s.subset = edit::PageSubset::kOdd;
  if (even_pages_->isChecked()) s.subset = edit::PageSubset::kEven;
  return s;
}

void PageDecorationsDialog::set_page_image(QImage image) {
  page_image_ = std::move(image);
  render_preview();
}

void PageDecorationsDialog::update_state() {
  const edit::PageDecorationSpec s = spec();
  QString problem;
  auto pages = edit::select_decoration_pages(s, page_count_);
  design::set_field_state(*ranges_,
                          pages ? design::FieldState::kNormal : design::FieldState::kError);
  if (!pages) {
    problem = tr("The page range is not valid");
  } else if (pages->empty()) {
    problem = tr("No pages match the selection");
  } else if (s.empty()) {
    problem = tr("Turn on page numbers or enter a header, footer or watermark");
  } else if (face_) {
    // 글꼴에 없는 글자 (번호는 숫자만이라 자리표시를 펼쳐 본다)
    std::string all = edit::expand_placeholders(s.number_format, 1234567890, 1234567890, context_);
    for (const auto& t : s.texts) all += edit::expand_placeholders(t, 1, 1, context_);
    all += s.watermark;
    const std::u32string missing = face_->missing(all);
    if (!missing.empty()) {
      problem = tr("The bundled font has no glyphs for: %1")
                    .arg(QString::fromUcs4(missing.data(), static_cast<qsizetype>(missing.size())));
    }
  }
  problem_->setText(problem);
  problem_->setVisible(!problem.isEmpty());
  apply_->setEnabled(problem.isEmpty());
  render_preview();
}

void PageDecorationsDialog::render_preview() {
  const edit::PageDecorationSpec s = spec();
  const double scale = kPreviewSize / std::max(current_size_.width, current_size_.height);
  const QSizeF page_px(current_size_.width * scale, current_size_.height * scale);
  QImage canvas(preview_->size() * devicePixelRatioF(), QImage::Format_ARGB32_Premultiplied);
  canvas.setDevicePixelRatio(devicePixelRatioF());
  canvas.fill(Qt::transparent);
  QPainter painter(&canvas);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setRenderHint(QPainter::TextAntialiasing);
  const QPointF origin((kPreviewSize - page_px.width()) / 2.0,
                       (kPreviewSize - page_px.height()) / 2.0);
  const QRectF page_rect(origin, page_px);
  if (!page_image_.isNull()) {
    painter.drawImage(page_rect, page_image_);
  } else {
    painter.fillRect(page_rect, palette().base());
  }
  painter.setPen(palette().mid().color());
  painter.drawRect(page_rect);
  // 현재 쪽이 대상이면 그 번호로, 아니면 안내만
  auto pages = edit::select_decoration_pages(s, page_count_);
  int ordinal = -1;
  if (pages) {
    const auto it = std::find(pages->begin(), pages->end(), current_page_);
    if (it != pages->end()) ordinal = static_cast<int>(it - pages->begin());
  }
  if (ordinal >= 0 && face_) {
    const int last = s.start + static_cast<int>(pages->size()) - 1;
    const auto lines =
        edit::layout_page_decorations(s, current_size_, s.start + ordinal, last, context_, *face_);
    for (const auto& line : lines) {
      QFont font(font_family_);
      font.setPixelSize(std::max(1, static_cast<int>(std::lround(line.size * scale))));
      painter.save();
      painter.translate(origin + QPointF(line.origin.x * scale, line.origin.y * scale));
      painter.rotate(-line.angle);  // 화면은 y 아래 — 반시계 각도는 음수 회전
      painter.setFont(font);
      // 문서에 들어갈 색 그대로 (사용자 선택 — 디자인 토큰 대상 아님)
      painter.setPen(QColor(line.color.r, line.color.g, line.color.b, line.color.a));
      painter.drawText(QPointF(0, 0), QString::fromStdString(line.text));
      painter.restore();
    }
    preview_note_->setText(tr("Preview of page %1").arg(current_page_ + 1));
  } else {
    preview_note_->setText(tr("Page %1 is not included").arg(current_page_ + 1));
  }
  painter.end();
  preview_->setPixmap(QPixmap::fromImage(canvas));
}

}  // namespace onpdf::app

#include "properties_panel.h"

#include "annotation_cards.h"
#include "annotation_panel.h"
#include "design/components.h"
#include "design/theme.h"
#include "design/tokens.h"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimeZone>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace onpdf::app {

namespace {

QString or_dash(const QString& s) {
  return s.isEmpty() ? QStringLiteral("—") : s;
}

QLabel* selectable_label(QWidget* parent) {
  auto* label = new QLabel(parent);
  label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  label->setWordWrap(true);
  return label;
}

// 이미지 형식 (PDF 필터 이름 → 사람이 읽는 이름)
QString image_format_text(const std::string& filter) {
  if (filter.find("DCTDecode") != std::string::npos) return QStringLiteral("JPEG");
  if (filter.find("JPXDecode") != std::string::npos) return QStringLiteral("JPEG 2000");
  if (filter.find("JBIG2Decode") != std::string::npos) return QStringLiteral("JBIG2");
  if (filter.find("CCITTFaxDecode") != std::string::npos) return QStringLiteral("CCITT");
  return PropertiesPanel::tr("Bitmap");  // Flate·없음 — 내보내면 PNG
}

}  // namespace

std::optional<QDateTime> parse_pdf_date(const std::string& pdf_date) {
  QString s = QString::fromStdString(pdf_date).trimmed();
  if (s.startsWith(QLatin1String("D:"))) s = s.mid(2);
  if (s.size() < 8) return std::nullopt;
  int digits = 0;
  while (digits < s.size() && digits < 14 && s.at(digits).isDigit()) ++digits;
  if (digits < 8 || digits % 2 != 0) return std::nullopt;
  const auto part = [&](int from, int fallback) {
    return from + 2 <= digits ? s.mid(from, 2).toInt() : fallback;
  };
  const QDate date(s.left(4).toInt(), s.mid(4, 2).toInt(), s.mid(6, 2).toInt());
  const QTime time(part(8, 0), part(10, 0), part(12, 0));
  if (!date.isValid() || !time.isValid()) return std::nullopt;
  const QString zone = s.mid(digits);
  if (zone.isEmpty()) return QDateTime(date, time);  // 시간대 없음: 현지 시각으로 본다
  if (zone.startsWith(QLatin1Char('Z'))) return QDateTime(date, time, QTimeZone::UTC);
  if (zone.startsWith(QLatin1Char('+')) || zone.startsWith(QLatin1Char('-'))) {
    QString rest = zone.mid(1);
    rest.remove(QLatin1Char('\''));
    const int hours = rest.left(2).toInt();
    const int minutes = rest.size() >= 4 ? rest.mid(2, 2).toInt() : 0;
    const int sign = zone.startsWith(QLatin1Char('-')) ? -1 : 1;
    return QDateTime(date, time,
                     QTimeZone::fromSecondsAheadOfUtc(sign * (hours * 3600 + minutes * 60)));
  }
  return QDateTime(date, time);
}

QString format_pdf_date(const std::string& pdf_date) {
  QString s = QString::fromStdString(pdf_date);
  if (s.startsWith(QLatin1String("D:"))) s = s.mid(2);
  if (s.size() < 12) return QString::fromStdString(pdf_date);
  for (int i = 0; i < 12; ++i)
    if (!s.at(i).isDigit()) return QString::fromStdString(pdf_date);
  return QStringLiteral("%1-%2-%3 %4:%5")
      .arg(s.mid(0, 4), s.mid(4, 2), s.mid(6, 2), s.mid(8, 2), s.mid(10, 2));
}

QString relative_time(const std::string& pdf_date, const QDateTime& now) {
  const std::optional<QDateTime> when = parse_pdf_date(pdf_date);
  if (!when) return QString::fromStdString(pdf_date);
  const qint64 seconds = when->secsTo(now);
  if (seconds < 0) return when->toLocalTime().toString(QStringLiteral("yyyy-MM-dd"));  // 미래
  if (seconds < 60) return PropertiesPanel::tr("Just now");
  if (seconds < 3600)
    return PropertiesPanel::tr("%n min ago", nullptr, static_cast<int>(seconds / 60));
  const QDate day = when->toTimeZone(now.timeZone()).date();
  if (day == now.date())
    return PropertiesPanel::tr("%n hour(s) ago", nullptr, static_cast<int>(seconds / 3600));
  if (day == now.date().addDays(-1)) return PropertiesPanel::tr("Yesterday");
  return day.toString(QStringLiteral("yyyy-MM-dd"));
}

PropertiesPanel::PropertiesPanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("properties_panel"));
  auto* outer = new QVBoxLayout(this);
  outer->setContentsMargins(0, 0, 0, 0);
  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  outer->addWidget(scroll);
  auto* body = new QWidget(scroll);
  scroll->setWidget(body);
  auto* column = new QVBoxLayout(body);
  column->setContentsMargins(design::space::kM, design::space::kM, design::space::kM,
                             design::space::kM);
  column->setSpacing(design::space::kM);
  title_ = new QLabel(body);
  title_->setObjectName(QStringLiteral("properties_title"));
  title_->setFont(design::font(design::TextRole::kSubtitle, title_->font()));
  column->addWidget(title_);

  stack_ = new QStackedWidget(body);
  column->addWidget(stack_);

  // 텍스트
  auto* text = new QWidget(stack_);
  auto* text_form = new QFormLayout(text);
  text_form->setContentsMargins(0, 0, 0, 0);
  text_form->setSpacing(design::space::kS);
  font_ = make_field("properties_font");
  size_ = make_field("properties_size");
  color_ = make_field("properties_color");
  paragraph_ = make_field("properties_paragraph");
  text_form->addRow(tr("Font"), font_);
  text_form->addRow(tr("Size"), size_);
  text_form->addRow(tr("Color"), color_);
  text_form->addRow(tr("Paragraph"), paragraph_);
  stack_->addWidget(text);

  // 이미지
  auto* image = new QWidget(stack_);
  auto* image_form = new QFormLayout(image);
  image_form->setContentsMargins(0, 0, 0, 0);
  image_form->setSpacing(design::space::kS);
  const auto spin = [&](const char* name) {
    auto* box = new QDoubleSpinBox(image);
    box->setObjectName(QLatin1String(name));
    box->setDecimals(1);
    box->setSuffix(QStringLiteral(" pt"));
    box->setKeyboardTracking(false);  // 확정(편집 끝·Enter) 때만 바뀐 값
    connect(box, &QDoubleSpinBox::valueChanged, this, [this, box] { image_value_edited(box); });
    return box;
  };
  image_x_ = spin("properties_image_x");
  image_y_ = spin("properties_image_y");
  image_w_ = spin("properties_image_w");
  image_h_ = spin("properties_image_h");
  auto* position = new QHBoxLayout();
  position->addWidget(image_x_);
  position->addWidget(image_y_);
  auto* size = new QHBoxLayout();
  size->addWidget(image_w_);
  size->addWidget(image_h_);
  aspect_lock_ = new QCheckBox(tr("Keep aspect ratio"), image);
  aspect_lock_->setObjectName(QStringLiteral("properties_aspect_lock"));
  aspect_lock_->setChecked(true);  // 세션 상태
  resolution_ = selectable_label(image);
  resolution_->setObjectName(QStringLiteral("properties_resolution"));
  format_ = selectable_label(image);
  image_locked_ = new QLabel(
      tr("This image was in the original document, so it can't be moved or resized."), image);
  image_locked_->setWordWrap(true);
  design::style_notice_banner(*image_locked_);
  image_form->addRow(tr("Position"), position);
  image_form->addRow(tr("Size"), size);
  image_form->addRow(QString(), aspect_lock_);
  image_form->addRow(tr("Resolution"), resolution_);
  image_form->addRow(tr("Format"), format_);
  image_form->addRow(image_locked_);
  stack_->addWidget(image);

  // 주석 (#307)
  auto* annotation = new QWidget(stack_);
  auto* annotation_column = new QVBoxLayout(annotation);
  annotation_column->setContentsMargins(0, 0, 0, 0);
  auto* form = new QFormLayout();
  form->setSpacing(design::space::kS);
  kind_ = new QLabel(annotation);
  kind_->setObjectName(QStringLiteral("properties_kind"));
  kind_->setFont(design::font(design::TextRole::kBodyStrong, kind_->font()));
  annot_page_ = new QLabel(annotation);
  author_ = selectable_label(annotation);
  modified_ = selectable_label(annotation);
  contents_ = selectable_label(annotation);
  contents_->setObjectName(QStringLiteral("properties_contents"));
  form->addRow(kind_);
  form->addRow(annot_page_);
  form->addRow(tr("Author"), author_);
  form->addRow(tr("Modified"), modified_);
  form->addRow(tr("Contents"), contents_);
  freetext_style_ = selectable_label(annotation);  // 텍스트 상자 (#390)
  freetext_style_->setObjectName(QStringLiteral("properties_freetext_style"));
  form->addRow(tr("Style"), freetext_style_);
  line_style_ = selectable_label(annotation);  // 선·화살표 (#391)
  line_style_->setObjectName(QStringLiteral("properties_line_style"));
  form->addRow(tr("Line"), line_style_);
  stamp_style_ = selectable_label(annotation);  // 도장 (#392)
  stamp_style_->setObjectName(QStringLiteral("properties_stamp"));
  form->addRow(tr("Stamp"), stamp_style_);
  annotation_form_ = form;
  // 답글·검토 상태 (#389)
  replies_ = new QLabel(annotation);
  replies_->setObjectName(QStringLiteral("properties_replies"));
  form->addRow(tr("Replies"), replies_);
  review_state_ = new QComboBox(annotation);
  review_state_->setObjectName(QStringLiteral("properties_review_state"));
  for (engine::ReviewState s :
       {engine::ReviewState::kNone, engine::ReviewState::kAccepted, engine::ReviewState::kRejected,
        engine::ReviewState::kCancelled, engine::ReviewState::kCompleted})
    review_state_->addItem(review_state_text(s), static_cast<int>(s));
  connect(review_state_, &QComboBox::activated, this, [this](int index) {
    if (syncing_state_) return;
    const auto state = static_cast<engine::ReviewState>(review_state_->itemData(index).toInt());
    if (state != shown_state_) emit review_state_edited(state);
  });
  form->addRow(tr("Review state"), review_state_);
  annotation_column->addLayout(form);
  buttons_ = new QVBoxLayout();
  buttons_->setSpacing(design::space::kXs);
  annotation_column->addLayout(buttons_);
  stack_->addWidget(annotation);

  // 문서 정보
  document_ = new QWidget(stack_);
  document_->setObjectName(QStringLiteral("properties_document"));
  auto* document_column = new QVBoxLayout(document_);
  document_column->setContentsMargins(0, 0, 0, 0);
  no_document_ = new QLabel(tr("Open a document to see its details."), document_);
  no_document_->setObjectName(QStringLiteral("properties_placeholder"));
  no_document_->setWordWrap(true);
  no_document_->setEnabled(false);  // 흐린 안내
  document_column->addWidget(no_document_);
  document_form_ = new QFormLayout();
  document_form_->setSpacing(design::space::kS);
  document_column->addLayout(document_form_);
  stack_->addWidget(document_);

  // 글꼴 대체 알림 카드
  notice_card_ = new QWidget(body);
  notice_card_->setObjectName(QStringLiteral("font_notice_card"));
  auto* notice_column = new QVBoxLayout(notice_card_);
  notice_column->setContentsMargins(0, 0, 0, 0);
  notice_column->setSpacing(design::space::kXs);
  notice_text_ = new QLabel(notice_card_);
  notice_text_->setObjectName(QStringLiteral("font_notice_text"));
  notice_text_->setWordWrap(true);
  design::style_notice_banner(*notice_text_);
  notice_column->addWidget(notice_text_);
  auto* notice_buttons = new QHBoxLayout();
  auto* find = new QPushButton(tr("Find Similar Font"), notice_card_);
  find->setObjectName(QStringLiteral("font_notice_find"));
  auto* ignore = new QPushButton(tr("Ignore"), notice_card_);
  ignore->setObjectName(QStringLiteral("font_notice_ignore"));
  notice_buttons->addWidget(find);
  notice_buttons->addWidget(ignore);
  notice_buttons->addStretch(1);
  notice_column->addLayout(notice_buttons);
  connect(find, &QPushButton::clicked, this, &PropertiesPanel::find_similar_font);
  connect(ignore, &QPushButton::clicked, this, &PropertiesPanel::ignore_font_notice);
  column->addWidget(notice_card_);
  notice_card_->hide();

  // 실행 취소 이력 (#347 — #334 최근 실행)
  auto* recent_title = new QLabel(tr("Recent Edits"), body);
  recent_title->setFont(design::font(design::TextRole::kBodyStrong, recent_title->font()));
  column->addWidget(recent_title);
  recent_ = new QListWidget(body);
  recent_->setObjectName(QStringLiteral("recent_edits"));
  recent_->setFrameShape(QFrame::NoFrame);
  recent_->setSelectionMode(QAbstractItemView::SingleSelection);
  recent_->setFocusPolicy(Qt::StrongFocus);
  recent_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  recent_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  recent_->installEventFilter(this);
  connect(recent_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
    const int page = item->data(Qt::UserRole).toInt();
    if (page >= 0) emit recent_activated(page);
  });
  connect(recent_, &QListWidget::itemDoubleClicked, this,
          [this](QListWidgetItem* item) { request_jump(item); });
  connect(recent_, &QListWidget::itemSelectionChanged, this, &PropertiesPanel::update_jump_button);
  column->addWidget(recent_);
  jump_ = new QPushButton(tr("Go Back to This Point"), body);
  jump_->setObjectName(QStringLiteral("recent_jump"));
  connect(jump_, &QPushButton::clicked, this, [this] {
    const auto selected = recent_->selectedItems();
    if (!selected.isEmpty()) request_jump(selected.front());
  });
  column->addWidget(jump_, 0, Qt::AlignLeft);
  column->addStretch(1);
  set_history({}, false, {});
  setMinimumWidth(200);
  set_document(std::nullopt);
  show_document();
}

QToolButton* PropertiesPanel::make_field(const char* object_name) {
  auto* button = new QToolButton(this);
  button->setObjectName(QLatin1String(object_name));
  button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  button->setPopupMode(QToolButton::InstantPopup);
  button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  button->setEnabled(false);
  return button;
}

void PropertiesPanel::set_actions(const QList<QAction*>& actions) {
  actions_ = actions;
  while (QLayoutItem* item = buttons_->takeAt(0)) {
    delete item->widget();
    delete item;
  }
  for (QAction* action : actions_) {
    auto* button = new QToolButton(this);
    button->setDefaultAction(action);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setAutoRaise(true);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (action->menu() != nullptr) button->setPopupMode(QToolButton::InstantPopup);
    if (!action->objectName().isEmpty())
      button->setObjectName(action->objectName() + QStringLiteral("_properties"));
    buttons_->addWidget(button);
  }
}

void PropertiesPanel::set_field_actions(QAction* font, QAction* size, QAction* color,
                                        QAction* align) {
  const auto bind = [](QToolButton* field, QAction* action) {
    if (action == nullptr) return;
    field->setMenu(action->menu());
    const auto sync = [field, action] {
      field->setEnabled(action->isEnabled());
      field->setToolTip(action->statusTip());
    };
    connect(action, &QAction::changed, field, sync);
    sync();
  };
  bind(font_, font);
  bind(size_, size);
  bind(color_, color);
  bind(paragraph_, align);
}

void PropertiesPanel::set_page(Page page) {
  page_ = page;
  stack_->setCurrentIndex(static_cast<int>(page));
  title_->setText(title());
}

QString PropertiesPanel::title() const {
  switch (page_) {
    case Page::kText:
      return tr("Text Properties");
    case Page::kImage:
      return tr("Image Properties");
    case Page::kAnnotation:
      return tr("Annotation Properties");
    case Page::kDocument:
      break;
  }
  return tr("Document Info");
}

void PropertiesPanel::show_text(const TextFieldValues& values) {
  font_->setText(values.font);
  size_->setText(values.size);
  color_->setText(values.color);
  color_->setIcon(design::color_swatch_icon(values.swatch));
  paragraph_->setText(or_dash(values.paragraph));
  set_page(Page::kText);
}

void PropertiesPanel::show_image(const ImageFieldValues& values) {
  image_ = values;
  filling_image_ = true;
  const double page_w = std::max(1.0, values.page.w);
  const double page_h = std::max(1.0, values.page.h);
  image_x_->setRange(-page_w, page_w);
  image_y_->setRange(-page_h, page_h);
  image_w_->setRange(0.1, page_w * 4);
  image_h_->setRange(0.1, page_h * 4);
  image_x_->setValue(values.rect.x);
  image_y_->setValue(values.rect.y);
  image_w_->setValue(values.rect.w);
  image_h_->setValue(values.rect.h);
  filling_image_ = false;
  for (QWidget* w : {static_cast<QWidget*>(image_x_), static_cast<QWidget*>(image_y_),
                     static_cast<QWidget*>(image_w_), static_cast<QWidget*>(image_h_),
                     static_cast<QWidget*>(aspect_lock_)})
    w->setEnabled(!values.locked);
  image_locked_->setVisible(values.locked);
  QString resolution = QStringLiteral("%1×%2 px").arg(values.pixel_width).arg(values.pixel_height);
  if (values.rect.w > 0 && values.pixel_width > 0)
    resolution +=
        QStringLiteral(" · %1 dpi").arg(std::lround(values.pixel_width / (values.rect.w / 72.0)));
  resolution_->setText(resolution);
  format_->setText(image_format_text(values.filter));
  set_page(Page::kImage);
}

bool PropertiesPanel::aspect_locked() const {
  return aspect_lock_->isChecked();
}

void PropertiesPanel::image_value_edited(QDoubleSpinBox* edited) {
  if (filling_image_ || image_.locked) return;
  onpdf::Rect rect{image_x_->value(), image_y_->value(), image_w_->value(), image_h_->value()};
  if (aspect_lock_->isChecked() && image_.rect.w > 0 && image_.rect.h > 0) {
    const double ratio = image_.rect.h / image_.rect.w;
    if (edited == image_w_) rect.h = rect.w * ratio;
    if (edited == image_h_) rect.w = rect.h / ratio;
  }
  // 명령이 끝나면 선택이 다시 채운다. 거절되면 다음 show_image 가 현재 값으로 되돌린다
  emit image_rect_edited(rect);
}

void PropertiesPanel::show_annotation(int page, const engine::AnnotationInfo& info,
                                      const AnnotationThread* thread) {
  kind_->setText(annotation_kind_text(info.kind));
  annot_page_->setText(tr("Page %1").arg(page + 1));
  author_->setText(or_dash(QString::fromStdString(info.author)));
  modified_->setText(or_dash(format_pdf_date(info.modified)));
  contents_->setText(or_dash(QString::fromStdString(info.contents)));
  if (info.freetext) {  // (#390)
    const engine::FreeTextStyle& s = *info.freetext;
    const QString fill = s.fill ? QColor(s.fill->r, s.fill->g, s.fill->b).name(QColor::HexRgb)
                                : tr("no fill");
    freetext_style_->setText(tr("%1 pt · border %2 pt · %3 · %4%")
                                 .arg(QString::number(s.font_size, 'g', 4))
                                 .arg(QString::number(s.border_width, 'g', 3))
                                 .arg(fill)
                                 .arg(std::lround(s.opacity * 100.0 / 255.0)));
  }
  annotation_form_->setRowVisible(freetext_style_, info.freetext.has_value());
  if (info.line) {  // (#391): 굵기 · 시작 → 끝 · 실선/점선
    const double width = info.border_width > 0.0f ? info.border_width : 1.0;
    line_style_->setText(tr("%1 pt · %2 → %3 · %4")
                             .arg(QString::number(width, 'g', 3))
                             .arg(line_ending_text(info.line->start))
                             .arg(line_ending_text(info.line->end))
                             .arg(info.line->dash.empty() ? tr("solid") : tr("dashed")));
  }
  annotation_form_->setRowVisible(line_style_, info.line.has_value());
  if (info.stamp) {  // (#392): 이름(없으면 종류) · 각도 · 불투명도
    const engine::StampInfo& st = *info.stamp;
    const QString name = !st.name.empty() ? QString::fromStdString(st.name)
                         : st.kind == engine::StampKind::kImage ? tr("Image")
                                                                 : tr("Text");
    stamp_style_->setText(tr("%1 · %2° · %3%")
                              .arg(name)
                              .arg(QString::number(st.angle, 'g', 4))
                              .arg(std::lround(st.opacity * 100.0 / 255.0)));
  }
  annotation_form_->setRowVisible(stamp_style_, info.stamp.has_value());
  shown_state_ = thread != nullptr ? thread->state : engine::ReviewState::kNone;
  replies_->setText(thread != nullptr ? QString::number(thread->reply_count())
                                      : or_dash(QString()));
  {
    const QScopedValueRollback guard(syncing_state_, true);
    review_state_->setCurrentIndex(review_state_->findData(static_cast<int>(shown_state_)));
  }
  set_page(Page::kAnnotation);
}

void PropertiesPanel::set_review_state_enabled(bool enabled, const QString& reason) {
  review_state_->setEnabled(enabled);
  review_state_->setToolTip(enabled ? QString() : reason);
}

void PropertiesPanel::set_document(const std::optional<DocumentFieldValues>& values) {
  while (document_form_->rowCount() > 0) document_form_->removeRow(0);
  no_document_->setVisible(!values.has_value());
  if (!values) return;
  const auto row = [this](const QString& name, const QString& value) {
    if (value.isEmpty()) return;  // 값이 없는 줄은 뺀다
    QLabel* label = selectable_label(document_);
    label->setText(value);
    document_form_->addRow(name, label);
  };
  row(tr("File"), values->file_name);
  row(tr("Pages"), QString::number(values->page_count));
  if (values->page_size.w > 0 && values->page_size.h > 0) {
    const auto mm = [](double pt) { return std::lround(pt * 25.4 / 72.0); };
    row(tr("Page size"),
        tr("%1 × %2 mm · %3")
            .arg(mm(values->page_size.w))
            .arg(mm(values->page_size.h))
            .arg(values->page_size.w > values->page_size.h ? tr("landscape") : tr("portrait")));
  }
  if (values->metadata.pdf_version > 0)
    row(tr("PDF version"), QStringLiteral("%1.%2")
                               .arg(values->metadata.pdf_version / 10)
                               .arg(values->metadata.pdf_version % 10));
  row(tr("Title"), QString::fromStdString(values->metadata.title));
  row(tr("Author"), QString::fromStdString(values->metadata.author));
  row(tr("Subject"), QString::fromStdString(values->metadata.subject));
  row(tr("Created with"), QString::fromStdString(values->metadata.creator));
  row(tr("PDF producer"), QString::fromStdString(values->metadata.producer));
  row(tr("Security"), values->security);
  if (values->signatures > 0)
    row(tr("Signatures"), tr("%n signature(s)", nullptr, values->signatures));
}

void PropertiesPanel::show_document() {
  set_page(Page::kDocument);
}

void PropertiesPanel::set_font_notice(const std::optional<FontNotice>& notice) {
  notice_card_->setVisible(notice.has_value());
  if (!notice) return;
  QStringList quoted;
  const QList<uint> codes = notice->missing.toUcs4();
  for (const uint code : codes) {
    const char32_t c = code;
    quoted << QStringLiteral("'%1'").arg(QString::fromUcs4(&c, 1));
  }
  const QString body =
      quoted.isEmpty()
          ? tr("Some characters are not in the font embedded in the document, so %1 was used "
               "instead. They may look slightly different.")
                .arg(notice->used_family)
          : tr("%1: %n character(s) not in the font embedded in the document, so %2 was used "
               "instead. They may look slightly different.",
               nullptr, static_cast<int>(codes.size()))
                .arg(quoted.join(QStringLiteral(", ")), notice->used_family);
  notice_text_->setText(QStringLiteral("<b>%1</b><br>%2")
                            .arg(tr("Font substituted").toHtmlEscaped(), body.toHtmlEscaped()));
}

void PropertiesPanel::set_history(const QList<HistoryRow>& rows, bool can_jump,
                                  const QString& blocked_reason) {
  constexpr int kPositionRole = Qt::UserRole + 1;
  const auto selected = recent_->selectedItems();
  const int keep = selected.isEmpty() ? -1 : selected.front()->data(kPositionRole).toInt();
  // 다시 만들어도 보던 자리를 지킨다 — clear() 는 스크롤을 맨 위로 돌린다
  const int scroll = recent_->verticalScrollBar()->value();
  can_jump_ = can_jump;
  blocked_reason_ = blocked_reason;
  const QSignalBlocker block(recent_);
  recent_->clear();
  current_position_ = 0;
  if (rows.isEmpty()) {
    auto* item = new QListWidgetItem(tr("No edits yet"), recent_);
    item->setFlags(Qt::NoItemFlags);
    item->setData(Qt::UserRole, -1);
    item->setData(kPositionRole, -1);
  }
  const QColor dim = recent_->palette().color(QPalette::PlaceholderText);
  for (const HistoryRow& row : rows) {
    // 색만으로 구분하지 않는다: 상태를 글로도 붙인다
    QString text = row.text;
    if (row.current) text += tr(" · now");
    if (row.redo) text += tr(" · can redo");
    if (row.saved) text += tr(" · saved");
    auto* item = new QListWidgetItem(text, recent_);
    item->setData(Qt::UserRole, row.page);
    item->setData(kPositionRole, row.position);
    if (row.current) {
      current_position_ = row.position;
      QFont bold = item->font();
      bold.setBold(true);
      item->setFont(bold);
    }
    if (row.redo) item->setForeground(dim);
    if (row.page >= 0) item->setToolTip(tr("Go to page %1").arg(row.page + 1));
    if (row.position == keep) item->setSelected(true);
  }
  const int shown = std::clamp(recent_->count(), 1, 8);  // 8줄까지 늘고 그 뒤 스크롤
  recent_->setFixedHeight(recent_->sizeHintForRow(0) * shown + 2 * recent_->frameWidth());
  recent_->doItemsLayout();  // 스크롤 범위를 새 줄로 맞춘 뒤에 되돌린다 (늦은 배치면 잘린다)
  recent_->verticalScrollBar()->setValue(scroll);
  if (const auto kept = recent_->selectedItems(); !kept.isEmpty())
    recent_->scrollToItem(kept.front(), QAbstractItemView::EnsureVisible);
  jump_->setVisible(!rows.isEmpty());
  update_jump_button();
}

void PropertiesPanel::set_jump_allowed(bool allowed, const QString& blocked_reason) {
  if (can_jump_ == allowed && blocked_reason_ == blocked_reason) return;
  can_jump_ = allowed;
  blocked_reason_ = blocked_reason;
  update_jump_button();
}

void PropertiesPanel::focus_history() {
  constexpr int kPositionRole = Qt::UserRole + 1;
  for (int i = 0; i < recent_->count(); ++i) {
    QListWidgetItem* item = recent_->item(i);
    if (item->data(kPositionRole).toInt() == current_position_ &&
        (item->flags() & Qt::ItemIsSelectable)) {
      recent_->setCurrentItem(item);
      item->setSelected(true);
      recent_->scrollToItem(item);
      break;
    }
  }
  recent_->setFocus(Qt::OtherFocusReason);
}

void PropertiesPanel::update_jump_button() {
  constexpr int kPositionRole = Qt::UserRole + 1;
  const auto selected = recent_->selectedItems();
  const int target = selected.isEmpty() ? -1 : selected.front()->data(kPositionRole).toInt();
  jump_->setText(target > current_position_ ? tr("Redo to This Point")
                                            : tr("Go Back to This Point"));
  const bool on = can_jump_ && target >= 0 && target != current_position_;
  jump_->setEnabled(on);
  jump_->setToolTip(!can_jump_                    ? blocked_reason_
                    : target < 0                  ? tr("Choose a point in the list")
                    : target == current_position_ ? tr("The document is already at this point")
                                                  : QString());
}

void PropertiesPanel::request_jump(QListWidgetItem* item) {
  constexpr int kPositionRole = Qt::UserRole + 1;
  if (item == nullptr || !can_jump_ || !(item->flags() & Qt::ItemIsEnabled)) return;
  const int position = item->data(kPositionRole).toInt();
  if (position < 0 || position == current_position_) return;
  emit history_jump_requested(position);
}

bool PropertiesPanel::eventFilter(QObject* watched, QEvent* event) {
  if (watched == recent_ && event->type() == QEvent::KeyPress) {
    const auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
      const auto selected = recent_->selectedItems();
      if (!selected.isEmpty()) request_jump(selected.front());
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

}  // namespace onpdf::app

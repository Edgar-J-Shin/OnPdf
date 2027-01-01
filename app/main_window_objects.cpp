// MainWindow 의 "고른 텍스트·이미지 다루기" (#331): 글꼴·정렬·스타일 복사, OnPdf 가 넣은 이미지의
// 교체·회전·순서·내보내기. 선택 막대·편집 메뉴·오른쪽 클릭 메뉴가 모두 여기로 온다.

#include "onpdf/core/platform/path.h"
#include "onpdf/edit/object_commands.h"
#include "onpdf/edit/text_box_commands.h"
#include "onpdf/edit/text_line_commands.h"

#include "annotation_cards.h"
#include "command_palette.h"
#include "document_view.h"
#include "edit_controller.h"
#include "font_popup.h"
#include "image_import.h"
#include "main_window.h"
#include "properties_panel.h"
#include "right_panel.h"
#include "selection_toolbar.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <algorithm>
#include <cmath>

namespace onpdf::app {
namespace {

using engine::ParagraphAlign;

constexpr ParagraphAlign kAligns[] = {ParagraphAlign::kLeft, ParagraphAlign::kCenter,
                                      ParagraphAlign::kRight, ParagraphAlign::kJustified};

bool same_rgb(const engine::Color& a, const engine::Color& b) {
  return a.r == b.r && a.g == b.g && a.b == b.b;
}

// 구간들의 글꼴·색이 하나가 아니다
bool runs_differ(const std::vector<engine::TextRunInfo>& runs) {
  return std::any_of(runs.begin(), runs.end(), [&](const engine::TextRunInfo& run) {
    return run.font_name != runs.front().font_name || !same_rgb(run.color, runs.front().color) ||
           std::abs(run.font_size - runs.front().font_size) > 0.01;
  });
}

}  // namespace

// ---------------------------------------------------------------- 메뉴

void MainWindow::build_object_menus(QMenu* edit) {
  const auto add = [this](QMenu* menu, const QString& text, const char* id, const QString& hint,
                          auto slot) {
    QAction* action = menu->addAction(text, this, slot);
    action->setObjectName(QLatin1String(id));
    action->setProperty(kPaletteHintProperty, hint);
    action->setEnabled(false);
    return action;
  };
  QMenu* text = edit->addMenu(tr("Te&xt"));
  text->menuAction()->setObjectName(QStringLiteral("text_menu"));
  text_font_action_ = add(text, tr("&Font..."), "text_font", tr("Change the font of selected text"),
                          [this] { show_font_popup(); });
  align_menu_ = text->addMenu(tr("&Align"));
  align_menu_->menuAction()->setObjectName(QStringLiteral("text_align"));
  auto* group = new QActionGroup(this);
  const QString names[] = {tr("Align &Left"), tr("Align &Center"), tr("Align &Right"),
                           tr("&Justify")};
  const char* ids[] = {"align_left", "align_center", "align_right", "align_justify"};
  for (int i = 0; i < 4; ++i) {
    const ParagraphAlign align = kAligns[i];
    align_actions_[i] = add(align_menu_, names[i], ids[i], tr("Align the selected text"),
                            [this, align] { align_selected_text(align); });
    align_actions_[i]->setCheckable(true);
    group->addAction(align_actions_[i]);
  }
  QMenu* image = edit->addMenu(tr("&Image"));
  image->menuAction()->setObjectName(QStringLiteral("image_menu"));
  replace_image_action_ =
      add(image, tr("Re&place Image..."), "replace_image",
          tr("Put another picture in the same place"), [this] { replace_selected_image(); });
  rotate_image_action_ =
      add(image, tr("Rotate Image &Right"), "rotate_image",
          tr("Turn the selected image 90° clockwise"), [this] { rotate_selected_image(); });
  image->addSeparator();
  image_front_action_ = add(image, tr("Bring to &Front"), "image_to_front",
                            tr("Place the image above everything else on the page"),
                            [this] { reorder_selected_image(engine::ObjectOrder::kToFront); });
  image_back_action_ = add(image, tr("Send to &Back"), "image_to_back",
                           tr("Place the image behind everything else on the page"),
                           [this] { reorder_selected_image(engine::ObjectOrder::kToBack); });
  image->addSeparator();
  export_image_action_ =
      add(image, tr("&Save Image As..."), "export_image",
          tr("Save the selected image as a separate file"), [this] { export_selected_image(); });
  // 선택 막대의 글꼴 ▾ (QWidget 이 든 메뉴라 메뉴 막대에는 달지 않는다 — macOS 네이티브 메뉴)
  font_popup_ = new FontPopup(this);
  connect(font_popup_, &QMenu::aboutToShow, this, [this] {
    ensure_font_catalog();
    refresh_font_popup();
  });
  connect(font_popup_, &FontPopup::font_picked, this,
          [this](const QString& family) { change_selected_font(family); });
  selection_font_action_ = new QAction(tr("Font"), this);
  selection_font_action_->setObjectName(QStringLiteral("selection_font"));
  selection_font_action_->setMenu(font_popup_);
}

void MainWindow::update_object_actions() {
  if (text_font_action_ == nullptr) return;
  const std::optional<TextTarget> text = text_target();
  const bool text_ok = text.has_value() && text_edits_allowed_;
  text_font_action_->setEnabled(text_ok);
  selection_font_action_->setEnabled(text_ok);
  const bool align_ok = text_ok && text->can_align;
  align_menu_->menuAction()->setEnabled(align_ok);
  align_menu_->menuAction()->setStatusTip(
      text_ok && !align_ok ? tr("A single line has no width to align to. Select a paragraph "
                                "(triple-click with the text tool)")
                           : QString());
  for (int i = 0; i < 4; ++i) {
    const bool supported =
        align_ok && (text->paragraph || kAligns[i] != ParagraphAlign::kJustified);
    align_actions_[i]->setEnabled(supported);
    align_actions_[i]->setStatusTip(align_ok && !supported
                                        ? tr("Only paragraphs of the document can be justified")
                                        : QString());
    align_actions_[i]->setChecked(align_ok && text->align == kAligns[i]);
  }

  const auto object = view_->selected_object();
  const bool image = object.has_value() && object->kind == engine::ObjectKind::kImage;
  const bool ours = image && !view_->selected_object_original();
  const bool signed_doc = session_->has_document() && session_->handle().info().signature_count > 0;
  const bool editable = ours && content_edits_allowed_;
  rotate_image_action_->setEnabled(editable);
  for (QAction* action : {replace_image_action_, image_front_action_, image_back_action_}) {
    action->setEnabled(editable && !signed_doc);  // 문서 바이트를 다시 쓴다
    action->setStatusTip(ours && signed_doc ? tr("Not available in a signed document") : QString());
  }
  const bool may_copy = session_->has_document() && session_->handle().info().permissions.extract;
  export_image_action_->setEnabled(image && may_copy);
  export_image_action_->setStatusTip(
      image && !may_copy ? tr("This document does not allow copying its content") : QString());
}

// ---------------------------------------------------------------- 텍스트

std::optional<MainWindow::TextTarget> MainWindow::text_target() const {
  if (view_->selected_annotation() || !session_->has_document()) return std::nullopt;
  TextTarget out;
  if (const auto line = view_->selected_line()) {
    if (!line->info.editable || session_->handle().info().signature_count > 0) return std::nullopt;
    out.page = line->page;
    out.key = line->info.id;
    out.existing_line = true;
    out.font_name = line->info.font_name;
    out.size = line->info.font_size;
    out.color = line->info.color;
    out.text = QString::fromStdString(line->info.text);
    out.runs = line->info.runs;
    out.mixed = line->info.mixed_fonts || line->info.mixed_colors;
    out.embedded = line->info.font_embedded && !line->info.font_type3;
    out.subset = line->info.font_subset;
    if (line->paragraph && line->info.paragraph != nullptr) {
      const engine::TextParagraphInfo& para = *line->info.paragraph;
      out.key = para.id;
      out.paragraph = out.can_align = true;
      out.align = para.alignment;
      out.color = para.color;
      out.text = QString::fromStdString(para.text);
      out.runs = para.runs;
      out.mixed = runs_differ(para.runs);
      if (para.font_size > 0) out.line_spacing = para.leading / para.font_size;
    }
  } else if (const auto box = view_->selected_text_box()) {
    out.page = box->page;
    out.key = box->box;
    out.font_name = box->font_name;
    out.size = box->font_size;
    out.color = box->color;
    out.text = QString::fromStdString(box->text);
    out.runs = box->style_runs();
    out.mixed = runs_differ(out.runs);
    out.paragraph = box->paragraph;
    // 구간을 지켜 고친 줄·원본 글꼴로 고친 줄은 한 줄이라 맞출 폭이 없다
    out.single_line = !box->paragraph && (box->runs.size() > 1 || box->original_font);
    out.can_align = box->paragraph || (!out.single_line && (box->lines > 1 || box->width > 0.0));
    out.align = box->align;
    // 우리가 넣은 글: 늘 임베딩·서브셋 (원본 글꼴로 고친 줄은 그 글꼴)
    if (box->original_font && !box->runs.empty()) out.subset = box->runs.front().font_subset;
    if (box->lines > 1) out.line_spacing = 1.2;  // OnPdf 상자의 배치 규칙 (text_layout)
  } else {
    return std::nullopt;
  }
  out.style = style_from_name(out.font_name);
  // 비임베딩 글꼴은 이름에 굵기가 없을 수 있어 구간이 잰 값을 먼저 쓴다
  if (out.existing_line && !out.runs.empty())
    out.style = {out.runs.front().weight, out.runs.front().italic};
  return out;
}

bool MainWindow::is_bundled_font(const std::string& base_font_name) const {
  return text_font_ != nullptr && base_font_name == text_font_->postscript_name();
}

bool MainWindow::fonts_ready(const std::string& base_font_name) {
  if (font_catalog_ != nullptr || is_bundled_font(base_font_name)) return true;
  ensure_font_catalog();
  show_transient(tr("Still finding fonts on this computer. Try again in a moment"));
  return false;
}

// 화면에 보일 패밀리 이름. 시스템 글꼴이면 그 이름, 아니면 BaseFont 에서 스타일을 뗀 것
QString MainWindow::font_family_of(const std::string& base_font_name) const {
  if (is_bundled_font(base_font_name)) return QString::fromStdString(text_font_->family_name());
  if (font_catalog_ != nullptr) {
    const auto found = font_catalog_->match(base_font_name, true, style_from_name(base_font_name));
    // 별칭(Helvetica → Arial)으로 찾은 것은 그 글꼴이 아니다
    if (!found.empty() && (found.front()->postscript == base_font_name ||
                           edit::FontCatalog::normalize_name(found.front()->family) ==
                               edit::FontCatalog::normalize_name(base_font_name)))
      return QString::fromStdString(found.front()->family);
  }
  QString name = QString::fromStdString(base_font_name);
  const qsizetype cut = name.indexOf(QLatin1Char(','));
  if (cut > 0) name.truncate(cut);
  const qsizetype dash = name.lastIndexOf(QLatin1Char('-'));
  if (dash > 0) name.truncate(dash);
  return name;
}

QString MainWindow::font_button_text(const TextTarget& target) const {
  for (const engine::TextRunInfo& run : target.runs)
    if (run.font_name != target.font_name) return tr("Mixed fonts");
  QString name = font_family_of(target.font_name);
  constexpr qsizetype kMaxLength = 18;  // 막대가 글꼴 이름으로 길어지지 않게
  if (name.size() > kMaxLength) name = name.left(kMaxLength - 1) + QChar(0x2026);
  return name.isEmpty() ? tr("Font") : name;
}

std::shared_ptr<const edit::FontFace> MainWindow::face_in_family(const QString& family,
                                                                 FontStyle style) {
  if (family.isEmpty()) return text_font_;
  if (font_catalog_ == nullptr) return nullptr;
  const std::string want = family.toStdString();
  const bool allow_cff = session_->handle().info().signature_count == 0;
  for (const edit::FontEntry* entry : font_catalog_->match(want, allow_cff, style)) {
    if (entry->family != want) continue;
    if (auto face = load_catalog_font(*entry)) return face;
  }
  // 이름 정규화가 패밀리 이름 자체를 바꾸는 글꼴 ("… MT" 등)
  for (const edit::FontEntry& entry : font_catalog_->entries()) {
    if (entry.family != want || (entry.cff && !allow_cff)) continue;
    if (auto face = load_catalog_font(entry)) return face;
  }
  return nullptr;
}

void MainWindow::refresh_font_popup() {
  const bool allow_cff =
      !session_->has_document() || session_->handle().info().signature_count == 0;
  QStringList families;
  if (font_catalog_ != nullptr) {
    for (const std::string& family : font_catalog_->families(allow_cff))
      families << QString::fromStdString(family);
    families.sort(Qt::CaseInsensitive);
  }
  font_popup_->set_fonts(
      text_font_ != nullptr ? QString::fromStdString(text_font_->family_name()) : QString(),
      families, font_catalog_ == nullptr);
  const auto target = text_target();
  if (!target || target->mixed) {
    font_popup_->set_current(QString());
  } else if (is_bundled_font(target->font_name)) {
    font_popup_->set_current(QStringLiteral(""));
  } else {
    font_popup_->set_current(font_family_of(target->font_name));
  }
}

void MainWindow::show_font_popup() {
  if (!text_font_action_->isEnabled()) return;
  // 선택 막대가 떠 있으면 그 아래, 아니면 문서 가운데 위
  QPoint at = view_->viewport()->mapToGlobal(
      QPoint(view_->viewport()->width() / 3, view_->viewport()->height() / 4));
  if (selection_toolbar_ != nullptr && selection_toolbar_->isVisible())
    at = selection_toolbar_->mapToGlobal(QPoint(0, selection_toolbar_->height()));
  font_popup_->popup(at);
}

bool MainWindow::face_covers(const edit::FontFace& face, const QString& text) {
  const std::u32string missing = face.missing(text.toUtf8().toStdString());
  if (missing.empty()) return true;
  QMessageBox box(QMessageBox::Warning, tr("Font"),
                  tr("%1 does not have these characters: %2\nThe font was not changed.")
                      .arg(QString::fromStdString(face.family_name()),
                           QString::fromStdU32String(missing.substr(0, 10))),
                  QMessageBox::Ok, this);
  box.setObjectName(QStringLiteral("font_missing_glyphs"));
  box.exec();
  return false;
}

bool MainWindow::change_selected_font(const QString& family) {
  const auto target = text_target();
  if (!target || !text_edits_allowed_) return false;
  const auto face = face_in_family(family, target->style);
  if (face == nullptr) {
    show_transient(tr("This font cannot be opened: %1").arg(family));
    return false;
  }
  if (!target->mixed && target->font_name == face->postscript_name()) return false;  // 이미 그 글꼴
  if (!face_covers(*face, target->text)) return false;
  return format_selected_text({face, std::nullopt}, std::nullopt, std::nullopt);
}

bool MainWindow::align_selected_text(ParagraphAlign align) {
  const auto target = text_target();
  if (!target || !target->can_align || !text_edits_allowed_) return false;
  if (!target->paragraph && align == ParagraphAlign::kJustified) return false;
  update_object_actions();  // 거절되면 체크 표시가 지금 값으로 남게
  if (target->align == align) return false;
  return format_selected_text({nullptr, align}, std::nullopt, std::nullopt);
}

// 고른 텍스트의 서식을 Command 하나로 바꾼다
bool MainWindow::format_selected_text(edit::TextRestyle restyle, std::optional<double> size,
                                      std::optional<engine::Color> color) {
  const auto target = text_target();
  if (!target || !text_edits_allowed_ || text_font_ == nullptr) return false;
  if (restyle.empty() && !size && !color) return false;
  if (target->paragraph)
    return run_paragraph_replace(target->page, target->key, std::nullopt, size, color, target->runs,
                                 target->text, false, false, std::move(restyle));
  if (!target->existing_line && !target->single_line)
    return replace_selected_text(std::nullopt, size, color, nullptr, std::move(restyle));
  // 한 줄: 정렬은 없다
  std::vector<std::shared_ptr<const edit::FontFace>> faces;
  bool keeps_runs = target->runs.size() > 1;
  if (const auto line = view_->selected_line()) {
    if (!confirm_mixed_line(line->info)) return false;
    keeps_runs = preserves_runs(line->info);
  }
  if (keeps_runs && restyle.face != nullptr) {
    faces.assign(target->runs.size(), restyle.face);
  } else if (keeps_runs) {
    RunFonts fonts = run_fonts_for(target->runs, target->text);
    if (!confirm_run_fonts(fonts.missing)) return false;
    faces = std::move(fonts.faces);
  }
  return run_line_replace(target->page, target->key, std::nullopt, size, color,
                          fallback_font_for(target->font_name, target->text), std::move(faces),
                          restyle.face);
}

bool MainWindow::copy_style() {
  if (view_->selected_annotation()) return copy_annotation_style();
  const auto target = text_target();
  if (!target) return false;
  ensure_font_catalog();  // 붙여 넣을 때 글꼴을 찾는다
  copied_text_style_ =
      CopiedTextStyle{target->font_name, target->style, target->size, target->color,
                      target->can_align ? std::optional(target->align) : std::nullopt};
  update_edit_actions();
  show_transient(tr("Copied the text style. Select other text and paste it"));
  return true;
}

bool MainWindow::paste_style() {
  if (view_->selected_annotation()) return paste_annotation_style();
  const auto target = text_target();
  if (!target || !copied_text_style_ || !text_edits_allowed_) return false;
  const CopiedTextStyle& style = *copied_text_style_;
  edit::TextRestyle restyle;
  bool font_skipped = false;
  if (target->mixed || target->font_name != style.font_name) {
    if (!fonts_ready(style.font_name)) return false;
    bool matched = false;
    auto face = fallback_font_for(style.font_name, target->text, style.style, &matched);
    if (matched) {
      restyle.face = std::move(face);
    } else {
      font_skipped = true;  // 이 컴퓨터에 없거나 글에 없는 글자가 있다 — 다른 글꼴로 바꾸지 않는다
    }
  }
  // 문서 줄의 양쪽 맞춤은 우리 상자에는 없다
  if (style.align && target->can_align && *style.align != target->align &&
      (target->paragraph || *style.align != ParagraphAlign::kJustified))
    restyle.align = style.align;
  std::optional<double> size;
  if (target->mixed || std::abs(target->size - style.size) >= 0.01) size = style.size;
  std::optional<engine::Color> color;
  if (target->mixed || !same_rgb(target->color, style.color)) color = style.color;
  const QString family = font_family_of(style.font_name);
  const bool changed = !restyle.empty() || size || color;
  if (changed && !format_selected_text(std::move(restyle), size, color)) return false;
  if (font_skipped) {
    show_transient(
        tr("The font was left unchanged because %1 cannot be used for this text").arg(family));
  } else if (!changed) {
    show_transient(tr("The text already has this style"));
  }
  return changed;
}

// ---------------------------------------------------------------- 이미지

std::optional<std::pair<int, std::string>> MainWindow::editable_image() const {
  const auto object = view_->selected_object();
  if (!object || object->kind != engine::ObjectKind::kImage || view_->selected_object_original() ||
      !content_edits_allowed_)
    return std::nullopt;
  return std::pair{object->page, object->box};
}

bool MainWindow::rotate_selected_image() {
  const auto image = editable_image();
  if (!image || !warn_signature_once()) return false;
  return edit_->run(std::make_shared<edit::RotateObjectCommand>(image->first, image->second));
}

bool MainWindow::reorder_selected_image(engine::ObjectOrder order) {
  const auto image = editable_image();
  if (!image || session_->handle().info().signature_count > 0) return false;
  auto command = std::make_shared<edit::ReorderObjectCommand>(image->first, image->second, order);
  tab_->pending_reorder = command;
  if (edit_->run(command)) return true;
  tab_->pending_reorder.reset();
  return false;
}

bool MainWindow::replace_selected_image(QString path) {
  const auto image = editable_image();
  if (!image || session_->handle().info().signature_count > 0) return false;
  if (path.isEmpty()) {
    const std::uint64_t document = tab_->document_generation;
    path = QFileDialog::getOpenFileName(
        this, tr("Replace Image"),
        start_dir(DirKind::kImage, QFileInfo(session_->path()).absolutePath()),
        image_file_filter());
    if (path.isEmpty() || document != tab_->document_generation) return false;
    remember_dir(DirKind::kImage, path);
  }
  return run_replace_image(image->first, image->second, path, false);
}

bool MainWindow::run_replace_image(int page, const std::string& id, const QString& path,
                                   bool force_pixels) {
  auto imported = import_image_file(path, force_pixels);
  if (!imported) {
    QMessageBox box(
        QMessageBox::Warning, tr("Replace Image"),
        tr("Cannot open this image: %1\n%2")
            .arg(QFileInfo(path).fileName(), QString::fromStdString(imported.error().message)),
        QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("image_open_failed"));
    box.exec();
    return false;
  }
  const bool jpeg = std::holds_alternative<engine::JpegBytes>(imported->spec.source);
  tab_->pending_replace = PendingReplace{page, id, path, jpeg};
  if (edit_->run(
          std::make_shared<edit::ReplaceImageCommand>(page, id, std::move(imported->spec.source))))
    return true;
  tab_->pending_replace.reset();
  return false;
}

void MainWindow::announce_object_edit() {
  tab_->pending_replace.reset();
  const auto reorder = tab_->pending_reorder.lock();
  if (reorder == nullptr) return;
  tab_->pending_reorder.reset();
  if (edit_->undo_command() == reorder && reorder->hidden())
    show_undo_notice(tr("The image is now completely hidden behind other content"), reorder);
}

bool MainWindow::object_edit_failed(onpdf::ErrorCode code, const QString& message) {
  if (tab_->pending_replace) {
    const PendingReplace pending = std::move(*tab_->pending_replace);
    tab_->pending_replace.reset();
    // PDFium 이 넣지 못한 JPEG(CMYK 등)은 디코딩해 픽셀로 다시 (이미지 추가와 같다)
    if (pending.jpeg && code == ErrorCode::kInvalidFormat &&
        run_replace_image(pending.page, pending.id, pending.path, true))
      return true;
    show_transient(tr("The image could not be replaced"));
    return true;
  }
  if (!tab_->pending_reorder.expired()) {
    const auto reorder = tab_->pending_reorder.lock();
    tab_->pending_reorder.reset();
    if (message == QLatin1String(engine::kOrderUnchanged)) {
      show_transient(reorder->order() == engine::ObjectOrder::kToBack
                         ? tr("The image is already at the back")
                         : tr("The image is already at the front"));
    } else {
      show_transient(tr("The order cannot be changed on this page"));
    }
    return true;
  }
  // 원본 이미지 (#463): 문서는 그대로다
  if (message == QLatin1String(engine::kImageClipped)) {
    show_transient(
        tr("This image shares a frame with other content, so it can only be placed inside it"));
    return true;
  }
  if (message.startsWith(QLatin1String(engine::kOriginalImageRefused))) {
    show_transient(tr("This image cannot be changed without affecting other content"));
    return true;
  }
  // 원본 글 옮기기 (#465): 문서는 그대로다
  if (message.startsWith(QLatin1String(engine::kOriginalTextRefused))) {
    const QString why = message.mid(static_cast<qsizetype>(engine::kOriginalTextRefused.size()));
    if (why == QLatin1String("clip")) {
      show_transient(
          tr("This text shares a frame with other content, so it can only be moved inside it"));
    } else if (why == QLatin1String("form")) {
      show_transient(tr("This text is part of a reusable block, so it cannot be moved"));
    } else {
      show_transient(tr("This text cannot be moved without affecting other content"));
    }
    return true;
  }
  return false;
}

void MainWindow::export_selected_image(const QString& path) {
  const auto object = view_->selected_object();
  if (!object || object->kind != engine::ObjectKind::kImage ||
      !session_->handle().info().permissions.extract)
    return;
  QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  const std::uint64_t document = tab_->document_generation;
  session_->handle().extract_image(
      object->page, object->box, engine::Priority::kHigh,
      [self, dispatcher, document, path](onpdf::Result<engine::ImageSource> result) {  // 워커
        if (!result && (result.error().code == ErrorCode::kCancelled ||
                        result.error().code == ErrorCode::kInvalidState))
          return;  // 문서가 닫혔다
        std::shared_ptr<const engine::ImageSource> image;
        if (result) image = std::make_shared<const engine::ImageSource>(std::move(*result));
        dispatcher->post_to(self, [document, path, image](MainWindow* window) {
          if (document != window->tab_->document_generation) return;
          if (image == nullptr) {
            window->show_transient(tr("This image cannot be saved as a file"));
          } else {
            window->save_exported_image(*image, path);
          }
        });
      });
}

void MainWindow::save_exported_image(const engine::ImageSource& image, QString path) {
  const QString suffix = image_source_suffix(image);
  if (path.isEmpty()) {
    if (QApplication::activeModalWidget() != nullptr) return;  // 그새 다른 창을 열었다
    const QFileInfo document(session_->path());
    const QString name = document.completeBaseName() + QStringLiteral("-image.") + suffix;
    path = QFileDialog::getSaveFileName(
        this, tr("Save Image As"),
        QDir(start_dir(DirKind::kImage, document.absolutePath())).filePath(name),
        suffix == QLatin1String("jpg") ? tr("JPEG images (*.jpg *.jpeg)")
                                       : tr("PNG images (*.png)"));
    if (path.isEmpty()) return;
    remember_dir(DirKind::kImage, path);
    // 내용과 다른 확장자를 적었으면 맞는 것을 붙인다. 그 이름의 파일이 있으면 다시 묻는다
    const QString typed = QFileInfo(path).suffix().toLower();
    if (typed != suffix && !(suffix == QLatin1String("jpg") && typed == QLatin1String("jpeg"))) {
      path += QLatin1Char('.') + suffix;
      if (QFileInfo::exists(path)) {
        QMessageBox box(
            QMessageBox::Question, tr("Save Image As"),
            tr("%1 already exists. Do you want to replace it?").arg(QFileInfo(path).fileName()),
            QMessageBox::NoButton, this);
        box.setObjectName(QStringLiteral("image_overwrite"));
        QPushButton* go = box.addButton(tr("Replace"), QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(tr("Cancel"), QMessageBox::RejectRole));
        box.exec();
        if (box.clickedButton() != go) return;
      }
    }
  }
  if (auto written = write_image_file(image, path); !written) {
    QMessageBox box(
        QMessageBox::Warning, tr("Save Image As"),
        tr("Cannot save the image: %1").arg(QString::fromStdString(written.error().message)),
        QMessageBox::Ok, this);
    box.setObjectName(QStringLiteral("image_save_failed"));
    box.exec();
    return;
  }
  show_transient(tr("Saved the image: %1").arg(QFileInfo(path).fileName()));
}

// ---------------------------------------------------------------- 오른쪽 자리 (#334)

PropertiesPanel* MainWindow::properties_panel() const noexcept {
  return right_panel_ != nullptr ? right_panel_->properties() : nullptr;
}

AnnotationCards* MainWindow::annotation_cards() const noexcept {
  return right_panel_ != nullptr ? right_panel_->cards() : nullptr;
}

void MainWindow::apply_right_panel() {
  if (right_panel_ == nullptr) return;
  const bool has = RightPanel::has_content(work_tab_);
  const bool on = has && right_visible_[static_cast<int>(work_tab_)];
  if (properties_action_ != nullptr) {
    properties_action_->setEnabled(has && session_->has_document() && !reading_mode_);
    properties_action_->setChecked(on);
    properties_action_->setStatusTip(
        has ? tr("Show annotations or the selection's properties on the right")
            : tr("The View and Pages tabs have no right panel"));
  }
  right_panel_->show_for(work_tab_);
  const bool visible = on && session_->has_document() && !reading_mode_;
  right_panel_->setVisible(visible);
  if (visible) {
    update_properties_panel();
    update_history();
  }
}

void MainWindow::update_history() {
  if (right_panel_ == nullptr) return;
  const EditController::History history = edit_->history();
  QList<HistoryRow> rows;
  const std::size_t now = history.position;
  for (std::size_t i = history.entries.size(); i-- > 0;) {
    const EditController::HistoryEntry& entry = history.entries[i];
    QString text = command_label(entry.id);
    if (entry.page >= 0) text = tr("%1 · p.%2").arg(text).arg(entry.page + 1);
    const std::size_t position = i + 1;
    rows.push_back({text, entry.page, static_cast<int>(position), position > now, position == now,
                    history.clean_position == position});
  }
  if (!rows.isEmpty()) {
    // 맨 아래 시작 줄: 위치 0. 상한·무효화로 잘렸으면 연 상태가 아니다
    rows.push_back({history.trimmed ? tr("Start of history") : tr("Opened document"), -1, 0, false,
                    now == 0, history.clean_position == std::size_t{0}});
  }
  right_panel_->properties()->set_history(rows, false, {});
  update_history_gate();
}

void MainWindow::update_history_gate() {
  if (right_panel_ == nullptr) return;
  const bool printing = document_in_use();
  QString reason;
  if (!session_->has_document())
    reason = tr("No document is open");
  else if (edit_->busy())
    reason = tr("Wait until the current edit finishes");
  else if (tab_->saving)
    reason = tr("Wait until saving finishes");
  else if (exporting_page_images())
    reason = tr("Wait until the export finishes");
  else if (printing)
    reason = tr("Wait until printing finishes");
  right_panel_->properties()->set_jump_allowed(reason.isEmpty(), reason);
}

void MainWindow::jump_history(int position) {
  const bool printing = document_in_use();
  if (position < 0 || tab_->saving || printing || !session_->has_document()) return;
  edit_->jump_to(static_cast<std::size_t>(position));
}

void MainWindow::show_undo_history() {
  if (!session_->has_document()) return;
  if (reading_mode_) set_work_tab(WorkTab::kEdit);  // 읽기 모드를 끝내고 편집 탭으로
  if (work_tab_ != WorkTab::kEdit) set_work_tab(WorkTab::kEdit);
  if (!right_visible_[static_cast<int>(WorkTab::kEdit)] && properties_action_->isEnabled())
    properties_action_->trigger();
  update_history();
  right_panel_->properties()->focus_history();
}

void MainWindow::update_document_info() {
  if (right_panel_ == nullptr) return;
  if (!session_->has_document()) {
    right_panel_->properties()->set_document(std::nullopt);
    return;
  }
  const engine::DocumentInfo& info = session_->handle().info();
  DocumentFieldValues values;
  values.file_name = QFileInfo(session_->path()).fileName();
  values.page_count = info.page_count;
  values.current_page = std::max(0, view_->current_page());
  if (values.current_page < static_cast<int>(info.page_sizes.size())) {
    const engine::PageSize size = info.page_sizes[static_cast<std::size_t>(values.current_page)];
    values.page_size = {size.width, size.height};
  }
  values.metadata = info.metadata;
  QStringList security;
  if (info.security.encrypted) {
    security << (info.security.requires_open_password ? tr("Password protected") : tr("Encrypted"));
    const engine::EditPermissions& p = info.permissions;
    if (!info.print.allowed) security << tr("printing not allowed");
    if (!p.extract) security << tr("copying not allowed");
    if (!p.modify_contents || !p.annotate || !p.assemble) security << tr("editing restricted");
  }
  values.security = security.join(QStringLiteral(" · "));
  values.signatures = info.signature_count;
  right_panel_->properties()->set_document(values);
}

TextFieldValues MainWindow::text_field_values(const TextTarget& target) const {
  TextFieldValues out;
  QString tag;
  if (!target.embedded)
    tag = tr("not embedded");
  else
    tag = target.subset ? tr("embedded, subset") : tr("embedded");
  out.font = target.mixed && font_button_text(target) == tr("Mixed fonts")
                 ? tr("Mixed fonts")
                 : QStringLiteral("%1 (%2)").arg(font_family_of(target.font_name), tag);
  out.size = QStringLiteral("%1 pt").arg(target.size, 0, 'g', 4);
  if (target.line_spacing > 0)
    out.size += QStringLiteral(" · %1%").arg(std::lround(target.line_spacing * 100.0));
  bool mixed_color = false;
  for (const engine::TextRunInfo& run : target.runs)
    mixed_color = mixed_color || run.color.r != target.color.r || run.color.g != target.color.g ||
                  run.color.b != target.color.b;
  out.swatch = target.color;
  out.color = mixed_color ? tr("Mixed colors")
                          : QStringLiteral("#%1%2%3")
                                .arg(target.color.r, 2, 16, QLatin1Char('0'))
                                .arg(target.color.g, 2, 16, QLatin1Char('0'))
                                .arg(target.color.b, 2, 16, QLatin1Char('0'))
                                .toUpper();
  if (target.can_align) {
    QString align;
    switch (target.align) {
      case ParagraphAlign::kLeft:
        align = tr("Left aligned");
        break;
      case ParagraphAlign::kCenter:
        align = tr("Centered");
        break;
      case ParagraphAlign::kRight:
        align = tr("Right aligned");
        break;
      case ParagraphAlign::kJustified:
        align = tr("Justified");
        break;
    }
    out.paragraph = target.paragraph ? tr("%1 · Reflow on").arg(align) : align;
  }
  return out;
}

void MainWindow::on_image_rect_edited(const onpdf::Rect& rect) {
  const auto object = view_->selected_object();
  if (!object || object->kind != engine::ObjectKind::kImage || view_->selected_object_locked()) {
    update_properties_panel();
    return;
  }
  const onpdf::Rect before = object->bbox;
  const bool same_size = std::abs(rect.w - before.w) < 0.05 && std::abs(rect.h - before.h) < 0.05;
  if (same_size) {
    on_text_move_requested(object->page, {object->box}, {rect.x - before.x, rect.y - before.y});
  } else {
    on_object_resize_requested(object->page, QString::fromStdString(object->box), before, rect);
  }
  // 바로 현재 값으로 되돌려 둔다 — 편집이 끝나면 다시 고른 이미지의 값으로 바뀐다
  update_properties_panel();
}

void MainWindow::find_similar_font() {
  if (!tab_->font_notice || selection_font_action_ == nullptr ||
      !selection_font_action_->isEnabled())
    return;
  // 원래 글꼴 이름의 첫 낱말 ("Helvetica Neue" → "Helvetica")
  QString query = tab_->font_notice->original_family.section(QLatin1Char(' '), 0, 0);
  font_popup_->set_query(query);
  QWidget* anchor =
      right_panel_->properties()->findChild<QWidget*>(QStringLiteral("font_notice_find"));
  const QPoint at = anchor != nullptr ? anchor->mapToGlobal(QPoint(0, anchor->height()))
                                      : view_->viewport()->mapToGlobal(QPoint(0, 0));
  font_popup_->popup(at);
}

}  // namespace onpdf::app

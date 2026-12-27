// MainWindow 의 도장 (#392): 주석 메뉴의 도장 ▾(표준 프리셋 5종·이미지…·최근 이미지·작성자 표시)와
// 회전 ▸, 도장 도구의 끌기 → AddAnnotationsCommand(텍스트 = edit 빌더 본문, 이미지 = 소스), 고른
// 도장의 회전·불투명도·색 → SetStampCommand. 이동·크기(비율 고정)는 다른 주석과 같은 경로(/Rect 만).
// 다른 프로그램 도장·소스 없는 이미지 도장은 옮기고·줄이고·지울 수만 있다 — 삭제 취소가 상태
// 토큰이라 서명 문서에서는 그 삭제도 막는다

#include "onpdf/edit/stamp_appearance.h"

#include "command_palette.h"
#include "design/components.h"
#include "document_view.h"
#include "edit_controller.h"
#include "image_import.h"
#include "main_window.h"
#include "settings.h"
#include <QActionGroup>
#include <QDate>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <algorithm>
#include <cmath>
#include <utility>
#include <variant>

namespace onpdf::app {

namespace {

constexpr int kStampImageMaxPx = 1024;             // 이미지 도장의 긴 변 상한 (파일 크기)
constexpr double kStampImagePageFraction = 0.25;  // 클릭으로 찍은 이미지 도장의 폭 = 쪽 폭 비율

// 프리셋 라벨·메뉴 글 (영어 원문 — 번역은 .ts). 라벨은 글꼴에 없는 글자가 있으면 규격 영어로 돌아간다
QString preset_label(std::string_view key) {
  if (key == "draft") return MainWindow::tr("DRAFT");
  if (key == "confidential") return MainWindow::tr("CONFIDENTIAL");
  if (key == "reviewed") return MainWindow::tr("REVIEWED");
  if (key == "final") return MainWindow::tr("FINAL");
  return MainWindow::tr("APPROVED");
}

QString preset_menu_text(std::string_view key) {
  if (key == "draft") return MainWindow::tr("&Draft");
  if (key == "confidential") return MainWindow::tr("&Confidential");
  if (key == "reviewed") return MainWindow::tr("&Reviewed");
  if (key == "final") return MainWindow::tr("&Final");
  return MainWindow::tr("&Approved");
}

// 긴 변이 kStampImageMaxPx 를 넘는 픽셀 이미지를 줄인다 (JPEG 바이트는 그대로 — 재압축하지 않는다)
void shrink_pixels(engine::ImagePixels& px) {
  const int longest = std::max(px.width, px.height);
  if (longest <= kStampImageMaxPx || px.width <= 0 || px.height <= 0) return;
  const QImage image(px.bgra.data(), px.width, px.height, px.width * 4, QImage::Format_ARGB32);
  const QImage scaled = image.scaled(QSize(kStampImageMaxPx, kStampImageMaxPx), Qt::KeepAspectRatio,
                                     Qt::SmoothTransformation)
                            .convertToFormat(QImage::Format_ARGB32);
  if (scaled.isNull()) return;
  engine::ImagePixels out;
  out.width = scaled.width();
  out.height = scaled.height();
  out.bgra.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
  for (int y = 0; y < out.height; ++y) {
    const std::size_t row = static_cast<std::size_t>(out.width) * 4;
    std::copy_n(scaled.constScanLine(y), row, out.bgra.data() + static_cast<std::size_t>(y) * row);
  }
  px = std::move(out);
}

double normalize_angle(double deg) {
  deg = std::fmod(deg, 360.0);
  if (deg > 180.0) deg -= 360.0;
  if (deg <= -180.0) deg += 360.0;
  if (std::abs(deg) < 1e-9) deg = 0.0;
  return deg;
}

}  // namespace

void MainWindow::build_stamp_menus(QMenu* annotate_menu) {
  stamp_menu_ = annotate_menu->addMenu(design::glyph_icon(design::Glyph::kStamp), tr("Stam&p"));
  stamp_menu_->setObjectName(QStringLiteral("stamp_menu"));
  stamp_menu_->menuAction()->setObjectName(QStringLiteral("stamp_menu"));
  stamp_menu_->menuAction()->setStatusTip(
      tr("Choose a stamp, then drag or click on the page to place it"));
  auto* presets = new QActionGroup(this);
  presets->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
  const auto& table = edit::stamp_presets();
  for (std::size_t i = 0; i < table.size(); ++i) {
    const edit::StampPreset& preset = table[i];
    QAction* a = presets->addAction(design::color_swatch_icon(preset.color),
                                    preset_menu_text(preset.key));
    a->setCheckable(true);
    a->setChecked(pending_stamp_.image_path.isEmpty() && pending_stamp_.preset_key == preset.key);
    a->setObjectName(QStringLiteral("stamp_preset_") +
                     QString::fromLatin1(preset.key.data(), static_cast<int>(preset.key.size())));
    a->setProperty(kPaletteHintProperty, tr("Text stamp \"%1\" — drag or click on the page")
                                             .arg(preset_label(preset.key)));
    const std::string key(preset.key);
    connect(a, &QAction::triggered, this, [this, key] { choose_stamp_preset(key); });
    stamp_menu_->addAction(a);
    stamp_preset_actions_[i] = a;
  }
  stamp_menu_->addSeparator();
  stamp_image_pick_action_ = stamp_menu_->addAction(tr("&Image…"));
  stamp_image_pick_action_->setObjectName(QStringLiteral("stamp_image_pick"));
  stamp_image_pick_action_->setStatusTip(tr("Choose an image file to use as a stamp"));
  connect(stamp_image_pick_action_, &QAction::triggered, this, [this] { choose_stamp_image({}); });
  stamp_recent_separator_ = stamp_menu_->addSeparator();
  stamp_with_author_action_ = stamp_menu_->addAction(tr("Include Author and &Date"));
  stamp_with_author_action_->setObjectName(QStringLiteral("stamp_with_author"));
  stamp_with_author_action_->setCheckable(true);
  stamp_with_author_action_->setChecked(stamp_with_author_);
  stamp_with_author_action_->setStatusTip(
      tr("Text stamps get a second line with the author name and today's date"));
  connect(stamp_with_author_action_, &QAction::toggled, this, [this](bool on) {
    stamp_with_author_ = on;
    settings_->set_stamp_with_author(on);
  });
  connect(stamp_menu_, &QMenu::aboutToShow, this, &MainWindow::refresh_stamp_menu);
  refresh_stamp_menu();
  // 회전 ▸: 고른 우리 도장에만 (update_edit_actions 가 켠다)
  stamp_rotate_menu_ = annotate_menu->addMenu(tr("Rotate Stam&p"));
  stamp_rotate_menu_->setObjectName(QStringLiteral("stamp_rotate"));
  stamp_rotate_menu_->menuAction()->setObjectName(QStringLiteral("stamp_rotate"));
  stamp_rotate_menu_->menuAction()->setEnabled(false);
  struct Entry {
    QString text;
    const char* id;
    double delta;
    bool reset;
  };
  const Entry entries[5] = {{tr("Rotate Left 15°"), "stamp_rotate_left15", 15.0, false},
                            {tr("Rotate Right 15°"), "stamp_rotate_right15", -15.0, false},
                            {tr("Rotate Left 90°"), "stamp_rotate_left90", 90.0, false},
                            {tr("Rotate Right 90°"), "stamp_rotate_right90", -90.0, false},
                            {tr("Reset Rotation"), "stamp_rotate_reset", 0.0, true}};
  for (int i = 0; i < 5; ++i) {
    const Entry& e = entries[i];
    QAction* a = stamp_rotate_menu_->addAction(e.text);
    a->setObjectName(QLatin1String(e.id));
    connect(a, &QAction::triggered, this,
            [this, delta = e.delta, reset = e.reset] { rotate_selected_stamp(delta, reset); });
    stamp_rotate_actions_[i] = a;
  }
}

void MainWindow::refresh_stamp_menu() {
  if (stamp_menu_ == nullptr) return;
  for (QAction* a : stamp_recent_actions_) {
    stamp_menu_->removeAction(a);
    a->deleteLater();
  }
  stamp_recent_actions_.clear();
  const QStringList recent = settings_->stamp_recent_images();
  for (int i = 0; i < recent.size(); ++i) {
    const QString& path = recent[i];
    auto* a = new QAction(QFileInfo(path).fileName(), stamp_menu_);
    a->setObjectName(QStringLiteral("stamp_recent_%1").arg(i));
    a->setToolTip(path);
    a->setStatusTip(tr("Image stamp from %1").arg(path));
    a->setCheckable(true);
    a->setChecked(pending_stamp_.image_path == path);
    connect(a, &QAction::triggered, this, [this, path] { choose_stamp_image(path); });
    stamp_menu_->insertAction(stamp_recent_separator_, a);
    stamp_recent_actions_.push_back(a);
  }
  for (QAction* a : stamp_preset_actions_) {
    if (a != nullptr)
      a->setChecked(pending_stamp_.image_path.isEmpty() &&
                    a->objectName() == QStringLiteral("stamp_preset_") +
                                           QString::fromStdString(pending_stamp_.preset_key));
  }
}

void MainWindow::choose_stamp_preset(const std::string& key) {
  pending_stamp_.preset_key = edit::stamp_preset(key) != nullptr ? key : std::string("approved");
  pending_stamp_.image_path.clear();
  refresh_stamp_menu();
  if (QAction* tool = tool_actions_[static_cast<int>(AnnotationTool::kStamp)];
      tool != nullptr && tool->isEnabled())
    tool->trigger();
}

void MainWindow::choose_stamp_image(const QString& path) {
  QString chosen = path;
  if (chosen.isEmpty()) {
    chosen = QFileDialog::getOpenFileName(
        this, tr("Stamp Image"),
        start_dir(DirKind::kImage, QFileInfo(session_.path()).absolutePath()), image_file_filter());
    if (chosen.isEmpty()) return;
    remember_dir(DirKind::kImage, chosen);
  }
  pending_stamp_.image_path = QFileInfo(chosen).absoluteFilePath();
  refresh_stamp_menu();
  if (QAction* tool = tool_actions_[static_cast<int>(AnnotationTool::kStamp)];
      tool != nullptr && tool->isEnabled())
    tool->trigger();
}

bool MainWindow::stamp_tool_active() const noexcept {
  return view_ != nullptr && view_->tool() == AnnotationTool::kStamp;
}

QString MainWindow::stamp_subtitle() const {
  if (!stamp_with_author_) return QString();
  const QString date = QLocale().toString(QDate::currentDate(), QLocale::ShortFormat);
  const QString author = QString::fromStdString(annotation_author());
  return author.isEmpty() ? date : author + QStringLiteral(" · ") + date;
}

QString MainWindow::stamp_change_block(const engine::AnnotationInfo& info) const {
  if (!info.stamp) return QString();
  if (!info.stamp->has_appearance) return tr("This stamp has no appearance to change");
  if (!info.stamp->ours)
    return tr("This stamp was made by another program; it can only be moved, resized or deleted");
  if (info.stamp->kind == engine::StampKind::kImage && !info.stamp->has_source)
    return tr("The image of this stamp cannot be read back, so it cannot be rotated or restyled");
  if (info.stamp->kind == engine::StampKind::kText && text_font_ == nullptr)
    return tr("The bundled font is missing, so text stamps cannot be changed");
  return QString();
}

bool MainWindow::stamp_delete_blocked(const engine::AnnotationInfo& info) const {
  // 다른 프로그램 도장·소스 없는 이미지 도장의 삭제 취소는 상태 토큰(문서 바이트) — 서명 문서는
  // 토큰을 뜰 수 없어 지우지 않는다
  if (!info.stamp || !session_.has_document()) return false;
  const bool snapshot_ok =
      info.stamp->ours &&
      (info.stamp->kind == engine::StampKind::kText || info.stamp->has_source);
  return !snapshot_ok && session_.handle().info().signature_count > 0;
}

void MainWindow::on_stamp_requested(int page, onpdf::Rect rect) {
  place_stamp(page, rect);
}

bool MainWindow::add_stamp_image_file(const QString& path, int page, onpdf::Rect rect) {
  if (!view_->has_document() || path.isEmpty()) return false;
  pending_stamp_.image_path = QFileInfo(path).absoluteFilePath();
  refresh_stamp_menu();
  return place_stamp(page, rect);
}

bool MainWindow::place_stamp(int page, onpdf::Rect rect) {
  if (!stamp_allowed_ || !view_->has_document()) return false;
  const auto& sizes = session_.handle().info().page_sizes;
  if (page < 0 || static_cast<std::size_t>(page) >= sizes.size()) return false;
  if (!warn_signature_once()) return false;
  const engine::PageSize size = sizes[static_cast<std::size_t>(page)];
  const bool click = rect.w < 4.0 || rect.h < 4.0;
  engine::AnnotationSpec spec;
  spec.kind = engine::AnnotationKind::kStamp;
  spec.flags = engine::kAnnotFlagPrint;
  spec.author = annotation_author();
  double w = 0.0, h = 0.0;
  if (!pending_stamp_.image_path.isEmpty()) {  // 이미지 도장
    const QString path = pending_stamp_.image_path;
    auto imported = import_image_file(path);
    if (!imported) {
      QMessageBox box(
          QMessageBox::Warning, tr("Stamp"),
          tr("Cannot open this image: %1\n%2")
              .arg(QFileInfo(path).fileName(), QString::fromStdString(imported.error().message)),
          QMessageBox::Ok, this);
      box.setObjectName(QStringLiteral("stamp_image_failed"));
      box.exec();
      return false;
    }
    engine::ImageSource source = std::move(imported->spec.source);
    int pw = imported->pixel_width, ph = imported->pixel_height;
    if (auto* px = std::get_if<engine::ImagePixels>(&source)) {
      shrink_pixels(*px);
      pw = px->width;
      ph = px->height;
    }
    if (pw <= 0 || ph <= 0) return false;
    const double aspect = static_cast<double>(ph) / static_cast<double>(pw);
    if (click) {
      w = size.width * kStampImagePageFraction;
      h = w * aspect;
    } else {  // 끈 사각형 안에 비율 맞춤
      w = rect.w;
      h = w * aspect;
      if (h > rect.h) {
        h = rect.h;
        w = h / aspect;
      }
    }
    if (w > size.width) {
      w = size.width;
      h = w * aspect;
    }
    if (h > size.height) {
      h = size.height;
      w = h / aspect;
    }
    spec.stamp_image = std::make_shared<const engine::ImageSource>(std::move(source));
    spec.stamp_image_px[0] = pw;
    spec.stamp_image_px[1] = ph;
    spec.color = {0, 0, 0, stamp_alpha_};
    spec.contents = QFileInfo(path).fileName().toStdString();
    settings_->add_stamp_recent_image(path);
    refresh_stamp_menu();
  } else {  // 텍스트 도장 (프리셋)
    if (text_font_ == nullptr) {
      show_transient(tr("The bundled font is missing, so text stamps cannot be made"));
      return false;
    }
    const edit::StampPreset* preset = edit::stamp_preset(pending_stamp_.preset_key);
    if (preset == nullptr) preset = edit::stamp_preset("approved");
    engine::StampTextStyle style;
    style.label = preset_label(preset->key).toStdString();
    style.subtitle = stamp_subtitle().toStdString();
    style.color = preset->color;
    style.name = std::string(preset->name);
    h = std::clamp(click ? edit::kStampDefaultHeightPt : rect.h, 8.0, size.height);
    auto natural = edit::text_stamp_natural_width(style, h, *text_font_);
    if (!natural) {  // 번역한 라벨의 글자가 글꼴에 없으면 규격 영어 라벨로
      style.label = std::string(preset->label);
      natural = edit::text_stamp_natural_width(style, h, *text_font_);
    }
    if (!natural) {
      style.subtitle.clear();  // 작성자 이름의 글자가 없으면 부제 없이
      natural = edit::text_stamp_natural_width(style, h, *text_font_);
    }
    if (!natural) {
      show_transient(tr("The stamp text has characters the bundled font cannot draw"));
      return false;
    }
    w = *natural;
    if (w > size.width) {  // 쪽보다 넓으면 비율대로 줄인다
      const double k = size.width / w;
      w = size.width;
      h *= k;
    }
    spec.stamp_text = style;
    spec.color = style.color;
    spec.color.a = stamp_alpha_;
    spec.contents = style.label;
  }
  spec.rect = {std::clamp(rect.x, 0.0, std::max(0.0, size.width - w)),
               std::clamp(rect.y, 0.0, std::max(0.0, size.height - h)), w, h};
  spec.stamp_base_width = w;
  spec.stamp_base_height = h;
  auto command = std::make_shared<edit::AddAnnotationsCommand>(
      std::vector<std::pair<int, engine::AnnotationSpec>>{{page, std::move(spec)}}, text_font_);
  if (!edit_->run(command)) return false;
  // 찍은 뒤에는 선택 도구로 돌아가 새 도장을 고른다 (바로 옮기거나 돌릴 수 있게)
  stamp_reselect_ = ReplyReselect{page, [command] {
                                    return command->items().empty()
                                               ? std::string()
                                               : command->items().front().second.id;
                                  }};
  tool_actions_[0]->setChecked(true);
  view_->set_tool(AnnotationTool::kSelect);
  return true;
}

bool MainWindow::set_selected_stamp(engine::StampUpdate update, const QString& message) {
  const auto selected = view_->selected_annotation();
  if (!selected || !selected->stamp) return false;
  if (!stamp_allowed_) {
    show_transient(tr("Stamps cannot be changed right now"));
    return true;
  }
  if (const QString block = stamp_change_block(*selected); !block.isEmpty()) {
    show_transient(block);
    return true;
  }
  if (!warn_signature_once()) return true;
  const std::shared_ptr<const edit::FontFace> face =
      selected->stamp->kind == engine::StampKind::kText ? text_font_ : nullptr;
  auto command = std::make_shared<edit::SetStampCommand>(view_->selected_annotation_page(),
                                                         selected->id, std::move(update), face);
  if (edit_->run(command)) {
    if (selected->id.starts_with('#'))
      stamp_reselect_ = ReplyReselect{view_->selected_annotation_page(),
                                      [command] { return command->annotation_id(); }};
    show_transient(message);
  }
  return true;
}

void MainWindow::rotate_selected_stamp(double delta_deg, bool reset) {
  const auto selected = view_->selected_annotation();
  if (!selected || !selected->stamp) return;
  engine::StampUpdate update;
  update.angle = reset ? 0.0 : normalize_angle(selected->stamp->angle + delta_deg);
  if (std::abs(*update.angle - selected->stamp->angle) < 1e-6) return;  // 같은 각도
  set_selected_stamp(std::move(update), tr("Rotated the stamp"));
}

}  // namespace onpdf::app

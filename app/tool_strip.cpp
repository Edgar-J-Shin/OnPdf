#include "tool_strip.h"

#include "main_window.h"  // MainWindow::tr — 팔레트 색 이름의 번역 문맥
#include "palette.h"
#include <QAction>
#include <QComboBox>
#include <QMenu>
#include <algorithm>

namespace onpdf::app {

namespace {
constexpr std::size_t index_of(AnnotationTool tool) {
  return static_cast<std::size_t>(tool);
}
constexpr int kSwatchesHiddenFrom = 4;
}  // namespace

design::Glyph tool_glyph(AnnotationTool tool) {
  using design::Glyph;
  switch (tool) {
    case AnnotationTool::kSelect:
      return Glyph::kSelect;
    case AnnotationTool::kHighlight:
      return Glyph::kHighlight;
    case AnnotationTool::kUnderline:
      return Glyph::kUnderline;
    case AnnotationTool::kStrikeOut:
      return Glyph::kStrikeOut;
    case AnnotationTool::kNote:
      return Glyph::kNote;
    case AnnotationTool::kPen:
      return Glyph::kPen;
    case AnnotationTool::kSquare:
      return Glyph::kRectangle;
    case AnnotationTool::kCircle:
      return Glyph::kEllipse;
    case AnnotationTool::kText:
      return Glyph::kText;
    case AnnotationTool::kImage:
      return Glyph::kImage;
    case AnnotationTool::kRedact:
      return Glyph::kRedact;
    case AnnotationTool::kEraser:
      return Glyph::kEraser;
    case AnnotationTool::kFreeText:
      return Glyph::kTextBox;
    case AnnotationTool::kTypewriter:
      return Glyph::kTypewriter;
    case AnnotationTool::kLine:
      return Glyph::kLine;
    case AnnotationTool::kArrow:
      return Glyph::kArrow;
    case AnnotationTool::kStamp:
      return Glyph::kStamp;
    case AnnotationTool::kSnapshot:
      return Glyph::kSnapshot;
  }
  return Glyph::kSelect;
}

ToolStrip::ToolStrip(const ToolStripActions& actions, QWidget* viewport)
    : FloatingBar(Surface::kLight, viewport) {
  using Variant = design::ShellButton::Variant;
  setObjectName(QStringLiteral("tool_strip"));
  setAccessibleName(tr("Tools"));
  QAction* select = actions.tools[index_of(AnnotationTool::kSelect)];
  const auto add_tool = [&](AnnotationTool tool, int hide_from = 0) {
    QAction* action = actions.tools[index_of(tool)];
    auto* button = new design::ShellButton(Variant::kTool, QString(), this);
    button->set_action(action);
    if (tool != AnnotationTool::kSelect) button->set_off_action(select);
    button->setObjectName(action->objectName() + QStringLiteral("_button"));
    tool_buttons_[index_of(tool)] = button;
    add_item(button, 0, hide_from, action);
  };
  add_tool(AnnotationTool::kSelect);
  add_tool(AnnotationTool::kHighlight);
  add_tool(AnnotationTool::kUnderline, 5);
  add_tool(AnnotationTool::kStrikeOut, 5);
  add_tool(AnnotationTool::kNote);
  // 텍스트 ▾: 텍스트 상자·타자기 (#390)
  auto* texts = new QMenu(tr("Text"), this);
  for (AnnotationTool tool : {AnnotationTool::kFreeText, AnnotationTool::kTypewriter})
    texts->addAction(actions.tools[index_of(tool)]);
  freetext_button_ = new design::ShellButton(Variant::kTool, tr("Text"), this);
  freetext_button_->setObjectName(QStringLiteral("freetext_button"));
  freetext_button_->setToolTip(tr("Text box"));
  freetext_button_->setAccessibleName(tr("Text box"));
  freetext_button_->setCheckable(true);
  freetext_button_->set_menu(texts);
  connect(freetext_button_, &QAbstractButton::clicked, this, [this] { refresh_items(); });
  connect(actions.tools[index_of(AnnotationTool::kFreeText)], &QAction::changed, this,
          &ToolStrip::refresh_items);
  tool_buttons_[index_of(AnnotationTool::kFreeText)] = freetext_button_;
  tool_buttons_[index_of(AnnotationTool::kTypewriter)] = freetext_button_;
  add_item(freetext_button_, 0, 4, texts->menuAction());
  // 도형 ▾: 사각형·원
  auto* shapes = new QMenu(tr("Shapes"), this);
  for (AnnotationTool tool : {AnnotationTool::kSquare, AnnotationTool::kCircle})
    shapes->addAction(actions.tools[index_of(tool)]);
  shape_button_ = new design::ShellButton(Variant::kTool, tr("Shapes"), this);
  shape_button_->setObjectName(QStringLiteral("shapes_button"));
  shape_button_->setToolTip(tr("Shapes"));
  shape_button_->setAccessibleName(tr("Shapes"));
  shape_button_->setCheckable(true);
  shape_button_->set_menu(shapes);
  // 누르면 목록만 편다 — 켜짐은 도구를 따른다
  connect(shape_button_, &QAbstractButton::clicked, this, [this] { refresh_items(); });
  connect(actions.tools[index_of(AnnotationTool::kSquare)], &QAction::changed, this,
          &ToolStrip::refresh_items);
  tool_buttons_[index_of(AnnotationTool::kSquare)] = shape_button_;
  tool_buttons_[index_of(AnnotationTool::kCircle)] = shape_button_;
  add_item(shape_button_, 0, 5, shapes->menuAction());
  // 선 ▾: 선·화살표 (#391)
  auto* lines = new QMenu(tr("Lines"), this);
  for (AnnotationTool tool : {AnnotationTool::kLine, AnnotationTool::kArrow})
    lines->addAction(actions.tools[index_of(tool)]);
  line_button_ = new design::ShellButton(Variant::kTool, tr("Line"), this);
  line_button_->setObjectName(QStringLiteral("line_button"));
  line_button_->setToolTip(tr("Line or arrow"));
  line_button_->setAccessibleName(tr("Line or arrow"));
  line_button_->setCheckable(true);
  line_button_->set_menu(lines);
  connect(line_button_, &QAbstractButton::clicked, this, [this] { refresh_items(); });
  connect(actions.tools[index_of(AnnotationTool::kLine)], &QAction::changed, this,
          &ToolStrip::refresh_items);
  tool_buttons_[index_of(AnnotationTool::kLine)] = line_button_;
  tool_buttons_[index_of(AnnotationTool::kArrow)] = line_button_;
  add_item(line_button_, 0, 5, lines->menuAction());
  // 도장 ▾ (#392): 메뉴는 MainWindow 의 도장 메뉴(프리셋·이미지·최근) — 고르면 도장 도구가 켜진다
  QAction* stamp_action = actions.tools[index_of(AnnotationTool::kStamp)];
  stamp_button_ = new design::ShellButton(Variant::kTool, tr("Stamp"), this);
  stamp_button_->setObjectName(QStringLiteral("stamp_button"));
  stamp_button_->setToolTip(tr("Stamp"));
  stamp_button_->setAccessibleName(tr("Stamp"));
  stamp_button_->setCheckable(true);
  if (actions.stamp != nullptr) stamp_button_->set_menu(actions.stamp);
  connect(stamp_button_, &QAbstractButton::clicked, this, [this] { refresh_items(); });
  connect(stamp_action, &QAction::changed, this, &ToolStrip::refresh_items);
  tool_buttons_[index_of(AnnotationTool::kStamp)] = stamp_button_;
  add_item(stamp_button_, 0, 5,
           actions.stamp != nullptr ? actions.stamp->menuAction() : stamp_action);
  add_tool(AnnotationTool::kPen);
  add_tool(AnnotationTool::kEraser);
  add_tool(AnnotationTool::kText);
  add_tool(AnnotationTool::kImage);
  add_tool(AnnotationTool::kRedact);
  apply_button_ = new design::ShellButton(Variant::kTool, QString(), this);
  apply_button_->set_action(actions.apply_redactions);
  apply_button_->setObjectName(QStringLiteral("apply_redactions_button"));
  add_item(apply_button_, 0, 3, actions.apply_redactions);

  for (int i = 0; i < kSwatchCount; ++i) {
    const engine::Color color = kPalette[i];
    auto* button = new design::ShellButton(Variant::kTool, QString(), this);
    button->setObjectName(QStringLiteral("swatch_%1").arg(i));
    button->setCheckable(true);
    button->set_swatch(color);
    button->setToolTip(MainWindow::tr(kPaletteNames[i]));
    button->setAccessibleName(MainWindow::tr(kPaletteNames[i]));
    connect(button, &QAbstractButton::clicked, this, [this, color] {
      refresh_colors();  // 스스로 뒤집힌 켜짐을 되돌린다 — 색이 실제로 바뀌면 set_colors 가 온다
      emit color_picked(color);
    });
    swatches_[static_cast<std::size_t>(i)] = button;
    add_item(button, 1, kSwatchesHiddenFrom);
  }
  const auto add_menu = [&](QMenu* menu, const char* name, const QString& tip, int hide_from) {
    auto* button = new design::ShellButton(Variant::kTool, QString(), this);
    button->setObjectName(QLatin1String(name));
    button->setToolTip(tip);
    button->setAccessibleName(tip);
    button->set_menu(menu);
    add_item(button, 1, hide_from, hide_from > 0 ? menu->menuAction() : nullptr);
    return button;
  };
  color_button_ =
      add_menu(actions.color, "annotation_color", MainWindow::tr("Annotation color"), 0);
  width_button_ =
      add_menu(actions.width, "annotation_width", MainWindow::tr("Line width (shapes and pen)"), 3);
  width_button_->set_glyph(design::Glyph::kLineWidth);
  opacity_button_ = add_menu(actions.opacity, "annotation_opacity", MainWindow::tr("Opacity"), 2);
  opacity_button_->set_glyph(design::Glyph::kOpacity);
  text_size_combo_ = new QComboBox(this);
  text_size_combo_->setObjectName(QStringLiteral("text_size"));
  text_size_combo_->setToolTip(MainWindow::tr("Text size"));
  text_size_combo_->setCursor(Qt::ArrowCursor);
  add_item(text_size_combo_, 1);
  refresh_items();
  refresh_colors();
  level_changed(0);
  hide();
}

bool ToolStrip::offers(Mode mode, AnnotationTool tool) {
  switch (tool) {
    case AnnotationTool::kSelect:
      return mode != Mode::kNone;
    case AnnotationTool::kText:
    case AnnotationTool::kImage:
    case AnnotationTool::kRedact:
      return mode == Mode::kEdit;
    case AnnotationTool::kSnapshot:  // 보기 도구 (#395): 어느 탭에서도 남고 도구 줄 버튼은 없다
      return true;
    default:
      return mode == Mode::kAnnotate;
  }
}

void ToolStrip::set_mode(Mode mode) {
  if (mode_ == mode) return;
  mode_ = mode;
  refresh_items();
  refresh_colors();
}

void ToolStrip::set_tool(AnnotationTool tool) {
  if (tool_ == tool) return;
  tool_ = tool;
  refresh_items();
}

void ToolStrip::refresh_items() {
  const bool annotate = mode_ == Mode::kAnnotate;
  for (int i = 0; i < kAnnotationToolCount; ++i)
    set_present(tool_buttons_[static_cast<std::size_t>(i)],
                offers(mode_, static_cast<AnnotationTool>(i)));
  set_present(apply_button_, mode_ == Mode::kEdit);
  for (design::ShellButton* b : swatches_) set_present(b, annotate);
  set_present(width_button_, annotate);
  set_present(opacity_button_, annotate);
  const bool freetext = tool_ == AnnotationTool::kFreeText || tool_ == AnnotationTool::kTypewriter;
  set_present(text_size_combo_, (mode_ == Mode::kEdit && tool_ == AnnotationTool::kText) ||
                                    (annotate && freetext));
  const bool shape = tool_ == AnnotationTool::kSquare || tool_ == AnnotationTool::kCircle;
  shape_button_->setChecked(shape);
  if (level() >= 1) shape_button_->set_glyph(tool_glyph(shape ? tool_ : AnnotationTool::kSquare));
  shape_button_->setEnabled(shape_button_->menu()->actions().first()->isEnabled());
  freetext_button_->setChecked(freetext);
  if (level() >= 1)
    freetext_button_->set_glyph(tool_glyph(freetext ? tool_ : AnnotationTool::kFreeText));
  freetext_button_->setEnabled(freetext_button_->menu()->actions().first()->isEnabled());
  const bool line = is_line_tool(tool_);  // (#391)
  line_button_->setChecked(line);
  if (level() >= 1) line_button_->set_glyph(tool_glyph(line ? tool_ : AnnotationTool::kLine));
  line_button_->setEnabled(line_button_->menu()->actions().first()->isEnabled());
  const bool stamp = tool_ == AnnotationTool::kStamp;  // (#392)
  stamp_button_->setChecked(stamp);
  stamp_button_->setEnabled(stamp_action_enabled());
}

bool ToolStrip::stamp_action_enabled() const {
  // 도장 메뉴(= 도구 동작)의 켜짐을 따른다 — 프리셋 항목은 글꼴 유무로 따로 꺼진다
  if (stamp_button_ == nullptr || stamp_button_->menu() == nullptr) return true;
  return stamp_button_->menu()->menuAction()->isEnabled();
}

void ToolStrip::set_colors(engine::Color annotation, engine::Color text) {
  annotation_color_ = annotation;
  text_color_ = text;
  refresh_colors();
}

void ToolStrip::set_color_enabled(bool enabled) {
  for (design::ShellButton* b : swatches_) b->setEnabled(enabled);
  color_button_->setEnabled(enabled);
}

void ToolStrip::refresh_colors() {
  const engine::Color color = mode_ == Mode::kEdit ? text_color_ : annotation_color_;
  bool listed = false;
  for (int i = 0; i < kSwatchCount; ++i) {
    const bool match =
        kPalette[i].r == color.r && kPalette[i].g == color.g && kPalette[i].b == color.b;
    swatches_[static_cast<std::size_t>(i)]->setChecked(match);
    listed = listed || match;
  }
  // 네 동그라미가 지금 색을 보여 주면 ▾ 만, 아니면 ▾ 앞에 지금 색
  const bool shown = mode_ == Mode::kAnnotate && level() < kSwatchesHiddenFrom;
  color_button_->set_swatch(listed && shown ? std::nullopt : std::optional(color));
}

design::ShellButton* ToolStrip::tool_button(AnnotationTool tool) const {
  design::ShellButton* button = tool_buttons_[index_of(tool)];
  return present(button) ? button : nullptr;
}

void ToolStrip::level_changed(int level) {
  // 시안대로 이름만 보이다가 1단계부터 이름 대신 아이콘
  const bool icons = level >= 1;
  const auto show = [icons](design::ShellButton* button, design::Glyph glyph) {
    if (button == nullptr) return;  // 도구 줄에 없는 도구 (스냅숏 #395)
    button->set_glyph(icons ? std::optional(glyph) : std::nullopt);
    button->set_icon_only(icons);
  };
  for (int i = 0; i < kAnnotationToolCount; ++i)
    show(tool_buttons_[static_cast<std::size_t>(i)], tool_glyph(static_cast<AnnotationTool>(i)));
  show(shape_button_,
       tool_glyph(tool_ == AnnotationTool::kCircle ? tool_ : AnnotationTool::kSquare));
  show(freetext_button_,
       tool_glyph(tool_ == AnnotationTool::kTypewriter ? tool_ : AnnotationTool::kFreeText));
  show(line_button_, tool_glyph(tool_ == AnnotationTool::kArrow ? tool_ : AnnotationTool::kLine));
  show(stamp_button_, design::Glyph::kStamp);
  show(apply_button_, design::Glyph::kApplyRedaction);
  refresh_colors();
}

}  // namespace onpdf::app

// MainWindow 의 "문서 위 텍스트 편집기" (#342): 줄·문단·OnPdf 상자 수정의 입구(begin_text_edit)·
// 확정 한 곳(commit_text_edit)·정리(settle_inline_edit). 편집기는 문서 뷰포트 위에 뜨고 확정은
// 지금까지의 Command(ReplaceTextLine·ReplaceParagraph·ReplaceTextBox)를 그대로 쓴다. 회전 쪽·세로
// 글은 모달 입력 창(edit_text_modal)

#include "onpdf/edit/annotation_commands.h"
#include "onpdf/edit/freetext_appearance.h"
#include "onpdf/edit/paragraph_layout.h"
#include "onpdf/edit/text_layout.h"

#include "annotation_dialog.h"
#include "design/platform.h"
#include "document_view.h"
#include "edit_controller.h"
#include "inline_text_editor.h"
#include "main_window.h"
#include "ui_dispatcher.h"
#include <QApplication>
#include <QEventLoop>
#include <QMessageBox>
#include <QPointer>
#include <QScopedValueRollback>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>
#include <algorithm>
#include <map>
#include <set>

namespace onpdf::app {

namespace {
constexpr int kRefreshMs = 100;  // 입력 뒤 밑줄·폭 요청을 모으는 시간

QString empty_text_hint() {
  return MainWindow::tr("To delete the text, select it and press Delete");
}
}  // namespace

InlineTextEditor* MainWindow::inline_editor() const {
  return view_->inline_editor();
}

// ---- 입구 ----

void MainWindow::begin_text_edit(TextEditTarget target) {
  const bool freetext = target.kind == TextEditTarget::Kind::kFreeText;  // (#390)
  if ((freetext ? !freetext_allowed_ : !text_edits_allowed_) || text_font_ == nullptr) return;
  if (freetext && !target.freetext) return;
  if (settle_inline_edit() == InlineSettle::kBlocked) return;  // 앞 편집기가 아직 열려 있다
  // 두 번 클릭 자리 (대상 안일 때만 — 수정 요청이 아니었던 클릭이 남아 있을 수 있다)
  std::optional<onpdf::Point> caret;
  if (const auto click = view_->take_edit_click(); click && click->first == target.page) {
    const onpdf::Rect r = target.bbox;
    const onpdf::Rect grown{r.x - 2.0, r.y - 2.0, r.w + 4.0, r.h + 4.0};
    if (grown.contains(click->second)) caret = click->second;
  }
  if (!target.upright) {  // 회전 쪽·세로 글: 편집기를 화면 방향으로 돌릴 수 없다
    edit_text_modal(target);
    return;
  }
  if (edit_->busy()) {
    show_transient(tr("Applying edits. Try again in a moment"));
    return;
  }
  const QString text = QString::fromStdString(target.text);
  // 줄 나누기 모델
  std::shared_ptr<InlineEditModel> model;
  switch (target.kind) {
    case TextEditTarget::Kind::kLine: {
      double baseline = target.bbox.h * 0.8;
      if (!target.runs.empty()) {
        const double b = target.runs.front().baseline_origin.y - target.bbox.y;
        if (b > 0.0 && b <= target.bbox.h + 1.0) baseline = b;
      }
      model = std::make_shared<InlineEditModel>(InlineEditModel::single(baseline));
      break;
    }
    case TextEditTarget::Kind::kParagraph: {
      engine::TextParagraphInfo info;
      if (target.paragraph != nullptr) {
        info = *target.paragraph;
      } else if (target.box) {  // 문단으로 고친 상자: 기하는 워커에서 받는다 (그동안 근사)
        info.runs = target.runs;
        info.width = target.box->width > 0.0 ? target.box->width : target.bbox.w;
        info.alignment = target.box->align;
        info.font_size = target.box->font_size;
        info.leading = target.box->font_size * 1.2;
      }
      model = std::make_shared<InlineEditModel>(InlineEditModel::paragraph(
          info, target.bbox, run_fonts_for(target.runs, text).faces, text_font_));
      break;
    }
    case TextEditTarget::Kind::kBox: {
      const auto& box = *target.box;
      const auto face = fallback_font_for(box.font_name, text);
      // 원본 글꼴·구간 상자는 한 줄 — 나누지 않는다
      if (!target.multiline())
        model = std::make_shared<InlineEditModel>(InlineEditModel::single(box.font_size * 0.9));
      else
        model = std::make_shared<InlineEditModel>(
            InlineEditModel::box(face, box.font_size, 1.2, box.width, box.align));
      break;
    }
    case TextEditTarget::Kind::kFreeText: {  // 텍스트 상자 주석 (#390)
      const engine::FreeTextStyle& style = *target.freetext;
      const auto face = freetext_face_for(target.id, style, text);
      const double inset = edit::freetext_inset(style);
      if (target.typewriter) {
        // 타자기: 글에 맞는 상자 — 비어 있으면 한 줄 높이에 입력할 자리를 넉넉히
        if (target.id.empty() || target.bbox.w < 1.0) {
          onpdf::Rect r = edit::typewriter_rect(style, {target.bbox.x, target.bbox.y},
                                                target.text, *face);
          r.w = std::max(r.w, 120.0);
          target.bbox = r;
        }
        model = std::make_shared<InlineEditModel>(InlineEditModel::single(inset + style.font_size * 0.88));
      } else {
        model = std::make_shared<InlineEditModel>(
            InlineEditModel::box(face, style.font_size, edit::kFreeTextLineSpacing,
                                 std::max(0.0, target.bbox.w - 2.0 * inset),
                                 edit::to_paragraph_align(style.align)));
      }
      // 편집기는 글 영역(테두리·여백 안쪽)에 맞춘다
      target.bbox = {target.bbox.x + inset, target.bbox.y + inset,
                     std::max(1.0, target.bbox.w - 2.0 * inset),
                     std::max(1.0, target.bbox.h - 2.0 * inset)};
      break;
    }
  }
  auto* editor =
      new InlineTextEditor(target.page, target.bbox, model, target.multiline(), view_->viewport());
  editor->set_content(text, editor_spans(target));
  auto* refresh = new QTimer(editor);
  refresh->setSingleShot(true);
  refresh->setInterval(kRefreshMs);
  connect(refresh, &QTimer::timeout, this, &MainWindow::refresh_inline_edit);
  connect(editor, &InlineTextEditor::content_changed, refresh, qOverload<>(&QTimer::start));
  connect(editor, &InlineTextEditor::commit_requested, this, &MainWindow::apply_inline_commit);
  connect(editor, &InlineTextEditor::cancelled, this, [this] {
    end_inline_edit();
    show_transient(QString());
  });
  tab_->inline_edit = InlineEditSession{
      std::move(target), model,  editor, ++inline_edit_serial_, tab_->document_generation,
      tab_->edit_generation,  refresh, {}, {}};
  view_->open_inline_editor(editor);
  if (caret)
    editor->set_cursor_position(editor->position_at(*caret));
  else
    editor->text_edit()->moveCursor(QTextCursor::End);
  if (model->mode() == InlineEditModel::Mode::kParagraph) {
    request_glyph_tables(model->initial_query());
    if (tab_->inline_edit->target.paragraph == nullptr) request_inline_paragraph();
  }
  refresh_inline_edit();
  statusBar()->showMessage(
      tr("Esc to cancel · %1 to apply")
          .arg(design::shortcut_text(QKeySequence(Qt::CTRL | Qt::Key_Return))));
}

std::vector<InlineTextEditor::Span> MainWindow::editor_spans(const TextEditTarget& target) {
  const auto format_for = [this](const engine::TextRunInfo& run,
                                 const std::shared_ptr<const edit::FontFace>& face, double size) {
    QTextCharFormat format;
    QFont font(editor_font_family(face));
    font.setWeight(static_cast<QFont::Weight>(std::clamp(run.weight, 100, 900)));
    font.setItalic(run.italic);
    format.setFont(font);
    // 문서의 글자 색 (모양 테마가 아니다)
    format.setForeground(QColor(run.color.r, run.color.g, run.color.b));
    format.setProperty(InlineTextEditor::kPointSizeProperty, size > 0.0 ? size : 12.0);
    return format;
  };
  std::vector<InlineTextEditor::Span> spans;
  const QString text = QString::fromStdString(target.text);
  if (target.kind == TextEditTarget::Kind::kFreeText && target.freetext) {  // (#390)
    const engine::FreeTextStyle& style = *target.freetext;
    engine::TextRunInfo run;
    run.font_name = style.font_name;
    run.font_size = style.font_size;
    run.color = style.text_color;
    spans.push_back(
        {static_cast<int>(text.size()),
         format_for(run, freetext_face_for(target.id, style, text), style.font_size)});
    return spans;
  }
  if (target.kind == TextEditTarget::Kind::kBox && target.runs.size() <= 1) {
    const auto& box = *target.box;
    engine::TextRunInfo run;
    run.font_name = box.font_name;
    run.font_size = box.font_size;
    run.color = box.color;
    const FontStyle style = style_from_name(box.font_name);
    run.weight = style.weight;
    run.italic = style.italic;
    spans.push_back({static_cast<int>(text.size()),
                     format_for(run, fallback_font_for(box.font_name, text), box.font_size)});
    return spans;
  }
  if (target.runs.empty()) return spans;
  const RunFonts fonts = run_fonts_for(target.runs, text);
  // 구간 글 (구간 사이 간격 공백 포함) — 이어 붙인 길이가 글과 다르면 편집기가 첫 서식 하나로 쓴다
  for (const auto& piece : edit::style_paragraph_text(target.runs, std::nullopt)) {
    const auto& run = target.runs[static_cast<std::size_t>(piece.source)];
    const auto face = static_cast<std::size_t>(piece.source) < fonts.faces.size() &&
                              fonts.faces[static_cast<std::size_t>(piece.source)] != nullptr
                          ? fonts.faces[static_cast<std::size_t>(piece.source)]
                          : text_font_;
    spans.push_back({static_cast<int>(QString::fromStdU32String(piece.text).size()),
                     format_for(run, face, run.font_size)});
  }
  return spans;
}

QString MainWindow::editor_font_family(const std::shared_ptr<const edit::FontFace>& face) {
  // 번들 글꼴은 앱 글꼴로 한 번 등록해야 Qt 가 그린다 (쪽 꾸밈 미리보기와 같은 이름)
  if (face == nullptr || face == text_font_) return decoration_font_family();
  return QString::fromStdString(face->family_name());
}

// ---- 입력 중 ----

void MainWindow::refresh_inline_edit() {
  if (!tab_->inline_edit || !tab_->inline_edit->editor) return;
  InlineTextEditor* editor = tab_->inline_edit->editor.data();
  const QString text = editor->text().normalized(QString::NormalizationForm_C);
  const std::u32string missing = missing_chars(tab_->inline_edit->target, text);
  editor->set_missing(missing);
  if (tab_->inline_edit->model->mode() == InlineEditModel::Mode::kParagraph) {
    // 구간 대체 글꼴은 글에 따라 바뀐다 (확정과 같은 고르기)
    tab_->inline_edit->model->set_run_faces(
        run_fonts_for(tab_->inline_edit->target.runs, text).faces);
    editor->relayout();
    const auto unknown = tab_->inline_edit->model->take_unknown();
    if (!unknown.empty()) request_glyph_tables(unknown);
  }
  update_font_substitution(text, missing);
}

void MainWindow::update_font_substitution(const QString& text, const std::u32string& missing) {
  if (!tab_->inline_edit || !tab_->inline_edit->editor) return;
  InlineEditSession& edit = *tab_->inline_edit;
  const TextEditTarget& target = edit.target;
  // 원래 글꼴이 있는 것은 다른 프로그램의 줄·문단뿐이다 — OnPdf 상자·텍스트 상자는 늘 넣은 글꼴
  const bool original = target.kind == TextEditTarget::Kind::kLine ||
                        target.kind == TextEditTarget::Kind::kParagraph;
  std::u32string substituted;
  std::set<int> sources;  // 대체 글꼴로 바뀔 구간
  std::map<int, std::u32string> unknown;
  if (original && !target.runs.empty()) {
    const std::string utf8 = text.toUtf8().toStdString();
    for (const auto& piece : edit::style_paragraph_text(target.runs, utf8)) {
      // 확정 뒤 글꼴 대체 카드(#334)와 같은 기준: 임베딩 글꼴 구간만. 비임베딩·Type3 구간은 원래도
      // 늘 대체 글꼴로 그리므로(확인 창 #239 가 따로 묻는다) 알리지 않는다
      if (piece.source < 0 || piece.source >= static_cast<int>(target.runs.size())) continue;
      const engine::TextRunInfo& run = target.runs[static_cast<std::size_t>(piece.source)];
      if (!run.font_embedded || run.font_type3) continue;
      const std::map<char32_t, bool>& table = edit.coverage[piece.source];
      const std::u32string& asked = edit.asked[piece.source];
      for (const char32_t c : piece.text) {
        if (c == U'\n' || QChar::isSpace(c) || missing.find(c) != std::u32string::npos) continue;
        if (const auto known = table.find(c); known != table.end()) {
          if (!known->second) {
            if (substituted.find(c) == std::u32string::npos) substituted += c;
            sources.insert(piece.source);
          }
        } else if (asked.find(c) == std::u32string::npos &&
                   unknown[piece.source].find(c) == std::u32string::npos) {
          unknown[piece.source] += c;
        }
      }
    }
  }
  QString note;
  if (!sources.empty()) {
    const RunFonts fonts = run_fonts_for(target.runs, text);
    QStringList families;
    for (const int s : sources) {
      const auto i = static_cast<std::size_t>(s);
      const auto face = i < fonts.faces.size() && fonts.faces[i] != nullptr
                            ? fonts.faces[i]
                            : fallback_font_for(target.runs[i].font_name, text);
      const QString family = face != nullptr && face != text_font_
                                 ? QString::fromStdString(face->family_name())
                                 : decoration_font_family();
      if (!families.contains(family)) families.push_back(family);
    }
    note = tr("Some characters aren't in the original font, so this text will use %1")
               .arg(families.join(QStringLiteral(", ")));
  }
  edit.editor->set_substituted(substituted, note);
  if (!unknown.empty()) request_glyph_tables(unknown);
}

void MainWindow::request_glyph_tables(const std::map<int, std::u32string>& chars) {
  if (!tab_->inline_edit || chars.empty() || !session_->has_document()) return;
  const TextEditTarget& target = tab_->inline_edit->target;
  std::vector<std::string> run_chars(target.runs.size());
  std::vector<std::u32string> asked(target.runs.size());
  for (const auto& [source, cs] : chars) {
    if (source < 0 || source >= static_cast<int>(target.runs.size())) continue;
    run_chars[static_cast<std::size_t>(source)] = edit::encode_utf8(cs);
    asked[static_cast<std::size_t>(source)] = cs;
    tab_->inline_edit->asked[source] += cs;  // 대체 글자 판정이 같은 글자를 다시 묻지 않게 (#477)
  }
  QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  const int serial = tab_->inline_edit->serial;
  session_->handle().load_glyph_tables(
      target.page, target.id, std::move(run_chars), engine::Priority::kHigh,
      [self, dispatcher, serial,
       asked = std::move(asked)](onpdf::Result<engine::DocumentHandle::GlyphTables> result) {
        if (!result) return;  // 줄을 못 찾음(문서가 바뀜): 임시 폭 그대로 — 확정은 실제 폭으로
        auto tables = std::make_shared<engine::DocumentHandle::GlyphTables>(std::move(*result));
        dispatcher->post_to(self, [serial, asked, tables](MainWindow* window) {
          auto& edit = window->tab_->inline_edit;
          if (!edit || edit->serial != serial || !edit->editor ||
              edit->document_generation != window->tab_->document_generation ||
              edit->edit_generation != window->tab_->edit_generation)
            return;
          edit->model->merge_tables(*tables, asked);
          // 원래 글꼴의 포함 여부 (#477): 표의 nullopt = 원래 글꼴이 못 그린다
          for (std::size_t s = 0; s < asked.size() && s < tables->size(); ++s) {
            const std::u32string& cs = asked[s];
            const auto& table = (*tables)[s];
            for (std::size_t k = 0; k < cs.size() && k < table.size(); ++k)
              edit->coverage[static_cast<int>(s)][cs[k]] = table[k].has_value();
          }
          edit->editor->relayout();
          const QString text = edit->editor->text().normalized(QString::NormalizationForm_C);
          window->update_font_substitution(text, edit->editor->missing());
        });
      });
}

void MainWindow::request_inline_paragraph() {
  if (!tab_->inline_edit || !session_->has_document()) return;
  QPointer<MainWindow> self(this);
  UiDispatcher* dispatcher = &dispatcher_;
  const int serial = tab_->inline_edit->serial;
  session_->handle().load_text_paragraph(
      tab_->inline_edit->target.page, tab_->inline_edit->target.id, engine::Priority::kHigh,
      [self, dispatcher, serial](onpdf::Result<engine::TextParagraphInfo> result) {
        if (!result) return;  // 근사 배치 그대로
        auto info = std::make_shared<engine::TextParagraphInfo>(std::move(*result));
        dispatcher->post_to(self, [serial, info](MainWindow* window) {
          auto& edit = window->tab_->inline_edit;
          if (!edit || edit->serial != serial || !edit->editor ||
              edit->document_generation != window->tab_->document_generation ||
              edit->edit_generation != window->tab_->edit_generation)
            return;
          const QString text = edit->editor->text().normalized(QString::NormalizationForm_C);
          // 모델은 편집기 배치와 공유한다: 같은 객체에 새 기하를 담는다 (폭 표는 다시 묻는다)
          *edit->model = InlineEditModel::paragraph(
              *info, edit->target.bbox, window->run_fonts_for(edit->target.runs, text).faces,
              window->text_font_);
          window->request_glyph_tables(edit->model->initial_query());
          edit->editor->relayout();
        });
      });
}

std::u32string MainWindow::missing_chars(const TextEditTarget& target, const QString& text) {
  const std::string utf8 = text.toUtf8().toStdString();
  switch (target.kind) {
    case TextEditTarget::Kind::kLine: {
      std::u32string missing = fallback_font_for(target.font_name, text)->missing(utf8);
      if (missing.empty() && target.line && preserves_runs(*target.line)) {
        for (const auto& face : run_fonts_for(target.runs, text).faces)
          if (face != nullptr && missing.empty()) missing = face->missing(utf8);
      }
      return missing;
    }
    case TextEditTarget::Kind::kParagraph: {
      for (const auto& face : run_fonts_for(target.runs, text).faces) {
        if (face == nullptr) continue;
        if (std::u32string missing = face->missing(utf8); !missing.empty()) return missing;
      }
      return {};
    }
    case TextEditTarget::Kind::kBox:
      return fallback_font_for(target.font_name, text)->missing(utf8);
    case TextEditTarget::Kind::kFreeText:  // (#390)
      if (!target.freetext) return {};
      return freetext_face_for(target.id, *target.freetext, text)->missing(utf8);
  }
  return {};
}

// ---- 확정 ----

MainWindow::TextCommit MainWindow::commit_text_edit(const TextEditTarget& target,
                                                    const QString& raw) {
  using Status = TextCommit::Status;
  if (edit_->busy()) return {Status::kBusy, {}};
  // 확정 자신의 실행은 실행 전 훅(앞 편집기 확정)을 건너뛴다
  const QScopedValueRollback<bool> guard(tab_->committing_inline, true);
  QString text = raw.normalized(QString::NormalizationForm_C);
  // 바쁨·권한은 위에서 걸렀으므로 실행 함수가 거짓이면 사용자가 확인 창을 거절한 것이다
  const auto started = [](bool ok) {
    return TextCommit{ok ? Status::kStarted : Status::kDeclined, {}};
  };
  switch (target.kind) {
    case TextEditTarget::Kind::kLine: {
      const auto& info = *target.line;
      text = text.replace(QLatin1Char('\n'), QLatin1Char(' ')).trimmed();  // 한 줄
      if (text.isEmpty()) {
        show_transient(empty_text_hint());
        return {};
      }
      if (text.toStdString() == info.text) return {};
      auto face = fallback_font_for(info.font_name, text);  // 원본 글꼴이 못 그릴 때 (#73)
      const std::string utf8 = text.toUtf8().toStdString();
      std::u32string missing = face->missing(utf8);  // 대체 글꼴에도 없는 글자는 거절
      RunFonts fonts;
      if (preserves_runs(info)) {  // 구간마다 자기 글꼴 (#239)
        fonts = run_fonts_for(info.runs, text);
        for (const auto& run_face : fonts.faces)
          if (run_face != nullptr && missing.empty()) missing = run_face->missing(utf8);
      }
      if (!missing.empty()) return {Status::kMissing, std::move(missing)};
      if (!confirm_run_fonts(fonts.missing)) return {Status::kDeclined, {}};
      return started(run_line_replace(target.page, info.id, text, std::nullopt, std::nullopt,
                                      std::move(face), std::move(fonts.faces)));
    }
    case TextEditTarget::Kind::kParagraph: {
      // 여러 줄 입력: 줄바꿈은 강제 줄바꿈으로 남긴다 (#248)
      text = text.trimmed();
      if (text.isEmpty()) {
        show_transient(empty_text_hint());
        return {};
      }
      if (text == QString::fromStdString(target.text)) return {};
      const std::u32string missing = missing_chars(target, text);
      if (!missing.empty()) return {Status::kMissing, missing};
      return started(run_paragraph_replace(target.page, target.id, text, std::nullopt, std::nullopt,
                                           target.runs, text));
    }
    case TextEditTarget::Kind::kBox: {
      const auto& box = *target.box;
      if (text.trimmed().isEmpty()) {  // 삭제는 Delete
        show_transient(empty_text_hint());
        return {};
      }
      if (text.toStdString() == box.text) return {};
      auto face = fallback_font_for(box.font_name, text);  // 같은 계열의 대체 글꼴 (#73)
      const std::u32string missing = face->missing(text.toUtf8().toStdString());
      if (!missing.empty()) return {Status::kMissing, missing};
      if (box.runs.size() > 1) {  // 구간을 지켜 고친 줄 (#239): 한 줄로
        const QString line = QString(text).replace(QLatin1Char('\n'), QLatin1Char(' ')).trimmed();
        RunFonts fonts = run_fonts_for(box.runs, line);
        if (!confirm_run_fonts(fonts.missing)) return {Status::kDeclined, {}};
        return started(run_line_replace(box.page, box.box, line, std::nullopt, std::nullopt, face,
                                        std::move(fonts.faces)));
      }
      if (box.original_font)  // 원본 글꼴로 고친 줄은 다시 원본 글꼴로 (#65)
        return started(run_line_replace(box.page, box.box, text, std::nullopt, std::nullopt, face));
      return started(replace_text_box(box, text, std::nullopt, std::nullopt, face));
    }
    case TextEditTarget::Kind::kFreeText: {  // 텍스트 상자 주석 (#390)
      if (!target.freetext || !freetext_allowed_) return {};
      engine::FreeTextStyle style = *target.freetext;
      if (target.typewriter)  // 한 줄
        text = text.replace(QLatin1Char('\n'), QLatin1Char(' '));
      text = text.trimmed();
      const auto face = freetext_face_for(target.id, style, text);
      if (face == nullptr) return {};
      const std::string utf8 = text.toUtf8().toStdString();
      if (const std::u32string missing = face->missing(utf8); !missing.empty())
        return {Status::kMissing, missing};
      if (target.id.empty()) {  // 새 상자: 빈 글은 만들지 않는다 (편집기만 닫힌다)
        if (text.isEmpty()) return {};
        if (!warn_signature_once()) return {Status::kDeclined, {}};
        engine::AnnotationSpec spec;
        spec.kind = engine::AnnotationKind::kFreeText;
        // 편집기 사각형은 글 영역이라 테두리·여백만큼 다시 넓힌다. 타자기는 글에 맞는 크기
        const double inset = edit::freetext_inset(style);
        spec.rect = target.typewriter
                        ? edit::typewriter_rect(style, {target.bbox.x - inset, target.bbox.y - inset},
                                                utf8, *face)
                        : onpdf::Rect{target.bbox.x - inset, target.bbox.y - inset,
                                      target.bbox.w + 2.0 * inset, target.bbox.h + 2.0 * inset};
        spec.contents = utf8;
        spec.flags = engine::kAnnotFlagPrint;
        spec.author = annotation_author();
        spec.freetext = style;
        auto command = std::make_shared<edit::AddAnnotationsCommand>(
            std::vector<std::pair<int, engine::AnnotationSpec>>{{target.page, std::move(spec)}},
            face);
        const bool ok = edit_->run(command);
        if (ok) {
          // 선택 도구로 돌아가 새 상자를 고른다 (핸들·속성을 바로 다룰 수 있게 — 줄 수정과 같다)
          tool_actions_[0]->setChecked(true);
          view_->set_tool(AnnotationTool::kSelect);
          tab_->freetext_reselect = ReplyReselect{
              target.page, [command] { return command->items().front().second.id; }};
        }
        return started(ok);
      }
      if (utf8 == target.text) return {};
      if (text.isEmpty()) {
        show_transient(empty_text_hint());
        return {};
      }
      if (!warn_signature_once()) return {Status::kDeclined, {}};
      engine::FreeTextUpdate update;
      update.text = utf8;
      if (target.typewriter) {  // 타자기 상자는 글에 맞춰 다시 잰다
        const double inset = edit::freetext_inset(style);
        update.rect = edit::typewriter_rect(style, {target.bbox.x - inset, target.bbox.y - inset},
                                            utf8, *face);
      }
      auto command =
          std::make_shared<edit::SetFreeTextCommand>(target.page, target.id, std::move(update), face);
      const bool ok = edit_->run(command);
      if (ok && target.id.starts_with('#'))
        tab_->freetext_reselect =
            ReplyReselect{target.page, [command] { return command->annotation_id(); }};
      return started(ok);
    }
  }
  return {};
}

void MainWindow::apply_inline_commit() {
  if (!tab_->inline_edit || !tab_->inline_edit->editor) return;
  const int serial = tab_->inline_edit->serial;
  const TextEditTarget target = tab_->inline_edit->target;  // 확인 창 동안 세션이 바뀔 수 있다
  const TextCommit result = commit_text_edit(target, tab_->inline_edit->editor->text());
  if (!tab_->inline_edit || tab_->inline_edit->serial != serial || !tab_->inline_edit->editor) {
    tab_->inline_settle_result = InlineSettle::kNone;
    return;
  }
  InlineTextEditor* editor = tab_->inline_edit->editor.data();
  switch (result.status) {
    case TextCommit::Status::kMissing:
      editor->reopen();
      editor->set_missing(result.missing);
      statusBar()->showMessage(tr("Some characters are not in the font: %1")
                                   .arg(QString::fromStdU32String(result.missing.substr(0, 10))),
                               6000);
      editor->focus_editor();
      tab_->inline_settle_result = InlineSettle::kBlocked;
      return;
    case TextCommit::Status::kBusy:
      editor->reopen();
      show_transient(tr("Applying edits. Try again in a moment"));
      editor->focus_editor();
      tab_->inline_settle_result = InlineSettle::kBlocked;
      return;
    case TextCommit::Status::kDeclined:  // 계속 고치거나 Esc 로 취소한다 (리뷰 W1)
      editor->reopen();
      editor->focus_editor();
      tab_->inline_settle_result = InlineSettle::kBlocked;
      return;
    case TextCommit::Status::kStarted:
      tab_->inline_settle_result = InlineSettle::kCommitted;
      end_inline_edit();
      return;
    case TextCommit::Status::kUnchanged:
      tab_->inline_settle_result = InlineSettle::kNone;
      end_inline_edit();
      return;
  }
}

void MainWindow::end_inline_edit() {
  tab_->inline_edit.reset();
  view_->close_inline_editor();
}

MainWindow::InlineSettle MainWindow::settle_inline_edit() {
  if (!tab_->inline_edit) return InlineSettle::kNone;
  if (!tab_->inline_edit->editor) {
    tab_->inline_edit.reset();
    return InlineSettle::kNone;
  }
  tab_->inline_settle_result.reset();
  tab_->inline_edit->editor->request_commit();  // → apply_inline_commit
  return std::exchange(tab_->inline_settle_result, std::nullopt).value_or(InlineSettle::kNone);
}

void MainWindow::wait_for_edit(int timeout_ms) {
  if (!edit_->busy()) return;
  QEventLoop loop;
  QTimer timeout;
  timeout.setSingleShot(true);
  connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
  const QMetaObject::Connection connection = connect(
      edit_, &EditController::state_changed, &loop,
      [this, &loop] {
        if (!edit_->busy()) loop.quit();
      },
      Qt::QueuedConnection);
  timeout.start(timeout_ms);
  loop.exec(QEventLoop::ExcludeUserInputEvents);
  disconnect(connection);
}

// ---- 회전 쪽: 모달 입력 창 ----

void MainWindow::edit_text_modal(const TextEditTarget& target) {
  const QString title = target.kind == TextEditTarget::Kind::kLine        ? tr("Edit Line")
                        : target.kind == TextEditTarget::Kind::kParagraph ? tr("Edit Paragraph")
                        : target.kind == TextEditTarget::Kind::kFreeText  ? tr("Text Box")
                                                                          : tr("Edit Text");
  QString current = QString::fromStdString(target.text);
  for (;;) {
    AnnotationDialog dialog(title, current, this);
    dialog.setObjectName(QStringLiteral("text_input"));
    if (dialog.exec() != QDialog::Accepted) return;
    current = dialog.text();
    const TextCommit result = commit_text_edit(target, current);
    if (result.status == TextCommit::Status::kBusy) {
      show_transient(tr("Applying edits. Try again in a moment"));
      return;
    }
    if (result.status != TextCommit::Status::kMissing) return;
    QMessageBox warn(QMessageBox::Warning, title,
                     tr("Some characters are not in the font: %1\nPlease use other characters.")
                         .arg(QString::fromStdU32String(result.missing.substr(0, 10))),
                     QMessageBox::Ok, this);
    warn.setObjectName(QStringLiteral("text_missing_glyphs"));
    warn.exec();
  }
}

}  // namespace onpdf::app

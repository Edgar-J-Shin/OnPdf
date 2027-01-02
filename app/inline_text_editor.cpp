#include "inline_text_editor.h"

#include "design/shell_widgets.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "design/platform.h"
#include <QAbstractTextDocumentLayout>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QGlyphRun>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>
#include <QRawFont>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextLayout>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace onpdf::app {

namespace {
constexpr int kBorder = 2;  // 테두리 (px)
// 편집기 바깥 끝 ~ 글 영역 (px): 테두리 선의 중심이 대상 상자 바깥 2px — 뷰의 선택 테두리(상자를
// 2px 넓힌 사각형에 2px 펜)와 같은 자리라 선택에서 편집으로 넘어가도 테두리가 움직이지 않는다
// (#353)
constexpr int kInset = kBorder + 1;

// UTF-16 글을 코드 포인트로 나누고, 코드 포인트 위치 → UTF-16 위치 표 (끝 포함)
std::u32string to_code_points(const QString& text, std::vector<int>& utf16_of) {
  std::u32string out;
  utf16_of.clear();
  for (int i = 0; i < text.size();) {
    utf16_of.push_back(i);
    const QChar c = text[i];
    if (c.isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
      out += static_cast<char32_t>(QChar::surrogateToUcs4(c, text[i + 1]));
      i += 2;
    } else {
      out += static_cast<char32_t>(c.unicode());
      ++i;
    }
  }
  utf16_of.push_back(static_cast<int>(text.size()));
  return out;
}
}  // namespace

// ---- 줄 나누기를 모델에 맡기는 문서 배치 (스파이크 #340 FixedBreakLayout) ----
class EditLayout final : public QAbstractTextDocumentLayout {
 public:
  EditLayout(QTextDocument* doc, std::shared_ptr<InlineEditModel> model, bool single)
      : QAbstractTextDocumentLayout(doc), model_(std::move(model)), single_(single) {}

  void set_scale(double px_per_pt) { px_ = px_per_pt; }
  void set_min_width(double px) { min_width_ = px; }
  void set_min_height(double px) { min_height_ = px; }
  void relayout() { documentChanged(0, 0, 0); }

  void draw(QPainter* painter, const PaintContext& ctx) override {
    painter->setPen(ctx.palette.color(QPalette::Text));
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      QList<QTextLayout::FormatRange> selections;
      const int bpos = b.position();
      for (const auto& s : ctx.selections) {
        const int start = std::max(s.cursor.selectionStart(), bpos) - bpos;
        const int end = std::min(s.cursor.selectionEnd(), bpos + b.length()) - bpos;
        if (end <= start) continue;
        QTextLayout::FormatRange r;
        r.start = start;
        r.length = end - start;
        r.format = s.format;
        selections.push_back(r);
      }
      b.layout()->draw(painter, {}, selections);
      if (ctx.cursorPosition >= bpos && ctx.cursorPosition < bpos + b.length()) {
        // 커서는 바탕(줄 뒤의 색)과 대비되게 — 어두운 띠 위에서 검은 커서가 묻혔다
        const QColor base = ctx.palette.color(QPalette::Base);
        painter->setPen(base.lightnessF() < 0.5 ? QColor(Qt::white) : QColor(Qt::black));
        b.layout()->drawCursor(painter, {}, ctx.cursorPosition - bpos, 1);
      }
    }
  }

  int hitTest(const QPointF& point, Qt::HitTestAccuracy) const override {
    int best = 0;
    double best_distance = 1e18;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      const QTextLayout* l = b.layout();
      for (int i = 0; i < l->lineCount(); ++i) {
        const QTextLine line = l->lineAt(i);
        const double top = line.y();
        const double bottom = top + line.height();
        const double distance =
            point.y() < top ? top - point.y() : (point.y() > bottom ? point.y() - bottom : 0.0);
        if (distance < best_distance) {
          best_distance = distance;
          best = b.position() + line.xToCursor(point.x());
        }
      }
    }
    return best;
  }

  int pageCount() const override { return 1; }
  QSizeF documentSize() const override { return size_; }
  QRectF frameBoundingRect(QTextFrame*) const override { return {{0, 0}, size_}; }
  QRectF blockBoundingRect(const QTextBlock& block) const override {
    // 줄 자리는 블록 안 좌표가 아니라 문서 좌표다(블록 위치 0). Qt 는 커서·선택을 다시 그릴 자리를
    // "이 상자의 왼쪽 위 + 줄 위치" 로 잡으므로 왼쪽 위는 블록 위치(0,0)여야 한다 — 줄 상자를
    // 그대로 돌려주면 첫 줄 y(위로 6px 등)가 두 번 더해져 끌어 고를 때 선택 아래쪽이 다시
    // 그려지지 않았다 (#353)
    const QRectF r = block.layout()->boundingRect();
    const QPointF at = block.layout()->position();
    return {at, QSizeF(std::max(0.0, r.right() - at.x()), std::max(0.0, r.bottom() - at.y()))};
  }

  [[nodiscard]] int line_count() const {
    int n = 0;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next())
      n += b.layout()->lineCount();
    return n;
  }

 protected:
  void documentChanged(int, int, int) override {
    // 모든 블록의 글(조합 글 포함)을 '\n' 으로 이어 모델에 준다
    QString joined;
    std::vector<int> offsets;
    std::vector<int> lengths;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      QTextLayout* l = b.layout();
      QString text = b.text();
      if (!l->preeditAreaText().isEmpty())
        text.insert(l->preeditAreaPosition(), l->preeditAreaText());
      if (!offsets.empty()) joined += QLatin1Char('\n');
      offsets.push_back(static_cast<int>(joined.size()));
      lengths.push_back(static_cast<int>(text.size()));
      joined += text;
    }
    std::vector<int> utf16_of;
    const std::u32string cps = to_code_points(joined, utf16_of);
    const std::vector<InlineEditModel::Line> lines = model_->lay_out(cps);
    const bool split = lines.size() > 1 || single_;
    const engine::ParagraphAlign align = model_->align();
    const double width_px = model_->width() * px_;
    const double leading_px = std::max(1.0, model_->leading() * px_);
    double max_right = std::max(min_width_, width_px);
    double max_bottom = 0.0;
    std::size_t next = 0;  // 다음 모델 줄
    double last_baseline = 0.0;
    int block_index = 0;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next(), ++block_index) {
      QTextLayout* l = b.layout();
      const int offset = offsets[static_cast<std::size_t>(block_index)];
      const int length = lengths[static_cast<std::size_t>(block_index)];
      // 이 블록의 줄 시작 (UTF-16, 블록 안)
      std::vector<std::pair<int, const InlineEditModel::Line*>> starts;
      while (next < lines.size()) {
        const int cp = std::clamp(lines[next].start, 0, static_cast<int>(cps.size()));
        const int u16 = utf16_of[static_cast<std::size_t>(cp)];
        if (u16 > offset + length) break;
        if (u16 >= offset && (starts.empty() || u16 > offset + starts.back().first))
          starts.emplace_back(u16 - offset, &lines[next]);
        ++next;
      }
      if (starts.empty() || starts.front().first != 0) starts.insert(starts.begin(), {0, nullptr});
      QTextOption option = l->textOption();
      // NoWrap 이면 setNumColumns 가 무시된다 — 줄 나누기는 칸 수로 정한다
      option.setWrapMode(QTextOption::WrapAnywhere);
      Qt::Alignment h = Qt::AlignLeft;
      if (align == engine::ParagraphAlign::kCenter) h = Qt::AlignHCenter;
      if (align == engine::ParagraphAlign::kRight) h = Qt::AlignRight;
      if (align == engine::ParagraphAlign::kJustified) h = Qt::AlignJustify;
      option.setAlignment(h);
      l->setTextOption(option);
      l->beginLayout();
      std::size_t i = 0;
      for (;;) {
        QTextLine line = l->createLine();
        if (!line.isValid()) break;
        const InlineEditModel::Line* info = i < starts.size() ? starts[i].second : nullptr;
        double x = 0.0;
        if (split && i < starts.size()) {
          const int end = i + 1 < starts.size() ? starts[i + 1].first : length;
          // 앞 줄이 모자라게 담았으면(합자가 줄 경계에 걸림) 실제 시작에서 센다
          const int columns = std::max(0, end - line.textStart());
          const bool aligned = align != engine::ParagraphAlign::kLeft && width_px > 0.0;
          if (info != nullptr && !aligned) x = info->x * px_;
          if (align == engine::ParagraphAlign::kJustified && info != nullptr) x = info->x * px_;
          // setNumColumns 는 글자가 아니라 글리프 수다 — 합자(fl·ff 등)가 있으면 글자를 더 담아
          // 줄 끝이 다음 낱말로 넘어간다 (#445). 담은 글자 수가 넘치면 칸 수를 줄인다
          int glyphs = columns;
          line.setNumColumns(glyphs);
          while (glyphs > 0 && line.textLength() > columns) line.setNumColumns(--glyphs);
          // 맞춤 폭은 Qt 의 줄 나누기 한도이기도 하다 — 화면 글꼴이 PDF 폭보다 넓으면 그 줄 안에서
          // WrapAnywhere 로 낱말 가운데를 끊고 뒤 줄이 모두 밀린다 (#445). 칸 수로 다 놓은 자연 폭
          // 보다 좁게 주지 않는다 (넘치는 줄은 늘리지 않고 그대로)
          if (aligned)
            line.setNumColumns(glyphs,
                               std::max({1.0, width_px - x, line.naturalTextWidth() + 1.0}));
        } else if (!split && width_px > 0.0) {
          line.setLineWidth(width_px);  // 모델이 나누지 못했다: Qt 로 근사
        } else {
          line.setLineWidth(1e6);  // 남은 글 (한 줄)
        }
        const double baseline = info != nullptr
                                    ? info->baseline * px_
                                    : (block_index == 0 && i == 0 ? model_->first_baseline() * px_
                                                                  : last_baseline + leading_px);
        line.setPosition({x, baseline - line.ascent()});
        last_baseline = baseline;
        max_right = std::max(max_right, x + line.naturalTextWidth());
        // 높이는 Qt 줄 상자(아래 여백 포함)가 아니라 글자 잉크 아래끝 — 선택 테두리(PDF 잉크
        // 상자)와 같은 크기로 열린다 (#353). 문서 높이 = 편집기 높이라 스크롤 범위가 없어 글이
        // 밀리지 않는다
        max_bottom = std::max(max_bottom, baseline);
        for (const QGlyphRun& run : line.glyphRuns()) {  // run.boundingRect() 는 줄 높이다
          const QRawFont font = run.rawFont();
          const QList<quint32> glyphs = run.glyphIndexes();
          const QList<QPointF> at = run.positions();
          for (qsizetype g = 0; g < glyphs.size() && g < at.size(); ++g)
            max_bottom = std::max(max_bottom, at[g].y() + font.boundingRect(glyphs[g]).bottom());
        }
        ++i;
      }
      l->endLayout();
    }
    size_ = {std::ceil(max_right) + 2.0, std::max(min_height_, std::ceil(max_bottom) + 1.0)};
    emit documentSizeChanged(size_);
    emit update();
  }

 private:
  std::shared_ptr<InlineEditModel> model_;
  bool single_;
  double px_ = 1.0;
  double min_width_ = 0.0;
  double min_height_ = 0.0;
  QSizeF size_;
};

// ---- 글꼴에 없는 글자 물결 밑줄, 대체 글꼴로 그릴 글자 점선 밑줄 (#477) ----
class MissingHighlighter final : public QSyntaxHighlighter {
 public:
  explicit MissingHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}
  void set_missing(const std::u32string& chars) {
    if (chars == missing_) return;
    missing_ = chars;
    rehighlight();
  }
  void set_substituted(const std::u32string& chars) {
    if (chars == substituted_) return;
    substituted_ = chars;
    rehighlight();
  }

 protected:
  void highlightBlock(const QString& text) override {
    if (missing_.empty() && substituted_.empty()) return;
    // 밑줄은 종이(colors.page, 늘 흰색) 위라 모양 테마와 무관한 시안의 경고 색 — 다크 테마의
    // warn_mark 는 어두운 바탕용이라 흰 종이에서 3:1 이 안 된다 (design_test). 두 경우는 색이 아니라
    // 모양(물결 = 그릴 수 없음, 점선 = 다른 글꼴)으로 나눈다
    QTextCharFormat missing;
    missing.setUnderlineStyle(QTextCharFormat::WaveUnderline);
    missing.setUnderlineColor(design::to_qcolor(design::primitive::kWarnMark));
    QTextCharFormat substituted;
    substituted.setUnderlineStyle(QTextCharFormat::DotLine);
    substituted.setUnderlineColor(design::to_qcolor(design::primitive::kWarnMark));
    for (int i = 0; i < text.size();) {
      int n = 1;
      char32_t c = text[i].unicode();
      if (text[i].isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate()) {
        c = QChar::surrogateToUcs4(text[i], text[i + 1]);
        n = 2;
      }
      if (missing_.find(c) != std::u32string::npos)
        setFormat(i, n, missing);
      else if (substituted_.find(c) != std::u32string::npos)
        setFormat(i, n, substituted);
      i += n;
    }
  }

 private:
  std::u32string missing_;
  std::u32string substituted_;
};

// ---- 편집기 ----

InlineTextEditor::InlineTextEditor(int page, onpdf::Rect target,
                                   std::shared_ptr<InlineEditModel> model, bool multiline,
                                   QWidget* parent)
    : QFrame(parent),
      page_(page),
      target_(target),
      model_(std::move(model)),
      multiline_(multiline) {
  setObjectName(QStringLiteral("inline_text_editor"));
  setFrameShape(QFrame::NoFrame);
  setFocusPolicy(Qt::NoFocus);
  auto* box = new QHBoxLayout(this);
  box->setContentsMargins(kInset, kInset, kInset, kInset);
  box->setSpacing(0);
  edit_ = new QTextEdit(this);
  edit_->setObjectName(QStringLiteral("inline_text_edit"));
  edit_->setFrameShape(QFrame::NoFrame);
  // macOS 스타일의 포커스 링을 끈다 — 우리 테두리 안쪽에 두 번째 테두리로 보였다 (#353)
  edit_->setAttribute(Qt::WA_MacShowFocusRect, false);
  edit_->setAcceptRichText(false);
  edit_->setLineWrapMode(QTextEdit::NoWrap);
  edit_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  edit_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  edit_->setTabChangesFocus(false);
  edit_->document()->setDocumentMargin(0);
  // 바탕은 종이, 글은 PDF 처럼 검정 (모양 테마와 무관 — 문서 위)
  QPalette palette = edit_->palette();
  const QColor paper = design::to_qcolor(design::current().colors.page);
  palette.setColor(QPalette::Base, paper);
  // 서식이 없는 글의 색: PDF 의 기본 채움 색(검정) — 모양 테마가 아니라 문서의 값이다
  palette.setColor(QPalette::Text, QColor(Qt::black));
  edit_->setPalette(palette);
  edit_->viewport()->setAutoFillBackground(true);
  layout_ = new EditLayout(edit_->document(), model_, !multiline_);
  edit_->document()->setDocumentLayout(layout_);  // 문서가 소유
  highlighter_ = new MissingHighlighter(edit_->document());
  box->addWidget(edit_);
  edit_->installEventFilter(this);
  connect(layout_, &QAbstractTextDocumentLayout::documentSizeChanged, this,
          [this](const QSizeF&) { fit_size(); });
  connect(edit_->document(), &QTextDocument::contentsChange, this,
          [this](int, int removed, int added) {
            if (!scaling_ && (removed > 0 || added > 0)) emit content_changed();
          });
}

InlineTextEditor::~InlineTextEditor() {
  delete note_.data();  // 뷰포트가 먼저 사라졌으면 QPointer 가 비어 있다
}

void InlineTextEditor::set_paper(const QColor& paper) {
  if (!paper.isValid()) return;
  QPalette palette = edit_->palette();
  palette.setColor(QPalette::Base, paper);
  edit_->setPalette(palette);
}

QColor InlineTextEditor::paper() const {
  return edit_->palette().color(QPalette::Base);
}

void InlineTextEditor::set_content(const QString& text, const std::vector<Span>& spans) {
  scaling_ = true;
  edit_->document()->setUndoRedoEnabled(false);
  edit_->clear();
  QTextCursor cursor(edit_->document());
  int total = 0;
  for (const auto& span : spans) total += span.length;
  if (spans.empty() || total != text.size()) {
    QTextCharFormat format = spans.empty() ? QTextCharFormat() : spans.front().format;
    cursor.insertText(text, format);
    edit_->setCurrentCharFormat(format);
  } else {
    int at = 0;
    for (const auto& span : spans) {
      cursor.insertText(text.mid(at, span.length), span.format);
      at += span.length;
    }
    edit_->setCurrentCharFormat(spans.back().format);
  }
  fit_text_ = text;
  fit_spans_ = spans;
  if (fit_spans_.empty() && !text.isEmpty())
    fit_spans_.push_back({static_cast<int>(text.size()), {}});
  apply_scale();
  edit_->document()->setUndoRedoEnabled(true);
  scaling_ = false;
  edit_->moveCursor(QTextCursor::End);
}

double InlineTextEditor::fit_tracking_px() const {
  // 한 줄 (#353): PDF 글꼴이 이 컴퓨터에 없으면 대체 글꼴로 그리는데, 글자 폭이 달라 글이 원래 줄
  // 폭보다 좁거나 넓게 보였다(맑은 고딕 굵게 → Apple SD Gothic Neo 는 8% 좁다). 처음 글을 지금
  // 배율의 실제 픽셀 글꼴(정수 픽셀 반올림 포함)로 재어, 원래 줄 폭과의 차이를 글자마다 고르게 나눈
  // 자간으로 맞춘다. Qt 는 자간을 마지막 글자 뒤에도 더하므로 글자 수로 나눈다. 보기만 바꾼다 —
  // 확정 결과의 폭은 엔진이 정한다
  if (multiline_ || fit_text_.size() < 2 || target_.w <= 0.0) return 0.0;
  double natural = 0.0;  // px
  double em = 0.0;       // px
  int at = 0;
  for (const auto& span : fit_spans_) {
    const double pt = span.format.property(kPointSizeProperty).toDouble();
    if (pt <= 0.0) return 0.0;
    QFont font = span.format.font();
    font.setPixelSize(std::max(1, static_cast<int>(std::lround(pt * px_per_pt_))));
    if (em == 0.0) em = font.pixelSize();
    natural += QFontMetricsF(font).horizontalAdvance(fit_text_.mid(at, span.length));
    at += span.length;
  }
  if (at != fit_text_.size()) return 0.0;  // 구간이 글과 맞지 않으면 손대지 않는다
  const auto glyphs = static_cast<double>(fit_text_.toStdU32String().size());
  const double tracking = (target_.w * px_per_pt_ - natural) / glyphs;
  return std::clamp(tracking, -0.1 * em, 0.3 * em);
}

QString InlineTextEditor::text() const {
  return edit_->toPlainText();
}

void InlineTextEditor::set_text(const QString& text) {
  QTextCursor cursor(edit_->document());
  const QTextCharFormat format = cursor.charFormat();
  cursor.select(QTextCursor::Document);
  cursor.insertText(text, format);
  edit_->setTextCursor(cursor);
}

void InlineTextEditor::set_cursor_position(int utf16) {
  QTextCursor cursor = edit_->textCursor();
  cursor.setPosition(std::clamp(utf16, 0, std::max(0, edit_->document()->characterCount() - 1)));
  edit_->setTextCursor(cursor);
}

int InlineTextEditor::position_at(onpdf::Point page_pt) const {
  const QPoint local(qRound((page_pt.x - target_.x) * px_per_pt_),
                     qRound((page_pt.y - target_.y) * px_per_pt_));
  return edit_->cursorForPosition(local).position();
}

void InlineTextEditor::apply_scale() {
  // 서식마다 쪽 pt 크기 × 배율 = 픽셀 크기. 서식 바꾸기는 실행 취소 기록에 남기지 않는다
  const bool was_scaling = scaling_;
  scaling_ = true;
  const double tracking = fit_tracking_px();
  QTextCursor cursor(edit_->document());
  cursor.beginEditBlock();
  for (QTextBlock b = edit_->document()->begin(); b.isValid(); b = b.next()) {
    for (auto it = b.begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (!fragment.isValid()) continue;
      QTextCharFormat format = fragment.charFormat();
      const double pt = format.property(kPointSizeProperty).toDouble();
      if (pt <= 0.0) continue;
      QFont font = format.font();
      font.setPixelSize(std::max(1, static_cast<int>(std::lround(pt * px_per_pt_))));
      font.setLetterSpacing(QFont::AbsoluteSpacing, tracking);
      format.setFont(font, QTextCharFormat::FontPropertiesSpecifiedOnly);
      cursor.setPosition(fragment.position());
      cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
      cursor.setCharFormat(format);
    }
  }
  cursor.endEditBlock();
  QTextCharFormat current = edit_->currentCharFormat();
  if (const double pt = current.property(kPointSizeProperty).toDouble(); pt > 0.0) {
    QFont font = current.font();
    font.setPixelSize(std::max(1, static_cast<int>(std::lround(pt * px_per_pt_))));
    font.setLetterSpacing(QFont::AbsoluteSpacing, tracking);
    current.setFont(font, QTextCharFormat::FontPropertiesSpecifiedOnly);
    edit_->setCurrentCharFormat(current);
  }
  scaling_ = was_scaling;
}

void InlineTextEditor::place(QPointF top_left, double px_per_pt) {
  top_left_ = top_left;
  if (std::abs(px_per_pt - px_per_pt_) > 1e-9) {
    px_per_pt_ = px_per_pt;
    layout_->set_scale(px_per_pt_);
    layout_->set_min_width(target_.w * px_per_pt_);
    layout_->set_min_height(target_.h * px_per_pt_);
    const bool undo = edit_->document()->isUndoRedoEnabled();
    edit_->document()->setUndoRedoEnabled(false);  // 배율 바꾸기는 실행 취소 대상이 아니다
    apply_scale();
    edit_->document()->setUndoRedoEnabled(undo);
    layout_->relayout();
  }
  fit_size();
}

void InlineTextEditor::fit_size() {
  const QSizeF doc = layout_->documentSize();
  const int w = static_cast<int>(std::ceil(std::max(doc.width(), target_.w * px_per_pt_)));
  const int h = static_cast<int>(std::ceil(std::max(doc.height(), 4.0)));
  setGeometry(QRect(QPoint(qRound(top_left_.x()) - kInset, qRound(top_left_.y()) - kInset),
                    QSize(w + 2 * kInset, h + 2 * kInset)));
  if (note_) {  // 편집기 바로 아래, 왼쪽 맞춤 (#477)
    note_->resize(note_->sizeHint());
    note_->move(geometry().left(), geometry().bottom() + 1 + design::space::kXs);
  }
}

void InlineTextEditor::focus_editor() {
  edit_->setFocus(Qt::OtherFocusReason);
}

void InlineTextEditor::relayout() {
  layout_->relayout();
}

void InlineTextEditor::set_missing(const std::u32string& chars) {
  missing_ = chars;
  highlighter_->set_missing(chars);
}

design::StatusChip* InlineTextEditor::font_note() const noexcept {
  return note_.data();
}

void InlineTextEditor::set_substituted(const std::u32string& chars, const QString& note) {
  substituted_ = chars;
  highlighter_->set_substituted(chars);
  if (note.isEmpty()) {
    if (note_) note_->hide();
    return;
  }
  if (!note_ && parentWidget() != nullptr) {
    note_ = new design::StatusChip(parentWidget());
    note_->setObjectName(QStringLiteral("inline_font_note"));
  }
  if (!note_) return;
  note_->set(note, design::StatusChip::Tone::kWarn);
  fit_size();
  note_->show();
  note_->raise();
}

int InlineTextEditor::line_count() const {
  return layout_->line_count();
}

void InlineTextEditor::request_commit() {
  if (finished_) return;
  finished_ = true;
  emit commit_requested();
}

void InlineTextEditor::cancel() {
  if (finished_) return;
  finished_ = true;
  emit cancelled();
}

bool InlineTextEditor::eventFilter(QObject* watched, QEvent* event) {
  if (watched != edit_) return QFrame::eventFilter(watched, event);
  if (event->type() == QEvent::ShortcutOverride &&
      design::is_tab_navigation_key(
          QKeySequence(static_cast<QKeyEvent*>(event)->keyCombination()))) {
    // 문서 탭 전환·닫기 (#483): 글 칸이 먹지 않게 창 단축키로 넘긴다 — 탭을 바꾸기 전에 확정한다
    event->ignore();
    return true;
  }
  if (event->type() == QEvent::KeyPress) {
    auto* key = static_cast<QKeyEvent*>(event);
    if (key->key() == Qt::Key_Escape) {
      cancel();
      return true;
    }
    if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
      request_commit();
      return true;
    }
    if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
      // 여러 줄은 Enter 가 줄바꿈(강제 줄바꿈), Ctrl/⌘+Enter 가 확정
      if (!multiline_ || (key->modifiers() & Qt::ControlModifier)) {
        request_commit();
        return true;
      }
      if (key->modifiers() & Qt::ShiftModifier) {  // 줄 구분자(U+2028) 대신 줄바꿈
        edit_->textCursor().insertText(QStringLiteral("\n"));
        return true;
      }
    }
  }
  if (event->type() == QEvent::FocusOut && !finished_) {
    // 입력기 후보 창·메뉴로 잠깐 나가거나 다른 앱으로 가는 경우는 확정하지 않는다. 확정은 다음
    // 턴에 — 포커스 이벤트 안에서 명령·확인 창을 열지 않는다
    const auto reason = static_cast<QFocusEvent*>(event)->reason();
    if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason) {
      QPointer<InlineTextEditor> self(this);
      QTimer::singleShot(0, this, [self] {
        if (self && !self->edit_->hasFocus()) self->request_commit();
      });
    }
  }
  return QFrame::eventFilter(watched, event);
}

void InlineTextEditor::paintEvent(QPaintEvent* event) {
  QFrame::paintEvent(event);
  QPainter painter(this);
  const auto& colors = design::current().colors;
  QPen pen(design::to_qcolor(colors.accent));
  pen.setWidth(kBorder);
  painter.setPen(pen);
  painter.setBrush(Qt::NoBrush);
  const double edge = kInset - kBorder;  // 선 중심 = 글 영역 바깥 kBorder (2px 펜이 [-3, -1])
  painter.drawRect(QRectF(rect()).adjusted(edge, edge, -edge, -edge));
}

}  // namespace onpdf::app

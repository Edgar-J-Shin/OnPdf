// Spike #340: 문서 위 텍스트 편집기 오버레이 — 결정용 측정 (제품 코드 아님, ctest 미등록)
//
//  onpdf_spike_inplace_editor breaks <font.ttf> <pdf...>   E1: Qt 줄바꿈 vs layout_paragraph
//  onpdf_spike_inplace_editor cost <font.ttf> <pdf...>     E2: 입력 중 글리프 판정 비용
//  onpdf_spike_inplace_editor ime <font.ttf>               E3: 한글 조합 + 주황 밑줄 강조
//  onpdf_spike_inplace_editor rotated <pdf...>             E4: 회전 쪽·세로 줄 빈도
//
// PDFium 은 이 프로세스의 메인 스레드에서만 쓴다(단일 스레드 — CLI·테스트와 같다).
#include "onpdf/core/engine/pdfium_document.h"
#include "onpdf/core/engine/pdfium_library.h"
#include "onpdf/core/platform/path.h"
#include "onpdf/edit/font_face.h"
#include "onpdf/edit/paragraph_layout.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QInputMethodEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextLayout>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace onpdf;
using engine::PdfiumDocument;

namespace {

constexpr double kScale = 16.0;  // Qt 정수 픽셀 크기의 반올림 오차를 줄인다 (1pt = 16px)

std::u32string decode(const std::string& s) {
  return QString::fromStdString(s).toStdU32String();
}
std::string encode(const std::u32string& s) {
  return QString::fromStdU32String(s).toUtf8().toStdString();
}

double now_ms() {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct Styled {
  std::vector<edit::ParagraphStyleRun> runs;
  std::u32string all;  // 이어 붙인 글 (Qt 와 같은 글자 순번)
};

// ReplaceParagraphCommand 의 unchanged_runs + 간격 공백과 같은 규칙
Styled styled_of(const engine::TextParagraphInfo& p) {
  Styled out;
  for (std::size_t i = 0; i < p.runs.size(); ++i) {
    const auto& r = p.runs[i];
    if (i > 0 && p.runs[i - 1].gap_is_space && !out.runs.empty() && !out.runs.back().text.empty() &&
        out.runs.back().text.back() != U' ')
      out.runs.back().text += U' ';
    out.runs.push_back({static_cast<int>(i), decode(r.text)});
  }
  for (const auto& r : out.runs) out.all += r.text;
  return out;
}

// 줄 시작 글자 순번
std::vector<int> starts_of(const edit::LaidParagraph& laid, const Styled& s) {
  // 조각 글을 순서대로 이어 원문 순번을 되찾는다 (조각은 원문 순서)
  std::vector<int> starts;
  int pos = 0;
  int line = -1;
  for (const auto& piece : laid.pieces) {
    const std::u32string t = decode(piece.utf8);
    // 조각 사이에 빠진 공백 (양쪽 맞춤이 낱말을 나누며 떼어 낸 공백 포함)
    while (pos < static_cast<int>(s.all.size()) && !t.empty() &&
           s.all[static_cast<std::size_t>(pos)] != t.front())
      ++pos;
    if (piece.line != line) {
      starts.push_back(pos);
      line = piece.line;
    }
    pos += static_cast<int>(t.size());
  }
  return starts;
}

struct QtVariant {
  // 구간마다 Qt 글자 간격 보정 (px, kScale 배율). 0 이면 보정 없음
  std::map<int, double> spacing;
  std::map<int, QFont> font;  // 구간마다 글꼴 (없으면 base)
  // 글자마다 보정 (구간 → 글자 → px). 있으면 spacing 대신 글자 하나마다 서식
  const std::map<int, std::map<char32_t, double>>* per_char = nullptr;
};

// BaseFont 이름 → 같은 이름의 시스템 글꼴 (없으면 base). 앱의 FontCatalog::match 대신 Qt 이름
// 맞추기
QFont named_font(const engine::TextRunInfo& run, const QFont& base) {
  static const QStringList families = QFontDatabase::families();
  QString name = QString::fromStdString(run.font_name);
  name = name.section(QLatin1Char(','), 0, 0).section(QLatin1Char('-'), 0, 0);
  static const QMap<QString, QString> alias = {
      {QStringLiteral("Times"), QStringLiteral("Times New Roman")},
      {QStringLiteral("TimesNewRoman"), QStringLiteral("Times New Roman")},
      {QStringLiteral("TimesNewRomanPS"), QStringLiteral("Times New Roman")},
      {QStringLiteral("TimesNewRomanPSMT"), QStringLiteral("Times New Roman")},
      {QStringLiteral("ArialMT"), QStringLiteral("Arial")},
      {QStringLiteral("Courier"), QStringLiteral("Courier New")},
      {QStringLiteral("CourierNewPSMT"), QStringLiteral("Courier New")}};
  if (alias.contains(name)) name = alias.value(name);
  for (const QString& fam : families) {
    QString flat = fam;
    flat.remove(QLatin1Char(' '));
    if (fam.compare(name, Qt::CaseInsensitive) == 0 ||
        flat.compare(name, Qt::CaseInsensitive) == 0) {
      QFont f(fam);
      f.setWeight(run.weight >= 600 ? QFont::Bold : QFont::Normal);
      f.setItalic(run.italic);
      return f;
    }
  }
  return base;
}

int g_inword_breaks = 0;

std::vector<int> qt_starts(const Styled& s, const engine::TextParagraphInfo& p, const QFont& base,
                           const QtVariant& v) {
  const QString text = QString::fromStdU32String(s.all);
  QTextLayout layout(text, base);
  QList<QTextLayout::FormatRange> formats;
  int pos = 0;
  for (const auto& r : s.runs) {
    QTextLayout::FormatRange f;
    f.start = static_cast<int>(
        QString::fromStdU32String(s.all.substr(0, static_cast<std::size_t>(pos))).size());
    f.length = static_cast<int>(QString::fromStdU32String(r.text).size());
    QFont font = v.font.count(r.source) ? v.font.at(r.source) : base;
    font.setPixelSize(static_cast<int>(
        std::lround(p.runs[static_cast<std::size_t>(r.source)].font_size * kScale)));
    if (auto it = v.spacing.find(r.source); it != v.spacing.end())
      font.setLetterSpacing(QFont::AbsoluteSpacing, it->second);
    if (v.per_char) {
      font.setKerning(false);
      int at = static_cast<int>(f.start);
      static const std::map<char32_t, double> empty;
      const auto found = v.per_char->find(r.source);
      const auto& table = found == v.per_char->end() ? empty : found->second;
      for (const char32_t c : r.text) {
        QTextLayout::FormatRange g;
        g.start = at;
        g.length = c > 0xFFFF ? 2 : 1;
        QFont gf = font;
        const auto it = table.find(c);
        gf.setLetterSpacing(QFont::AbsoluteSpacing, it == table.end() ? 0.0 : it->second);
        g.format.setFont(gf);
        formats.push_back(g);
        at += g.length;
      }
    } else {
      f.format.setFont(font);
      formats.push_back(f);
    }
    pos += static_cast<int>(r.text.size());
  }
  layout.setFormats(formats);
  QTextOption opt;
  opt.setWrapMode(QTextOption::WordWrap);
  layout.setTextOption(opt);
  layout.beginLayout();
  std::vector<int> starts;
  bool first = true;
  const bool indented = p.alignment == engine::ParagraphAlign::kLeft ||
                        p.alignment == engine::ParagraphAlign::kJustified;
  for (;;) {
    QTextLine line = layout.createLine();
    if (!line.isValid()) break;
    const double indent = first && indented ? p.first_indent : 0.0;
    line.setLineWidth((p.width - indent) * kScale);
    // 글자 순번(UTF-16) → 코드 포인트 순번
    starts.push_back(static_cast<int>(text.left(line.textStart()).toStdU32String().size()));
    first = false;
  }
  layout.endLayout();
  for (std::size_t k = 1; k < starts.size(); ++k) {
    const auto at = static_cast<std::size_t>(starts[k]);
    if (at > 0 && at <= s.all.size() && s.all[at - 1] != U' ' && s.all[at - 1] != U'\n')
      ++g_inword_breaks;
  }
  return starts;
}

int run_breaks(const QString& font_path, int argc, char** argv) {
  const int fid = QFontDatabase::addApplicationFont(font_path);
  QFont base(QFontDatabase::applicationFontFamilies(fid).value(0));
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  base.setVariableAxis(QFont::Tag("wght"), 400);  // FontFace 와 같은 인스턴스
#endif
  auto face = edit::FontFace::load(path_from_utf8(font_path.toStdString()));
  if (!face) return 2;
  engine::PdfiumLibrary::Options lib;
  engine::PdfiumLibrary library(lib);
  // 분류: all-original(원본 글꼴만) / fallback(대체 구간 포함)
  struct Tally {
    int paragraphs = 0, naive_same = 0, fixed_same = 0, naive_lines = 0, fixed_lines = 0;
    int named_same = 0, named_fixed_same = 0, named_lines = 0, named_fixed_lines = 0;
    int named_found = 0, inword = 0, per_same = 0, per_lines = 0, per_inword = 0;
    double sum_ratio = 0.0, max_dev = 0.0;  // Qt 자연 폭 / 참 자연 폭
  };
  std::map<std::string, Tally> tally;
  for (int i = 0; i < argc; ++i) {
    auto doc = PdfiumDocument::open(path_from_utf8(argv[i]));
    if (!doc) continue;
    for (int page = 0; page < doc->page_count(); ++page) {
      auto lines = doc->text_lines(page);
      if (!lines) continue;
      std::map<std::string, std::shared_ptr<const engine::TextParagraphInfo>> paras;
      for (const auto& l : *lines)
        if (l.paragraph) paras[l.paragraph->id] = l.paragraph;
      for (const auto& [id, p] : paras) {
        const Styled s = styled_of(*p);
        if (s.all.empty() || p->width <= 0) continue;
        // 참 폭 표 (ReplaceParagraphCommand 와 같은 경로)
        std::map<int, std::map<char32_t, double>> adv;
        bool fallback = false, ok = true;
        for (const auto& r : s.runs) {
          const auto& run = p->runs[static_cast<std::size_t>(r.source)];
          std::u32string unique;
          for (char32_t c : r.text)
            if (unique.find(c) == std::u32string::npos) unique += c;
          auto covers = doc->run_font_covers(page, id, r.source, encode(r.text));
          if (!covers) {
            ok = false;
            break;
          }
          auto& table = adv[r.source];
          if (*covers) {
            auto w = doc->measure_run_glyphs(page, id, r.source, encode(unique));
            if (!w || w->size() != unique.size()) {
              ok = false;
              break;
            }
            for (std::size_t k = 0; k < unique.size(); ++k)
              table[unique[k]] = (*w)[k] + run.letter_spacing;
          } else {
            fallback = true;
            if (!(*face)->missing(encode(unique)).empty()) {
              ok = false;
              break;
            }
            for (char32_t c : unique)
              table[c] = (*face)->shape(encode(std::u32string(1, c)), run.font_size).width +
                         run.letter_spacing;
          }
        }
        if (!ok) continue;
        const auto laid = edit::layout_paragraph(
            s.runs,
            [&](int src, char32_t c) {
              auto it = adv[src].find(c);
              return it == adv[src].end() ? 0.0 : it->second;
            },
            [&](int src) { return p->runs[static_cast<std::size_t>(src)].font_size; }, p->width,
            p->first_indent, p->alignment);
        const auto ref = starts_of(laid, s);
        // Qt 자연 폭과 참 자연 폭 → 구간별 글자 간격 보정
        QtVariant naive, fixed;
        double qt_total = 0, true_total = 0;
        for (const auto& r : s.runs) {
          const auto& run = p->runs[static_cast<std::size_t>(r.source)];
          QFont f = base;
          f.setPixelSize(static_cast<int>(std::lround(run.font_size * kScale)));
          const double qt_w = QFontMetricsF(f).horizontalAdvance(QString::fromStdU32String(r.text));
          double true_w = 0;
          for (char32_t c : r.text) true_w += adv[r.source][c] * kScale;
          qt_total += qt_w;
          true_total += true_w;
          const int n = static_cast<int>(QString::fromStdU32String(r.text).size());
          if (n > 0) fixed.spacing[r.source] = (true_w - qt_w) / n;
        }
        const auto a = qt_starts(s, *p, base, naive);
        g_inword_breaks = 0;
        const auto b = qt_starts(s, *p, base, fixed);
        const int inword = g_inword_breaks;
        QtVariant named, named_fixed;
        bool found = false;
        for (const auto& r : s.runs) {
          const auto& run = p->runs[static_cast<std::size_t>(r.source)];
          QFont nf = named_font(run, base);
          found |= nf.family() != base.family();
          named.font[r.source] = nf;
          named_fixed.font[r.source] = nf;
          nf.setPixelSize(static_cast<int>(std::lround(run.font_size * kScale)));
          const double qt_w =
              QFontMetricsF(nf).horizontalAdvance(QString::fromStdU32String(r.text));
          double true_w = 0;
          for (char32_t c : r.text) true_w += adv[r.source][c] * kScale;
          const int n = static_cast<int>(QString::fromStdU32String(r.text).size());
          if (n > 0) named_fixed.spacing[r.source] = (true_w - qt_w) / n;
        }
        // 글자마다 보정: 참 폭 − Qt 폭 (커닝 끔)
        std::map<int, std::map<char32_t, double>> delta;
        for (const auto& r : s.runs) {
          const auto& run = p->runs[static_cast<std::size_t>(r.source)];
          QFont qf = base;
          qf.setKerning(false);
          qf.setPixelSize(static_cast<int>(std::lround(run.font_size * kScale)));
          const QFontMetricsF fm(qf);
          for (const char32_t c : r.text)
            delta[r.source][c] =
                adv[r.source][c] * kScale -
                fm.horizontalAdvance(QString::fromStdU32String(std::u32string(1, c)));
        }
        QtVariant per;
        per.per_char = &delta;
        g_inword_breaks = 0;
        const auto e = qt_starts(s, *p, base, per);
        const int per_inword = g_inword_breaks;
        const auto c = qt_starts(s, *p, base, named);
        const auto d = qt_starts(s, *p, base, named_fixed);
        auto& t = tally[fallback ? "fallback" : "original"];
        ++t.paragraphs;
        t.naive_same += a == ref;
        t.fixed_same += b == ref;
        t.naive_lines += a.size() == ref.size();
        t.fixed_lines += b.size() == ref.size();
        t.named_same += c == ref;
        t.named_fixed_same += d == ref;
        t.named_lines += c.size() == ref.size();
        t.named_fixed_lines += d.size() == ref.size();
        t.named_found += found;
        t.inword += inword > 0;
        t.per_same += e == ref;
        t.per_lines += e.size() == ref.size();
        t.per_inword += per_inword > 0;
        if (std::getenv("SPIKE_DUMP_PER") && e != ref) {
          auto join = [](const std::vector<int>& v) {
            std::string o;
            for (int x : v) o += std::to_string(x) + ",";
            return o;
          };
          std::printf("PERDIFF %s p%d align=%d inword=%d\n  ref=%s\n  per=%s\n  text=%s\n", argv[i],
                      page, static_cast<int>(p->alignment), per_inword, join(ref).c_str(),
                      join(e).c_str(), encode(s.all).substr(0, 200).c_str());
        }
        const double ratio = true_total > 0 ? qt_total / true_total : 1.0;
        t.sum_ratio += ratio;
        t.max_dev = std::max(t.max_dev, std::abs(ratio - 1.0));
        if (std::getenv("SPIKE_DUMP") && b != ref) {
          auto join = [](const std::vector<int>& v) {
            std::string o;
            for (int x : v) o += std::to_string(x) + ",";
            return o;
          };
          std::printf(
              "DIFF %s p%d align=%d width=%.1f indent=%.1f size=%.1f ratio=%.3f fb=%d\n"
              "  ref=%s\n  naive=%s\n  fixed=%s\n  text=%s\n",
              argv[i], page, static_cast<int>(p->alignment), p->width, p->first_indent,
              p->runs.front().font_size, ratio, fallback, join(ref).c_str(), join(a).c_str(),
              join(b).c_str(), encode(s.all).substr(0, 160).c_str());
        }
      }
    }
  }
  for (const auto& [k, t] : tally)
    std::printf(
        "%-9s paragraphs=%d  breaks same: naive=%d (%.0f%%) fixed=%d (%.0f%%)  line count same: "
        "naive=%d fixed=%d  Qt/true width mean=%.3f max|dev|=%.3f\n",
        k.c_str(), t.paragraphs, t.naive_same, 100.0 * t.naive_same / std::max(1, t.paragraphs),
        t.fixed_same, 100.0 * t.fixed_same / std::max(1, t.paragraphs), t.naive_lines,
        t.fixed_lines, t.sum_ratio / std::max(1, t.paragraphs), t.max_dev);
  for (const auto& [k, t] : tally)
    std::printf(
        "%-9s per-char spacing | breaks same=%d (%.0f%%) line count same=%d | Qt broke "
        "inside a word: %d\n",
        k.c_str(), t.per_same, 100.0 * t.per_same / std::max(1, t.paragraphs), t.per_lines,
        t.per_inword);
  for (const auto& [k, t] : tally)
    std::printf(
        "%-9s named font found=%d | breaks same: named=%d (%.0f%%) named+fixed=%d (%.0f%%) "
        "| line count same: named=%d named+fixed=%d | Qt broke inside a word (fixed): %d\n",
        k.c_str(), t.named_found, t.named_same, 100.0 * t.named_same / std::max(1, t.paragraphs),
        t.named_fixed_same, 100.0 * t.named_fixed_same / std::max(1, t.paragraphs), t.named_lines,
        t.named_fixed_lines, t.inword);
  return 0;
}

int run_cost(const QString& font_path, int argc, char** argv) {
  auto face = edit::FontFace::load(path_from_utf8(font_path.toStdString()));
  if (!face) return 2;
  const std::string unit = "가나다라마바사 Hello, World! 한국어 문단 편집 ";
  for (int n : {200, 2000, 20000}) {
    std::string text;
    while (static_cast<int>(text.size()) < n * 2) text += unit;
    const double t0 = now_ms();
    int reps = 0;
    while (now_ms() - t0 < 200) {
      (void)(*face)->missing(text);
      ++reps;
    }
    std::printf("FontFace::missing %6zu bytes: %.3f ms/call\n", text.size(),
                (now_ms() - t0) / reps);
  }
  // 엔진 쪽 원본 글꼴 판정 (워커 왕복 한 번 분량)
  engine::PdfiumLibrary::Options lib;
  engine::PdfiumLibrary library(lib);
  double worst = 0, sum = 0;
  int calls = 0;
  for (int i = 0; i < argc; ++i) {
    auto doc = PdfiumDocument::open(path_from_utf8(argv[i]));
    if (!doc) continue;
    for (int page = 0; page < doc->page_count() && page < 5; ++page) {
      auto lines = doc->text_lines(page);
      if (!lines) continue;
      for (const auto& l : *lines) {
        if (!l.editable) continue;
        const double t0 = now_ms();
        (void)doc->run_font_covers(page, l.id, 0, l.text + "한");
        const double dt = now_ms() - t0;
        worst = std::max(worst, dt);
        sum += dt;
        ++calls;
      }
    }
  }
  std::printf("run_font_covers: %d calls, mean %.3f ms, worst %.3f ms\n", calls,
              calls ? sum / calls : 0.0, worst);
  // 문단 열 때 폭 표: 문단 구간의 고유 글자 + ASCII 인쇄 글자 95개
  double mw_sum = 0, mw_worst = 0;
  int mw_calls = 0;
  for (int i = 0; i < argc; ++i) {
    auto doc = PdfiumDocument::open(path_from_utf8(argv[i]));
    if (!doc) continue;
    for (int page = 0; page < doc->page_count() && page < 5; ++page) {
      auto lines = doc->text_lines(page);
      if (!lines) continue;
      std::map<std::string, std::shared_ptr<const engine::TextParagraphInfo>> paras;
      for (const auto& l : *lines)
        if (l.paragraph) paras[l.paragraph->id] = l.paragraph;
      for (const auto& [id, p] : paras) {
        const double t0 = now_ms();
        for (std::size_t r = 0; r < p->runs.size(); ++r) {
          std::u32string unique;
          for (char32_t c : decode(p->runs[r].text) +
                                U" !\"#$%&'()*+,-./"
                                U"0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`"
                                U"abcdefghijklmnopqrstuvwxyz{|}~")
            if (unique.find(c) == std::u32string::npos) unique += c;
          auto covers = doc->run_font_covers(page, id, static_cast<int>(r), encode(unique));
          if (covers && *covers)
            (void)doc->measure_run_glyphs(page, id, static_cast<int>(r), encode(unique));
        }
        const double dt = now_ms() - t0;
        mw_sum += dt;
        mw_worst = std::max(mw_worst, dt);
        ++mw_calls;
      }
    }
  }
  std::printf(
      "width table at open (covers+measure, all runs): %d paragraphs, mean %.3f ms, "
      "worst %.3f ms\n",
      mw_calls, mw_calls ? mw_sum / mw_calls : 0.0, mw_worst);
  // layout_paragraph 비용 (메인 스레드, 순수 함수) — 글자 수별
  for (int n : {200, 2000, 10000}) {
    std::u32string text;
    const std::u32string chunk = U"가나다 라마 Hello world 문단 ";
    while (static_cast<int>(text.size()) < n) text += chunk;
    std::vector<edit::ParagraphStyleRun> runs{{0, text}};
    const double t0 = now_ms();
    int reps = 0;
    while (now_ms() - t0 < 200) {
      (void)edit::layout_paragraph(
          runs, [](int, char32_t c) { return c < 128 ? 5.5 : 11.0; }, [](int) { return 11.0; },
          300.0, 0.0, engine::ParagraphAlign::kJustified);
      ++reps;
    }
    std::printf("layout_paragraph %5d chars: %.3f ms\n", n, (now_ms() - t0) / reps);
  }
  return 0;
}

// 글꼴에 없는 글자에 주황 물결 밑줄
class MissingHighlighter final : public QSyntaxHighlighter {
 public:
  MissingHighlighter(QTextDocument* doc, std::shared_ptr<const edit::FontFace> face)
      : QSyntaxHighlighter(doc), face_(std::move(face)) {}
  int calls = 0;

 protected:
  void highlightBlock(const QString& text) override {
    ++calls;
    QTextCharFormat bad;
    bad.setUnderlineStyle(QTextCharFormat::WaveUnderline);
    bad.setUnderlineColor(QColor(0xE8, 0x7A, 0x00));  // 스파이크: 토큰 대신 고정 색
    int i = 0;
    for (const char32_t c : text.toStdU32String()) {
      const int len = c > 0xFFFF ? 2 : 1;
      if (!face_->missing(QString::fromStdU32String(std::u32string(1, c)).toStdString()).empty())
        setFormat(i, len, bad);
      i += len;
    }
  }

 private:
  std::shared_ptr<const edit::FontFace> face_;
};

int run_ime(const QString& font_path) {
  auto face = edit::FontFace::load(path_from_utf8(font_path.toStdString()));
  if (!face) return 2;
  QPlainTextEdit edit;
  edit.setPlainText(QStringLiteral("가나 "));
  auto* hl = new MissingHighlighter(edit.document(), *face);
  edit.show();
  edit.setFocus();
  edit.moveCursor(QTextCursor::End);
  auto send = [&](const QString& preedit, const QString& commit) {
    QList<QInputMethodEvent::Attribute> attrs;
    attrs.append({QInputMethodEvent::Cursor, static_cast<int>(preedit.size()), 1, {}});
    QInputMethodEvent ev(preedit, attrs);
    ev.setCommitString(commit);
    QApplication::sendEvent(&edit, &ev);
  };
  // ㅎ → 하 → 한 (조합 중) → "한" 확정 + 다음 조합 ㄱ → 글 → 확정
  send(QStringLiteral("ㅎ"), {});
  send(QStringLiteral("하"), {});
  send(QStringLiteral("한"), {});
  const QString preedit = edit.textCursor().block().layout()->preeditAreaText();
  const QRect caret = edit.inputMethodQuery(Qt::ImCursorRectangle).toRect();
  send(QStringLiteral("ㄱ"), QStringLiteral("한"));
  send(QStringLiteral("글"), {});
  send({}, QStringLiteral("글"));
  // 글꼴에 없는 글자 (이모지 — Noto Sans KR 에 없다) 를 넣고 밑줄 확인
  edit.insertPlainText(QString::fromUtf8("\xF0\x9F\x98\x80"));
  const int calls_before = hl->calls;
  QApplication::processEvents();
  std::printf("highlight calls before events=%d after=%d\n", calls_before, hl->calls);
  const QString text = edit.toPlainText();
  bool underlined = false;
  for (const auto& r : edit.document()->firstBlock().layout()->formats())
    underlined |= r.format.underlineStyle() == QTextCharFormat::WaveUnderline;
  std::printf("preedit during compose='%s' caret=(%d,%d %dx%d)\n", preedit.toUtf8().constData(),
              caret.x(), caret.y(), caret.width(), caret.height());
  std::printf(
      "final text='%s' expected='가나 한글😀' -> %s; wave underline on missing: %s; "
      "highlight calls=%d\n",
      text.toUtf8().constData(),
      text == QString::fromUtf8("가나 한글\xF0\x9F\x98\x80") ? "OK" : "MISMATCH",
      underlined ? "yes" : "no", hl->calls);
  // 2단계: 첫 강조가 끝난 뒤 조합·입력 — 글자마다 다시 강조되는지, 조합 글이 남는지
  const int c0 = hl->calls;
  send(QStringLiteral("ㄷ"), {});
  send(QStringLiteral("다"), {});
  const QString pre2 = edit.textCursor().block().layout()->preeditAreaText();
  const int c1 = hl->calls;
  send({}, QStringLiteral("다"));
  edit.insertPlainText(QString::fromUtf8("\xF0\x9F\x98\x81"));
  int waves = 0;
  for (const auto& r : edit.document()->firstBlock().layout()->formats())
    waves += r.format.underlineStyle() == QTextCharFormat::WaveUnderline;
  std::printf(
      "phase2: calls during compose +%d, after commit+insert +%d, preedit='%s', "
      "wave ranges=%d, text='%s'\n",
      c1 - c0, hl->calls - c1, pre2.toUtf8().constData(), waves,
      edit.toPlainText().toUtf8().constData());
  // 비용: 2,000 글자 한 블록 다시 강조
  edit.setPlainText(QString(1000, QChar(0xAC00)) + QString(1000, QLatin1Char('a')));
  QApplication::processEvents();
  const double t0 = now_ms();
  for (int k = 0; k < 20; ++k) edit.insertPlainText(QStringLiteral("b"));
  std::printf("2,000-char block: %.2f ms per keystroke (highlight + layout)\n",
              (now_ms() - t0) / 20);
  return 0;
}

int run_rotated(int argc, char** argv) {
  engine::PdfiumLibrary::Options lib;
  engine::PdfiumLibrary library(lib);
  int pages = 0, rotated_pages = 0, lines = 0, rotated_lines = 0, vertical = 0, para_lines = 0;
  for (int i = 0; i < argc; ++i) {
    auto doc = PdfiumDocument::open(path_from_utf8(argv[i]));
    if (!doc) continue;
    for (int page = 0; page < doc->page_count(); ++page) {
      ++pages;
      auto rot = doc->page_rotation(page);
      const bool rotated = rot && *rot != 0;
      rotated_pages += rotated;
      auto ls = doc->text_lines(page);
      if (!ls) continue;
      for (const auto& l : *ls) {
        ++lines;
        if (rotated && l.editable) ++rotated_lines;
        if (l.reason == "vertical") ++vertical;
        if (l.paragraph) ++para_lines;
      }
    }
  }
  std::printf(
      "pages=%d rotated=%d | lines=%d editable-on-rotated=%d vertical(refused)=%d "
      "in-paragraph=%d\n",
      pages, rotated_pages, lines, rotated_lines, vertical, para_lines);
  return 0;
}

// 줄바꿈을 호출자가 정하는 문서 배치 (한 블록 평문). breaks(text) = 줄마다 UTF-16 글자 수
class FixedBreakLayout final : public QAbstractTextDocumentLayout {
 public:
  using Breaker = std::function<std::vector<int>(const QString&)>;
  FixedBreakLayout(QTextDocument* doc, Breaker breaker, double leading)
      : QAbstractTextDocumentLayout(doc), breaker_(std::move(breaker)), leading_(leading) {}
  int layouts = 0;

  void draw(QPainter* painter, const PaintContext& ctx) override {
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      QVector<QTextLayout::FormatRange> sel;
      const int bpos = b.position();
      for (const auto& s : ctx.selections) {
        QTextLayout::FormatRange r;
        r.start = s.cursor.selectionStart() - bpos;
        r.length = s.cursor.selectionEnd() - s.cursor.selectionStart();
        r.format = s.format;
        sel.push_back(r);
      }
      b.layout()->draw(painter, {}, sel);
      if (ctx.cursorPosition >= bpos && ctx.cursorPosition <= bpos + b.length())
        b.layout()->drawCursor(painter, {}, ctx.cursorPosition - bpos);
    }
  }
  int hitTest(const QPointF& point, Qt::HitTestAccuracy) const override {
    const QTextBlock b = document()->begin();
    QTextLayout* l = b.layout();
    for (int i = 0; i < l->lineCount(); ++i) {
      const QTextLine line = l->lineAt(i);
      if (point.y() < line.y() + line.height() || i + 1 == l->lineCount())
        return b.position() + line.xToCursor(point.x());
    }
    return b.position();
  }
  int pageCount() const override { return 1; }
  QSizeF documentSize() const override { return size_; }
  QRectF frameBoundingRect(QTextFrame*) const override { return {{0, 0}, size_}; }
  QRectF blockBoundingRect(const QTextBlock& block) const override {
    return block.layout()->boundingRect();
  }

 protected:
  void documentChanged(int, int, int) override {
    ++layouts;
    double y = 0;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      QTextLayout* l = b.layout();
      // 조합 중 글자도 줄 나누기에 넣는다 (Qt 는 preedit 을 블록 글에 끼워 배치한다)
      QString text = b.text();
      if (!l->preeditAreaText().isEmpty())
        text.insert(l->preeditAreaPosition(), l->preeditAreaText());
      const std::vector<int> cols = breaker_(text);
      l->beginLayout();
      std::size_t i = 0;
      for (;;) {
        QTextLine line = l->createLine();
        if (!line.isValid()) break;
        if (i < cols.size())
          line.setNumColumns(cols[i++]);
        else
          line.setLineWidth(1e6);  // 남은 글 (조합 중 글자 등)
        line.setPosition({0, y});
        y += leading_;
      }
      l->endLayout();
    }
    size_ = {800, y};
    emit documentSizeChanged(size_);
    emit update();
  }

 private:
  Breaker breaker_;
  double leading_;
  QSizeF size_;
};

int run_fixed(const QString& font_path) {
  const int fid = QFontDatabase::addApplicationFont(font_path);
  QFont font(QFontDatabase::applicationFontFamilies(fid).value(0));
  font.setPixelSize(16);
  // 줄 나누기 규칙 대신 시험용: 낱말 4개마다 (공백 뒤)
  int breaker_calls = 0;
  auto breaker = [&](const QString& text) {
    ++breaker_calls;
    std::vector<int> cols;
    int start = 0, words = 0;
    for (int i = 0; i < text.size(); ++i)
      if (text[i] == QLatin1Char(' ') && ++words % 4 == 0) {
        cols.push_back(i + 1 - start);
        start = i + 1;
      }
    cols.push_back(static_cast<int>(text.size()) - start);
    return cols;
  };
  QTextEdit edit;
  edit.setFont(font);
  edit.document()->setDefaultFont(font);
  auto* layout = new FixedBreakLayout(edit.document(), breaker, 24.0);
  edit.document()->setDocumentLayout(layout);
  new MissingHighlighter(edit.document(),
                         *edit::FontFace::load(path_from_utf8(font_path.toStdString())));
  edit.resize(600, 300);
  edit.show();
  edit.setPlainText(QStringLiteral("하나 둘 셋 넷 다섯 여섯 일곱 여덟 아홉 열"));
  QApplication::processEvents();
  auto starts = [&] {
    QString out;
    QTextLayout* l = edit.document()->begin().layout();
    for (int i = 0; i < l->lineCount(); ++i) out += QString::number(l->lineAt(i).textStart()) + ",";
    return out;
  };
  std::printf("fixed layout line starts=%s (expect 0,12,25,)\n", starts().toUtf8().constData());
  // 끝에 한글 조합
  edit.moveCursor(QTextCursor::End);
  auto send = [&](const QString& preedit, const QString& commit) {
    QList<QInputMethodEvent::Attribute> attrs;
    attrs.append({QInputMethodEvent::Cursor, static_cast<int>(preedit.size()), 1, {}});
    QInputMethodEvent ev(preedit, attrs);
    ev.setCommitString(commit);
    QApplication::sendEvent(&edit, &ev);
  };
  send(QStringLiteral(" 하"), {});
  send(QStringLiteral(" 한"), {});
  const QString pre = edit.document()->begin().layout()->preeditAreaText();
  const QRect caret = edit.inputMethodQuery(Qt::ImCursorRectangle).toRect();
  send({}, QStringLiteral(" 한"));
  std::printf("compose preedit='%s' caret=(%d,%d %dx%d) text='%s'\n", pre.toUtf8().constData(),
              caret.x(), caret.y(), caret.width(), caret.height(),
              edit.toPlainText().toUtf8().constData());
  // 클릭으로 커서 옮기기: 둘째 줄 첫 글자 근처
  const QPoint click(edit.viewport()->mapFrom(&edit, QPoint(0, 0)) + QPoint(6, 24 + 8));
  QMouseEvent press(QEvent::MouseButtonPress, click, edit.viewport()->mapToGlobal(click),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, click, edit.viewport()->mapToGlobal(click),
                      Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(edit.viewport(), &press);
  QApplication::sendEvent(edit.viewport(), &release);
  std::printf("click on line 2 -> cursor %d (line 2 starts at 12)\n", edit.textCursor().position());
  // 키보드 이동: 아래 화살표
  edit.moveCursor(QTextCursor::Start);
  QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
  QApplication::sendEvent(&edit, &down);
  std::printf("Down from start -> cursor %d; layouts=%d breaker calls=%d\n",
              edit.textCursor().position(), layout->layouts, breaker_calls);
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  if (argc < 2) return 1;
  const std::string mode = argv[1];
  if (mode == "rotated") return run_rotated(argc - 2, argv + 2);
  if (argc < 3) return 1;
  const QString font = QString::fromUtf8(argv[2]);
  if (mode == "breaks") return run_breaks(font, argc - 3, argv + 3);
  if (mode == "cost") return run_cost(font, argc - 3, argv + 3);
  if (mode == "ime") return run_ime(font);
  if (mode == "fixed") return run_fixed(font);
  if (mode == "fontcheck") {
    const int fid = QFontDatabase::addApplicationFont(font);
    const QString fam = QFontDatabase::applicationFontFamilies(fid).value(0);
    std::printf("family=%s styles=%s\n", fam.toUtf8().constData(),
                QFontDatabase::styles(fam).join(QStringLiteral("|")).toUtf8().constData());
    auto face = edit::FontFace::load(path_from_utf8(font.toStdString()));
    const QString sample = QStringLiteral("The quick brown fox 첫째 둘째 가나다라");
    const double hb = (*face)->shape(sample.toStdString(), 176).width;
    auto show = [&](const char* what, QFont f) {
      f.setPixelSize(176);
      std::printf("%-28s Qt/HB=%.4f\n", what, QFontMetricsF(f).horizontalAdvance(sample) / hb);
    };
    show("plain", QFont(fam));
    QFont w(fam);
    w.setWeight(QFont::Normal);
    show("setWeight(Normal)", w);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    QFont v(fam);
    v.setVariableAxis(QFont::Tag("wght"), 400);
    show("setVariableAxis(wght 400)", v);
#endif
    show("database Regular", QFontDatabase::font(fam, QStringLiteral("Regular"), 12));
    return 0;
  }
  return 1;
}

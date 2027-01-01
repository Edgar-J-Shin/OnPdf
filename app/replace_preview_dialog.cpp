#include "replace_preview_dialog.h"

#include "design/components.h"
#include "design/theme.h"
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>
#include <algorithm>
#include <map>
#include <set>

namespace onpdf::app {
namespace {

// 바뀐 자리가 보이게 앞뒤를 줄인 글. 앞·뒤 공통 부분을 걷어 바뀐 범위를 찾는다
QString excerpt(const QString& before, const QString& after) {
  qsizetype same = 0;
  while (same < before.size() && same < after.size() && before[same] == after[same]) ++same;
  const qsizetype from = same > 24 ? same - 20 : 0;
  QString out = after.mid(from, 90).simplified();
  if (from > 0) out.prepend(QStringLiteral("…"));
  if (from + 90 < after.size()) out.append(QStringLiteral("…"));
  return out;
}

}  // namespace

QString ReplacePreviewDialog::skip_text(edit::ReplaceSkip reason) {
  switch (reason) {
    case edit::ReplaceSkip::kNotEditable:
      return tr("text that cannot be edited");
    case edit::ReplaceSkip::kMixedStyle:
      return tr("mixed styles that would be lost");
    case edit::ReplaceSkip::kNoRoom:
      return tr("not enough room");
    case edit::ReplaceSkip::kNoGlyph:
      return tr("no font has the characters");
    case edit::ReplaceSkip::kNotFound:
      return tr("not page text");
    case edit::ReplaceSkip::kFailed:
      return tr("would affect other content");
  }
  return {};
}

QString ReplacePreviewDialog::skipped_summary(const std::vector<edit::ReplaceSkipped>& skipped) {
  std::map<edit::ReplaceSkip, int> counts;
  for (const auto& s : skipped) counts[s.reason] += s.count;
  QStringList parts;
  for (const auto& [reason, count] : counts)
    parts << tr("%1: %n place(s)", nullptr, count).arg(skip_text(reason));
  return parts.join(QStringLiteral(" · "));
}

ReplacePreviewDialog::ReplacePreviewDialog(const edit::ReplacePlan& plan, const QString& query,
                                           const QString& replacement, QWidget* parent)
    : QDialog(parent) {
  setObjectName(QStringLiteral("replace_preview"));
  setWindowTitle(tr("Replace All"));
  auto* layout = new QVBoxLayout(this);
  layout->setSpacing(design::space::kM);
  const auto label = [&](const QString& text, const char* name) {
    auto* l = new QLabel(text, this);
    l->setObjectName(QLatin1String(name));
    l->setTextFormat(Qt::PlainText);  // 문서의 글이 들어간다
    l->setWordWrap(true);
    layout->addWidget(l);
    return l;
  };
  std::set<int> pages;
  QString missing;
  QStringList families;
  int substituted = 0;
  for (const auto& item : plan.items) {
    pages.insert(item.page);
    if (item.substituted.empty()) continue;
    substituted += item.count;
    for (const QChar c : QString::fromStdString(item.substituted))
      if (!missing.contains(c) && missing.size() < 30) missing += c;
    const QString family = QString::fromStdString(item.substitute_family);
    if (!family.isEmpty() && !families.contains(family)) families << family;
  }
  const int count = plan.match_count();
  label(count == 0
            ? tr("None of the matches can be replaced.")
            : tr("Replace \"%1\" with \"%2\" in %n place(s)", nullptr, count)
                      .arg(query, replacement) +
                  QStringLiteral(" · ") + tr("%n page(s)", nullptr, static_cast<int>(pages.size())),
        "replace_summary");
  if (substituted > 0) {
    design::style_notice_banner(*label(
        tr("%n place(s) will use another font (%1) because the original font cannot draw: %2",
           nullptr, substituted)
            .arg(families.join(QStringLiteral(", ")), missing),
        "replace_substitution"));
  }
  if (!plan.skipped.empty())
    label(tr("Left as is — %1").arg(skipped_summary(plan.skipped)), "replace_skipped");

  auto* list = new QListWidget(this);
  list->setObjectName(QStringLiteral("replace_list"));
  list->setSelectionMode(QAbstractItemView::NoSelection);
  list->setAlternatingRowColors(true);
  list->setWordWrap(true);
  list->setResizeMode(QListView::Adjust);
  list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  list->setFocusPolicy(Qt::NoFocus);
  for (const auto& item : plan.items) {
    if (list->count() >= kMaxRows) break;
    const QString before = QString::fromStdString(item.before);
    const QString after = QString::fromStdString(item.after);
    QString row = tr("Page %1").arg(item.page + 1) + QStringLiteral(" · ") + excerpt(before, after);
    if (item.count > 1) row += QStringLiteral("  ") + tr("(%n place(s))", nullptr, item.count);
    if (!item.substituted.empty()) row += QStringLiteral("  ") + tr("(another font)");
    auto* entry = new QListWidgetItem(row, list);
    entry->setToolTip(before.toHtmlEscaped());
  }
  layout->addWidget(list, 1);
  label(tr("Text that turns out to have no room is skipped. Undo brings everything back at once."),
        "replace_note");

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
  QPushButton* go = buttons->addButton(tr("Replace All"), QDialogButtonBox::AcceptRole);
  go->setObjectName(QStringLiteral("replace_go"));
  go->setEnabled(count > 0);
  go->setDefault(count > 0);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  layout->addWidget(buttons);
  resize(520, 420);
}

}  // namespace onpdf::app

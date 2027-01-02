#include "recent_documents.h"

#include "design/components.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "i18n.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QUrl>

namespace onpdf::app {

#if defined(Q_OS_MACOS)
bool reveal_in_finder(const QString& path);  // reveal_apple.mm
#endif

namespace {

constexpr qreal kRadius = 8.0;
constexpr int kCardPad = 12;
constexpr int kRowThumbW = 32;
constexpr int kRowThumbH = 40;

QColor qc(const design::Rgba& c) {
  return design::to_qcolor(c);
}

// 자물쇠 (열기 암호 문서): 고리 + 몸통
void paint_lock(QPainter& p, const QRectF& area, const QColor& color) {
  const qreal s = std::min(area.width(), area.height()) * 0.28;
  const QPointF c = area.center();
  const QRectF body(c.x() - s / 2, c.y() - s * 0.1, s, s * 0.75);
  p.save();
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(color, std::max(1.5, s / 9), Qt::SolidLine, Qt::RoundCap));
  p.setBrush(Qt::NoBrush);
  const QRectF shackle(c.x() - s * 0.32, c.y() - s * 0.55, s * 0.64, s * 0.9);
  p.drawArc(shackle, 0, 180 * 16);
  p.drawLine(QPointF(shackle.left(), shackle.center().y()), QPointF(shackle.left(), body.top()));
  p.drawLine(QPointF(shackle.right(), shackle.center().y()), QPointF(shackle.right(), body.top()));
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  p.drawRoundedRect(body, s / 8, s / 8);
  p.restore();
}

// 문서 자리표시: 글줄 몇 개 (시안의 회색 줄)
void paint_placeholder_lines(QPainter& p, const QRectF& area, const QColor& color) {
  p.save();
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  const qreal pad = area.width() * 0.11;
  qreal y = area.top() + pad;
  const qreal h = std::max(2.0, area.height() * 0.025);
  const qreal widths[] = {0.6, 0.85, 0.7, 1.0, 0.85, 0.7};
  for (const qreal w : widths) {
    p.drawRoundedRect(QRectF(area.left() + pad, y, (area.width() - 2 * pad) * w, h), h / 2, h / 2);
    y += area.height() * 0.1;
    if (y > area.bottom() - pad) break;
  }
  p.restore();
}

// 고정 핀: 둥근 머리 + 침
void paint_pin(QPainter& p, const QRectF& area, const QColor& color) {
  p.save();
  p.setRenderHint(QPainter::Antialiasing);
  const qreal s = std::min(area.width(), area.height());
  const QPointF c = area.center();
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  p.drawEllipse(QPointF(c.x(), c.y() - s * 0.15), s * 0.28, s * 0.28);
  p.setPen(QPen(color, std::max(1.2, s / 10), Qt::SolidLine, Qt::RoundCap));
  p.drawLine(QPointF(c.x(), c.y() + s * 0.1), QPointF(c.x(), c.y() + s * 0.45));
  p.restore();
}

// 썸네일 칸: 이미지가 있으면 가운데 맞춤 + 얇은 테두리, 없으면 바탕 + 자리표시/자물쇠
void paint_thumb(QPainter& p, const QRectF& box, const QImage& thumb, bool locked) {
  const design::ShellRoles& shell = design::current().shell;
  p.save();
  p.setRenderHint(QPainter::SmoothPixmapTransform);
  if (!thumb.isNull()) {
    QSizeF size = QSizeF(thumb.size()).scaled(box.size(), Qt::KeepAspectRatio);
    const QRectF target(box.center().x() - size.width() / 2, box.center().y() - size.height() / 2,
                        size.width(), size.height());
    p.drawImage(target, thumb);
    p.setPen(QPen(qc(shell.line), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRect(target.adjusted(0.5, 0.5, -0.5, -0.5));
  } else {
    p.setPen(QPen(qc(shell.line), 1.0));
    p.setBrush(qc(shell.track));
    p.drawRect(box.adjusted(0.5, 0.5, -0.5, -0.5));
    if (locked) {
      paint_lock(p, box, qc(shell.text_muted));
    } else {
      paint_placeholder_lines(p, box, qc(shell.line));
    }
  }
  p.restore();
}

}  // namespace

// ---------------------------------------------------------------- 시각 글

QString recent_time_text(const QDateTime& when, const QDateTime& now) {
  if (!when.isValid()) return {};
  // 시스템 로캘이 아니라 앱 화면 언어로 — 영어 화면에 한국 로캘(또는 그 반대)이 섞이지 않게
  const QLocale locale(current_language() == Language::kKorean ? QLocale::Korean
                                                               : QLocale::English);
  const qint64 seconds = when.secsTo(now);
  if (seconds >= 0 && seconds < 60) return RecentModel::tr("Just now");
  const QDate day = when.toLocalTime().date();
  const QDate today = now.toLocalTime().date();
  if (day == today)
    return RecentModel::tr("Today %1")
        .arg(locale.toString(when.toLocalTime().time(), QLocale::ShortFormat));
  if (day == today.addDays(-1)) return RecentModel::tr("Yesterday");
  if (day.year() == today.year() && day < today)
    return locale.toString(day, RecentModel::tr("MMMM d", "date format of this year's dates"));
  return day.toString(QStringLiteral("yyyy-MM-dd"));
}

QString recent_meta_text(const RecentEntry& entry, const QDateTime& now) {
  QStringList parts;
  const QString time = recent_time_text(entry.opened, now);
  if (!time.isEmpty()) parts << time;
  if (entry.pages >= 0) parts << RecentModel::tr("%n page(s)", nullptr, entry.pages);
  return parts.join(QStringLiteral(" · "));
}

QString reveal_in_file_manager_text() {
  // 번역 문맥은 처음 이 문구를 쓴 시작 화면 그대로
#if defined(Q_OS_MACOS)
  return QCoreApplication::translate("onpdf::app::StartPage", "Show in Finder");
#elif defined(Q_OS_WIN)
  return QCoreApplication::translate("onpdf::app::StartPage", "Show in Explorer");
#else
  return QCoreApplication::translate("onpdf::app::StartPage", "Show in Folder");
#endif
}

bool reveal_in_file_manager(const QString& path) {
  const QFileInfo info(path);
  if (!info.exists()) return false;
#if defined(Q_OS_MACOS)
  if (reveal_in_finder(info.absoluteFilePath())) return true;  // NSWorkspace (#360)
#elif defined(Q_OS_WIN)
  if (QProcess::startDetached(
          QStringLiteral("explorer.exe"),
          {QStringLiteral("/select,") + QDir::toNativeSeparators(info.absoluteFilePath())}))
    return true;
#endif
  return QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()));
}

// ---------------------------------------------------------------- 모델

void RecentModel::set_documents(std::vector<RecentDocument> documents) {
  beginResetModel();
  docs_ = std::move(documents);
  endResetModel();
}

int RecentModel::rowCount(const QModelIndex& parent) const {
  return parent.isValid() ? 0 : static_cast<int>(docs_.size());
}

QVariant RecentModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) return {};
  const RecentDocument& doc = docs_[static_cast<size_t>(index.row())];
  const QFileInfo info(doc.entry.path);
  switch (role) {
    case Qt::DisplayRole:
    case Qt::AccessibleTextRole:
      return info.fileName();
    case Qt::ToolTipRole:
      return QDir::toNativeSeparators(doc.entry.path);
    case kPathRole:
      return doc.entry.path;
    case kPinnedRole:
      return doc.entry.pinned;
    case kLockedRole:
      return doc.entry.locked;
    case kMetaRole:
      return recent_meta_text(doc.entry, now_.isValid() ? now_ : QDateTime::currentDateTime());
    case kFolderRole:
      return QDir::toNativeSeparators(info.absolutePath());
    case kThumbRole:
      return doc.thumb;
    default:
      return {};
  }
}

// ---------------------------------------------------------------- delegate

QSize RecentDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
  Q_UNUSED(index);
  if (list_) return {option.rect.width() > 0 ? option.rect.width() : 400, kRowHeight};
  return {kCardWidth, kCardHeight};
}

void RecentDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                           const QModelIndex& index) const {
  painter->save();
  if (list_) {
    paint_row(*painter, option, index);
  } else {
    paint_card(*painter, option, index);
  }
  painter->restore();
}

void RecentDelegate::paint_card(QPainter& p, const QStyleOptionViewItem& option,
                                const QModelIndex& index) const {
  const design::ShellRoles& shell = design::current().shell;
  const bool hot = (option.state & (QStyle::State_MouseOver | QStyle::State_Selected)) != 0;
  p.setRenderHint(QPainter::Antialiasing);
  const QRectF card = QRectF(option.rect).adjusted(0.75, 0.75, -4.75, -4.75);
  QPainterPath path;
  path.addRoundedRect(card, kRadius, kRadius);
  p.fillPath(path, qc(shell.surface));
  p.setPen(QPen(qc(hot ? shell.brand : shell.line), hot ? 1.5 : 1.0));
  if ((option.state & QStyle::State_HasFocus) && !hot)
    p.setPen(QPen(qc(shell.brand), 1.0, Qt::DashLine));
  p.drawPath(path);

  const QRectF thumb(card.left() + kCardPad, card.top() + kCardPad, kThumbWidth, kThumbHeight);
  paint_thumb(p, thumb, index.data(RecentModel::kThumbRole).value<QImage>(),
              index.data(RecentModel::kLockedRole).toBool());

  const int left = static_cast<int>(card.left()) + kCardPad;
  const int width = static_cast<int>(card.width()) - 2 * kCardPad;
  int y = static_cast<int>(thumb.bottom()) + design::space::kS;
  const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
  const QFontMetrics fs(strong);
  const bool pinned = index.data(RecentModel::kPinnedRole).toBool();
  const int pin = pinned ? fs.height() : 0;
  p.setFont(strong);
  p.setPen(qc(shell.text));
  p.drawText(QRect(left, y, width - pin, fs.height()), Qt::AlignLeft | Qt::AlignVCenter,
             fs.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, width - pin));
  if (pinned) paint_pin(p, QRectF(left + width - pin, y, pin, fs.height()), qc(shell.brand));
  y += fs.height() + 2;
  const QFont caption = design::font(design::TextRole::kCaption, option.font);
  const QFontMetrics fc(caption);
  p.setFont(caption);
  p.setPen(qc(shell.text_muted));
  p.drawText(QRect(left, y, width, fc.height()), Qt::AlignLeft | Qt::AlignVCenter,
             fc.elidedText(index.data(RecentModel::kMetaRole).toString(), Qt::ElideRight, width));
}

void RecentDelegate::paint_row(QPainter& p, const QStyleOptionViewItem& option,
                               const QModelIndex& index) const {
  const design::ShellRoles& shell = design::current().shell;
  const bool hot = (option.state & (QStyle::State_MouseOver | QStyle::State_Selected)) != 0;
  p.setRenderHint(QPainter::Antialiasing);
  const QRectF row = QRectF(option.rect).adjusted(0.75, 1.75, -0.75, -1.75);
  QPainterPath path;
  path.addRoundedRect(row, kRadius / 2, kRadius / 2);
  if (hot) {
    p.fillPath(path, qc(shell.brand_soft));
  }
  if (option.state & QStyle::State_HasFocus) {
    p.setPen(QPen(qc(shell.brand), 1.0, Qt::DashLine));
    p.drawPath(path);
  }
  const int pad = design::space::kS;
  const QRectF thumb(row.left() + pad, row.center().y() - kRowThumbH / 2.0, kRowThumbW, kRowThumbH);
  paint_thumb(p, thumb, index.data(RecentModel::kThumbRole).value<QImage>(),
              index.data(RecentModel::kLockedRole).toBool());

  const QFont strong = design::font(design::TextRole::kBodyStrong, option.font);
  const QFont caption = design::font(design::TextRole::kCaption, option.font);
  const QFontMetrics fs(strong);
  const QFontMetrics fc(caption);
  const QString meta = index.data(RecentModel::kMetaRole).toString();
  const int meta_w = std::min(fc.horizontalAdvance(meta), static_cast<int>(row.width() / 3));
  const int left = static_cast<int>(thumb.right()) + pad;
  const int right = static_cast<int>(row.right()) - pad;
  const bool pinned = index.data(RecentModel::kPinnedRole).toBool();
  const int pin = pinned ? fs.height() : 0;
  const int text_w = std::max(0, right - meta_w - pad - left - pin);
  const int top = static_cast<int>(row.center().y()) - (fs.height() + fc.height()) / 2;
  p.setFont(strong);
  p.setPen(qc(shell.text));
  p.drawText(QRect(left, top, text_w, fs.height()), Qt::AlignLeft | Qt::AlignVCenter,
             fs.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, text_w));
  if (pinned) paint_pin(p, QRectF(left + text_w, top, pin, fs.height()), qc(shell.brand));
  p.setFont(caption);
  p.setPen(qc(shell.text_muted));
  p.drawText(QRect(left, top + fs.height(), text_w + pin, fc.height()),
             Qt::AlignLeft | Qt::AlignVCenter,
             fc.elidedText(index.data(RecentModel::kFolderRole).toString(), Qt::ElideMiddle,
                           text_w + pin));
  p.drawText(
      QRect(right - meta_w, static_cast<int>(row.top()), meta_w, static_cast<int>(row.height())),
      Qt::AlignRight | Qt::AlignVCenter, fc.elidedText(meta, Qt::ElideRight, meta_w));
}

}  // namespace onpdf::app

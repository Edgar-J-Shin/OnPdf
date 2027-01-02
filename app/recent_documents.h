#pragma once

// 시작 화면의 최근 문서 (#338, Figma 8:320): 항목·모델·카드/목록 delegate·시각 글.
// 데이터는 Settings::recent_documents() + recent_thumbs 가 채우고, StartPage 가 모델을 소유한다.

#include "settings.h"
#include <QAbstractListModel>
#include <QDateTime>
#include <QImage>
#include <QStyledItemDelegate>
#include <vector>

namespace onpdf::app {

struct RecentDocument {
  RecentEntry entry;
  QImage thumb;  // 첫 쪽 (없으면 null — 자리표시, entry.locked 면 자물쇠)
};

class RecentModel : public QAbstractListModel {
  Q_OBJECT
 public:
  enum Role {
    kPathRole = Qt::UserRole + 1,
    kPinnedRole,
    kMetaRole,    // "시각 · N쪽"
    kFolderRole,  // 폴더 (네이티브 구분자)
    kThumbRole,   // QImage
    kLockedRole,
  };
  using QAbstractListModel::QAbstractListModel;

  void set_documents(std::vector<RecentDocument> documents);
  [[nodiscard]] const std::vector<RecentDocument>& documents() const noexcept { return docs_; }
  void set_now(const QDateTime& now) { now_ = now; }  // 테스트 (비면 현재 시각)

  [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
  [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;

 private:
  std::vector<RecentDocument> docs_;
  QDateTime now_;
};

class RecentDelegate : public QStyledItemDelegate {
  Q_OBJECT
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  static constexpr int kCardWidth = 154;  // 칸 (카드 150 + 틈 4)
  static constexpr int kCardHeight = 234;
  static constexpr int kThumbWidth = 124;
  static constexpr int kThumbHeight = 160;
  static constexpr int kRowHeight = 56;

  void set_list_mode(bool on) { list_ = on; }
  [[nodiscard]] bool list_mode() const noexcept { return list_; }

  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;
  [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem& option,
                               const QModelIndex& index) const override;

 private:
  void paint_card(QPainter& p, const QStyleOptionViewItem& option, const QModelIndex& index) const;
  void paint_row(QPainter& p, const QStyleOptionViewItem& option, const QModelIndex& index) const;
  bool list_ = false;
};

// 카드의 시각: "Just now" · "Today 3:10 PM" · "Yesterday" · "December 9" · "2025-12-09"
[[nodiscard]] QString recent_time_text(const QDateTime& when, const QDateTime& now);
// "시각 · N쪽" (모르는 쪽은 뺀다)
[[nodiscard]] QString recent_meta_text(const RecentEntry& entry, const QDateTime& now);

// 파일 관리자에서 그 파일을 보인다 (macOS Finder 선택·Windows 탐색기 선택, 그 밖은 폴더 열기)
bool reveal_in_file_manager(const QString& path);
// 그 동작의 메뉴 글 — "Finder에서 보기"·"탐색기에서 보기"·"폴더에서 보기" (시작 화면·탭 메뉴, #486)
[[nodiscard]] QString reveal_in_file_manager_text();

}  // namespace onpdf::app

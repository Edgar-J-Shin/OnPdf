#pragma once

// 글꼴 고르기 펼침 목록 (#331): 검색칸 + 이 컴퓨터의 글꼴 패밀리. 선택 막대의 "글꼴 ▾" 과 편집 >
// 텍스트 > 글꼴… 이 같은 것을 쓴다. 첫 항목은 앱과 함께 온 기본 글꼴이고, 시스템 글꼴을 찾는 중이면
// 그 사실을 목록 아래에 보인다.

#include <QMenu>
#include <QStringList>

class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;

namespace onpdf::app {

class FontPopup : public QMenu {
  Q_OBJECT
 public:
  explicit FontPopup(QWidget* parent = nullptr);

  // default_name 은 기본 글꼴의 이름 (비면 항목을 넣지 않는다)
  void set_fonts(const QString& default_name, const QStringList& families, bool loading);
  // 지금 글꼴: 패밀리 이름, 빈 문자열 = 기본 글꼴, null = 목록에 없음
  void set_current(const QString& family);
  // 다음에 열 때 검색칸에 넣을 글 (#334 글꼴 대체 카드의 비슷한 글꼴 찾기)
  void set_query(const QString& query);
  [[nodiscard]] QLineEdit* search() const noexcept { return search_; }
  [[nodiscard]] QListWidget* list() const noexcept { return list_; }
  [[nodiscard]] QStringList visible_fonts() const;

 signals:
  void font_picked(const QString& family);  // 빈 문자열 = 기본 글꼴

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void showEvent(QShowEvent* event) override;

 private:
  void apply_filter(const QString& text);
  void pick(QListWidgetItem* item);
  void select_current();

  QLineEdit* search_ = nullptr;
  QListWidget* list_ = nullptr;
  QLabel* state_ = nullptr;
  QString current_;
  QString next_query_;
  bool loading_ = false;
};

}  // namespace onpdf::app

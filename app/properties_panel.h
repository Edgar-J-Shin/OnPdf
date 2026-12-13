#pragma once

// 속성 패널 (UX 개선 계획 4단계, Figma "속성 패널"). 문서 오른쪽에 붙어 지금 고른 주석의 종류·쪽·
// 작성자·수정 시각·내용을 보이고, 색·불투명도·굵기·메모 편집·삭제 버튼을 둔다. 버튼은 메인 창의
// QAction 을 그대로 써서 메뉴·도구 막대와 같은 동작·켜짐 상태를 갖는다. 보기 메뉴에서 켜고 끈다.

#include "onpdf/core/engine/annotation.h"

#include <QList>
#include <QWidget>
#include <optional>

class QAction;
class QLabel;
class QToolButton;
class QVBoxLayout;

namespace onpdf::app {

class PropertiesPanel : public QWidget {
  Q_OBJECT
 public:
  explicit PropertiesPanel(QWidget* parent = nullptr);

  // 버튼으로 보일 동작 (색 ▾ · 불투명도 ▾ · 굵기 ▾ · 메모 편집 · 삭제)
  void set_actions(const QList<QAction*>& actions);
  // 고른 주석. 없으면 안내 문구만 보인다
  void show_annotation(int page, const engine::AnnotationInfo& info);
  void clear();

  [[nodiscard]] bool showing_annotation() const noexcept { return !details_->isHidden(); }

 private:
  QLabel* placeholder_ = nullptr;
  QWidget* details_ = nullptr;
  QLabel* kind_ = nullptr;
  QLabel* page_ = nullptr;
  QLabel* author_ = nullptr;
  QLabel* modified_ = nullptr;
  QLabel* contents_ = nullptr;
  QVBoxLayout* buttons_ = nullptr;
  QList<QAction*> actions_;
};

// PDF 날짜 "D:20261213093000+09'00'" → "2026-12-13 09:30". 읽을 수 없으면 원래 문자열
[[nodiscard]] QString format_pdf_date(const std::string& pdf_date);

}  // namespace onpdf::app

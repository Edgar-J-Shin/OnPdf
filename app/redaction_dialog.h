#pragma once

// 리댁션 적용 확인 창 (#207): 표시 수·지울 글리프·이미지 요약, 덮개 색, 이미지 제거 여부, 적용할 수
// 없는 표시 목록(사유)과 "나머지만 적용". 미리보기(RedactionPreview)는 호출자가 워커에서 받아
// 넘긴다. 이미지 제거 체크를 끄면 수치만 다시 계산한다(재조회 없음)

#include "onpdf/core/engine/redaction.h"

#include <QDialog>
#include <vector>

class QCheckBox;
class QLabel;
class QListWidget;
class QPushButton;
class QRadioButton;
class QToolButton;

namespace onpdf::app {

class RedactionDialog : public QDialog {
  Q_OBJECT
 public:
  RedactionDialog(const engine::RedactionPreview& preview,
                  const std::vector<engine::RedactionMark>& marks, engine::RedactionOptions initial,
                  QWidget* parent = nullptr);

  [[nodiscard]] engine::RedactionOptions options() const;
  // 적용할 표시 index (건너뛸 표시 제외, 입력 순서)
  [[nodiscard]] std::vector<int> apply_indices() const;
  [[nodiscard]] bool has_skipped() const noexcept { return skipped_ > 0; }
  // 건너뛰는 이유의 사용자 문구 (상태 표시줄·목록 공용)
  [[nodiscard]] static QString skip_text(engine::RedactionSkip skip);

 private:
  void update_summary();

  engine::RedactionPreview preview_;
  engine::Color color_;
  int skipped_ = 0;
  int pages_ = 0;
  QLabel* summary_ = nullptr;
  QLabel* whole_warning_ = nullptr;
  QToolButton* color_button_ = nullptr;
  QCheckBox* remove_images_ = nullptr;
  QListWidget* skipped_list_ = nullptr;
  QRadioButton* apply_rest_ = nullptr;
  QPushButton* ok_ = nullptr;
};

}  // namespace onpdf::app

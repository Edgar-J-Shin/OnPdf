#pragma once

// "모두 바꾸기" 미리보기 (#467): 바꿀 곳 수·쪽 수, 원래 글꼴에 없어 다른 글꼴로 넣을 글자, 바꿀 수
// 없는 곳과 이유, 바꾼 뒤의 글 목록. 계획(ReplacePlan)은 호출자가 워커에서 받아 넘긴다

#include "onpdf/edit/replace_matches.h"

#include <QDialog>
#include <vector>

class QLabel;
class QListWidget;

namespace onpdf::app {

class ReplacePreviewDialog : public QDialog {
  Q_OBJECT
 public:
  ReplacePreviewDialog(const edit::ReplacePlan& plan, const QString& query,
                       const QString& replacement, QWidget* parent = nullptr);
  [[nodiscard]] static QString skip_text(edit::ReplaceSkip reason);
  // "이유 n곳 · 이유 n곳" (없으면 빈 글)
  [[nodiscard]] static QString skipped_summary(const std::vector<edit::ReplaceSkipped>& skipped);

  static constexpr int kMaxRows = 500;
};

}  // namespace onpdf::app

#pragma once

// 쪽을 이미지로 내보내기 (#385): 쪽 범위·형식·해상도. 결과만 돌려주고 파일 자리는 창이 묻는다

#include "page_image_job.h"
#include <QDialog>
#include <vector>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QRadioButton;

namespace onpdf::app {

class PageImageDialog : public QDialog {
  Q_OBJECT
 public:
  struct Context {
    std::vector<engine::PageSize> sizes;  // 쪽마다
    int current_page = 0;                 // 0 기준
    std::vector<int> selected;  // 썸네일에서 고른 쪽 (여럿이면 범위 칸에 채운다)
    bool pending_redactions = false;  // 적용하지 않은 리댁션 표시가 있다
  };

  PageImageDialog(Context context, const PageImageOptions& defaults, QWidget* parent = nullptr);

  [[nodiscard]] std::vector<int> pages() const;  // 0 기준, 오름차순. 범위가 틀리면 비어 있다
  [[nodiscard]] PageImageOptions options() const;

 private:
  void update_state();

  Context context_;
  QRadioButton* current_ = nullptr;
  QRadioButton* all_ = nullptr;
  QRadioButton* range_ = nullptr;
  QLineEdit* ranges_ = nullptr;
  QComboBox* format_ = nullptr;
  QComboBox* dpi_ = nullptr;
  QLabel* summary_ = nullptr;
  QDialogButtonBox* buttons_ = nullptr;
};

}  // namespace onpdf::app

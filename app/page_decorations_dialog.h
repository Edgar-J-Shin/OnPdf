#pragma once

// 쪽 꾸밈 대화상자 (#260): 쪽 번호·머리말·꼬리말·워터마크 설정과 현재 쪽 미리보기. 미리보기의
// 자리는 엔진과 같은 배치 함수(edit::layout_page_decorations)로 계산한다

#include "onpdf/edit/page_decorations.h"

#include <QDialog>
#include <QImage>
#include <memory>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QToolButton;

namespace onpdf::app {

class PageDecorationsDialog : public QDialog {
  Q_OBJECT
 public:
  enum class Outcome { kCancel, kApply, kClear };

  PageDecorationsDialog(const edit::PageDecorationSpec& initial, int decorated_pages,
                        int page_count, int current_page, engine::PageSize current_size,
                        std::shared_ptr<const edit::FontFace> face, QString font_family,
                        edit::DecorationContext context, QWidget* parent = nullptr);

  [[nodiscard]] edit::PageDecorationSpec spec() const;
  [[nodiscard]] Outcome outcome() const noexcept { return outcome_; }
  // 현재 쪽 그림 (워커 렌더가 늦게 온다)
  void set_page_image(QImage image);

 private:
  void update_state();  // 검증·단추·미리보기
  void render_preview();
  QToolButton* make_color_button(const char* name, engine::Color* target, bool with_alpha);

  std::shared_ptr<const edit::FontFace> face_;
  QString font_family_;
  edit::DecorationContext context_;
  int page_count_;
  int current_page_;
  engine::PageSize current_size_;
  QImage page_image_;
  Outcome outcome_ = Outcome::kCancel;
  engine::Color color_{0, 0, 0, 255};
  engine::Color watermark_color_{128, 128, 128, 64};

  QCheckBox* number_ = nullptr;
  QComboBox* number_format_ = nullptr;
  QSpinBox* start_ = nullptr;
  QComboBox* number_anchor_ = nullptr;
  QLineEdit* texts_[edit::kDecoAnchorCount] = {};
  QPlainTextEdit* watermark_ = nullptr;
  QDoubleSpinBox* watermark_size_ = nullptr;
  QDoubleSpinBox* watermark_angle_ = nullptr;
  QSpinBox* opacity_ = nullptr;
  QDoubleSpinBox* size_ = nullptr;
  QDoubleSpinBox* margin_ = nullptr;
  QRadioButton* all_pages_ = nullptr;
  QRadioButton* range_pages_ = nullptr;
  QRadioButton* odd_pages_ = nullptr;
  QRadioButton* even_pages_ = nullptr;
  QLineEdit* ranges_ = nullptr;
  QLabel* preview_ = nullptr;
  QLabel* preview_note_ = nullptr;
  QLabel* problem_ = nullptr;
  QPushButton* apply_ = nullptr;
};

}  // namespace onpdf::app

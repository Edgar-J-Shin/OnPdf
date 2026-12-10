#pragma once

// 쪽 꾸밈 대화상자 (#260): 쪽 번호·머리말·꼬리말·워터마크 설정과 현재 쪽 미리보기. 미리보기의
// 자리는 엔진과 같은 배치 함수(edit::layout_page_decorations)로 계산한다

#include "onpdf/edit/page_decorations.h"

#include <QDialog>
#include <QImage>
#include <memory>
#include <optional>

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
                        edit::DecorationContext context,
                        std::shared_ptr<const edit::DecorationImageSource> cached_image = nullptr,
                        QWidget* parent = nullptr);

  [[nodiscard]] edit::PageDecorationSpec spec() const;
  [[nodiscard]] Outcome outcome() const noexcept { return outcome_; }
  // 현재 쪽 그림 (워커 렌더가 늦게 온다)
  void set_page_image(QImage image);
  // 이미지 워터마크 원본 (#268): 새로 골랐거나 이 세션이 기억한 것. 없으면 문서 안 이미지를 둔다
  [[nodiscard]] std::shared_ptr<const edit::DecorationImageSource> image_source() const {
    return image_source_;
  }
  // "이 범위만 바꾸기" (#268)
  [[nodiscard]] bool only_targets() const;
  // [이미지 고르기…] 와 같다 (테스트 훅 — 파일 대화상자 없이)
  bool set_image_file(const QString& path);

 private:
  void update_state();  // 검증·단추·미리보기
  void render_preview();
  QToolButton* make_color_button(const char* name, engine::Color* target, bool with_alpha);
  void update_image_label();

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
  // 이미지 워터마크 (#268)
  std::optional<edit::DecorationImageRef> initial_image_;  // 문서에 있던 설정 (비교용)
  std::optional<edit::DecorationImageRef> image_;          // 지금 고른 이미지 (지문·픽셀 크기)
  std::shared_ptr<const edit::DecorationImageSource> image_source_;
  QImage image_preview_;
  QString image_name_;
  QLabel* image_label_ = nullptr;
  QPushButton* image_clear_ = nullptr;
  QDoubleSpinBox* image_size_ = nullptr;
  QDoubleSpinBox* image_angle_ = nullptr;
  QSpinBox* image_opacity_ = nullptr;
  QCheckBox* only_targets_ = nullptr;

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

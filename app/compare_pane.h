#pragma once

// 전후 비교의 쪽 한 칸 (#344): 종이 위에 그림(겹쳐 보기면 두 장 — 위 그림은 불투명도)을 그리고
// 바뀐 곳 상자를 쪽 포인트 사각형으로 받아 배율로 그린다. 원본 상자 = 점선, 현재 상자 = 실선,
// 왼쪽 위 번호 배지 — 색만으로 구분하지 않는다. 고른 변경은 굵게 + 바깥 후광

#include <QImage>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QWidget>
#include <vector>

namespace onpdf::app {

class ComparePane : public QWidget {
  Q_OBJECT
 public:
  struct Box {
    QRectF rect_pt;            // 쪽 포인트 (좌상단 원점)
    bool before_style = false;  // 원본 쪽 상자 (점선)
    int number = 0;             // 배지 번호 (1부터, 0 = 없음)
    bool selected = false;
  };

  explicit ComparePane(QWidget* parent = nullptr);

  // base 위에 over 를 opacity 로 (over 가 비면 base 만). 그림은 쪽 전체 — 그릴 때 쪽 상자에 맞춘다
  void set_images(QImage base, QImage over = {}, double over_opacity = 0.0);
  void set_over_opacity(double opacity);
  void set_page_size_pt(QSizeF size);
  void set_zoom(double px_per_pt);  // 논리 픽셀 / 포인트
  void set_boxes(std::vector<Box> boxes);
  void set_message(const QString& message);  // 그림 대신 보일 안내 (빈 글 = 없음)

  [[nodiscard]] const QImage& image() const noexcept { return base_; }
  [[nodiscard]] const std::vector<Box>& boxes() const noexcept { return boxes_; }
  [[nodiscard]] double zoom() const noexcept { return zoom_; }
  [[nodiscard]] QString message() const { return message_; }
  // 쪽 포인트 사각형의 위젯 좌표 (스크롤을 맞출 때)
  [[nodiscard]] QRectF to_widget(const QRectF& rect_pt) const;

  [[nodiscard]] QSize sizeHint() const override;

 signals:
  void zoom_requested(int steps);  // Ctrl/⌘ + 휠

 protected:
  void paintEvent(QPaintEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;

 private:
  [[nodiscard]] QRectF page_rect() const;
  void refresh_size();

  QImage base_;
  QImage over_;
  double over_opacity_ = 0.0;
  QSizeF page_pt_{612.0, 792.0};
  double zoom_ = 1.0;
  std::vector<Box> boxes_;
  QString message_;
};

}  // namespace onpdf::app

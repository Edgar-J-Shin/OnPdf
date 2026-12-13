#pragma once

// 지운 뒤 5초 동안 보이는 "되돌리기" 안내 (UX 개선 계획 5단계, Figma "삭제 후 안내"). 문서 보기
// 아래쪽 가운데에 떠서 "2쪽을 지웠습니다 [실행 취소]"를 보이고, 5초 뒤 저절로 사라진다.

#include <QFrame>
#include <QTimer>

class QLabel;
class QPushButton;

namespace onpdf::app {

class UndoNotice : public QFrame {
  Q_OBJECT
 public:
  static constexpr int kTimeoutMs = 5000;

  explicit UndoNotice(QWidget* host);

  void show_message(const QString& text);
  [[nodiscard]] QString text() const;

 signals:
  void undo_requested();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void place();

  QLabel* label_ = nullptr;
  QPushButton* undo_ = nullptr;
  QTimer timer_;
};

}  // namespace onpdf::app

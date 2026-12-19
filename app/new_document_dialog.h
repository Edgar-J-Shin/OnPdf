#pragma once

// 새 PDF 대화상자 (#351): 빈 쪽(용지·방향·쪽 수) 또는 이미지(목록·추가·드롭·순서·맞춤).
// 결과만 돌려주고 파일은 만들지 않는다 — MainWindow::create_new_document

#include "settings.h"
#include <QDialog>
#include <QStringList>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QListWidget;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QStackedWidget;

namespace onpdf::app {

struct NewDocumentRequest {
  NewDocumentDefaults options;
  int count = 1;       // 빈 쪽 수
  QStringList images;  // 이미지 종류: 쪽 순서대로
};

class NewDocumentDialog : public QDialog {
  Q_OBJECT
 public:
  explicit NewDocumentDialog(const NewDocumentDefaults& defaults, QWidget* parent = nullptr);

  // 이미지 종류로 바꾸고 목록을 이 파일들로 (시작 화면 드롭). 이미지가 아닌 파일은 뺀다
  void set_images(const QStringList& paths);
  void add_images(const QStringList& paths);
  [[nodiscard]] NewDocumentRequest request() const;
  // 지금 만들 수 없는 이유 (비면 만들 수 있다)
  [[nodiscard]] QString problem() const;

 protected:
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  // 목록은 InternalMove 라 바깥 파일 드롭을 받지 않는다 — viewport 에서 가로챈다 (리뷰 W5)
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  void choose_images();
  void move_selected(int delta);
  void update_state();

  QRadioButton* blank_kind_ = nullptr;
  QRadioButton* image_kind_ = nullptr;
  QStackedWidget* pages_ = nullptr;
  QComboBox* paper_ = nullptr;
  QComboBox* orientation_ = nullptr;
  QSpinBox* count_ = nullptr;
  QListWidget* images_ = nullptr;
  QPushButton* remove_ = nullptr;
  QPushButton* up_ = nullptr;
  QPushButton* down_ = nullptr;
  QComboBox* fit_ = nullptr;
  QLabel* note_ = nullptr;     // 뺀 파일 안내
  QLabel* problem_ = nullptr;  // 만들 수 없는 이유
  QDialogButtonBox* buttons_ = nullptr;
  QPushButton* create_ = nullptr;
};

}  // namespace onpdf::app

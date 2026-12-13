#pragma once

// 전후 비교 (UX 계획 6단계, #317): 원본(백업 또는 디스크 파일)과 지금 문서(편집 내용을 임시
// 파일로 저장한 것)의 같은 쪽을 나란히 보여 준다. 두 쪽은 대화상자가 가진 세션 두 개로 렌더해
// 본문 보기의 렌더와 겹치지 않는다. 모달이 아니다 — 메인 창에서 쪽을 바꿔 가며 볼 수 있다

#include "document_session.h"
#include <QDialog>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

class QLabel;
class QPushButton;

namespace onpdf::app {

class UiDispatcher;

class CompareDialog : public QDialog {
  Q_OBJECT
 public:
  CompareDialog(engine::PdfiumWorker& worker, UiDispatcher& dispatcher, QWidget* parent = nullptr);
  ~CompareDialog() override;

  // 지금 문서를 쓸 임시 파일 경로 (대화상자가 닫히면 지워진다)
  [[nodiscard]] QString current_file_path() const;
  // before: 원본 파일, before_label: 그 설명. current: current_file_path() 에 저장을 마친 뒤 부른다
  void start(const QString& before, const QString& before_label, const QString& password, int page);
  // 임시 저장이 실패했을 때
  void fail(const QString& message);

  void set_page(int page);
  [[nodiscard]] int page() const noexcept { return page_; }
  [[nodiscard]] int page_count() const noexcept;  // 두 문서 중 큰 쪽 수
  [[nodiscard]] bool ready() const noexcept { return before_done_ && after_done_; }
  [[nodiscard]] int before_page_count() const noexcept { return before_count_; }
  [[nodiscard]] int after_page_count() const noexcept { return after_count_; }
  [[nodiscard]] const QImage& before_image() const noexcept { return before_image_; }
  [[nodiscard]] const QImage& after_image() const noexcept { return after_image_; }

 private:
  void render();
  void show_side(QLabel* label, const QImage& image, const QString& missing);
  void update_controls();
  [[nodiscard]] float scale_for(const DocumentSession& session, int page) const;

  DocumentSession before_;
  DocumentSession after_;
  QTemporaryDir temp_;
  QLabel* before_caption_ = nullptr;
  QLabel* after_caption_ = nullptr;
  QLabel* before_view_ = nullptr;
  QLabel* after_view_ = nullptr;
  QLabel* page_label_ = nullptr;
  QPushButton* prev_ = nullptr;
  QPushButton* next_ = nullptr;
  int page_ = 0;
  int before_count_ = -1;  // -1: 아직 열지 않음
  int after_count_ = -1;
  bool before_done_ = false;
  bool after_done_ = false;
  QImage before_image_;
  QImage after_image_;
};

}  // namespace onpdf::app

#pragma once

// 문서 보안 대화상자 (#181): 열기 암호·권한 암호·권한을 정한다. 결과는 다음 저장에 적용된다
// (engine::DocumentSecurity — 두 암호가 비면 평문). 암호 칸은 늘 비어서 시작한다(기존 암호는 알 수
// 없거나 보여 주지 않는다) — 켠 항목은 암호를 새로 입력해야 한다

#include "onpdf/core/engine/document_security.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;

namespace onpdf::app {

class DocumentSecurityDialog : public QDialog {
  Q_OBJECT
 public:
  struct Initial {
    bool open_required = false;  // 지금 열 때 암호가 필요하다
    bool restricted = false;     // 지금 권한이 제한돼 있다
    engine::SecurityPermissions permissions;
  };

  explicit DocumentSecurityDialog(const Initial& initial, QWidget* parent = nullptr);

  // 확인으로 닫힌 뒤의 결과 (SASLprep 한 UTF-8 암호 — password_prep.h, #204)
  [[nodiscard]] engine::DocumentSecurity security() const;
  // 입력 검사: 문제가 있으면 사용자에게 보일 이유 (테스트용으로 공개)
  [[nodiscard]] QString problem() const;
  // 확인을 눌렀을 때 문제 칸 (#197): 디자인 시스템 오류 상태로 강조된 칸, 없으면 nullptr
  [[nodiscard]] QLineEdit* error_field() const noexcept { return error_field_; }

  void accept() override;

 private:
  void update_enabled();
  // ASCII 가 아닌 글자가 든 암호 경고 (#191): PDFKit(macOS 미리보기·Safari)은 그런 열기 암호를 풀지
  // 못한다. 막지는 않는다
  void update_ascii_warning();
  // 문제 이유와 그 칸 (problem·accept 공용)
  struct Problem {
    QString reason;
    QLineEdit* field = nullptr;
  };
  [[nodiscard]] Problem find_problem() const;
  void clear_error();  // 사용자가 고치기 시작하면 강조·안내를 지운다

  QCheckBox* open_required_ = nullptr;
  QLineEdit* user_password_ = nullptr;
  QLineEdit* user_confirm_ = nullptr;
  QCheckBox* restrict_ = nullptr;
  QLineEdit* owner_password_ = nullptr;
  QLineEdit* owner_confirm_ = nullptr;
  QComboBox* print_ = nullptr;
  QCheckBox* copy_ = nullptr;
  QCheckBox* modify_ = nullptr;
  QCheckBox* annotate_ = nullptr;
  QCheckBox* fill_forms_ = nullptr;
  QCheckBox* assemble_ = nullptr;
  QLabel* ascii_warning_ = nullptr;
  QLabel* error_ = nullptr;
  QLineEdit* error_field_ = nullptr;
};

}  // namespace onpdf::app

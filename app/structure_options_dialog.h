#pragma once

// 병합·분할·복구(#281)·용량 줄이기(#473) 옵션 (#195): 분할은 몇 쪽마다 + 결과 보안, 병합·복구는
// 결과 보안만, 용량 줄이기는 단계 + 결과 보안.
//   keep  원본과 같게 (분할·복구 — 원본이 암호 문서일 때만) / 첫 파일과 같게 (병합 — 평문이면 평문)
//   plain 암호 없음
//   set   새 보안 설정… (DocumentSecurityDialog — 비ASCII 경고 포함)
// 소유자(권한) 암호 없이 연 암호 원본은 plain·set 을 막는다 (제한 우회, #185 — 분할·복구·용량)

#include "onpdf/core/engine/compress_plan.h"
#include "onpdf/core/engine/document_security.h"

#include <QDialog>

class QComboBox;
class QLabel;
class QSpinBox;

namespace onpdf::app {

class StructureOptionsDialog : public QDialog {
  Q_OBJECT
 public:
  enum class Mode { kSplit, kMerge, kRepair, kCompress };
  enum class Choice { kKeep, kPlain, kSet };
  struct Context {
    int page_count = 0;             // 분할: 전체 쪽 수
    bool source_encrypted = false;  // 분할·복구: 원본이 암호 문서
    bool owner_access = true;       // 분할·복구: 소유자(권한) 암호로 열었거나 평문
    // 용량 줄이기: 손실 단계(그림 다시 부호화)를 쓸 수 있다 — 평문·소유자·수정 권한 중 하나
    bool lossy_allowed = true;
    engine::CompressLevel level = engine::CompressLevel::kBalanced;  // 용량 줄이기: 처음 고른 단계
  };

  StructureOptionsDialog(Mode mode, const Context& context, QWidget* parent = nullptr);

  [[nodiscard]] int every() const;  // 분할: 몇 쪽마다
  [[nodiscard]] Choice choice() const;
  [[nodiscard]] engine::CompressLevel level() const;  // 용량 줄이기 (#473)
  [[nodiscard]] const engine::DocumentSecurity& security() const noexcept { return security_; }

 private:
  void on_choice_changed(int index);

  Mode mode_;
  QSpinBox* every_ = nullptr;
  QComboBox* security_box_ = nullptr;
  QComboBox* level_box_ = nullptr;  // 용량 줄이기: compress_level
  QLabel* level_note_ = nullptr;    // compress_level_note
  engine::DocumentSecurity security_;  // set 을 고르면 대화상자 결과
  int last_index_ = 0;                 // set 대화상자를 취소하면 되돌린다
};

}  // namespace onpdf::app

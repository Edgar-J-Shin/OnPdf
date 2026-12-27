#pragma once

// 탭별 도구 줄 (#330, Figma 시안 주석 탭): 문서 위쪽 가운데에 떠 있는 밝은 막대.
//   주석: 선택·형광펜·밑줄·취소선·메모·텍스트 ▾·도형 ▾·선 ▾·펜·지우개 │ 색 4개·나머지 색 ▾·두께 ▾·
//         투명도 ▾ (+ 텍스트 상자·타자기 도구면 글자 크기, #390; 선·화살표 ▾ 는 #391)
//   편집: 선택·텍스트·이미지·가리기·가리기 적용 │ 색 ▾ (+ 텍스트 도구면 글자 크기)
// 보기·페이지 탭과 읽기 모드에는 없다. 버튼은 주석 메뉴의 QAction 을 따르고, 켜진 도구를 다시
// 누르면 선택 도구로 돌아간다. 좁으면 이름 → 아이콘 → "⋯" 순으로 줄인다.

#include "document_view.h"
#include "floating_bar.h"
#include <array>

class QActionGroup;
class QComboBox;
class QMenu;

namespace onpdf::app {

// 도구의 글리프 (메뉴·도구 줄 공용)
[[nodiscard]] design::Glyph tool_glyph(AnnotationTool tool);

struct ToolStripActions {
  std::array<QAction*, kAnnotationToolCount> tools{};  // AnnotationTool 순서
  QAction* apply_redactions = nullptr;
  QMenu* color = nullptr;    // 색 ▾ 목록
  QMenu* width = nullptr;    // 두께 ▾ 목록
  QMenu* opacity = nullptr;  // 투명도 ▾ 목록
  QMenu* stamp = nullptr;    // 도장 ▾ 목록 (프리셋·이미지·최근, #392)
};

class ToolStrip : public FloatingBar {
  Q_OBJECT
 public:
  enum class Mode { kNone, kAnnotate, kEdit };
  ToolStrip(const ToolStripActions& actions, QWidget* viewport);

  void set_mode(Mode mode);
  [[nodiscard]] Mode mode() const noexcept { return mode_; }
  // 이 탭의 도구 줄이 다루는 도구인가 (kNone 이면 모두 아님)
  [[nodiscard]] static bool offers(Mode mode, AnnotationTool tool);
  // 지금 켜진 도구 (도형 버튼의 켜짐, 글자 크기 칸)
  void set_tool(AnnotationTool tool);
  // 새 주석의 색(주석 탭)과 새 텍스트의 색(편집 탭)
  void set_colors(engine::Color annotation, engine::Color text);
  void set_color_enabled(bool enabled);

  // 도구의 버튼. 사각형·원은 도형 버튼, 지금 탭에 없으면 nullptr
  [[nodiscard]] design::ShellButton* tool_button(AnnotationTool tool) const;
  [[nodiscard]] design::ShellButton* swatch(int index) const {
    return swatches_.at(static_cast<std::size_t>(index));
  }
  [[nodiscard]] design::ShellButton* color_button() const noexcept { return color_button_; }
  [[nodiscard]] design::ShellButton* width_button() const noexcept { return width_button_; }
  [[nodiscard]] design::ShellButton* opacity_button() const noexcept { return opacity_button_; }
  [[nodiscard]] QComboBox* text_size_combo() const noexcept { return text_size_combo_; }
  static constexpr int kSwatchCount = 4;

 signals:
  void color_picked(onpdf::engine::Color color);

 protected:
  void level_changed(int level) override;

 private:
  void refresh_items();
  void refresh_colors();
  [[nodiscard]] bool stamp_action_enabled() const;

  std::array<design::ShellButton*, kAnnotationToolCount> tool_buttons_{};  // 도형 둘은 같은 버튼
  design::ShellButton* shape_button_ = nullptr;
  design::ShellButton* freetext_button_ = nullptr;  // 텍스트 상자·타자기 ▾ (#390)
  design::ShellButton* line_button_ = nullptr;      // 선·화살표 ▾ (#391)
  design::ShellButton* stamp_button_ = nullptr;     // 도장 ▾ (#392): 메뉴가 프리셋·이미지를 고른다
  design::ShellButton* apply_button_ = nullptr;
  std::array<design::ShellButton*, kSwatchCount> swatches_{};
  design::ShellButton* color_button_ = nullptr;
  design::ShellButton* width_button_ = nullptr;
  design::ShellButton* opacity_button_ = nullptr;
  QComboBox* text_size_combo_ = nullptr;
  Mode mode_ = Mode::kNone;
  AnnotationTool tool_ = AnnotationTool::kSelect;
  engine::Color annotation_color_{};
  engine::Color text_color_{};
};

}  // namespace onpdf::app

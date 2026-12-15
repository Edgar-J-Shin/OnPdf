#pragma once

// 현재 테마: 플랫폼 × 색 모양(라이트·다크) × 시스템 강조색으로 토큰을 고른 스냅샷.
//  - current() 는 그릴 때마다 불러도 된다 (모양·강조색이 같으면 캐시를 돌려준다). 메인 스레드 전용
//  - 시스템 테마가 바뀌면 Qt 가 앱 팔레트를 바꾸고 모든 위젯에 PaletteChange → update() 가 가므로
//    위젯은 paintEvent 에서 current() 를 다시 읽기만 하면 된다 (따로 연결할 신호가 없다)
//  - 사용자가 고른 모양(설정 > 일반 > 모양)은 apply_preference 가 Qt 에 넘긴다 (Qt 6.8+)

#include "design/tokens.h"
#include <QColor>
#include <QFont>
#include <optional>

class QApplication;

namespace onpdf::app::design {

enum class ThemePreference { kSystem, kLight, kDark };

struct Theme {
  Platform platform;
  Scheme scheme;
  ColorRoles colors;
  ElevationScale elevation;
  Metrics metrics;
  Motion motion;
  TypeRamp type;
  // 셸 (#323): 상단 바·작업 탭 등 시안대로 직접 그리는 창 틀. 고대비면 시스템 색
  ShellRoles shell;
  ShellMetrics shell_metrics;
  ShellType shell_type;
  bool high_contrast = false;
};

// 순수 함수: 입력만으로 테마를 만든다 (테스트가 플랫폼·모양을 바꿔 가며 부른다)
// high_contrast 에 시스템 색을 주면 셸 역할이 그 색으로 바뀐다 (고대비 모드)
[[nodiscard]] Theme make_theme(Platform platform, Scheme scheme,
                               std::optional<Rgba> system_accent = std::nullopt,
                               std::optional<SystemColors> high_contrast = std::nullopt);

// 앱 상태(QStyleHints::colorScheme, 앱 팔레트의 강조색)에서 고른 현재 테마
[[nodiscard]] const Theme& current();

// 앱 상태의 색 모양. Qt 가 모르면(Unknown) 창 배경 밝기로 판단한다
[[nodiscard]] Scheme current_scheme();

// 사용자가 고른 모양을 적용한다. Qt 6.8 미만은 지원하지 않아 false (시스템을 따른다)
bool apply_preference(ThemePreference preference);
[[nodiscard]] bool preference_supported();

// 시작 때 한 번 (main): 플랫폼 글꼴 계열 — Windows 11 은 Segoe UI Variable + 한글 대체
// 맑은 고딕, macOS 는 시스템 글꼴(SF Pro + Apple SD Gothic Neo)을 그대로 둔다. 크기는 OS 설정을
// 존중해 바꾸지 않는다
void install(QApplication& app);

// 글자 단계 (TextRole) 의 글꼴. base 는 보통 위젯의 font()
[[nodiscard]] QFont font(TextRole role, const QFont& base);

// 셸 글자 단계의 글꼴 (#323)
[[nodiscard]] QFont shell_font(ShellTypeStep step, const QFont& base);

[[nodiscard]] inline QColor to_qcolor(Rgba c) {
  return QColor(c.r, c.g, c.b, c.a);
}
[[nodiscard]] inline Rgba from_qcolor(const QColor& c) {
  return {static_cast<std::uint8_t>(c.red()), static_cast<std::uint8_t>(c.green()),
          static_cast<std::uint8_t>(c.blue()), static_cast<std::uint8_t>(c.alpha())};
}

}  // namespace onpdf::app::design

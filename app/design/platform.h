#pragma once

// 플랫폼 관례 (Windows 11 Fluent / macOS HIG). 디자인 시스템 가운데 "모양이 아니라 동작" 인 부분:
// 창 제목 형식·프록시 아이콘·통합 툴바·단축키. 플랫폼 분기(#ifdef)는 platform.cpp 한 곳에만 둔다.
// Linux 개발 빌드는 Windows(Fluent) 관례를 따른다 — 배포 타깃이 아니라 CI·개발용이다.

#include "design/tokens.h"
#include <QKeySequence>
#include <QList>
#include <QString>

class QMainWindow;

namespace onpdf::app::design {

// 이 실행 파일이 따르는 플랫폼 (컴파일 시점)
[[nodiscard]] Platform host_platform();

// ---- 창 (window chrome) ----

// 문서 창 제목. document_name 이 비면 앱 이름만. 수정 표시 자리 "[*]" 를 넣는다
//   Windows: "a.pdf[*] - OnPdf"   macOS: "a.pdf[*]"
[[nodiscard]] QString window_title(const QString& document_name,
                                   Platform platform = host_platform());

// 창을 만들 때 한 번. 상단 바(#323)가 도구 막대 영역을 대신하므로 macOS 통합 제목·툴바는 쓰지
// 않는다 (도구 막대 영역이 비어 있다) — 플랫폼 창 설정이 생기면 여기에 둔다
void apply_window_chrome(QMainWindow& window);

// 열린 문서 경로를 창에 알린다 — macOS 는 제목 막대의 프록시 아이콘(⌘-클릭 경로 메뉴),
// Windows 는 작업 표시줄·Alt+Tab 이 쓰는 문서 경로. 빈 문자열이면 지운다
void set_window_document(QMainWindow& window, const QString& path);

// ---- 단축키 ----
// Qt 의 표준 키(QKeySequence::StandardKey)가 플랫폼 차이를 이미 아는 동작(열기·저장·실행 취소·
// 다시 실행·찾기·다음 찾기·확대…)은 그것을 그대로 쓴다. 여기에는 표준 키가 없거나 플랫폼마다
// 관례가 다른 동작만 둔다. 메뉴 텍스트에 보이는 키 표기(⌘/Ctrl)는 Qt 가 플랫폼에 맞게 그린다.
enum class Shortcut {
  kQuit,           // Win: Ctrl+Q (Alt+F4 는 시스템)        mac: ⌘Q
  kPreferences,    // Win: Ctrl+,                            mac: ⌘, (앱 메뉴)
  kToggleSidebar,  // Win: F4 (Office·Edge 패널 관례)        mac: ⌃⌘S (HIG "Show Sidebar")
  kRotateRight,    // Win: Ctrl+R                            mac: ⌘R (미리보기 관례)
  kRotateLeft,     // Win: Ctrl+Shift+R                      mac: ⌘L (미리보기 관례)
  kFitWidth,       // 공통 Ctrl/⌘+1
  kFitPage,        // 공통 Ctrl/⌘+2
  kActualSize,     // 공통 Ctrl/⌘+0
  kAddBookmark,  // Win: Ctrl+B (Acrobat)                  mac: ⌘D (미리보기 "책갈피 추가") — #256
  kCommandPalette,  // 공통 Ctrl/⌘+K (VS Code·Figma 관례) — docs/ux-improvement-plan.md 1번
  kCompare,  // Win: Ctrl+D                            mac: ⌥⌘D (⌘D 는 책갈피) — #317
  // 작업 탭 보기·주석·편집·페이지 (#323): Ctrl/⌘+1·2 는 폭·쪽 맞춤이라 Alt 를 더한다
  kWorkTab1,  // Win: Ctrl+Alt+1                        mac: ⌥⌘1
  kWorkTab2,
  kWorkTab3,
  kWorkTab4,
  kReadingMode,  // Win: F9   mac: ⌃⌘R — #326
  kNewDocument,  // 공통 Ctrl/⌘+N — #351
  kReplace,      // Win: Ctrl+H (Office·메모장)            mac: ⌥⌘F — #467
  kToggleProperties,  // 오른쪽 패널 — Win: Ctrl+Alt+P  mac: ⌥⌘P (⌘P 는 인쇄) — #475
  // 문서 탭 (#483). 보조 키는 shortcuts() 에만 있다
  kCloseTab,  // Win: Ctrl+W, Ctrl+F4                  mac: ⌘W
  kNextTab,   // Win: Ctrl+Tab, Ctrl+PgDn              mac: ⌃Tab, ⌘⇧]
  kPrevTab,   // Win: Ctrl+Shift+Tab, Ctrl+PgUp        mac: ⌃⇧Tab, ⌘⇧[
  kReopenClosedTab,  // 공통 Ctrl/⌘+Shift+T — #486
};

[[nodiscard]] QKeySequence shortcut(Shortcut which, Platform platform = host_platform());

// 주 키 + 보조 키 (QAction::setShortcuts 용). 첫째가 shortcut(which) 이다
[[nodiscard]] QList<QKeySequence> shortcuts(Shortcut which, Platform platform = host_platform());

// 문서 탭 전환·닫기 키인가 — 글 편집기(QTextEdit·QLineEdit)가 ShortcutOverride 로 먹지 않게
// 넘길 때 쓴다 (#483)
[[nodiscard]] bool is_tab_navigation_key(const QKeySequence& keys,
                                         Platform platform = host_platform());

// 안내 문구에 넣을 키 표기 ("Ctrl+O" / "⌘O") — 네이티브 형식
[[nodiscard]] QString shortcut_text(const QKeySequence& keys);

}  // namespace onpdf::app::design

#pragma once

// macOS 의 자동 창 탭(NSWindow 탭 막대)을 끈다 (#483): 앱이 한 창 안에 문서 탭을 두므로, 시스템이
// 보기 메뉴에 "탭 막대 보기"·"모든 탭 보기" 를 더하고 창을 탭으로 합치면 안 된다.
// QApplication 을 만든 뒤, 창을 만들기 전에 한 번 부른다. 다른 플랫폼에서는 아무 일도 하지 않는다

namespace onpdf::app {

#ifdef __APPLE__
void disable_automatic_window_tabbing();
#else
inline void disable_automatic_window_tabbing() {}
#endif

}  // namespace onpdf::app

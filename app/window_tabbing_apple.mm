// macOS 자동 창 탭 끄기 (#483) — window_tabbing.h
#include "window_tabbing.h"

#import <AppKit/AppKit.h>

namespace onpdf::app {

void disable_automatic_window_tabbing() {
  NSWindow.allowsAutomaticWindowTabbing = NO;
}

}  // namespace onpdf::app

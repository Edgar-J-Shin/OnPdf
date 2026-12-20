// Finder 에서 보기 (#360): 샌드박스(App Store)에서도 되는 NSWorkspace. 외부 명령 open -R 은 심사
// 위험이 있다
#include <QString>

#import <AppKit/AppKit.h>

namespace onpdf::app {

bool reveal_in_finder(const QString& path) {
  @autoreleasepool {
    NSString* native = path.toNSString();
    if (native.length == 0) return false;
    NSURL* url = [NSURL fileURLWithPath:native];
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
    return true;
  }
}

}  // namespace onpdf::app

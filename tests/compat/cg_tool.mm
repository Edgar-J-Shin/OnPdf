// CoreGraphics 호환 검사 도구 (#179, macOS 전용 테스트 보조 — 제품 코드 아님). macOS 미리보기·
// Safari·Quick Look 이 쓰는 엔진으로 PDF 를 렌더(PDFKit → CoreGraphics, 주석 포함)하거나 텍스트를
// 추출(PDFKit)한다.
// compat 테스트가 Poppler 명령줄 도구처럼 std::system 으로 부른다.
//
//   onpdf_cg_tool --version
//   onpdf_cg_tool render <pdf> <page(1부터)> <dpi> <out.png> [--password P]
//   onpdf_cg_tool text <pdf> <page(1부터)> [--password P]          (UTF-8 표준 출력)
//   onpdf_cg_tool info <pdf> [--password P]    (encrypted= locked= copy= print= — #191)
//
// 종료 코드: 0 성공, 1 사용법, 2 열기 실패(풀지 못한 암호 포함), 3 쪽 없음, 4 PNG 쓰기 실패.
// PDFKit 은 ASCII 가 아닌 열기 암호(한글 등)를 풀지 못한다 (#191, macOS 26.6 실측 — Apple 한계)

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <PDFKit/PDFKit.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace {

struct CFDeleter {
  void operator()(CFTypeRef ref) const noexcept {
    if (ref != nullptr) CFRelease(ref);
  }
};
template <class T>
using CFPtr = std::unique_ptr<std::remove_pointer_t<T>, CFDeleter>;

int usage() {
  std::fprintf(stderr, "usage: onpdf_cg_tool --version | render <pdf> <page> <dpi> <out.png> | "
                       "text <pdf> <page> | info <pdf> | outline <pdf>  [--password P]\n");
  return 1;
}

NSURL* file_url(const char* utf8) {
  return [NSURL fileURLWithPath:[NSString stringWithUTF8String:utf8]];
}

// 문서를 열고, 잠겨 있으면 암호로 푼다 (빈 사용자 암호는 이미 풀려 있다). 못 열거나 못 풀면 nil
PDFDocument* open_document(const char* pdf, const char* password) {
  PDFDocument* doc = [[PDFDocument alloc] initWithURL:file_url(pdf)];
  if (doc == nil) {
    std::fprintf(stderr, "cannot open %s\n", pdf);
    return nil;
  }
  if (doc.isLocked && password != nullptr)
    (void)[doc unlockWithPassword:[NSString stringWithUTF8String:password]];
  if (doc.isLocked) {
    std::fprintf(stderr, "cannot unlock %s\n", pdf);
    return nil;
  }
  return doc;
}

// PDFKit 으로 그린다 — CGContextDrawPDFPage 는 쪽 본문만 그리고 주석·폼 칸은 그리지 않는다.
// 미리보기는 PDFPage 가 주석(위젯 포함)까지 그린 모양을 보여 준다
int render(const char* pdf, int page_number, double dpi, const char* out, const char* password) {
  PDFDocument* doc = open_document(pdf, password);
  if (doc == nil) return 2;
  if (page_number < 1 || static_cast<NSUInteger>(page_number) > doc.pageCount) {
    std::fprintf(stderr, "no page %d\n", page_number);
    return 3;
  }
  PDFPage* page = [doc pageAtIndex:static_cast<NSUInteger>(page_number - 1)];
  const NSRect box = [page boundsForBox:kPDFDisplayBoxCropBox];
  double w = box.size.width, h = box.size.height;
  if (page.rotation % 180 != 0) std::swap(w, h);
  const auto width = static_cast<size_t>(std::lround(w * dpi / 72.0));
  const auto height = static_cast<size_t>(std::lround(h * dpi / 72.0));
  if (width == 0 || height == 0) return 3;
  CFPtr<CGColorSpaceRef> space(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
  CFPtr<CGContextRef> ctx(CGBitmapContextCreate(nullptr, width, height, 8, width * 4, space.get(),
                                                kCGImageAlphaPremultipliedLast));
  if (!ctx) return 4;
  CGContextSetRGBFillColor(ctx.get(), 1, 1, 1, 1);
  CGContextFillRect(ctx.get(), CGRectMake(0, 0, width, height));
  CGContextScaleCTM(ctx.get(), dpi / 72.0, dpi / 72.0);
  // drawWithBox:toContext: 는 회전·CropBox 원점을 반영해 (0,0)-(w,h) 에 그린다
  [page drawWithBox:kPDFDisplayBoxCropBox toContext:ctx.get()];
  CFPtr<CGImageRef> image(CGBitmapContextCreateImage(ctx.get()));
  CFPtr<CGImageDestinationRef> dest(CGImageDestinationCreateWithURL(
      (__bridge CFURLRef)file_url(out), CFSTR("public.png"), 1, nullptr));
  if (!image || !dest) return 4;
  CGImageDestinationAddImage(dest.get(), image.get(), nullptr);
  if (!CGImageDestinationFinalize(dest.get())) {
    std::fprintf(stderr, "cannot write %s\n", out);
    return 4;
  }
  return 0;
}

int text(const char* pdf, int page_number, const char* password) {
  PDFDocument* doc = open_document(pdf, password);
  if (doc == nil) return 2;
  if (page_number < 1 || static_cast<NSUInteger>(page_number) > doc.pageCount) {
    std::fprintf(stderr, "no page %d\n", page_number);
    return 3;
  }
  NSString* s = [[doc pageAtIndex:static_cast<NSUInteger>(page_number - 1)] string];
  if (s != nil) std::fputs(s.UTF8String, stdout);
  return 0;
}

// 암호화·잠김·권한 (#191): 암호가 있으면 먼저 풀어 본다 (풀지 못해도 상태를 출력하고 0)
int info(const char* pdf, const char* password) {
  PDFDocument* doc = [[PDFDocument alloc] initWithURL:file_url(pdf)];
  if (doc == nil) {
    std::fprintf(stderr, "cannot open %s\n", pdf);
    return 2;
  }
  if (doc.isLocked && password != nullptr)
    (void)[doc unlockWithPassword:[NSString stringWithUTF8String:password]];
  std::printf("encrypted=%d locked=%d copy=%d print=%d\n", doc.isEncrypted ? 1 : 0,
              doc.isLocked ? 1 : 0, doc.allowsCopying ? 1 : 0, doc.allowsPrinting ? 1 : 0);
  return 0;
}

// 목차 (#256): 전위 순서 "깊이|제목|쪽(1부터, 대상 없음 -)" — 제목의 개행·탭은 공백으로
void print_outline(PDFDocument* doc, PDFOutline* parent, int depth) {
  for (NSUInteger i = 0; i < parent.numberOfChildren; ++i) {
    PDFOutline* child = [parent childAtIndex:i];
    PDFPage* page = child.destination.page;
    if (page == nil && [child.action isKindOfClass:[PDFActionGoTo class]])
      page = static_cast<PDFActionGoTo*>(child.action).destination.page;
    std::string title = child.label != nil ? child.label.UTF8String : "";
    for (char& c : title)
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    const std::string where =
        page == nil ? std::string("-") : std::to_string([doc indexForPage:page] + 1);
    std::printf("%d|%s|%s\n", depth, title.c_str(), where.c_str());
    print_outline(doc, child, depth + 1);
  }
}

int outline_command(const char* pdf, const char* password) {
  PDFDocument* doc = open_document(pdf, password);
  if (doc == nil) return 2;
  if (doc.outlineRoot != nil) print_outline(doc, doc.outlineRoot, 0);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  @autoreleasepool {
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
      std::printf("CoreGraphics (%s)\n",
                  NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String);
      return 0;
    }
    // 끝의 "--password P" 를 떼어 낸다
    const char* password = nullptr;
    if (argc >= 4 && std::strcmp(argv[argc - 2], "--password") == 0) {
      password = argv[argc - 1];
      argc -= 2;
    }
    if (argc == 6 && std::strcmp(argv[1], "render") == 0)
      return render(argv[2], std::atoi(argv[3]), std::atof(argv[4]), argv[5], password);
    if (argc == 4 && std::strcmp(argv[1], "text") == 0)
      return text(argv[2], std::atoi(argv[3]), password);
    if (argc == 3 && std::strcmp(argv[1], "info") == 0) return info(argv[2], password);
    if (argc == 3 && std::strcmp(argv[1], "outline") == 0)
      return outline_command(argv[2], password);
    return usage();
  }
}

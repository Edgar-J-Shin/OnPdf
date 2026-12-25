// CoreGraphics 호환 검사 도구 (#179, macOS 전용 테스트 보조 — 제품 코드 아님). macOS 미리보기·
// Safari·Quick Look 이 쓰는 엔진으로 PDF 를 렌더(PDFKit → CoreGraphics, 주석 포함)하거나 텍스트를
// 추출(PDFKit)한다.
// compat 테스트가 Poppler 명령줄 도구처럼 std::system 으로 부른다.
//
//   onpdf_cg_tool --version
//   onpdf_cg_tool render <pdf> <page(1부터)> <dpi> <out.png> [--password P]
//   onpdf_cg_tool text <pdf> <page(1부터)> [--password P]          (UTF-8 표준 출력)
//   onpdf_cg_tool info <pdf> [--password P]    (encrypted= locked= copy= print= — #191)
//   onpdf_cg_tool outline <pdf> [--password P]  (깊이|제목|쪽 — #256)
//   onpdf_cg_tool annots <pdf> [--password P]   (쪽|Subtype|NM|부모 NM|State|StateModel|Contents —
//   #389)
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
                       "text <pdf> <page> | info <pdf> | outline <pdf> | annots <pdf>  "
                       "[--password P]\n");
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

// 주석 목록 (#389): 쪽(1부터)|Subtype|NM|답글이면 부모(/IRT)의 NM|State|StateModel|Contents 한
// 줄씩. PDFKit 의 valueForAnnotationKey: 는 사전 값(/IRT)을 돌려주지 않아(nil, macOS 26.7 실측)
// CoreGraphics 파서(CGPDFDocument — 미리보기·PDFKit 이 쓰는 같은 파서)로 주석 사전을 직접 읽는다.
// 개행·탭은 공백으로
std::string one_line(std::string out) {
  for (char& c : out)
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  return out;
}

std::string cf_utf8(CFStringRef s) {
  if (s == nullptr) return {};
  const CFIndex length =
      CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
  std::string out(static_cast<size_t>(length), '\0');
  if (!CFStringGetCString(s, out.data(), length, kCFStringEncodingUTF8)) return {};
  out.resize(std::strlen(out.c_str()));
  return out;
}

// 문자열 값(PDFDocEncoding·UTF-16 BOM 모두 CGPDFStringCopyTextString 이 푼다)
std::string dict_string(CGPDFDictionaryRef dict, const char* key) {
  CGPDFStringRef value = nullptr;
  if (dict == nullptr || !CGPDFDictionaryGetString(dict, key, &value)) return {};
  CFPtr<CFStringRef> text(CGPDFStringCopyTextString(value));
  return one_line(cf_utf8(text.get()));
}

// 이름 값("/Text" 의 "Text"); 상태(/State)는 규격상 문자열이지만 이름으로 쓴 파일도 받는다
std::string dict_name(CGPDFDictionaryRef dict, const char* key) {
  const char* name = nullptr;
  if (dict == nullptr || !CGPDFDictionaryGetName(dict, key, &name) || name == nullptr) return {};
  return name;
}

std::string dict_text(CGPDFDictionaryRef dict, const char* key) {
  std::string s = dict_string(dict, key);
  return s.empty() ? dict_name(dict, key) : s;
}

int annots_command(const char* pdf, const char* password) {
  CFPtr<CGPDFDocumentRef> doc(CGPDFDocumentCreateWithURL((__bridge CFURLRef)file_url(pdf)));
  if (!doc) {
    std::fprintf(stderr, "cannot open %s\n", pdf);
    return 2;
  }
  if (CGPDFDocumentIsEncrypted(doc.get()) && !CGPDFDocumentIsUnlocked(doc.get()) &&
      password != nullptr)
    (void)CGPDFDocumentUnlockWithPassword(doc.get(), password);
  if (!CGPDFDocumentIsUnlocked(doc.get())) {
    std::fprintf(stderr, "cannot unlock %s\n", pdf);
    return 2;
  }
  const size_t pages = CGPDFDocumentGetNumberOfPages(doc.get());
  for (size_t p = 1; p <= pages; ++p) {
    CGPDFPageRef page = CGPDFDocumentGetPage(doc.get(), p);
    CGPDFDictionaryRef page_dict = page != nullptr ? CGPDFPageGetDictionary(page) : nullptr;
    CGPDFArrayRef annots = nullptr;
    if (page_dict == nullptr || !CGPDFDictionaryGetArray(page_dict, "Annots", &annots)) continue;
    const size_t count = CGPDFArrayGetCount(annots);
    for (size_t i = 0; i < count; ++i) {
      CGPDFDictionaryRef annot = nullptr;
      if (!CGPDFArrayGetDictionary(annots, i, &annot)) continue;
      CGPDFDictionaryRef parent = nullptr;
      std::string parent_nm;
      if (CGPDFDictionaryGetDictionary(annot, "IRT", &parent))
        parent_nm = dict_string(parent, "NM");
      std::printf("%zu|%s|%s|%s|%s|%s|%s\n", p, dict_name(annot, "Subtype").c_str(),
                  dict_string(annot, "NM").c_str(), parent_nm.c_str(),
                  dict_text(annot, "State").c_str(), dict_text(annot, "StateModel").c_str(),
                  dict_string(annot, "Contents").c_str());
    }
  }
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
    if (argc == 3 && std::strcmp(argv[1], "annots") == 0) return annots_command(argv[2], password);
    return usage();
  }
}

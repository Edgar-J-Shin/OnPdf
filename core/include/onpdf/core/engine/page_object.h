#pragma once

// 쪽 객체(텍스트·이미지) 값 타입 — PDFium 없음 (#49). 좌표는 쪽 포인트(좌상단 원점, 회전 반영).
// 이미지 디코딩은 앱(Qt)이 하고 core 는 BGRA 픽셀 또는 JPEG 원본 바이트만 받는다 (원칙 1: core 는
// UI 를 모른다).

#include "onpdf/core/engine/image_source.h"  // ImagePixels·JpegBytes·ImageSource
#include "onpdf/core/engine/text_line.h"     // DocumentStateId
#include "onpdf/core/engine/text_object.h"
#include "onpdf/core/geometry.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace onpdf::engine {

enum class ObjectKind { kText, kImage };

struct ImageSpec {
  ImageSource source;
  Rect rect;       // 놓을 자리 (쪽 포인트)
  std::string id;  // 비면 엔진이 만든다 (재실행·복원은 같은 id)
};

// 쪽 꾸밈 이미지 워터마크 (#268): 이미지 하나를 Form XObject 로 만들어 모든 자리가 참조한다(쪽마다
// 사본을 쓰지 않는다 — 1,000쪽 288MB → 0.7MB). 불투명도는 Form 안 이미지의 채움 알파(바깥 알파는
// Form 안의 /ca 1 이 덮는다)
struct DecorationImageSpec {
  std::variant<ImagePixels, JpegBytes> source;
  std::uint8_t alpha = 255;
};

// 한 자리: 보이는 방향 기준 왼쪽 아래 원점(쪽 포인트)에서 폭·높이, 반시계 각도(°)
struct DecorationImagePlacement {
  int page = 0;
  Point origin;
  double width = 0.0;
  double height = 0.0;
  double angle = 0.0;
};

// 디코딩 상한 (픽셀 수). 넘으면 거절한다
inline constexpr std::int64_t kMaxImagePixels = 64LL * 1000 * 1000;

// 조회용: 쪽 객체 하나. 텍스트는 OnPdf 마크가 있는 것만, 이미지는 쪽 직속 이미지 전부
// (마크가 없는 기존 이미지는 id = "#obj<쪽 객체 index>", marked = false — 편집은
// place_original_image / remove_original_image, #463)
struct PageObjectInfo {
  ObjectKind kind = ObjectKind::kText;
  std::string id;
  bool marked = false;
  int index = -1;       // 쪽 객체 순서 (z 순서: 클수록 위)
  Rect bbox;            // 쪽 포인트
  TextObjectInfo text;  // kind == kText
  int pixel_width = 0;  // kind == kImage
  int pixel_height = 0;
  std::string filter;  // 첫 필터 이름 ("DCTDecode", "FlateDecode" …). 없으면 빈 문자열
};

// 쪽에서의 순서 (#331): 모든 내용 뒤에 깔기 / 위에 얹기
enum class ObjectOrder { kToBack, kToFront };

struct ReorderResult {
  DocumentStateId before = 0;  // 수술 전 상태 토큰 (호출자가 drop)
  bool hidden = false;         // 맨 뒤로: 다른 내용에 완전히 가려졌다 (흰 배경·스캔 쪽)
};
// 원본 이미지의 id 인가 (#463)
[[nodiscard]] inline bool is_original_image_id(std::string_view id) {
  return id.starts_with("#obj");
}
// place_original_image 오류 (kUnsupported): 다른 내용과 함께 쓰는 클립이 새 자리를 자른다
inline constexpr std::string_view kImageClipped = "image clipped at the new place";
// place_original_image·remove_original_image 오류의 머리말: 이 이미지만 고칠 수 없다 (뒤에 진단용
// 사유)
inline constexpr std::string_view kOriginalImageRefused = "original image: ";
// reorder_object 오류 (kUnsupported): 이미 그 자리다
inline constexpr std::string_view kOrderUnchanged = "order-unchanged";

// 떼어 내 문서가 보관하는 객체 묶음 (삭제·추가 취소). Command 는 이 토큰만 쥔다
using DetachedId = std::uint64_t;

}  // namespace onpdf::engine

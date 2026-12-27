#pragma once

// 주석 값 타입 (PDFium 없음). edit/ 의 Command 와 app 의 뷰가 함께 쓴다.
// 좌표: AnnotationInfo·AnnotationSpec 은 "쪽 포인트"(좌상단 원점, 회전 반영), AnnotationSnapshot 은
// PDF 사용자 좌표 원시값.

#include "onpdf/core/engine/image_source.h"  // ImageSource (이미지 도장 #392)
#include "onpdf/core/geometry.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace onpdf::engine {

enum class AnnotationKind {
  kHighlight,
  kUnderline,
  kStrikeOut,
  kSquiggly,
  kText,
  kInk,
  kSquare,
  kCircle,
  kFreeText,  // 텍스트 상자·타자기 (#390)
  kLine,      // 선·화살표 (#391)
  kPolyLine,  // 폴리라인 (#391, 읽기·이동·삭제·꼭짓점 — 긋기 도구는 P1)
  kStamp,     // 도장 (#392)
  kLink,
  kOther
};

struct Color {
  std::uint8_t r = 0, g = 0, b = 0, a = 255;
  friend bool operator==(const Color&, const Color&) = default;
};

// FreeText 글 정렬 (/Q 0·1·2)
enum class TextAlign { kLeft, kCenter, kRight };

// FreeText 상자의 모양 (#390). 파일에는 표준 키로만 쓴다: 글자색·크기 = /DA, 정렬 = /Q(쓰기는
// 못 하므로 /DS text-align 과 AP 에만), 채움 = /C(+알파 /CA), 테두리 = /Border [0 0 w], 글꼴 이름 =
// /DA 의 Tf 이름(우리 상자는 "Helv" — 다른 뷰어가 AP 를 다시 만들 때 쓰는 이름일 뿐, 모양은 우리 AP).
// 겉모양(AP)은 글리프 외곽선 경로라 글꼴 자원이 없다 — 설계 02-design.md
struct FreeTextStyle {
  Color text_color{0, 0, 0, 255};  // 알파는 쓰지 않는다 (opacity 가 /CA)
  double font_size = 12.0;
  std::optional<Color> fill;         // /C 배경. 없으면 투명
  double border_width = 1.0;         // 0 = 테두리 없음
  // /CA. 채움이 없는 상자는 255 — /CA 는 /C 와 함께만 써지므로(PDFium SetColor) 엔진·AP 빌더가
  // 채움 없는 상자의 값을 255 로 정규화한다 (normalized_freetext_style)
  std::uint8_t opacity = 255;
  TextAlign align = TextAlign::kLeft;
  bool typewriter = false;           // /IT /FreeTextTypewriter (읽기 전용 — 쓰기는 테두리 0·채움 없음)
  std::string font_name = "Helv";    // /DA 의 글꼴 자원 이름
  friend bool operator==(const FreeTextStyle&, const FreeTextStyle&) = default;
};

// 파일에 쓸 수 있는 꼴로: 채움이 없으면 불투명도 255 (/CA 를 /C 없이 쓸 수 없다 — 리뷰 W1)
[[nodiscard]] inline FreeTextStyle normalized_freetext_style(FreeTextStyle style) noexcept {
  if (!style.fill) style.opacity = 255;
  if (style.fill) style.fill->a = style.opacity;
  return style;
}

// 조회용: 스타일 + 다른 프로그램 상자의 성질
struct FreeTextInfo : FreeTextStyle {
  bool has_bs = false;         // /BS 가 있다 (두께는 /BS /W)
  bool has_callout = false;    // /CL — 말풍선 선. 글·크기 수정을 막는다 (AP 를 다시 만들면 선을 잃는다)
  bool has_rich_text = false;  // /RC — 글을 바꾸면 같은 NM 으로 다시 만들어 /RC 를 뗀다
  std::string ds;              // /DS 원문
};

// Command 가 계획을 만들 때 읽는 현재 값
struct FreeTextState {
  Rect rect;  // 쪽 포인트
  std::string text;
  FreeTextInfo info;
};

// set_freetext 의 변경 (#390). 있는 것만 바꾼다. appearance 는 새 AP 본문(상자 로컬 좌표 — 원점 =
// 상자 왼쪽 아래, y 위, 단위 pt; 엔진이 쪽 회전을 흡수하는 cm 으로 감싼다) — 언제나 필요하다
struct FreeTextUpdate {
  std::optional<std::string> text;
  std::optional<FreeTextStyle> style;
  std::optional<Rect> rect;  // 쪽 포인트
  std::string appearance;
};

// ---- 선·화살표 (#391) ----
// PDFium 은 /Line·/PolyLine 을 만들지도 그리지도 못하고(스파이크 tests/spike/line_spike.cpp) /L·/LE·
// /Vertices·/BS /D 를 쓸 API 도 없다. 그래서 메모리 문서에는 /Square 운반체 + 우리 AP(경로 연산자,
// edit 의 build_line_appearance)로 두고, 엔진 표(NM → 기하·스타일)가 진실이며, 비증분 저장의 qpdf
// 재작성이 /Subtype /Line·/L·/LE·/BS·/IC 를 쓴다(답글 /IRT 와 같은 모델 — 증분 저장은 거절).
// 선 끝 모양 (PDF 1.7 표 176). 파일에는 영어 이름 그대로 (line_ending_name)
enum class LineEnding {
  kNone,
  kSquare,
  kCircle,
  kDiamond,
  kOpenArrow,
  kClosedArrow,
  kButt,
  kROpenArrow,
  kRClosedArrow,
  kSlash
};

inline constexpr LineEnding kAllLineEndings[] = {
    LineEnding::kNone,        LineEnding::kSquare, LineEnding::kCircle,     LineEnding::kDiamond,
    LineEnding::kOpenArrow,   LineEnding::kClosedArrow, LineEnding::kButt, LineEnding::kROpenArrow,
    LineEnding::kRClosedArrow, LineEnding::kSlash};

[[nodiscard]] constexpr std::string_view line_ending_name(LineEnding e) noexcept {
  switch (e) {
    case LineEnding::kSquare:
      return "Square";
    case LineEnding::kCircle:
      return "Circle";
    case LineEnding::kDiamond:
      return "Diamond";
    case LineEnding::kOpenArrow:
      return "OpenArrow";
    case LineEnding::kClosedArrow:
      return "ClosedArrow";
    case LineEnding::kButt:
      return "Butt";
    case LineEnding::kROpenArrow:
      return "ROpenArrow";
    case LineEnding::kRClosedArrow:
      return "RClosedArrow";
    case LineEnding::kSlash:
      return "Slash";
    case LineEnding::kNone:
      break;
  }
  return "None";
}

[[nodiscard]] constexpr std::optional<LineEnding> line_ending_from_name(
    std::string_view name) noexcept {
  for (LineEnding e : kAllLineEndings) {
    if (line_ending_name(e) == name) return e;
  }
  return std::nullopt;
}

// 선의 스타일 — 색·굵기·불투명도는 AnnotationSpec/AnnotationInfo 의 color(a = /CA)·border_width
struct LineStyle {
  LineEnding start = LineEnding::kNone;
  LineEnding end = LineEnding::kNone;
  std::vector<double> dash;       // /BS /D (pt). 비어 있으면 실선
  std::optional<Color> interior;  // /IC — 닫힌 머리·원·사각의 채움. 없으면 선 색으로 채운다
  friend bool operator==(const LineStyle&, const LineStyle&) = default;
};

// 조회용: 스타일 + 기하 + 다른 프로그램 선의 성질
struct LineInfo : LineStyle {
  std::vector<Point> points;  // 쪽 포인트. 선은 2개, 폴리라인은 2개 이상
  bool polyline = false;
  // /LL ≠ 0 또는 /Cap true — 지시선·캡션은 우리 빌더가 그리지 않으므로 수정·이동을 막는다 (삭제만)
  bool has_leader = false;
  bool has_bs = false;  // /BS 가 있다 (폭은 /BS /W — 저장 재작성이 우리 값으로 다시 쓴다)
};

// Command 가 이전 값으로 보관하는 현재 상태
struct LineState {
  LineInfo info;
  Color color;  // a = 불투명도
  double border_width = 1.0;
};

// set_line 의 변경 (#391). 있는 것만 바꾼다. rect(점 경계 + 머리 여백, 쪽 포인트)와 appearance(그
// 상자의 로컬 좌표 AP 본문 — FreeTextUpdate 와 같은 규약)는 언제나 필요하다: 엔진은 선을 그리지 못한다
struct LineUpdate {
  std::optional<std::vector<Point>> points;  // 쪽 포인트
  std::optional<LineStyle> style;
  std::optional<Color> color;  // a = /CA
  std::optional<double> border_width;
  Rect rect;
  std::string appearance;
};

// /F 플래그 (PDF 1.7 §12.5.3)
constexpr int kAnnotFlagHidden = 1 << 1;
constexpr int kAnnotFlagPrint = 1 << 2;
constexpr int kAnnotFlagNoZoom = 1 << 3;
constexpr int kAnnotFlagNoRotate = 1 << 4;
constexpr int kAnnotFlagNoView = 1 << 5;

// 답글 종류 (/RT, #389): 답글(기본 R) 또는 묶음(Group)
enum class ReplyType { kNone, kReply, kGroup };

// 검토 상태 (/StateModel /Review 의 /State 값, #389). 파일에는 영어 이름 그대로 쓴다 — Acrobat 과
// 같은 값이라 다른 뷰어의 댓글 목록이 읽는다
enum class ReviewState { kNone, kAccepted, kRejected, kCancelled, kCompleted };

inline constexpr std::string_view kStateModelReview = "Review";

[[nodiscard]] constexpr std::string_view review_state_name(ReviewState state) noexcept {
  switch (state) {
    case ReviewState::kAccepted:
      return "Accepted";
    case ReviewState::kRejected:
      return "Rejected";
    case ReviewState::kCancelled:
      return "Cancelled";
    case ReviewState::kCompleted:
      return "Completed";
    case ReviewState::kNone:
      break;
  }
  return "None";
}

[[nodiscard]] constexpr std::optional<ReviewState> parse_review_state(
    std::string_view name) noexcept {
  for (ReviewState s : {ReviewState::kNone, ReviewState::kAccepted, ReviewState::kRejected,
                        ReviewState::kCancelled, ReviewState::kCompleted}) {
    if (review_state_name(s) == name) return s;
  }
  return std::nullopt;
}

// ---- 도장 (#392) ----
// PDFium 은 /Stamp 를 만들지만(FPDFPage_CreateAnnot) AP 는 만들지 않는다(스파이크
// tests/spike/stamp_spike.cpp) → 운반체 없이 /Subtype /Stamp + 우리 AP. 텍스트 도장은 FreeText 처럼
// 글리프 외곽선 경로(edit build_text_stamp_appearance), 이미지 도장은 FPDFAnnot_AppendObject 로 넣은
// 이미지 객체(PDFium 이 /Resources /XObject 를 채운다). 이동·크기는 /Rect 만 바꾼다(AP 불변 — 모든
// 뷰어가 BBox→Rect 로 맞춘다). 크기는 **비율 고정**(PDFKit 은 비균등 /Rect 를 균등 맞춤 + 가운데로
// 그린다). 회전은 본문에 굽고(/Rect = 회전 경계) 매개변수(각도·회전 전 크기·불투명도·라벨)는 AP 본문의
// 마크 콘텐츠 "/OnPdf <<…>> BDC … EMC" 에 둔다 — 다시 연 문서에서도 PDFium 마크 API 로 읽는다. 마크의
// 문자열 값은 ASCII 만 믿을 수 있어(비ASCII 는 깨진다) 라벨·부제는 UTF-8 바이트의 16진으로 쓴다
enum class StampKind { kText, kImage };

// 텍스트 도장 모양. 치수는 모두 회전 전 높이 h 의 비율(edit 빌더) — 크기를 바꿔도 모양이 같다
struct StampTextStyle {
  std::string label;               // UTF-8 (앱이 tr() 로 준다 — "APPROVED")
  std::string subtitle;            // 작성자·날짜 묶음. 비어 있으면 한 줄
  Color color{198, 40, 40, 255};  // 테두리·글자색. a 는 쓰지 않는다(불투명도는 AnnotationSpec::color.a)
  std::string name;                // 규격 /Name (Approved·Draft·…). 비어 있으면 쓰지 않는다
  friend bool operator==(const StampTextStyle&, const StampTextStyle&) = default;
};

// 조회용 (annotations()·stamp_info 가 채운다)
struct StampInfo {
  StampKind kind = StampKind::kImage;
  double angle = 0.0;  // 반시계, 도
  double base_width = 0.0, base_height = 0.0;  // 회전 전 크기(쪽 포인트). /Rect 는 회전 경계
  std::uint8_t opacity = 255;                  // /CA
  std::optional<StampTextStyle> text;          // kText 면 있다
  int image_width_px = 0, image_height_px = 0;  // kImage
  std::string name;      // /Name (다른 프로그램 도장 포함)
  bool ours = false;     // 매개변수를 안다(마크) → 회전·불투명도·색을 바꿀 수 있다
  bool has_source = false;      // 이미지 소스가 있다(엔진 표 또는 JPEG 되읽기) → 재생성 가능
  bool has_appearance = true;   // /Name 만 있는 도장은 false (PDFium 도 그리지 않는다)
  friend bool operator==(const StampInfo&, const StampInfo&) = default;
};

// 도장 매개변수 마크 (#392): AP 본문의 "/OnPdf << … >> BDC … EMC". 텍스트 도장은 edit 빌더가 본문에
// 직접 쓰고, 이미지 도장은 엔진이 FPDFPageObj_AddMark 로 건다 — 둘 다 다시 열면 PDFium 마크 API 로
// 읽힌다. 값은 정수(×100 — 각도·크기) 또는 ASCII 문자열만: PDFium 은 비ASCII 문자열 파라미터를 깨뜨린다
// (스파이크 S13) → 라벨·부제는 UTF-8 바이트의 16진(stamp_hex_encode)
namespace stamp_mark {
inline constexpr const char* kTag = "OnPdf";
inline constexpr const char* kKind = "Stamp";  // "text" | "image"
inline constexpr const char* kAngle = "Angle";  // 도 ×100
inline constexpr const char* kWidth = "W";      // 회전 전 폭 pt ×100
inline constexpr const char* kHeight = "H";     // 회전 전 높이 pt ×100
inline constexpr const char* kAlpha = "Alpha";  // 0~255
inline constexpr const char* kPxW = "PxW";      // 이미지 픽셀 크기
inline constexpr const char* kPxH = "PxH";
inline constexpr const char* kColor = "Color";  // "RRGGBB"
inline constexpr const char* kName = "Name";    // /Name (ASCII)
inline constexpr const char* kLabel = "Label";  // UTF-8 16진
inline constexpr const char* kSubtitle = "Sub";  // UTF-8 16진
inline constexpr const char* kText = "text";
inline constexpr const char* kImage = "image";
inline constexpr int kScale = 100;
}  // namespace stamp_mark

[[nodiscard]] inline std::string stamp_hex_encode(std::string_view bytes) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const char ch : bytes) {
    const auto c = static_cast<unsigned char>(ch);
    out.push_back(kDigits[c >> 4]);
    out.push_back(kDigits[c & 15]);
  }
  return out;
}

// 16진 → 바이트. 홀수 길이·16진 아닌 글자가 있으면 빈 문자열
[[nodiscard]] inline std::string stamp_hex_decode(std::string_view hex) {
  if (hex.size() % 2 != 0) return {};
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  std::string out;
  out.reserve(hex.size() / 2);
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    const int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) return {};
    out.push_back(static_cast<char>((hi << 4) | lo));
  }
  return out;
}

// 색 ↔ "RRGGBB"
[[nodiscard]] inline std::string stamp_color_hex(Color c) {
  const char bytes[3] = {static_cast<char>(c.r), static_cast<char>(c.g), static_cast<char>(c.b)};
  return stamp_hex_encode(std::string_view(bytes, 3));
}
[[nodiscard]] inline std::optional<Color> stamp_color_from_hex(std::string_view hex) {
  const std::string bytes = stamp_hex_decode(hex);
  if (bytes.size() != 3) return std::nullopt;
  return Color{static_cast<std::uint8_t>(bytes[0]), static_cast<std::uint8_t>(bytes[1]),
               static_cast<std::uint8_t>(bytes[2]), 255};
}

// 회전 전 크기 w×h 를 angle(도, 반시계)만큼 돌린 경계 상자 크기 (쪽 포인트). 엔진·edit 빌더·앱이 같은
// 식을 쓴다
[[nodiscard]] inline std::pair<double, double> stamp_rotated_size(double w, double h,
                                                                    double angle_deg) noexcept {
  constexpr double kPi = 3.14159265358979323846;
  const double c = std::abs(std::cos(angle_deg * kPi / 180.0));
  const double s = std::abs(std::sin(angle_deg * kPi / 180.0));
  return {w * c + h * s, w * s + h * c};
}

// Command 가 이전 값으로 보관하는 현재 상태
struct StampState {
  StampInfo info;
  Rect rect;  // 쪽 포인트 (회전 경계)
};

// set_stamp 의 변경. 있는 것만 바꾼다. rect 만 있으면 /Rect 만(비율이 1% 넘게 어긋나면
// kInvalidArgument "stamp-aspect"). angle·opacity·color 가 있으면 AP 를 다시 쓴다 — 텍스트 도장은
// appearance(새 회전 경계 상자의 로컬 좌표 본문) 필수, 이미지 도장은 소스로 다시 만든다
struct StampUpdate {
  std::optional<Rect> rect;  // 쪽 포인트(회전 경계)
  std::optional<double> angle;
  std::optional<std::uint8_t> opacity;
  std::optional<Color> color;  // 텍스트 도장만 (a 는 무시)
  std::string appearance;
};

// 끌어서 옮길 수 있는 주석 (#217): 펜·사각형·원·메모. 형광펜·밑줄·취소선은 글자에 붙은 표시라
// 옮기지 않는다 (Acrobat 과 같다). 넷 다 PDFium 이 모양(AP)을 다시 만들 수 있는 종류다. 도장(#392)은
// /Rect 만 옮긴다(AP 불변)
[[nodiscard]] constexpr bool annotation_movable(AnnotationKind kind) noexcept {
  return kind == AnnotationKind::kInk || kind == AnnotationKind::kSquare ||
         kind == AnnotationKind::kCircle || kind == AnnotationKind::kText ||
         kind == AnnotationKind::kFreeText || kind == AnnotationKind::kLine ||
         kind == AnnotationKind::kPolyLine || kind == AnnotationKind::kStamp;
}

// AP 를 우리가 그리는 종류 (#390 FreeText, #391 Line·PolyLine, #392 Stamp). 엔진에서 AP 를 지우는 모든
// 경로(저장 전 AP 확인·스냅샷·색·두께·이동)는 이 종류를 건너뛴다 — 지우면 PDFium 이 못 그리거나
// (FreeText 한글·Line·Stamp) 운반체(/Square)의 사각형을 그린다. 새로 AP 를 지우는 경로를 만들면 반드시
// 이 함수를 본다
[[nodiscard]] constexpr bool is_custom_appearance_kind(AnnotationKind kind) noexcept {
  return kind == AnnotationKind::kFreeText || kind == AnnotationKind::kLine ||
         kind == AnnotationKind::kPolyLine || kind == AnnotationKind::kStamp;
}

[[nodiscard]] constexpr bool is_line_kind(AnnotationKind kind) noexcept {
  return kind == AnnotationKind::kLine || kind == AnnotationKind::kPolyLine;
}

// 조회용 스냅샷 한 항목 (뷰 hit-test·상태 표시). 워커에서 만들고 메인에서 읽는다
struct AnnotationInfo {
  std::string id;  // /NM. 없으면 "#<index>" (편집하면 NM 이 부여된다)
  AnnotationKind kind = AnnotationKind::kOther;
  Rect rect;  // 쪽 포인트
  Color color;
  bool has_color = false;                  // AP 가 있는 주석은 색을 읽지 못한다
  std::string contents, author, modified;  // UTF-8
  // 마크업(형광펜·밑줄·취소선·물결)이 덮은 쪽 글 (#334). 요청했을 때만 채운다(텍스트 쪽을 연다) —
  // annotations(page, true). 200 코드 포인트에서 자르고 "…"
  std::string marked_text;
  int flags = 0;
  bool editable = false;  // 마크업·Text·Ink·Square·Circle 만. 링크·위젯·팝업은 편집 대상이 아니다
  float border_width = 0.0f;  // /Border 폭 (AP 와 무관하게 읽힌다)
  bool has_border = false;
  float opacity = 1.0f;  // /CA (없으면 1). AP 가 있어도 읽힌다
  bool has_bs = false;   // /BS 가 있는 주석: 두께는 삭제·재생성으로만 바꿀 수 있다
  bool has_appearance =
      false;  // /AP /N 이 있다 (새·고친 주석은 렌더·저장 때 PDFium 이 만든다, #53)
  // 답글·검토 상태 (#389). in_reply_to 가 비어 있지 않으면 이 주석은 답글(또는 상태 주석)이고
  // 부모 id(NM 또는 "#index")를 가리킨다 — 쪽 위에 그리지 않고 선택도 안 된다(editable=false)
  std::string in_reply_to;
  ReplyType reply_type = ReplyType::kNone;
  std::string state;          // /State 원문 ("Accepted" …). 비어 있으면 상태 주석이 아니다
  std::string state_model;    // /StateModel 원문 ("Review"·"Marked")
  std::string creation_date;  // /CreationDate
  // 텍스트 상자 (#390): kind == kFreeText 일 때만. color 는 글자색(알파 = opacity)
  std::optional<FreeTextInfo> freetext;
  // 선·폴리라인 (#391): kind 가 kLine·kPolyLine 일 때만. color 는 선 색(알파 = opacity), border_width
  // 는 굵기(/BS /W 또는 /Border), rect 는 점 경계 + 머리 여백
  std::optional<LineInfo> line;
  // 도장 (#392): kind == kStamp 일 때만. rect 는 회전 경계, opacity 는 /CA
  std::optional<StampInfo> stamp;
  // 펜 (#395): kind == kInk 일 때만, 쪽 포인트 획 목록 — 지우개의 획 거리 판정·자르기 입력.
  // 읽지 못하면 비어 있다(그 펜은 끌어 지우기 대상이 아니다)
  std::vector<std::vector<Point>> ink;
};

// 이 주석을 옮길 수 있나: 종류 + 말풍선(/CL) 텍스트 상자 제외 (#390 리뷰 W2 — /CL 좌표는 PDFium 공개
// API 로 옮길 수 없어 선이 옛 자리에 남는다) + 지시선·캡션(/LL·/Cap) 선 제외 (#391 — 우리 빌더가
// 그리지 않는다) + AP 없는(이름만) 도장 제외 (#392 — 그려지지 않아 옮길 것이 없다)
[[nodiscard]] inline bool annotation_movable(const AnnotationInfo& info) noexcept {
  return annotation_movable(info.kind) && !(info.freetext && info.freetext->has_callout) &&
         !(info.line && info.line->has_leader) && !(info.stamp && !info.stamp->has_appearance);
}

// 모서리 핸들로 크기를 바꿀 수 있나: 텍스트 상자(#390), AP 가 있는 도장(#392 — 비율 고정)
[[nodiscard]] inline bool annotation_resizable(const AnnotationInfo& info) noexcept {
  if (info.kind == AnnotationKind::kFreeText) return true;
  return info.kind == AnnotationKind::kStamp && info.stamp && info.stamp->has_appearance;
}

[[nodiscard]] inline bool is_reply(const AnnotationInfo& info) noexcept {
  return !info.in_reply_to.empty();
}

// 선 두께(/Border)가 의미 있는 종류: 펜·사각형·원 (edit 의 Command 와 app 의 메뉴가 같은 기준을
// 쓴다)
[[nodiscard]] constexpr bool has_border_width(AnnotationKind kind) noexcept {
  return kind == AnnotationKind::kInk || kind == AnnotationKind::kSquare ||
         kind == AnnotationKind::kCircle || kind == AnnotationKind::kFreeText ||
         is_line_kind(kind);
}

// 생성 명세 (Command 가 값으로 보관). 좌표는 쪽 포인트
struct AnnotationSpec {
  AnnotationKind kind = AnnotationKind::kHighlight;
  Color color{255, 255, 0, 255};
  int flags = kAnnotFlagPrint;  // 새 주석은 /F 가 없어 인쇄되지 않으므로 Print 를 기본으로
  std::vector<Rect> quads;      // 마크업: 줄별 사각형 (QuadPoints 하나씩)
  Rect rect;  // Text(아이콘)·Square·Circle·Ink 의 bbox. 마크업은 quads 합집합으로 계산
  std::vector<std::vector<Point>> ink;  // Ink 스트로크
  double border_width = 0.0;            // Ink·Square·Circle 선 폭(pt). 0 이면 쓰지 않음
  std::optional<Color>
      interior;  // Square·Circle 채움색(/IC). 없으면 채우지 않음. 알파는 무시(color.a 가 /CA)
  std::string contents, author;  // UTF-8
  std::string id;  // /NM. 비어 있으면 엔진이 만든다 (재실행 때 같은 NM 을 쓰도록 Command 가 채운다)
  // 답글 (#389): 비어 있지 않으면 부모 id. kind 는 kText 여야 하고 rect·quads·ink 는 무시된다(부모
  // /Rect 를 쓴다). 엔진이 빈 AP 를 붙여 어느 뷰어도 아이콘을 그리지 않게 하고, /IRT·/RT 는 저장
  // 때 qpdf 가 쓴다(PDFium 공개 API 로는 간접 참조를 못 쓴다)
  std::string in_reply_to;
  std::string state, state_model;  // 상태 주석이면 "Accepted"·"Review" 처럼 (/State·/StateModel)
  // 텍스트 상자 (#390): kind == kFreeText 면 둘 다 필수. rect 가 상자, contents 가 글, color 는
  // 무시(글자색은 freetext->text_color). appearance 는 상자 로컬 좌표의 AP 본문 (FreeTextUpdate 참고)
  std::optional<FreeTextStyle> freetext;
  std::string appearance;
  // 선·폴리라인 (#391): kind 가 kLine(점 2개)·kPolyLine(2개 이상)이면 line_points·line_style·rect(점
  // 경계 + 머리 여백 — edit::line_rect)·appearance(그 상자 로컬 좌표의 본문) 필수. color = 선 색(a =
  // /CA), border_width = 굵기(0 이면 1). interior 는 쓰지 않는다(line_style->interior 가 /IC)
  std::vector<Point> line_points;
  std::optional<LineStyle> line_style;
  // 도장 (#392): kind == kStamp 면 rect = 회전 경계(쪽 포인트), color.a = 불투명도(/CA), stamp_angle
  // = 반시계 도. 텍스트 도장은 stamp_text + appearance(그 상자 로컬 좌표 본문, 마크 포함 — edit 빌더)
  // 필수, 이미지 도장은 stamp_image + stamp_image_px(원본 픽셀 크기) 필수. contents 는 라벨(앱이 채움)
  std::optional<StampTextStyle> stamp_text;
  std::shared_ptr<const ImageSource> stamp_image;
  int stamp_image_px[2] = {0, 0};
  double stamp_angle = 0.0;
  // 회전 전 크기(쪽 포인트). 0 이면 rect 크기(각도 0 으로 본다). rect 는 stamp_rotated_size 의 경계
  double stamp_base_width = 0.0, stamp_base_height = 0.0;
  bool stamp_prepared = false;  // Command 가 rect·appearance 를 채웠다 (다시 실행은 그대로)
};

// 답글·상태 주석의 /F: Acrobat 메모와 같다 (빈 AP 라 보이지 않지만 플래그는 규격대로)
inline constexpr int kReplyFlags = kAnnotFlagPrint | kAnnotFlagNoZoom | kAnnotFlagNoRotate;

// 삭제·색·내용 취소용 원시값 (PDF 사용자 좌표, 좌하단 원점). 같은 NM 으로 다시 만들 수 있다.
// 모양 스트림(AP)은 보관하지 않는다: 스냅샷을 뜰 때 AP 를 지우고 색·내부색·불투명도를 읽어 두며,
// 복원 뒤 PDFium 이 같은 모양을 다시 만든다 (AP 텍스트만 되돌리면 /Resources 가 빠져 하이라이트가
// 글자를 덮는다)
struct AnnotationSnapshot {
  AnnotationKind kind = AnnotationKind::kOther;
  std::string id;                           // /NM (스냅샷을 뜰 때 없으면 부여한다)
  std::array<double, 4> rect{};             // left, bottom, right, top
  std::vector<std::array<float, 8>> quads;  // FS_QUADPOINTSF 순서 (x1 y1 … x4 y4)
  std::vector<std::vector<Point>> ink;      // 사용자 좌표
  Color color;                              // /C + /CA(a)
  bool has_color = false;
  Color interior;  // /IC (Square·Circle 채움). 알파는 color.a 와 같다 (/CA 하나)
  bool has_interior = false;
  float border_width = 0.0f;  // /Border 만 읽힌다 (/BS /W 는 PDFium API 로 못 읽는다 — 한계)
  bool has_border = false;
  bool has_bs = false;  // /BS 존재 (복원 때는 쓰지 않는다 — 삭제·재생성으로 두께를 바꾸는 근거)
  int flags = 0;
  std::string contents, author, modified, subject;  // UTF-8
  // 답글·상태 (#389). in_reply_to 는 부모 NM. replies 는 이 주석의 후손(답글·상태 주석) 스냅샷을
  // 전위 순서로 평탄하게 둔 것 — 부모를 지울 때 함께 지우고 복원할 때 함께 되살린다(각 항목의
  // replies 는 비어 있다)
  std::string in_reply_to, state, state_model, creation_date;
  std::vector<AnnotationSnapshot> replies;
  // 텍스트 상자 (#390)는 예외로 AP 본문을 보관한다 — 우리가 만든 외곽선 경로라 /Resources 가 필요
  // 없고, PDFium 은 FreeText 의 한글을 다시 그리지 못한다. appearance 는 GetAP 원문(엔진의 cm 포함)
  std::optional<FreeTextStyle> freetext;
  std::string appearance;
  // 선·폴리라인 (#391): 엔진은 appearance 를 비워 두고 **Command 가 빌더의 상자 로컬 본문**과 그
  // 본문의 기준 상자 line_rect(쪽 포인트)를 채운다 — 우리 선이든 다른 프로그램 선이든 복원은 운반체
  // + 우리 AP 다(다른 프로그램 /Rect 는 본문과 맞지 않을 수 있어 rect 대신 line_rect 를 쓴다).
  // line->points 는 여기서는 **사용자 좌표**
  std::optional<LineInfo> line;
  Rect line_rect;
  // 도장 (#392): 엔진이 표의 info 를 채운다. 우리 텍스트 도장은 appearance(GetAP 원문), 우리 이미지
  // 도장은 stamp_image(소스)로 되살린다. 둘 다 없으면(다른 프로그램 도장·소스 없는 이미지) 스냅샷으로
  // 복원할 수 없다 — Command 가 상태 토큰(remove_annotation_keeping_state)을 쓴다
  std::optional<StampInfo> stamp;
  std::shared_ptr<const ImageSource> stamp_image;
};

}  // namespace onpdf::engine

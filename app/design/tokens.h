#pragma once

// OnPdf 디자인 토큰. 앱이 직접 그리는 모든 색·치수·글자 비율·그림자·모션 값의 단일 출처.
// Qt 없이 constexpr 로만 정의해 단위 테스트가 값(대비율·격자)을 그대로 검사한다.
//
// 3단 구조 (docs/design-system.md):
//   ① 원시 토큰(primitive)   — 회색 단계·강조 파랑 같은 원래 값. 위젯 코드는 직접 쓰지 않는다
//   ② 의미 토큰(semantic)     — ColorRoles: "캔버스", "선택 채움" 처럼 쓰임새로 이름 붙인 값.
//                               플랫폼(Windows·macOS) × 모양(라이트·다크)마다 따로 정한다
//   ③ 컴포넌트 토큰           — design/components.h 의 그리기 함수가 ②를 조합한다
//
// 네이티브 컨트롤(버튼·입력칸·메뉴)은 Qt 의 플랫폼 스타일(windows11 / macos)이 그린다 — 여기서
// 다시 칠하지 않는다. 토큰은 앱이 QPainter 로 직접 그리는 부분과 플랫폼 관례 값에만 쓴다.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace onpdf::app::design {

enum class Platform { kWindows, kMacOS };
enum class Scheme { kLight, kDark };

// 8비트 RGBA. QColor 로의 변환은 design/theme.h 의 to_qcolor
struct Rgba {
  std::uint8_t r = 0, g = 0, b = 0, a = 255;

  [[nodiscard]] constexpr Rgba with_alpha(std::uint8_t alpha) const { return {r, g, b, alpha}; }
  friend constexpr bool operator==(const Rgba&, const Rgba&) = default;
};

// ---------------------------------------------------------------- ① 원시 토큰

namespace primitive {
// 중립 회색 단계 (Fluent 2 neutral ramp 에 가깝게, 숫자 = 밝기 %)
inline constexpr Rgba kWhite{255, 255, 255};
inline constexpr Rgba kGray98{250, 250, 250};
inline constexpr Rgba kGray94{240, 240, 240};
inline constexpr Rgba kGray90{230, 230, 230};
inline constexpr Rgba kGray86{219, 219, 219};
inline constexpr Rgba kGray44{112, 112, 112};  // 흰 바탕 위 4.5:1 이상 (보조 글자)
inline constexpr Rgba kGray38{97, 97, 97};
inline constexpr Rgba kGray78{199, 199, 199};
inline constexpr Rgba kGray17{44, 44, 44};
inline constexpr Rgba kGray12{32, 32, 32};
inline constexpr Rgba kGray11{28, 28, 30};
inline constexpr Rgba kBlack{0, 0, 0};

// 플랫폼 기본 강조색 — 시스템 강조색을 읽지 못할 때만 (Theme 이 QPalette::Accent 를 우선)
inline constexpr Rgba kFluentAccentLight{0, 95, 184};   // Windows 11 기본 파랑 (AccentDark1)
inline constexpr Rgba kFluentAccentDark{96, 205, 255};  // 다크 (AccentLight2)
inline constexpr Rgba kMacAccentLight{0, 122, 255};     // systemBlue
inline constexpr Rgba kMacAccentDark{10, 132, 255};     // systemBlue (Dark)

// 상태 색 (Fluent: SystemFillColorCritical·Background / macOS: systemRed 계열)
inline constexpr Rgba kCriticalBgLight{253, 231, 233};
inline constexpr Rgba kCriticalBgDark{68, 39, 38};
inline constexpr Rgba kCautionBgLight{255, 244, 206};
inline constexpr Rgba kCautionBgDark{67, 53, 25};

// 문서 위 강조 (PDF 내용 위에 겹치므로 모양과 무관하게 같다 — 내용은 늘 흰 종이)
inline constexpr Rgba kSearchHit{255, 220, 0, 110};
inline constexpr Rgba kSearchCurrent{255, 140, 0, 150};
inline constexpr Rgba kInkPreview{200, 0, 120, 200};
inline constexpr Rgba kRedactionMark{220, 30, 30, 255};  // 리댁션 표시 테두리 (#207)
inline constexpr Rgba kRedactionCover{0, 0, 0, 255};     // 덮개 기본 색
inline constexpr Rgba kCompareBefore{200, 30, 30};  // 전후 비교 원본 상자 (#344)
inline constexpr Rgba kCompareAfter{24, 128, 64};   // 현재 상자
// 셸 (Figma "OnPDF UI/UX 제안" 2026-12-15, #323). 상단 바·작업 탭·칩·다크 툴바가 쓴다
inline constexpr Rgba kShellSurface{255, 255, 255};   // 상단 바·패널 바탕
inline constexpr Rgba kShellTrack{243, 243, 241};     // #f3f3f1 세그먼트 바탕·검색 칸
inline constexpr Rgba kShellLine{226, 224, 218};      // #e2e0da 테두리·구분선
inline constexpr Rgba kShellText{29, 29, 27};         // #1d1d1b
inline constexpr Rgba kShellMuted{107, 106, 102};     // #6b6a66
inline constexpr Rgba kBrand{47, 111, 222};           // #2f6fde
inline constexpr Rgba kBrandText{42, 99, 200};        // #2a63c8 — 글자용 (연파랑 위 4.5:1 보정)
inline constexpr Rgba kBrandSoft{230, 238, 252};      // #e6eefc
inline constexpr Rgba kWarnMark{178, 106, 0};         // #b26a00 점·아이콘 (시안 값)
inline constexpr Rgba kWarnText{160, 95, 0};          // #a05f00 글자용 보정
inline constexpr Rgba kGoodMark{31, 138, 76};         // #1f8a4c
inline constexpr Rgba kGoodText{27, 122, 67};         // #1b7a43 글자용 보정
inline constexpr Rgba kDarkBar{38, 38, 42};           // #26262a 다크 툴바
inline constexpr Rgba kDarkBarRaised{58, 58, 64};     // #3a3a40 마우스 올림·드롭다운 칸
inline constexpr Rgba kDarkBarPressed{74, 74, 82};    // #4a4a52 (캡처에서 잰 값)
inline constexpr Rgba kDarkBarText{242, 242, 240};    // #f2f2f0
inline constexpr Rgba kDarkBarDivider{85, 85, 92};    // #55555c
inline constexpr Rgba kDarkBarDanger{255, 143, 130};  // #ff8f82 삭제 (#330, 캡처에서 잰 값)
// 셸 다크 모양 (디자인 리뷰 문서의 다크 팔레트 — 같은 역할)
inline constexpr Rgba kShellSurfaceDark{30, 30, 28};
inline constexpr Rgba kShellTrackDark{38, 38, 36};
inline constexpr Rgba kShellLineDark{52, 51, 47};
inline constexpr Rgba kShellTextDark{236, 235, 230};
inline constexpr Rgba kShellMutedDark{163, 162, 156};
inline constexpr Rgba kBrandDark{122, 165, 245};
inline constexpr Rgba kBrandSoftDark{31, 43, 64};
inline constexpr Rgba kWarnDark{224, 164, 74};
inline constexpr Rgba kGoodDark{92, 196, 138};
}  // namespace primitive

// ---------------------------------------------------------------- ② 의미 토큰

struct ColorRoles {
  // 문서 영역
  Rgba canvas;           // 쪽 뒤 바탕 (DocumentView·인쇄 미리보기)
  Rgba canvas_text;      // 캔버스 위 안내 글 ("파일을 여세요")
  Rgba page;             // 종이 — 늘 흰색 (PDF 내용 기준)
  Rgba page_border;      // 다크 캔버스에서 종이 가장자리 (그림자가 안 보이므로)
  Rgba page_muted_text;  // 종이 위 보조 글 ("이 쪽은 표시할 수 없습니다")
  // 어두운 종이 (#479): 흰 바탕이 가는 색·검은 글이 가는 색. 앱 모양과 무관하게 같다
  Rgba dark_page;
  Rgba dark_page_text;
  // 강조. 문서 위 표시(선택 테두리·핸들·선택 채움)는 늘 흰 종이 위에 그려지므로 모양과 무관하게
  // 흰색 대비 3:1 이상인 accent 를, 창 크롬(썸네일 현재 쪽·다중 선택)은 창 바탕에 맞춘 ui_accent 를
  // 쓴다
  Rgba accent;           // 문서 위 강조 (흰 종이 기준)
  Rgba ui_accent;        // 창 크롬 위 강조 (모양의 창 바탕 기준)
  Rgba on_accent;        // accent 위 글자·핸들 테두리
  Rgba selection_fill;   // 글자 선택 채움
  Rgba form_field_fill;  // 채울 수 있는 폼 칸 표시
  Rgba disabled_stroke;  // 편집 불가 줄 hover·선택
  // 문서 위 고정 강조
  Rgba search_hit;
  Rgba search_current;
  Rgba ink_preview;
  Rgba redaction_mark;   // 리댁션 표시 테두리·선택 (#207)
  Rgba redaction_cover;  // 리댁션 덮개 기본 색 (설정의 기본값)
  Rgba compare_before;   // 전후 비교 원본 상자(점선)·배지 (#344)
  Rgba compare_after;    // 현재 상자(실선)·배지
  // 상태
  Rgba critical_bg;  // 입력칸 오류 (검색 결과 없음)
  Rgba critical_text;
  Rgba caution_bg;  // 안내 띠 (목차 손상 등)
  Rgba caution_text;
  // 창 크롬(툴바)과 그 위 아이콘 글리프 (#208). chrome 은 네이티브 스타일이 칠하는 툴바 바탕의
  // 근사값 — 앱은 칠하지 않고 글리프 대비 검사·스페시먼에만 쓴다
  Rgba chrome;
  Rgba glyph;           // 툴바·메뉴 아이콘 선 (Fluent TextFillColorPrimary / macOS labelColor)
  Rgba glyph_disabled;  // 비활성 아이콘 (Fluent TextFillColorDisabled / macOS tertiaryLabelColor)
  // 컨트롤 장식
  Rgba swatch_border;  // 색 견본 테두리
  Rgba divider;        // 얇은 구분선·썸네일 테두리
  // 인쇄 미리보기
  Rgba printable_guide;  // 인쇄 가능 영역 점선
  Rgba clip_overlay;     // 잘리는 영역 덮개
};

// 그림자 (elevation). 오프셋·번짐은 논리 px. 번짐은 components 가 겹 사각형으로 근사한다
struct Elevation {
  int offset_y = 0;
  int blur = 0;
  Rgba color;
};

struct ElevationScale {
  Elevation page;    // 캔버스 위 종이 (Fluent "Card" 2dp / macOS 문서 그림자)
  Elevation flyout;  // 떠 있는 편집기·팝업 (Fluent "Flyout" 16dp)
  Elevation dialog;  // 대화상자 (Fluent "Dialog" 64dp) — 네이티브가 그리므로 참고값
};

// 컨트롤 치수 (논리 px). 네이티브 스타일이 쓰는 값과 맞춰 앱이 그리는 부분이 어울리게 한다
struct Metrics {
  int control_radius;     // 버튼·입력칸 모서리
  int overlay_radius;     // 팝업·대화상자·창 모서리
  int control_height;     // 기본 컨트롤 높이
  int toolbar_icon;       // 툴바 아이콘 한 변
  int swatch;             // 색 견본 한 변
  int focus_ring_width;   // 포커스 링 굵기
  int focus_ring_offset;  // 포커스 링과 대상 사이 틈
  int selection_stroke;   // 선택 테두리 굵기
  int handle;             // 크기 조절 핸들 한 변
};

// 모션 (ms). Fluent: 83/167/250/333 ms 단계 · macOS: NSAnimationContext 기본 0.25s 중심
struct Motion {
  int instant;  // 눌림·hover 색 전환
  int fast;     // 작은 요소 나타남/사라짐
  int normal;   // 패널 펼침·스크롤 이동
  int slow;     // 큰 전환 (사이드바 열고 닫기)
};

// 글자 단계: 몸글(body) 대비 배율. 실제 크기는 시스템 글꼴 크기에 곱한다 —
// 사용자가 OS 에서 키운 글자 크기를 존중하기 위해 절대값을 쓰지 않는다
enum class TextRole { kCaption, kBody, kBodyStrong, kSubtitle, kTitle };

struct TypeStep {
  double scale;  // body 대비
  int weight;    // QFont::Weight 값 (400 보통, 600 세미볼드, 700 볼드)
};

struct TypeRamp {
  std::array<TypeStep, 5> steps;  // TextRole 순서
  [[nodiscard]] constexpr const TypeStep& at(TextRole role) const {
    return steps[static_cast<std::size_t>(role)];
  }
};

// 간격: 4px 격자. 플랫폼 공통 (Fluent·HIG 모두 4/8 배수를 쓴다)
namespace space {
inline constexpr int kXxs = 2;
inline constexpr int kXs = 4;
inline constexpr int kS = 8;
inline constexpr int kM = 12;
inline constexpr int kL = 16;
inline constexpr int kXl = 24;
inline constexpr int kXxl = 32;
}  // namespace space

// ---------------------------------------------------------------- 플랫폼 × 모양별 값

[[nodiscard]] constexpr Rgba default_accent(Platform platform, Scheme scheme) {
  if (platform == Platform::kWindows)
    return scheme == Scheme::kLight ? primitive::kFluentAccentLight : primitive::kFluentAccentDark;
  return scheme == Scheme::kLight ? primitive::kMacAccentLight : primitive::kMacAccentDark;
}

// 색 역할. ui_accent 는 시스템 강조색(없으면 default_accent), doc_accent 는 흰 종이 위에서
// 3:1 이상이 되도록 조정한 같은 계열 색 (design::make_theme 가 계산한다)
[[nodiscard]] constexpr ColorRoles color_roles(Platform platform, Scheme scheme, Rgba ui_accent,
                                               Rgba doc_accent) {
  using namespace primitive;
  const bool light = scheme == Scheme::kLight;
  const bool win = platform == Platform::kWindows;
  ColorRoles c{};
  // 캔버스: Windows 는 Mica 바탕(밝음 F3/어두움 20)보다 한 단계 깊게, macOS 는 문서 창의
  // underPageBackground 처럼 살짝 더 회색. 흰 종이와 1.2:1 이상 떨어지게 한다
  c.canvas = light ? (win ? Rgba{229, 229, 229} : Rgba{222, 222, 224})
                   : (win ? Rgba{32, 32, 32} : Rgba{30, 30, 32});
  c.canvas_text = light ? kGray38 : kGray78;
  c.page = kWhite;
  c.page_border = light ? Rgba{0, 0, 0, 24} : Rgba{255, 255, 255, 36};
  c.page_muted_text = kGray44;
  c.dark_page = kShellSurfaceDark;
  c.dark_page_text = kShellTextDark;
  c.accent = doc_accent;
  c.ui_accent = ui_accent;
  c.on_accent = kWhite;
  c.selection_fill = doc_accent.with_alpha(90);
  c.form_field_fill = doc_accent.with_alpha(34);
  c.disabled_stroke = light ? Rgba{128, 128, 128, 220} : Rgba{160, 160, 160, 220};
  c.search_hit = kSearchHit;
  c.search_current = kSearchCurrent;
  c.ink_preview = kInkPreview;
  c.redaction_mark = kRedactionMark;
  c.redaction_cover = kRedactionCover;
  c.compare_before = kCompareBefore;
  c.compare_after = kCompareAfter;
  c.critical_bg = light ? kCriticalBgLight : kCriticalBgDark;
  c.critical_text = light ? kBlack : kWhite;
  c.caution_bg = light ? kCautionBgLight : kCautionBgDark;
  c.caution_text = light ? kBlack : kWhite;
  // Windows: Mica 바탕 F3/20, 글자 채움 검정 89%·흰색, 비활성 36%
  // macOS: windowBackgroundColor EC/32, labelColor 85%, tertiaryLabelColor 26%
  c.chrome = light ? (win ? Rgba{243, 243, 243} : Rgba{236, 236, 236})
                   : (win ? Rgba{32, 32, 32} : Rgba{50, 50, 50});
  c.glyph = light ? (win ? Rgba{0, 0, 0, 228} : Rgba{0, 0, 0, 217})
                  : (win ? Rgba{255, 255, 255, 255} : Rgba{255, 255, 255, 217});
  c.glyph_disabled = light ? (win ? Rgba{0, 0, 0, 92} : Rgba{0, 0, 0, 66})
                           : (win ? Rgba{255, 255, 255, 93} : Rgba{255, 255, 255, 64});
  c.swatch_border = light ? Rgba{0, 0, 0, 90} : Rgba{255, 255, 255, 110};
  c.divider = light ? Rgba{0, 0, 0, 38} : Rgba{255, 255, 255, 40};
  c.printable_guide = light ? Rgba{170, 170, 170} : Rgba{150, 150, 150};
  c.clip_overlay = Rgba{0, 0, 0, 70};
  return c;
}

[[nodiscard]] constexpr ElevationScale elevation(Platform platform, Scheme scheme) {
  // 다크에서는 그림자가 잘 보이지 않으므로 더 짙게 + 종이 테두리(page_border)로 보완
  const std::uint8_t k = scheme == Scheme::kLight ? 1 : 2;
  if (platform == Platform::kWindows) {
    return {.page = {1, 4, Rgba{0, 0, 0, static_cast<std::uint8_t>(36 * k)}},
            .flyout = {8, 16, Rgba{0, 0, 0, static_cast<std::uint8_t>(36 * k)}},
            .dialog = {32, 64, Rgba{0, 0, 0, static_cast<std::uint8_t>(48 * k)}}};
  }
  return {.page = {1, 3, Rgba{0, 0, 0, static_cast<std::uint8_t>(50 * k)}},
          .flyout = {6, 14, Rgba{0, 0, 0, static_cast<std::uint8_t>(40 * k)}},
          .dialog = {16, 40, Rgba{0, 0, 0, static_cast<std::uint8_t>(55 * k)}}};
}

[[nodiscard]] constexpr Metrics metrics(Platform platform) {
  if (platform == Platform::kWindows) {
    // Fluent 2 (WinUI 3): ControlCornerRadius 4, OverlayCornerRadius 8, 표준 높이 32,
    // 포커스 = 2px 바깥 띠 + 1px 틈
    return {.control_radius = 4,
            .overlay_radius = 8,
            .control_height = 32,
            .toolbar_icon = 20,
            .swatch = 16,
            .focus_ring_width = 2,
            .focus_ring_offset = 1,
            .selection_stroke = 2,
            .handle = 8};
  }
  // macOS HIG (regular 크기): 푸시 버튼 높이 22, 모서리 5~6, 창 10,
  // 포커스 링 = 강조색 3px(반투명), 틈 없음
  return {.control_radius = 6,
          .overlay_radius = 10,
          .control_height = 22,
          .toolbar_icon = 18,
          .swatch = 14,
          .focus_ring_width = 3,
          .focus_ring_offset = 0,
          .selection_stroke = 2,
          .handle = 8};
}

[[nodiscard]] constexpr Motion motion(Platform platform) {
  if (platform == Platform::kWindows)
    return {.instant = 83, .fast = 167, .normal = 250, .slow = 333};
  return {.instant = 100, .fast = 150, .normal = 250, .slow = 350};
}

[[nodiscard]] constexpr TypeRamp type_ramp(Platform platform) {
  // Windows (Fluent): Caption 12 / Body 14 / Body Strong 14 / Subtitle 20 / Title 28 px
  // macOS (HIG):      Caption 10 / Body 13 / Headline 13 / Title 3 15 / Title 1 22 pt
  if (platform == Platform::kWindows)
    return {{{{12.0 / 14, 400}, {1.0, 400}, {1.0, 600}, {20.0 / 14, 600}, {28.0 / 14, 600}}}};
  return {{{{10.0 / 13, 400}, {1.0, 400}, {1.0, 700}, {15.0 / 13, 600}, {22.0 / 13, 700}}}};
}

// ---------------------------------------------------------------- 셸 (#323)
// 상단 바·작업 탭·패널 탭·칩·다크 툴바처럼 Figma 시안대로 앱이 직접 그리는 창 틀. 문서 영역의
// ColorRoles 와 섞지 않는다. 플랫폼 공통(시안이 플랫폼을 구분하지 않는다), 모양(라이트·다크)만
// 다르다. 글자에 쓰는 brand_text·warn_text·good_text 는 시안 색에서 명도만 낮춘 보정값
// (WCAG AA 4.5:1), 점·아이콘·바탕은 시안 값 그대로다

struct ShellRoles {
  Rgba surface;               // 상단 바·패널
  Rgba track;                 // 세그먼트 바탕, 검색 칸
  Rgba line;                  // 상단 바 아래 선, 검색 칸·배지 테두리
  Rgba text;                  // 로고·파일 이름
  Rgba text_muted;            // 기본 탭 글자, 검색 안내 글
  Rgba brand;                 // 주요 버튼 바탕, 로고 사각형, 포커스 테두리
  Rgba brand_text;            // 선택된 탭·알약 글자
  Rgba brand_soft;            // 선택된 알약 탭·주석 도구
  Rgba on_brand;              // 주요 버튼 글자
  Rgba warn_mark, warn_text;  // 저장 안 됨: 점 / 글자
  Rgba good_mark, good_text;  // 저장됨
  Rgba tab_hover, tab_pressed, tab_selected_bg, tab_shadow;
  Rgba primary_hover, primary_pressed, primary_busy, primary_disabled_bg;
  Rgba primary_disabled_text;  // 라이트: 시안의 흰 글자 / 다크: 어두운 바탕에 묻히지 않게 보조
                               // 글자색
  // 다크 툴바: 모양과 무관하게 같은 값 (늘 어두운 막대)
  Rgba dark_bar, dark_raised, dark_pressed, dark_text, dark_divider;
  Rgba dark_on_bg, dark_on_text;  // 켜짐 = 흰 배경·검은 글자
  Rgba dark_danger;               // 되돌리기 어려운 동작(삭제)의 글자 (#330)
  double disabled_opacity_tab = 0.40;
  double disabled_opacity_tool = 0.35;
};

[[nodiscard]] constexpr ShellRoles shell_roles(Scheme scheme) {
  using namespace primitive;
  const bool light = scheme == Scheme::kLight;
  ShellRoles s{};
  s.surface = light ? kShellSurface : kShellSurfaceDark;
  s.track = light ? kShellTrack : kShellTrackDark;
  s.line = light ? kShellLine : kShellLineDark;
  s.text = light ? kShellText : kShellTextDark;
  s.text_muted = light ? kShellMuted : kShellMutedDark;
  s.brand = light ? kBrand : kBrandDark;
  s.brand_text = light ? kBrandText : kBrandDark;
  s.brand_soft = light ? kBrandSoft : kBrandSoftDark;
  s.on_brand = light ? kWhite : Rgba{21, 21, 19};
  s.warn_mark = light ? kWarnMark : kWarnDark;
  s.warn_text = light ? kWarnText : kWarnDark;
  s.good_mark = light ? kGoodMark : kGoodDark;
  s.good_text = light ? kGoodText : kGoodDark;
  s.tab_hover = light ? Rgba{233, 232, 228} : Rgba{48, 48, 45};
  s.tab_pressed = light ? Rgba{221, 220, 215} : Rgba{58, 57, 54};
  s.tab_selected_bg = light ? kWhite : Rgba{58, 57, 54};
  s.tab_shadow = light ? Rgba{0, 0, 0, 20} : Rgba{0, 0, 0, 0};
  s.primary_hover = light ? Rgba{40, 98, 199} : Rgba{143, 179, 247};
  s.primary_pressed = light ? Rgba{34, 83, 173} : Rgba{166, 195, 248};
  s.primary_busy = light ? Rgba{143, 176, 238} : Rgba{58, 85, 131};
  s.primary_disabled_bg = light ? Rgba{207, 205, 199} : Rgba{58, 57, 54};
  s.primary_disabled_text = light ? kWhite : kShellMutedDark;
  s.dark_bar = kDarkBar;
  s.dark_raised = kDarkBarRaised;
  s.dark_pressed = kDarkBarPressed;
  s.dark_text = kDarkBarText;
  s.dark_divider = kDarkBarDivider;
  s.dark_on_bg = kWhite;
  s.dark_on_text = kShellText;
  s.dark_danger = kDarkBarDanger;
  return s;
}

// 고대비(Windows 고대비·macOS "대비 증가")에서는 셸이 시스템 색으로 돌아간다. theme.cpp 가
// QPalette 에서 채운다. 선택됨은 색이 아니라 굵기 + 강조 바탕으로 구분된다
struct SystemColors {
  Rgba window, window_text, highlight, highlighted_text, mid, disabled_text;
};

[[nodiscard]] constexpr ShellRoles shell_roles_from_palette(const SystemColors& c) {
  ShellRoles s{};
  s.surface = s.track = c.window;
  s.line = c.mid;
  s.text = s.text_muted = s.brand_text = c.window_text;
  s.brand = c.highlight;
  s.brand_soft = c.window;
  s.on_brand = c.highlighted_text;
  s.warn_mark = s.good_mark = c.window_text;
  s.warn_text = s.good_text = c.window_text;
  s.tab_hover = s.tab_pressed = s.tab_selected_bg = c.window;
  s.tab_shadow = c.window.with_alpha(0);
  s.primary_hover = s.primary_pressed = s.primary_busy = c.highlight;
  s.primary_disabled_bg = c.window;
  s.primary_disabled_text = c.disabled_text;
  s.dark_bar = s.dark_raised = s.dark_pressed = c.window;
  s.dark_text = s.dark_danger = c.window_text;
  s.dark_divider = c.mid;
  s.dark_on_bg = c.highlight;
  s.dark_on_text = c.highlighted_text;
  return s;
}

// 셸 치수 (논리 px, 시안 값, 플랫폼 공통)
struct ShellMetrics {
  int top_bar_height = 52, top_bar_padding = 16, top_bar_gap = 16;
  int logo_mark = 22, logo_mark_radius = 6, logo_gap = 8;
  int segment_track_radius = 10, segment_track_padding = 3, segment_gap = 2;
  int segment_item_radius = 8, segment_item_pad_x = 16, segment_item_pad_y = 5;
  int pill_radius = 6, pill_pad_x = 6, pill_pad_y = 3, pill_gap = 2;
  int field_radius = 8, field_pad_l = 12, field_pad_r = 8, field_pad_y = 6, field_gap = 40;
  int badge_radius = 4, badge_pad_x = 6, badge_pad_y = 1;
  int primary_radius = 8, primary_pad_x = 14, primary_pad_y = 6;
  int chip_pad_x = 4, chip_pad_y = 6, chip_dot = 8, chip_gap = 6;
  int dark_bar_radius = 10, dark_item_radius = 6, dark_item_pad_x = 8, dark_item_pad_y = 3;
  // 2단계 (#326): 패널 탭 둘레 여백, 플로팅 바(안쪽 여백·항목 간격·구분선 둘레·viewport 아래 여백)
  int panel_tab_pad = 8;
  int float_bar_pad = 6, float_bar_gap = 2, float_bar_divider_gap = 6, float_bar_margin = 24;
  int status_bar_height = 30;  // 단계 C
  // 탭별 도구 줄 (#330, 단계 D): viewport 위 여백, 그림자가 들어갈 둘레, 색 동그라미, 펼침 화살표
  int tool_strip_margin = 12, tool_strip_shadow = 6, tool_swatch = 18;
  int swatch_dot = 12, menu_arrow = 6;
  // 명령 팔레트 (#328, 단계 J): 창 크기, 입력 줄 높이, 항목(아이콘 칸·안쪽 여백·목록 둘레), 하단 줄
  int palette_width = 640, palette_height = 394, palette_input_height = 54;
  int palette_row_icon = 28, palette_row_pad = 12, palette_row_pad_y = 7, palette_list_pad = 8;
  int palette_footer_height = 36;
  int right_panel_width = 272;  // 오른쪽 자리 (#334, 시안 272px — 분할기로 200~400)
  int focus_ring = 2;           // 시안: 키보드 포커스 2px 파란 테두리
  int focus_gap = 1;
};

// 셸 글자: 시안 px 을 macOS 몸글 13 기준 배율로 바꿔 시스템 글꼴 크기에 곱한다 (사용자 글자
// 크기 존중 — TypeRamp 와 같은 원칙)
struct ShellTypeStep {
  double scale;
  int weight;
};
struct ShellType {
  ShellTypeStep logo{15.0 / 13, 700};
  ShellTypeStep tab{1.0, 500};
  ShellTypeStep tab_selected{1.0, 700};
  ShellTypeStep chip{12.0 / 13, 500};
  ShellTypeStep field{12.0 / 13, 400};
  ShellTypeStep badge{11.0 / 13, 500};
  ShellTypeStep button{1.0, 600};
};

// 버튼 상태 결정표 (시안 "버튼 상태 가이드"). 우선순위: 비활성 > 처리 중(주요) > 누름 >
// 선택됨/켜짐 > 마우스 올림 > 기본. 포커스는 다른 상태 위에 테두리만 덧붙인다
enum class ShellVariant { kWorkTab, kPillTab, kPrimary, kGhost, kDark, kTool };

struct ButtonState {
  bool hovered = false, pressed = false, checked = false, focused = false;
  bool enabled = true, busy = false;
};

struct ButtonVisual {
  bool has_fill = false;
  Rgba fill;
  Rgba text;
  int weight = 500;
  bool shadow = false;
  bool has_ring = false;
  Rgba ring;
  double opacity = 1.0;
};

[[nodiscard]] constexpr ButtonVisual resolve_button(ShellVariant variant, ButtonState st,
                                                    const ShellRoles& s) {
  ButtonVisual v{};
  const auto fill = [&v](Rgba c) {
    v.has_fill = true;
    v.fill = c;
  };
  switch (variant) {
    case ShellVariant::kWorkTab:
      v.text = s.text_muted;
      if (!st.enabled) {
        v.opacity = s.disabled_opacity_tab;
      } else if (st.pressed && !st.checked) {
        fill(s.tab_pressed);
        v.text = s.text;  // 회색 글자는 진한 바탕 위에서 4.5:1 이 안 된다 → 본문 색
      } else if (st.checked) {
        fill(s.tab_selected_bg);
        v.text = s.brand_text;
        v.weight = 700;
        v.shadow = s.tab_shadow.a > 0;
      } else if (st.hovered) {
        fill(s.tab_hover);
        v.text = s.text;
      }
      break;
    case ShellVariant::kPillTab:
    case ShellVariant::kTool:
      v.text = variant == ShellVariant::kTool ? s.text : s.text_muted;
      if (!st.enabled) {
        v.opacity =
            variant == ShellVariant::kTool ? s.disabled_opacity_tool : s.disabled_opacity_tab;
      } else if (st.checked) {
        fill(s.brand_soft);
        v.text = s.brand_text;
        v.weight = 700;
      } else if (st.hovered || st.pressed) {
        fill(s.tab_hover);
        v.text = s.text;
      }
      break;
    case ShellVariant::kPrimary:
      v.text = s.on_brand;
      v.weight = 600;
      if (!st.enabled) {
        fill(s.primary_disabled_bg);
        v.text = s.primary_disabled_text;
      } else if (st.busy) {
        fill(s.primary_busy);
      } else if (st.pressed) {
        fill(s.primary_pressed);
      } else if (st.hovered) {
        fill(s.primary_hover);
      } else {
        fill(s.brand);
      }
      break;
    case ShellVariant::kGhost:
      v.text = s.text;
      if (!st.enabled) {
        v.opacity = s.disabled_opacity_tab;
      } else if (st.pressed) {
        fill(s.tab_pressed);
      } else if (st.hovered) {
        fill(s.tab_hover);
      }
      break;
    case ShellVariant::kDark:
      v.text = s.dark_text;
      if (!st.enabled) {
        v.opacity = s.disabled_opacity_tool;
      } else if (st.pressed) {
        fill(s.dark_pressed);
      } else if (st.checked) {
        fill(s.dark_on_bg);
        v.text = s.dark_on_text;
        v.weight = 700;
      } else if (st.hovered) {
        fill(s.dark_raised);
      }
      break;
  }
  if (st.focused && st.enabled) {
    v.has_ring = true;
    v.ring = s.brand;
  }
  return v;
}

// 창 제목 관례.
//  Windows: "<문서>[*] - OnPdf"  (Fluent·탐색기 관례: 문서 이름 먼저, 하이픈)
//  macOS:   "<문서>[*]"          (앱 이름은 메뉴 막대에 있으므로 쓰지 않는다 — 프록시 아이콘 포함)
inline constexpr std::string_view kAppName = "OnPdf";
[[nodiscard]] constexpr bool title_includes_app_name(Platform platform) {
  return platform == Platform::kWindows;
}
[[nodiscard]] constexpr std::string_view title_separator(Platform platform) {
  return platform == Platform::kWindows ? std::string_view(" - ") : std::string_view();
}

// ---------------------------------------------------------------- 접근성 계산 (테스트·검증용)

// WCAG 2.x 상대 휘도 대비율. 반투명 색은 bg 위에 합성한 뒤 잰다
[[nodiscard]] constexpr Rgba composite(Rgba fg, Rgba bg) {
  const auto mix = [&](std::uint8_t f, std::uint8_t b) {
    return static_cast<std::uint8_t>((f * fg.a + b * (255 - fg.a) + 127) / 255);
  };
  return {mix(fg.r, bg.r), mix(fg.g, bg.g), mix(fg.b, bg.b), 255};
}

[[nodiscard]] inline double relative_luminance(Rgba c) {
  const auto lin = [](std::uint8_t v) {
    const double s = v / 255.0;
    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}

[[nodiscard]] inline double contrast_ratio(Rgba fg, Rgba bg) {
  const double a = relative_luminance(composite(fg, bg));
  const double b = relative_luminance(bg);
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

}  // namespace onpdf::app::design

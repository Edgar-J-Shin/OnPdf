#pragma once

// 디자인 시스템 컴포넌트: 앱이 QPainter 로 직접 그리거나 팔레트를 바꾸는 요소를 한 곳에서.
// 각 함수는 design::current() 의 토큰만 쓰므로 라이트·다크·플랫폼이 자동으로 맞는다.
//
//   문서 표면   paint_page_surface      캔버스 위 흰 종이 + 그림자(elevation.page) + 다크 테두리
//               page_shadow_extent      다시 그릴 영역을 넓힐 그림자 폭
//               paint_page_notice       종이 위 보조 안내 ("이 쪽은 표시할 수 없습니다")
//   선택·조작   selection_pen           선택 테두리 (accent / 편집 불가는 disabled_stroke)
//               paint_handle            크기 조절 핸들 (accent 채움 + on_accent 테두리)
//   컨트롤     color_swatch_icon       색 견본 아이콘 (둥근 모서리 + 테두리)
//               glyph_icon / paint_glyph 툴바 아이콘 (24 격자 선 그림, 칠할 때 현재 테마 색)
//               set_field_state         입력칸 상태 (오류 = critical_bg) — 네이티브 테두리 유지
//               style_notice_banner     안내 띠 (caution_bg, 4px 격자 여백)

#include "onpdf/core/engine/annotation.h"

#include "design/theme.h"
#include <QIcon>
#include <QPen>
#include <QRectF>
#include <QString>

class QLabel;
class QLineEdit;
class QPainter;

namespace onpdf::app::design {

// ---- 문서 표면 ----
// paper: 종이 색을 바꿀 때 (어두운 종이 #479 — 가장자리 선도 그린다). nullptr 이면 colors.page
void paint_page_surface(QPainter& painter, const QRectF& page, const Theme& theme = current(),
                        const Rgba* paper = nullptr);
[[nodiscard]] int page_shadow_extent(const Theme& theme = current());
void paint_page_notice(QPainter& painter, const QRectF& page, const QString& text,
                       const QFont& base, const Theme& theme = current());

// ---- 선택·조작 ----
[[nodiscard]] QPen selection_pen(bool enabled = true, int width = 0,
                                 Qt::PenStyle style = Qt::SolidLine,
                                 const Theme& theme = current());
void paint_handle(QPainter& painter, const QPointF& center, const Theme& theme = current());

// ---- 컨트롤 ----
[[nodiscard]] QIcon color_swatch_icon(engine::Color color, const Theme& theme = current());

// 툴바·메뉴 아이콘 (#208). 도구와 잇는 표는 tool_glyph(tool_strip.h).
// 24×24 격자의 선 그림(둥근 끝·이음)이라 어떤 크기·화면 배율에서도 또렷하다
enum class Glyph {
  kSelect,
  kHighlight,
  kUnderline,
  kStrikeOut,
  kNote,
  kPen,
  kRectangle,
  kEllipse,
  kText,
  kImage,
  kRedact,          // 리댁션 표시 (#207): 글줄 위의 검은 띠
  kDelete,          // 주석 삭제 (휴지통)
  kLineWidth,       // 선 두께
  kOpacity,         // 불투명도
  kApplyRedaction,  // 리댁션 적용: 띠 + 확인 표시
  kAdd,             // 추가 (목차 책갈피 추가, #256): 더하기
  kZoomOut,         // 보기 조절 막대 (UX 계획 2단계): 돋보기 + 빼기
  kZoomIn,          // 돋보기 + 더하기
  kFitWidth,        // 폭 맞춤: 쪽 + 좌우 화살표
  kFitPage,         // 쪽 맞춤: 쪽 + 네 귀퉁이
  kFullScreen,      // 전체 화면: 바깥으로 벌어진 네 귀퉁이
  kMore,            // 메뉴 더 보기 (#323): 가로 점 세 개
  kEraser,          // 지우개 (#330): 기울인 지우개 + 바닥 선
  kReply,           // 답글 (#389): 말풍선 + 왼쪽 아래 꼬리
  kTextBox,         // 텍스트 상자 (#390): 사각형 + T
  kTypewriter,      // 타자기 (#390): T + 밑줄 커서
  kLine,            // 선 (#391): 대각선
  kArrow,           // 화살표 (#391): 대각선 + 열린 머리
  kStamp,           // 도장 (#392): 둥근 사각 테두리 + 가운데 짧은 띠
  kSnapshot,        // 영역을 그림으로 복사 (#395): 안쪽 귀퉁이 넷 + 점선 사각형
  kClose,           // 닫기 (문서 탭 #483): × 두 획
};
inline constexpr int kGlyphCount = static_cast<int>(Glyph::kClose) + 1;

// rect 가운데 정사각형에 color 로 그린다 (스페시먼·테스트는 테마를 골라 직접 부른다)
void paint_glyph(QPainter& painter, const QRectF& rect, Glyph glyph, const QColor& color);

// 아이콘으로 쓸 때: 그릴 때마다 current() 의 glyph(비활성 = glyph_disabled, 메뉴 강조 = 강조
// 글자색)로 칠하므로 라이트·다크가 바뀌어도 다시 만들 필요가 없다
[[nodiscard]] QIcon glyph_icon(Glyph glyph);

// ---- 셸 (#323) ----
// 단축키 배지 ("Ctrl K"): surface 바탕 + line 테두리 + 둥근 모서리. 글꼴은 호출자가 정해 둔다
void paint_key_badge(QPainter& painter, const QRectF& rect, const QString& text,
                     const Theme& theme = current());
// 키보드 포커스 테두리: 대상 바깥 1px 틈 + 2px brand
void paint_focus_ring(QPainter& painter, const QRectF& target, double radius,
                      const Theme& theme = current());

enum class FieldState { kNormal, kError };
void set_field_state(QLineEdit& edit, FieldState state);

void style_notice_banner(QLabel& label);

}  // namespace onpdf::app::design

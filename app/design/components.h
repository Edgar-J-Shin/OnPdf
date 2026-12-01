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
void paint_page_surface(QPainter& painter, const QRectF& page, const Theme& theme = current());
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

enum class FieldState { kNormal, kError };
void set_field_state(QLineEdit& edit, FieldState state);

void style_notice_banner(QLabel& label);

}  // namespace onpdf::app::design

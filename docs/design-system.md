# OnPdf 디자인 시스템

OnPdf 는 Qt 6 Widgets 앱이다. 버튼·입력칸·메뉴·대화상자 같은 **네이티브 컨트롤은 Qt 의 플랫폼
스타일**(Windows 11 `windows11`, macOS `macos`)이 그리므로 그대로 둔다. 디자인 시스템은 그 위에서
**앱이 직접 그리는 부분**(문서 캔버스·종이·선택 표시·썸네일·인쇄 미리보기·색 견본·안내 띠)과
**플랫폼마다 다른 관례**(글꼴·창 제목·단축키·강조색·라이트/다크)를 한 곳에서 정한다.

코드: `app/design/`

| 파일 | 내용 |
|---|---|
| `tokens.h` | 토큰 (Qt 없음, `constexpr`): 원시 색·의미 색 역할·간격·모서리·그림자·모션·글자 단계·창 제목 관례·WCAG 대비 계산 |
| `theme.h/.cpp` | 현재 테마 스냅샷 `design::current()` — 플랫폼 × 색 모양 × 시스템 강조색. 글꼴 설치, 색 모양 설정 적용 |
| `platform.h/.cpp` | 플랫폼 관례: 창 제목·프록시 아이콘·통합 툴바·단축키 표. `#ifdef` 는 여기에만 |
| `components.h/.cpp` | 컴포넌트: 종이 표면·안내 글·선택 펜·핸들·색 견본·입력칸 오류 상태·안내 띠 |

테스트: `tests/app/design_test.cpp` (대비율·격자·플랫폼 치수·단축키·창 제목·컴포넌트 픽셀·설정 왕복)

## 1. 원칙

1. **네이티브 우선.** Qt 스타일이 그리는 컨트롤을 stylesheet 로 덮지 않는다 — Fluent 의 밑줄 강조,
   macOS 포커스 링 같은 플랫폼 표현이 사라진다. 상태 표현이 필요하면 팔레트만 바꾼다
   (`set_field_state`).
2. **색은 이름(역할)으로.** 위젯 코드에 `QColor(0, 120, 215)` 같은 값을 쓰지 않는다. 쓰임새에 맞는
   `design::current().colors.<역할>` 을 쓰고, 없으면 `tokens.h` 에 역할을 추가한다.
3. **문서는 늘 흰 종이.** PDF 내용은 다크 모드에서도 반전하지 않는다. 종이 위에 그리는 표시
   (선택·핸들·검색 강조)는 흰색 기준 대비를 지킨다 — 그래서 강조색이 두 개다(`accent`·`ui_accent`).
4. **OS 설정을 존중.** 글자 크기는 시스템 글꼴 크기에 배율을 곱하고(절대 px 금지), 강조색은 시스템
   값을 읽는다. 라이트/다크는 기본적으로 시스템을 따른다.
5. **접근성.** 글자 역할은 WCAG AA 4.5:1, 선택 테두리 등 비글자 요소는 3:1 이상 — 테스트가 막는다.

## 2. 토큰

### 2.1 색 (의미 역할)

`color_roles(platform, scheme, ui_accent, doc_accent)` 가 플랫폼 × 모양마다 정한다.

| 역할 | 쓰임 | Windows 라이트 | Windows 다크 | macOS 라이트 | macOS 다크 |
|---|---|---|---|---|---|
| `canvas` | 쪽 뒤 바탕 | `#E5E5E5` | `#202020` | `#DEDEE0` | `#1E1E20` |
| `canvas_text` | 캔버스 안내 글 | `#616161` | `#C7C7C7` | `#616161` | `#C7C7C7` |
| `page` | 종이 | `#FFFFFF` | `#FFFFFF` | `#FFFFFF` | `#FFFFFF` |
| `page_border` | 다크 종이 가장자리 | 검정 9% | 흰색 14% | 검정 9% | 흰색 14% |
| `page_muted_text` | 종이 위 보조 글 | `#707070` | `#707070` | `#707070` | `#707070` |
| `accent` | 문서 위 선택·핸들 | 시스템 강조색 (흰색 대비 3:1 미만이면 어둡게 보정) ||||
| `ui_accent` | 썸네일 현재 쪽·다중 선택 | 시스템 강조색 (창 바탕 대비 3:1 미만이면 플랫폼 기본) ||||
| `selection_fill` | 글자 선택 | `accent` 35% ||||
| `form_field_fill` | 채울 수 있는 폼 칸 | `accent` 13% ||||
| `search_hit` / `search_current` | 검색 결과 / 현재 결과 | 노랑 43% / 주황 59% (모양 무관) ||||
| `critical_bg` | 입력칸 오류 | `#FDE7E9` | `#442726` | `#FDE7E9` | `#442726` |
| `caution_bg` | 안내 띠 | `#FFF4CE` | `#433519` | `#FFF4CE` | `#433519` |
| `chrome` | 툴바 바탕 근사값 (앱은 칠하지 않음 — 대비 검사·스페시먼용) | `#F3F3F3` | `#202020` | `#ECECEC` | `#323232` |
| `glyph` | 툴바·메뉴 아이콘 선 | 검정 89% | `#FFFFFF` | 검정 85% | 흰색 85% |
| `glyph_disabled` | 비활성 아이콘 | 검정 36% | 흰색 36% | 검정 26% | 흰색 25% |
| `swatch_border` | 색 견본 테두리 | 검정 35% | 흰색 43% | 검정 35% | 흰색 43% |
| `divider` | 얇은 구분선·썸네일 테두리 | 검정 15% | 흰색 16% | 검정 15% | 흰색 16% |

플랫폼 기본 강조색(시스템 값을 읽지 못할 때): Windows `#005FB8`(라이트, AccentDark1) /
`#60CDFF`(다크, AccentLight2), macOS `#007AFF` / `#0A84FF`(systemBlue).

### 2.2 간격 — 4px 격자

`space::kXxs 2 · kXs 4 · kS 8 · kM 12 · kL 16 · kXl 24 · kXxl 32` (Fluent·HIG 공통)

### 2.3 모서리·치수 (`metrics(platform)`)

| | Windows (Fluent 2) | macOS (HIG) |
|---|---|---|
| 컨트롤 모서리 | 4 | 6 |
| 오버레이·창 모서리 | 8 | 10 |
| 기본 컨트롤 높이 | 32 | 22 (regular) |
| 툴바 아이콘 | 20 | 18 |
| 색 견본 | 16 | 14 |
| 포커스 링 | 2px + 1px 틈 | 3px, 틈 없음 |
| 선택 테두리 / 핸들 | 2 / 8 | 2 / 8 |

### 2.4 그림자 (`elevation(platform, scheme)`)

| 단계 | 쓰임 | Windows | macOS |
|---|---|---|---|
| `page` | 캔버스 위 종이 | y 1, 번짐 4, 검정 14% | y 1, 번짐 3, 검정 20% |
| `flyout` | 떠 있는 편집기·팝업 | y 8, 번짐 16 | y 6, 번짐 14 |
| `dialog` | 대화상자(참고값 — 네이티브) | y 32, 번짐 64 | y 16, 번짐 40 |

다크에서는 알파를 2배로 하고 종이에 `page_border` 선을 더한다(어두운 캔버스에 그림자가 묻힌다).

### 2.5 모션 (`motion(platform)`, ms)

| | instant | fast | normal | slow |
|---|---|---|---|---|
| Windows (Fluent) | 83 | 167 | 250 | 333 |
| macOS | 100 | 150 | 250 | 350 |

### 2.6 글자 단계 (`type_ramp(platform)`, 몸글 대비 배율)

| 역할 | Windows (Fluent px) | macOS (HIG pt) |
|---|---|---|
| `kCaption` | 12/14 | 10/13 |
| `kBody` | 1.0 | 1.0 |
| `kBodyStrong` | 1.0, 600 | 1.0, 700 (Headline) |
| `kSubtitle` | 20/14, 600 | 15/13, 600 (Title 3) |
| `kTitle` | 28/14, 600 | 22/13, 700 (Title 1) |

`design::font(role, widget->font())` 로 쓴다. 기준 크기는 OS 설정을 그대로 쓴다.

## 3. 플랫폼 적응

| 항목 | Windows 11 (Fluent) | macOS (HIG) | 구현 |
|---|---|---|---|
| UI 글꼴 | Segoe UI Variable Text → Segoe UI → 맑은 고딕 | 시스템 글꼴(SF Pro, 한글 Apple SD Gothic Neo) | `design::install` |
| 강조색 | 시스템 강조색 (`QPalette::Accent`) | 시스템 강조색 | `design::current` |
| 라이트/다크 | 시스템 따름 + 설정에서 고정 | 같음 | `apply_preference` (Qt 6.8+) |
| 창 제목 | `a.pdf - OnPdf` (수정 시 `*`) | `a.pdf` (수정 시 닫기 버튼의 점) + 프록시 아이콘 | `window_title`·`set_window_document` |
| 툴바 | 기본 | 통합 제목·툴바 | `apply_window_chrome` |
| 사이드바 단축키 | F4 | ⌃⌘S | `shortcut(kToggleSidebar)` |
| 왼쪽 회전 | Ctrl+Shift+R | ⌘L (미리보기 관례) | `shortcut(kRotateLeft)` |
| 오른쪽 회전 | Ctrl+R | ⌘R | `shortcut(kRotateRight)` |
| 종료 / 설정 | Ctrl+Q / Ctrl+, | ⌘Q / ⌘, (앱 메뉴) | `shortcut(kQuit/kPreferences)` |
| 명령 팔레트 | Ctrl+K | ⌘K | `shortcut(kCommandPalette)` |
| 열기·저장·실행 취소·다시 실행·찾기 등 | Qt 표준 키 (다시 실행 Ctrl+Y) | Qt 표준 키 (⇧⌘Z) | `QKeySequence::StandardKey` |
| 안내 문구의 키 표기 | `Ctrl+O` | `⌘O` | `shortcut_text` |

## 4. 컴포넌트

| 함수 | 쓰는 곳 |
|---|---|
| `paint_page_surface` / `page_shadow_extent` | `DocumentView` 쪽, `PrintPreviewView` 용지 |
| `paint_page_notice` | 렌더 거부 쪽 안내 (뷰·인쇄 미리보기) |
| `selection_pen` / `paint_handle` | 주석·줄·텍스트 상자·이미지 선택, 크기 조절 핸들 |
| `color_swatch_icon` | 주석 색 메뉴·설정의 색 콤보 |
| `glyph_icon` / `paint_glyph` | 주석 툴바 아이콘 (#208) — 도구 11종(리댁션 #207 포함) + 삭제·두께·불투명도·리댁션 적용. 24 격자 선 그림(굵기 1.75, 둥근 끝), `QIconEngine` 이 그릴 때 `current()` 의 `glyph`/`glyph_disabled` 로 칠한다 |
| `set_field_state` | 검색칸 "결과 없음" |
| `style_notice_banner` | 목차 손상 안내 띠 (시스템 모양이 바뀌면 다시 칠함) |

**주석 툴바**: 도구는 아이콘만(`Qt::ToolButtonIconOnly`, 체크 가능 — 이름은 툴팁·접근성 이름·주석
메뉴), 아이콘 크기 `metrics.toolbar_icon`. 값이 있는 버튼(두께·불투명도)은 아이콘 + 값
(`ToolButtonTextBesideIcon`), 색은 견본만. 버튼 바탕(hover·체크)은 네이티브 스타일이 그린다.

썸네일 카드(`ThumbnailDelegate`)는 `page`·`ui_accent`(현재 쪽 3px 링·다중 선택 배경)·`divider`·
글자 단계(현재 쪽 `kBodyStrong`, 나머지 `kCaption`)를 직접 쓴다.

## 5. 라이트/다크 전환 흐름

시스템 모양이 바뀌거나 설정에서 고르면 Qt 가 앱 팔레트를 바꾸고 모든 위젯에 `PaletteChange` →
`update()` 가 간다. 직접 그리는 위젯은 `paintEvent` 에서 `design::current()` 를 다시 읽으므로 따로
연결할 신호가 없다(`current()` 는 모양·강조색이 같으면 캐시를 돌려준다). 팔레트를 직접 바꾼 위젯
(안내 띠)은 `ApplicationPaletteChange` 에서 다시 칠한다.

설정: 설정 > 일반 > 모양 (`general/appearance` = `system`·`light`·`dark`). Qt 6.8 미만이면 항목이
비활성이고 시스템을 따른다.

## 6. 새 UI 를 만들 때

1. 네이티브 컨트롤로 되면 그것을 쓴다 (stylesheet 금지).
2. 직접 그려야 하면 색은 `current().colors`, 여백은 `space::`, 굵기·모서리는 `metrics` 에서.
3. 같은 모양을 두 곳에서 그리면 `components.h` 에 함수로 올린다.
4. 새 색 역할을 넣으면 `design_test.cpp` 에 대비 검사를 추가한다.
5. 플랫폼마다 다른 단축키는 `Shortcut` 표에 추가한다 (`QKeySequence::StandardKey` 가 있으면 그것을).

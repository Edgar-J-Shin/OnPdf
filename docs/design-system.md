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
| `components.h/.cpp` | 컴포넌트: 종이 표면·안내 글·선택 펜·핸들·색 견본·입력칸 오류 상태·안내 띠·단축키 배지·포커스 테두리 |
| `shell_widgets.h/.cpp` | 셸 위젯(#323): `TabStrip`(세그먼트·알약)·`ShellButton`·`SearchField`·`StatusChip` — 7절 |

테스트: `tests/app/design_test.cpp` (대비율·격자·플랫폼 치수·단축키·창 제목·컴포넌트 픽셀·설정 왕복)

## 1. 원칙

1. **네이티브 우선.** Qt 스타일이 그리는 컨트롤을 stylesheet 로 덮지 않는다 — Fluent 의 밑줄 강조,
   macOS 포커스 링 같은 플랫폼 표현이 사라진다. 상태 표현이 필요하면 팔레트만 바꾼다
   (`set_field_state`). **예외는 창 틀(셸) 하나**: 상단 바·작업 탭·패널 탭·칩·다크 툴바·카드는
   Figma 시안대로 직접 그린다(2026-12-15 결정, #323 — 7절). 대화상자·메뉴·입력칸·콤보·스크롤
   막대는 여전히 네이티브다.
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
| `compare_before` / `compare_after` | 전후 비교 원본 상자(점선) / 현재 상자(실선)·번호 배지 | `#C81E1E` / `#188040` (모양 무관 — 종이 위) ||||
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
| 메뉴 막대 | 숨김 — 상단 바 "⋯"·Alt 단독으로 연다(동작은 창에 붙여 단축키 유지) | 전역 메뉴 막대 그대로 | `MainWindow::set_compact_menu` |
| 창 틀 | 상단 바(52px) | 제목 막대 아래 상단 바 (통합 제목·툴바는 쓰지 않는다) | `TopBar`·`apply_window_chrome` |
| 작업 탭 | Ctrl+Alt+1~4 | ⌥⌘1~4 (Ctrl/⌘+1·2 는 폭·쪽 맞춤) | `shortcut(kWorkTab1..4)` |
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

**제자리 텍스트 편집기**(`InlineTextEditor`, #342): 문서 위 편집기는 종이 위에 있으므로 바탕은
`colors.page`, 서식 없는 글은 PDF 기본 채움 색(검정 — 문서의 값), 테두리는 `accent` 2px(문서 위
선택과 같은 색). 글꼴에 없는 글자의 물결 밑줄은 `primitive::kWarnMark` 를 모양 테마와 무관하게 쓴다 — 다크
테마의 `shell.warn_mark` 는 어두운 바탕용이라 흰 종이에서 3:1 이 안 된다(`design_test`
`MissingGlyphUnderlineIsVisibleOnPaper`).

**전후 비교 상자**(`ComparePane`, #344): 원본 자리는 `compare_before` **점선** 2px, 지금 자리는
`compare_after` **실선** 2px — 선 모양과 번호 배지로도 구분해 색만으로 나누지 않는다. 배지는 상자 색
원 + `on_accent` 숫자(4.5:1), 고른 변경은 3px + 같은 색 반투명 후광. 두 색 모두 종이 위 3:1
(`design_test` `DocumentOverlaysVisibleOnPaper`).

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

## 7. 셸 위젯 (#323)

Figma 시안 "OnPDF UI/UX 제안"(파일 `3jxTXNkZ1qfpCmuKhJB3iP`)의 화면 틀은 **시안 그대로** 옮긴다
(2026-12-15 결정). 그래서 창 틀만은 네이티브 스타일 대신 `QPainter` 로 직접 그린다.

1. **범위.** 직접 그리는 것: 상단 바(`TopBar`)·작업 탭·패널 탭·상태 칩·검색 칸 모양·주요 버튼·다크
   툴바·카드. 그대로 네이티브: 대화상자·메뉴(오른쪽 클릭 포함)·입력칸·콤보·스크롤 막대.
   stylesheet 는 여전히 쓰지 않는다.
2. **토큰.** `design::current().shell`(`ShellRoles`)·`shell_metrics`(`ShellMetrics`, 시안 px)·
   `shell_type`(시안 글자 px 을 몸글 13 기준 배율로 — OS 글자 크기에 곱한다). 문서 영역의
   `ColorRoles` 와 섞지 않는다. 플랫폼 공통, 라이트·다크만 다르다(다크 툴바는 모양과 무관).
3. **브랜드 파랑.** 셸(탭·주요 버튼·포커스 테두리)은 시안의 파랑 `#2f6fde` 고정. 문서 위 강조
   (`accent`)와 네이티브 컨트롤은 지금처럼 시스템 강조색.
4. **대비 보정.** 시안 색 가운데 글자로 쓰면 AA 4.5:1 에 못 미치는 것은 같은 색상에서 명도만 낮춘
   글자 전용 값을 쓴다. 점·아이콘·바탕은 시안 값 그대로(`MarksKeepFigmaValues` 가 고정).

   | 쓰임 | 시안 | 글자용 |
   |---|---|---|
   | 선택된 탭 글자 (`brand_text`) | `#2f6fde` | `#2a63c8` |
   | 저장 안 됨 (`warn_text`) | `#b26a00` | `#a05f00` |
   | 저장됨 (`good_text`) | `#1f8a4c` | `#1b7a43` |

   마우스를 올리거나 누른 탭은 글자가 회색(`text_muted`)에서 본문 색(`text`)으로 바뀐다 — 회색
   글자는 그 바탕(`tab_hover`·`tab_pressed`)에서 4.5:1 이 안 된다. 처리 중·비활성 주요 버튼은
   대비 검사 대상이 아니다(잠깐 보이거나 쓸 수 없는 상태).
5. **버튼 상태 = `resolve_button`.** 시안 "버튼 상태 가이드"의 표를 `tokens.h` 의 순수 함수 하나로
   옮겼다(변형 6 × 상태). 우선순위: 비활성 > 처리 중 > 누름 > 선택됨/켜짐 > 마우스 올림 > 기본,
   포커스는 그 위에 2px 테두리만 덧붙인다. 선택됨은 색 **과** 굵기로 보인다. 위젯은 이 결과만
   칠하고 `design_test` 의 `ResolveButtonFollowsTheStateTable` 이 표 전체를 검사한다. 마우스 올림·
   누름 단계 색은 시안 캡처에서 잰 근사값이다(Figma MCP 가 그 줄을 빈 프레임으로 돌려줬다).
6. **고대비.** Windows 고대비·macOS "대비 증가"(Qt 6.10+ `QAccessibilityHints`)면 셸 역할이 전부
   시스템 팔레트 색(`shell_roles_from_palette`)으로 바뀌고, 선택된 탭은 굵기 + 테두리로 구분한다.
7. **접근성.** 탭 항목·버튼은 `QAbstractButton` 이라 접근성 이름·포커스가 표준 경로를 탄다. 탭
   묶음은 탭 순서에서 한 칸(고른 항목)이고 좌우 화살표로 옮긴다.
8. **직접 배치.** 직접 그리는 위젯의 폭은 글꼴에 따라 달라 중첩 `QLayout` 의 실제 최소 폭이
   선언과 어긋난다(#325 CI). 상단 바·떠 있는 막대(`FloatingBar`)는 `required_width(level)` 을 스스로 계산하고
   `arrange()` 로 자식을 놓는다 — 폭이 모자라면 단계(`level`)를 올려 덜 중요한 것부터 숨긴다.
   테스트는 고정 px 이 아니라 위젯이 말한 폭으로 본다.
9. **2단계 위젯(#326).**
   - `SidePanel`: 알약 탭(`TabStrip::kPill`, objectName `panel_tabs`) + 쌓인 패널. 고른 탭을 다시
     누르면 `collapse_requested`. 오른쪽 1px 선(`shell.line`)만 직접 그린다.
   - `SearchPanel`: 입력칸(네이티브) + 결과 목록. 항목은 두 줄("N쪽" `text_muted` / 문맥, 일치는
     굵게 `brand_text`)을 delegate 가 그린다.
   - `ViewControlBar`: 문서 viewport 아래 가운데에 뜨는 다크 막대(`shell.dark_bar`, 구분선
     `dark_divider`, 치수 `float_bar_*`). 버튼은 `ShellButton(kDark)` + `set_action` — 글·체크·
     활성은 QAction 을 따른다. 라이트·다크와 무관하게 같은 색.
   - `StatusStrip`: `QStatusBar` 는 그대로 두고(임시 메시지 유지) 왼쪽·오른쪽 위젯만 채운다.
     버튼은 `ShellButton(kGhost)` 작은 크기(`set_small`) + 흐린 단축키 글(`set_key_text`).
10. **3단계(#328): 명령 팔레트·오른쪽 클릭 메뉴.**
   - `CommandPalette`: 네이티브 `QDialog` 틀 안을 셸 색으로 그린다(치수 `palette_*`). 목록은
     `QListView` + delegate — 구역 제목 행은 고를 수 없고, 고른 줄은 `brand_soft` 바탕 + `brand_text`
     굵은 이름, 설명은 대비 때문에 `text`. 글은 팔레트를 바꾸지 않고 그때그때 토큰으로 칠한다.
   - 메뉴·도구 동작에는 **고정 `objectName`** 을 준다(최근 사용의 열쇠, 겹치면 테스트가 실패한다).
     둘째 줄 설명은 `palette_hint` 속성 — `statusTip` 은 쓸 수 없는 이유로 덮이기 때문이다.
   - 오른쪽 클릭 메뉴는 네이티브 `QMenu` 다. 무엇을 어떤 순서로 보일지는 `context_menus.h` 의 표
     (`menu_layout`)만 고친다: 위 7개 이하 + "더 보기". 아직 할 수 없는 일은 넣지 않는다.
11. **4단계(#330): 떠 있는 막대.**
   - `FloatingBar` 가 공용 바탕이다: 문서 viewport 의 자식, 묶음이 바뀌는 곳에 구분선, 좁으면
     단계를 올려 `hide_from` 이 낮은 항목부터 빼고 "⋯" 메뉴에 넣는다. 다크(`dark_bar`)는 모양과
     무관한 색, 라이트(`surface`)는 그림자가 있다(`shadow_extent` 만큼 rect 가 더 크다).
   - `ToolStrip`(라이트): 주석·편집 탭의 도구. 켜진 도구를 다시 누르면 선택 도구. 색 동그라미는
     `kPalette` 앞 4개, 나머지는 ▾. 좁으면 이름 → 아이콘 → "⋯".
   - `SelectionToolbar`(다크): 고른 대상의 항목은 `selection_layout.h` 표로만 정한다. 할 수 없는
     일은 넣지 않는다. 삭제는 `dark_danger`(다크 막대 위 4.5:1 이상). 색 동그라미 테두리는 막대
     글자색 — 검은색이 막대에 묻히지 않게. 120ms 로 나타나고 시스템이 애니메이션을 끄면 바로.
   - 이런 막대의 버튼은 포커스를 받지 않는다(선택 막대). 같은 일은 메뉴·팔레트로 할 수 있어야 한다.
   - 글꼴 ▾ 은 `FontPopup`(검색칸이 든 `QMenu`, #331)이다. 위젯이 든 메뉴라 메뉴 막대에는 달지 않고
     (macOS 네이티브 메뉴가 그리지 못한다) 편집 > 텍스트 > 글꼴… 이 같은 것을 띄운다.
   - 꺼진 버튼의 도구 설명에는 동작의 `statusTip`(왜 꺼졌는지)이 붙는다.
13. **5단계(#334): 오른쪽 자리.**
   - `RightPanel`(objectName `right_panel`, 폭 `shell_metrics.right_panel_width` 272, 분할기로
     200~400): 주석 탭 = `AnnotationCards`, 편집 탭 = `PropertiesPanel`, 보기·페이지 탭은 없다.
     보이기는 탭별로 기억한다(설정 `shell/right_annotate`·`shell/right_edit`, 기본 켬).
   - `AnnotationCards`: 머리 "주석 N개" + 필터 칩(`TabStrip::kPill` — 왼쪽 패널 탭과 같은 모양) +
     카드 목록(`QListView` + delegate, 카드 바탕 `shell.surface`, 테두리 `shell.line`, 고른 주석은
     `brand_soft` 바탕 + `brand` 테두리, 꼬리 글 `text_muted`). 위젯 카드를 만들지 않는다.
   - `PropertiesPanel`: 네이티브 폼(`QFormLayout`·`QToolButton`·`QDoubleSpinBox`) 그대로. 텍스트
     칸은 선택 막대와 **같은 QAction 의 메뉴**를 연다(새 동작을 만들지 않는다). 글꼴 대체 카드는
     `style_notice_banner`(caution) + 네이티브 버튼 둘.
14. **6단계(#336): 페이지 탭.**
   - `PageOrganizer`: 바탕 `colors.canvas`(문서 보기와 같음), 머리 줄 제목(`kSubtitle`, `shell.text`) +
     안내(`kCaption`, `shell.text_muted`) | 다크 `PageToolbar`(`FloatingBar` kDark — 선택 막대와 같은
     막대를 레이아웃 안에 둔다, 삭제는 `set_danger`), 아래 가운데 힌트 줄(바탕 `shell.surface`, 테두리
     `shell.line`, 모서리 `dark_bar_radius`).
   - 격자 선택은 색 + 모양 둘 다(3px `ui_accent` 테두리 + 체크 배지, 번호도 강조색·굵게) — 색만으로
     구별하지 않는다. 끌기 배지는 `ui_accent` 알약 + `on_accent` 글.

15. **7단계(#338): 시작 화면.**
   - 바탕 `colors.canvas`, 가운데 열 최대 1120px. 드롭 영역은 `shell.brand` 점선(평소 알파 0.45, 끌어
     올리면 진하게 + `shell.brand_soft` 칠) — 색만이 아니라 선 굵기도 바뀐다.
   - 버튼은 셸 버튼: [파일 열기] kPrimary + `set_key_text`, [여러 PDF 합치기] kGhost. 제목 `kTitle`,
     안내 `kBody` `shell.text_muted`.
   - 카드: `shell.surface` + `shell.line` 1px 둥근 8, hover·선택은 `shell.brand` 1.5px(포커스만이면
     점선). 썸네일 칸 124×160(없으면 `shell.track` + 글줄 자리표시 / 암호 문서는 자물쇠), 이름
     `kBodyStrong`(가운데 생략), 메타 `kCaption` `shell.text_muted`, 고정은 `shell.brand` 핀. 목록 보기는
     줄 56px, hover 바탕 `shell.brand_soft`.
   - 자물쇠·핀은 delegate 안에서 그린다(Glyph 표에 넣지 않았다 — 시작 화면에서만 쓴다).

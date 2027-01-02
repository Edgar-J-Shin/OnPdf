// 디자인 시스템 (app/design): 토큰 대비율(WCAG)·4px 격자·플랫폼별 치수·단축키·창 제목,
// 테마 스냅샷(강조색 보정·글자 단계), 설정의 색 모양 왕복과 설정 화면 항목

#include "design/components.h"
#include "design/shell_widgets.h"
#include "design/platform.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "settings.h"
#include "settings_dialog.h"
#include <QAction>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <algorithm>
#include <gtest/gtest.h>

namespace onpdf::app::design {
namespace {

constexpr Platform kPlatforms[] = {Platform::kWindows, Platform::kMacOS};
constexpr Scheme kSchemes[] = {Scheme::kLight, Scheme::kDark};

std::string label(Platform p, Scheme s) {
  return std::string(p == Platform::kWindows ? "windows" : "macos") +
         (s == Scheme::kLight ? "/light" : "/dark");
}

// ---------------------------------------------------------------- 토큰

TEST(DesignTokens, TextRolesMeetWcagAA) {
  for (Platform p : kPlatforms) {
    for (Scheme s : kSchemes) {
      SCOPED_TRACE(label(p, s));
      const ColorRoles c = make_theme(p, s).colors;
      EXPECT_GE(contrast_ratio(c.canvas_text, c.canvas), 4.5);
      EXPECT_GE(contrast_ratio(c.page_muted_text, c.page), 4.5);
      EXPECT_GE(contrast_ratio(c.critical_text, c.critical_bg), 4.5);
      EXPECT_GE(contrast_ratio(c.caution_text, c.caution_bg), 4.5);
      EXPECT_GE(contrast_ratio(c.dark_page_text, c.dark_page), 7.0);  // 어두운 종이 (#479)
    }
  }
}

TEST(DesignTokens, DocumentOverlaysVisibleOnPaper) {
  // 선택 테두리·핸들은 늘 흰 종이 위 — 다크 모드의 밝은 강조색도 3:1 이상으로 보정된다
  for (Platform p : kPlatforms) {
    for (Scheme s : kSchemes) {
      SCOPED_TRACE(label(p, s));
      const ColorRoles c = make_theme(p, s).colors;
      EXPECT_GE(contrast_ratio(c.accent, c.page), 3.0);
      EXPECT_GE(contrast_ratio(c.on_accent, c.accent), 3.0);  // 핸들 테두리
      // 종이가 캔버스와 구분된다 (라이트는 그림자, 다크는 큰 밝기 차)
      EXPECT_GE(contrast_ratio(c.page, c.canvas), 1.2);
      // 리댁션 표시 테두리는 흰 종이 위에서 보이고, 덮개 기본 색은 종이와 확실히 구분된다 (#207)
      EXPECT_GE(contrast_ratio(c.redaction_mark, c.page), 3.0);
      EXPECT_GE(contrast_ratio(c.redaction_cover, c.page), 7.0);
      // 전후 비교 상자는 종이 위 3:1, 번호 배지 글자(on_accent) 는 4.5:1 (#344)
      EXPECT_GE(contrast_ratio(c.compare_before, c.page), 3.0);
      EXPECT_GE(contrast_ratio(c.compare_after, c.page), 3.0);
      EXPECT_GE(contrast_ratio(c.on_accent, c.compare_before), 4.5);
      EXPECT_GE(contrast_ratio(c.on_accent, c.compare_after), 4.5);
    }
  }
}

TEST(DesignTokens, ToolbarGlyphsReadOnChrome) {
  // 툴바 아이콘은 비글자 요소(3:1)지만 글자처럼 읽히므로 4.5:1, 비활성은 그보다 옅게 (#208)
  for (Platform p : kPlatforms) {
    for (Scheme s : kSchemes) {
      SCOPED_TRACE(label(p, s));
      const ColorRoles c = make_theme(p, s).colors;
      EXPECT_GE(contrast_ratio(c.glyph, c.chrome), 4.5);
      const double disabled = contrast_ratio(c.glyph_disabled, c.chrome);
      EXPECT_GT(disabled, 1.2);
      EXPECT_LT(disabled, contrast_ratio(c.glyph, c.chrome));
    }
  }
}

TEST(DesignTokens, SpacingIsOnFourPixelGrid) {
  for (int v : {space::kXs, space::kS, space::kM, space::kL, space::kXl, space::kXxl})
    EXPECT_EQ(v % 4, 0) << v;
  EXPECT_EQ(space::kXxs, 2);  // 미세 조정용 반 단계
}

TEST(DesignTokens, PlatformMetricsFollowConventions) {
  const Metrics win = metrics(Platform::kWindows);
  const Metrics mac = metrics(Platform::kMacOS);
  // Fluent 2: ControlCornerRadius 4 / OverlayCornerRadius 8, 표준 높이 32
  EXPECT_EQ(win.control_radius, 4);
  EXPECT_EQ(win.overlay_radius, 8);
  EXPECT_EQ(win.control_height, 32);
  // HIG: regular 컨트롤 22, 창 모서리 10
  EXPECT_EQ(mac.control_height, 22);
  EXPECT_EQ(mac.overlay_radius, 10);
  for (const Metrics& m : {win, mac}) {
    EXPECT_LT(m.control_radius, m.overlay_radius);
    EXPECT_GT(m.focus_ring_width, 0);
  }
  // 모션 단계는 짧은 것부터
  for (Platform p : kPlatforms) {
    const Motion mo = motion(p);
    EXPECT_LT(mo.instant, mo.fast);
    EXPECT_LT(mo.fast, mo.normal);
    EXPECT_LT(mo.normal, mo.slow);
  }
}

TEST(DesignTokens, TypeRampIsRelativeToBody) {
  for (Platform p : kPlatforms) {
    const TypeRamp r = type_ramp(p);
    EXPECT_DOUBLE_EQ(r.at(TextRole::kBody).scale, 1.0);
    EXPECT_LT(r.at(TextRole::kCaption).scale, 1.0);
    EXPECT_GT(r.at(TextRole::kSubtitle).scale, 1.0);
    EXPECT_GT(r.at(TextRole::kTitle).scale, r.at(TextRole::kSubtitle).scale);
    EXPECT_GT(r.at(TextRole::kBodyStrong).weight, r.at(TextRole::kBody).weight);
  }
}

TEST(DesignTokens, DarkPagesGetStrongerShadow) {
  for (Platform p : kPlatforms) {
    EXPECT_GT(elevation(p, Scheme::kDark).page.color.a, elevation(p, Scheme::kLight).page.color.a);
    EXPECT_GT(elevation(p, Scheme::kLight).flyout.blur, elevation(p, Scheme::kLight).page.blur);
  }
}

// ---------------------------------------------------------------- 테마

TEST(DesignTheme, UnusableSystemAccentFallsBackToPlatformBlue) {
  // 회색에 가까운 강조색(배경과 대비 < 3) → 플랫폼 기본
  const Theme t = make_theme(Platform::kWindows, Scheme::kDark, Rgba{40, 40, 40});
  EXPECT_EQ(t.colors.ui_accent, default_accent(Platform::kWindows, Scheme::kDark));
  const Theme ok = make_theme(Platform::kMacOS, Scheme::kLight, Rgba{175, 82, 222});  // purple
  EXPECT_EQ(ok.colors.ui_accent, (Rgba{175, 82, 222}));
}

TEST(DesignTheme, BrightAccentIsDarkenedOnlyForDocument) {
  const Rgba bright{96, 205, 255};  // Fluent 다크 기본 (흰색 대비 ≈ 1.7)
  const Theme t = make_theme(Platform::kWindows, Scheme::kDark, bright);
  EXPECT_EQ(t.colors.ui_accent, bright);
  EXPECT_NE(t.colors.accent, bright);
  EXPECT_GE(contrast_ratio(t.colors.accent, primitive::kWhite), 3.0);
  EXPECT_EQ(t.colors.selection_fill.a, 90);
}

TEST(DesignTheme, CurrentFollowsHostPlatform) {
  const Theme& t = current();
  EXPECT_EQ(t.platform, host_platform());
  EXPECT_EQ(t.scheme, current_scheme());
#if defined(Q_OS_MACOS)
  EXPECT_EQ(host_platform(), Platform::kMacOS);
#else
  EXPECT_EQ(host_platform(), Platform::kWindows);
#endif
}

TEST(DesignTheme, FontScalesFromBase) {
  QFont base;
  base.setPointSizeF(10.0);
  const QFont caption = font(TextRole::kCaption, base);
  const QFont title = font(TextRole::kTitle, base);
  EXPECT_LT(caption.pointSizeF(), 10.0);
  EXPECT_GT(title.pointSizeF(), 10.0);
  EXPECT_DOUBLE_EQ(font(TextRole::kBody, base).pointSizeF(), 10.0);
  EXPECT_GT(font(TextRole::kBodyStrong, base).weight(), font(TextRole::kBody, base).weight());
}

// ---------------------------------------------------------------- 플랫폼 관례

TEST(DesignPlatform, WindowTitleFormat) {
  EXPECT_EQ(window_title(QString(), Platform::kWindows), QStringLiteral("OnPdf"));
  EXPECT_EQ(window_title(QString(), Platform::kMacOS), QStringLiteral("OnPdf"));
  EXPECT_EQ(window_title(QStringLiteral("a.pdf"), Platform::kWindows),
            QStringLiteral("a.pdf[*] - OnPdf"));
  EXPECT_EQ(window_title(QStringLiteral("a.pdf"), Platform::kMacOS), QStringLiteral("a.pdf[*]"));
}

TEST(DesignPlatform, ShortcutsDifferWhereConventionsDo) {
  EXPECT_EQ(shortcut(Shortcut::kToggleSidebar, Platform::kWindows), QKeySequence(Qt::Key_F4));
  EXPECT_EQ(shortcut(Shortcut::kToggleSidebar, Platform::kMacOS),
            QKeySequence(Qt::META | Qt::CTRL | Qt::Key_S));
  EXPECT_EQ(shortcut(Shortcut::kRotateLeft, Platform::kWindows),
            QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R));
  EXPECT_EQ(shortcut(Shortcut::kRotateLeft, Platform::kMacOS), QKeySequence(Qt::CTRL | Qt::Key_L));
  EXPECT_EQ(shortcut(Shortcut::kReplace, Platform::kWindows), QKeySequence(Qt::CTRL | Qt::Key_H));
  EXPECT_EQ(shortcut(Shortcut::kReplace, Platform::kMacOS),
            QKeySequence(Qt::ALT | Qt::CTRL | Qt::Key_F));  // ⌘H 는 시스템(숨기기) — #467
  EXPECT_EQ(shortcut(Shortcut::kAddBookmark, Platform::kWindows),
            QKeySequence(Qt::CTRL | Qt::Key_B));
  EXPECT_EQ(shortcut(Shortcut::kAddBookmark, Platform::kMacOS), QKeySequence(Qt::CTRL | Qt::Key_D));
  EXPECT_EQ(shortcut(Shortcut::kCompare, Platform::kWindows), QKeySequence(Qt::CTRL | Qt::Key_D));
  EXPECT_EQ(shortcut(Shortcut::kCompare, Platform::kMacOS),
            QKeySequence(Qt::ALT | Qt::CTRL | Qt::Key_D));
  for (Platform p : kPlatforms) {
    // 오른쪽 패널: Windows Ctrl+Alt+P, macOS ⌥⌘P (Qt 의 CTRL 이 ⌘) — #475
    EXPECT_EQ(shortcut(Shortcut::kToggleProperties, p),
              QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_P));
    EXPECT_EQ(shortcut(Shortcut::kRotateRight, p), QKeySequence(Qt::CTRL | Qt::Key_R));
    EXPECT_EQ(shortcut(Shortcut::kCommandPalette, p), QKeySequence(Qt::CTRL | Qt::Key_K));
    EXPECT_FALSE(shortcut(Shortcut::kQuit, p).isEmpty());
    EXPECT_FALSE(shortcut(Shortcut::kPreferences, p).isEmpty());
  }
}

// ---------------------------------------------------------------- 컴포넌트

// 동작에 묶인 버튼의 툴팁: 이름 · 단축키, 꺼져 있으면 이유 줄 (#475·#331)
TEST(DesignComponents, ActionButtonTooltipShowsShortcut) {
  QAction action(QStringLiteral("Copy &Style"));
  action.setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_C));
  action.setStatusTip(QStringLiteral("Select text first"));
  ShellButton button(ShellButton::Variant::kGhost);
  button.set_action(&action);
  const QString keys = shortcut_text(action.shortcut());
  EXPECT_EQ(button.toolTip(), QStringLiteral("Copy Style \u00b7 ") + keys);
  action.setEnabled(false);
  EXPECT_EQ(button.toolTip(),
            QStringLiteral("Copy Style \u00b7 ") + keys + QStringLiteral("\nSelect text first"));
  QAction plain(QStringLiteral("Delete"));
  ShellButton bare(ShellButton::Variant::kGhost);
  bare.set_action(&plain);
  EXPECT_EQ(bare.toolTip(), QStringLiteral("Delete")) << "단축키가 없으면 이름만";
}


TEST(DesignComponents, PageSurfaceIsWhiteWithShadowBelow) {
  const Theme t = make_theme(Platform::kWindows, Scheme::kLight);
  QImage image(60, 60, QImage::Format_ARGB32);
  image.fill(to_qcolor(t.colors.canvas));
  {
    QPainter p(&image);
    paint_page_surface(p, QRectF(10, 10, 40, 40), t);
  }
  EXPECT_EQ(image.pixelColor(30, 30), QColor(Qt::white));
  // 종이 바로 아래는 그림자로 캔버스보다 어둡다
  EXPECT_LT(image.pixelColor(30, 51).lightness(), to_qcolor(t.colors.canvas).lightness());
  EXPECT_GT(page_shadow_extent(t), 0);
}

TEST(DesignComponents, EveryGlyphDrawsInsideItsCell) {
  for (int i = 0; i < kGlyphCount; ++i) {
    SCOPED_TRACE(i);
    QImage image(40, 40, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
      QPainter p(&image);
      paint_glyph(p, QRectF(10, 10, 20, 20), static_cast<Glyph>(i), Qt::black);
    }
    int inside = 0;
    int outside = 0;
    for (int y = 0; y < 40; ++y) {
      for (int x = 0; x < 40; ++x) {
        if (qAlpha(image.pixel(x, y)) == 0) continue;
        (x >= 9 && x <= 30 && y >= 9 && y <= 30 ? inside : outside) += 1;
      }
    }
    EXPECT_GT(inside, 20);
    EXPECT_EQ(outside, 0);
  }
}

TEST(DesignComponents, GlyphIconUsesThemeColors) {
  // 그릴 때 current() 를 읽는다: 보통은 glyph, 비활성은 glyph_disabled
  const QIcon icon = glyph_icon(Glyph::kLineWidth);  // 가장 굵은 줄은 픽셀을 꽉 채운다
  const auto max_alpha = [](const QPixmap& pm) {
    const QImage img = pm.toImage();
    int a = 0;
    for (int y = 0; y < img.height(); ++y)
      for (int x = 0; x < img.width(); ++x) a = std::max(a, qAlpha(img.pixel(x, y)));
    return a;
  };
  const QPixmap normal = icon.pixmap(QSize(24, 24), QIcon::Normal);
  const QPixmap disabled = icon.pixmap(QSize(24, 24), QIcon::Disabled);
  EXPECT_EQ(max_alpha(normal), current().colors.glyph.a);
  EXPECT_EQ(max_alpha(disabled), current().colors.glyph_disabled.a);
}

TEST(DesignComponents, FieldErrorStateRoundTrips) {
  QLineEdit edit;
  const QColor normal = edit.palette().color(QPalette::Base);
  set_field_state(edit, FieldState::kError);
  EXPECT_EQ(edit.palette().color(QPalette::Base), to_qcolor(current().colors.critical_bg));
  set_field_state(edit, FieldState::kNormal);
  EXPECT_EQ(edit.palette().color(QPalette::Base), normal);
}

TEST(DesignComponents, NoticeBannerUsesCautionColors) {
  QLabel label(QStringLiteral("notice"));
  style_notice_banner(label);
  style_notice_banner(label);  // 두 번 불러도 필터는 하나
  EXPECT_TRUE(label.autoFillBackground());
  EXPECT_EQ(label.palette().color(QPalette::Window), to_qcolor(current().colors.caution_bg));
  EXPECT_EQ(label.findChildren<QObject*>(QStringLiteral("design_banner_restyler")).size(), 1);
}

// ---------------------------------------------------------------- 셸 (#323)

TEST(DesignShell, RolesMeetWcagAA) {
  for (Scheme scheme : {Scheme::kLight, Scheme::kDark}) {
    SCOPED_TRACE(scheme == Scheme::kLight ? "light" : "dark");
    const ShellRoles s = shell_roles(scheme);
    // 글자: 상단 바 바탕·세그먼트 트랙 위
    for (Rgba fg : {s.text, s.text_muted, s.brand_text, s.warn_text, s.good_text}) {
      EXPECT_GE(contrast_ratio(fg, s.surface), 4.5);
      EXPECT_GE(contrast_ratio(fg, s.track), 4.5);
    }
    // 마우스 올린·누른 탭은 글자가 본문 색으로 바뀐다 (회색 글자는 그 바탕에서 4.5:1 미만)
    EXPECT_GE(contrast_ratio(s.text, s.tab_hover), 4.5);
    EXPECT_GE(contrast_ratio(s.text, s.tab_pressed), 4.5);
    EXPECT_GE(contrast_ratio(s.brand_text, s.tab_selected_bg), 4.5);
    EXPECT_GE(contrast_ratio(s.brand_text, s.brand_soft), 4.5);
    for (Rgba bg : {s.brand, s.primary_hover, s.primary_pressed})
      EXPECT_GE(contrast_ratio(s.on_brand, bg), 4.5);
    // 다크 툴바
    for (Rgba bg : {s.dark_bar, s.dark_raised, s.dark_pressed})
      EXPECT_GE(contrast_ratio(s.dark_text, bg), 4.5);
    for (Rgba bg : {s.dark_bar, s.dark_raised})  // 삭제: 평소·마우스 올림 (#330)
      EXPECT_GE(contrast_ratio(s.dark_danger, bg), 4.5);
    EXPECT_GE(contrast_ratio(s.dark_on_text, s.dark_on_bg), 4.5);
    // 비글자: 포커스 테두리·상태 점 3:1 (WCAG 1.4.11)
    for (Rgba mark : {s.brand, s.warn_mark, s.good_mark})
      EXPECT_GE(contrast_ratio(mark, s.surface), 3.0);
  }
}

// 제자리 편집기의 "글꼴에 없는 글자" 밑줄(#342): 종이 위 비글자 표시 3:1
TEST(DesignShell, MissingGlyphUnderlineIsVisibleOnPaper) {
  for (Platform p : kPlatforms) {
    for (Scheme s : kSchemes) {
      SCOPED_TRACE(label(p, s));
      EXPECT_GE(contrast_ratio(primitive::kWarnMark, make_theme(p, s).colors.page), 3.0);
    }
  }
}

TEST(DesignShell, MarksKeepFigmaValues) {
  // 보정은 글자 역할에만: 점·바탕은 시안 값 그대로
  const ShellRoles s = shell_roles(Scheme::kLight);
  EXPECT_EQ(s.brand, (Rgba{47, 111, 222}));
  EXPECT_EQ(s.brand_soft, (Rgba{230, 238, 252}));
  EXPECT_EQ(s.warn_mark, (Rgba{178, 106, 0}));
  EXPECT_EQ(s.good_mark, (Rgba{31, 138, 76}));
  EXPECT_EQ(s.track, (Rgba{243, 243, 241}));
  EXPECT_EQ(s.line, (Rgba{226, 224, 218}));
  EXPECT_EQ(s.dark_bar, (Rgba{38, 38, 42}));
  const ShellMetrics m;
  EXPECT_EQ(m.top_bar_height, 52);
  EXPECT_EQ(m.segment_track_radius, 10);
  EXPECT_EQ(m.focus_ring, 2);
  // 다크 툴바는 모양과 무관하다
  EXPECT_EQ(shell_roles(Scheme::kDark).dark_bar, s.dark_bar);
}

TEST(DesignShell, ResolveButtonFollowsTheStateTable) {
  const ShellRoles s = shell_roles(Scheme::kLight);
  const auto st = [](bool hovered, bool pressed, bool checked, bool enabled = true,
                     bool busy = false, bool focused = false) {
    return ButtonState{hovered, pressed, checked, focused, enabled, busy};
  };
  {  // 작업 탭: 회색 글자 / 옅은 회색 / 더 진한 / 흰 바탕+그림자+파란 굵은 글자 / 40%
    const ButtonVisual rest = resolve_button(ShellVariant::kWorkTab, st(false, false, false), s);
    EXPECT_FALSE(rest.has_fill);
    EXPECT_EQ(rest.text, s.text_muted);
    EXPECT_EQ(rest.weight, 500);
    const ButtonVisual hover = resolve_button(ShellVariant::kWorkTab, st(true, false, false), s);
    EXPECT_TRUE(hover.has_fill);
    EXPECT_EQ(hover.fill, s.tab_hover);
    EXPECT_EQ(hover.text, s.text);
    const ButtonVisual down = resolve_button(ShellVariant::kWorkTab, st(true, true, false), s);
    EXPECT_EQ(down.fill, s.tab_pressed);
    const ButtonVisual on = resolve_button(ShellVariant::kWorkTab, st(true, false, true), s);
    EXPECT_EQ(on.fill, s.tab_selected_bg);
    EXPECT_EQ(on.text, s.brand_text);
    EXPECT_EQ(on.weight, 700);  // 선택됨은 색 + 굵기
    EXPECT_TRUE(on.shadow);
    const ButtonVisual off = resolve_button(ShellVariant::kWorkTab, st(true, true, true, false), s);
    EXPECT_FALSE(off.has_fill);  // 비활성이 가장 먼저
    EXPECT_DOUBLE_EQ(off.opacity, 0.40);
  }
  {  // 알약 탭·주석 도구: 켜짐 = 연파랑 + 파란 굵은 글자, 도구 비활성 35%
    const ButtonVisual on = resolve_button(ShellVariant::kPillTab, st(false, false, true), s);
    EXPECT_EQ(on.fill, s.brand_soft);
    EXPECT_EQ(on.text, s.brand_text);
    EXPECT_EQ(on.weight, 700);
    EXPECT_EQ(resolve_button(ShellVariant::kPillTab, st(true, false, false), s).fill, s.tab_hover);
    EXPECT_EQ(resolve_button(ShellVariant::kTool, st(false, false, false), s).text, s.text);
    EXPECT_DOUBLE_EQ(resolve_button(ShellVariant::kTool, st(false, false, false, false), s).opacity,
                     0.35);
  }
  {  // 주요 버튼: 파랑 / 조금 진한 / 더 진한 / 처리 중 옅은 파랑 / 비활성 회색
    EXPECT_EQ(resolve_button(ShellVariant::kPrimary, st(false, false, false), s).fill, s.brand);
    EXPECT_EQ(resolve_button(ShellVariant::kPrimary, st(true, false, false), s).fill,
              s.primary_hover);
    EXPECT_EQ(resolve_button(ShellVariant::kPrimary, st(true, true, false), s).fill,
              s.primary_pressed);
    EXPECT_EQ(resolve_button(ShellVariant::kPrimary, st(true, true, false, true, true), s).fill,
              s.primary_busy);  // 처리 중 > 누름
    const ButtonVisual off =
        resolve_button(ShellVariant::kPrimary, st(true, false, false, false, true), s);
    EXPECT_EQ(off.fill, s.primary_disabled_bg);  // 비활성 > 처리 중
    EXPECT_EQ(off.text, s.primary_disabled_text);
  }
  {  // 다크 툴바: 밝은 글자 / 어두운 회색 / 더 밝은 회색 / 흰 바탕+검은 글자 / 35%
    EXPECT_FALSE(resolve_button(ShellVariant::kDark, st(false, false, false), s).has_fill);
    EXPECT_EQ(resolve_button(ShellVariant::kDark, st(false, false, false), s).text, s.dark_text);
    EXPECT_EQ(resolve_button(ShellVariant::kDark, st(true, false, false), s).fill, s.dark_raised);
    EXPECT_EQ(resolve_button(ShellVariant::kDark, st(true, true, true), s).fill, s.dark_pressed);
    const ButtonVisual on = resolve_button(ShellVariant::kDark, st(true, false, true), s);
    EXPECT_EQ(on.fill, s.dark_on_bg);
    EXPECT_EQ(on.text, s.dark_on_text);
    EXPECT_DOUBLE_EQ(resolve_button(ShellVariant::kDark, st(false, false, true, false), s).opacity,
                     0.35);
  }
  // 포커스는 다른 상태 위에 테두리만 덧붙인다 (비활성 제외)
  for (ShellVariant v : {ShellVariant::kWorkTab, ShellVariant::kPillTab, ShellVariant::kPrimary,
                         ShellVariant::kGhost, ShellVariant::kDark, ShellVariant::kTool}) {
    const ButtonVisual plain = resolve_button(v, st(true, false, true), s);
    const ButtonVisual focused = resolve_button(v, st(true, false, true, true, false, true), s);
    EXPECT_TRUE(focused.has_ring);
    EXPECT_EQ(focused.ring, s.brand);
    EXPECT_FALSE(plain.has_ring);
    EXPECT_EQ(focused.has_fill, plain.has_fill);
    EXPECT_EQ(focused.fill, plain.fill);
    EXPECT_EQ(focused.text, plain.text);
    EXPECT_FALSE(resolve_button(v, st(false, false, false, false, false, true), s).has_ring);
  }
}

TEST(DesignShell, HighContrastUsesSystemColors) {
  const SystemColors sys{.window = {0, 0, 0},
                         .window_text = {255, 255, 255},
                         .highlight = {26, 235, 255},
                         .highlighted_text = {0, 0, 0},
                         .mid = {255, 255, 255},
                         .disabled_text = {63, 242, 63}};
  const Theme theme = make_theme(Platform::kWindows, Scheme::kDark, std::nullopt, sys);
  EXPECT_TRUE(theme.high_contrast);
  const ShellRoles& s = theme.shell;
  const auto is_system = [&sys](Rgba c) {
    c.a = 255;
    return c == sys.window || c == sys.window_text || c == sys.highlight ||
           c == sys.highlighted_text || c == sys.mid || c == sys.disabled_text;
  };
  for (Rgba c : {s.surface,
                 s.track,
                 s.line,
                 s.text,
                 s.text_muted,
                 s.brand,
                 s.brand_text,
                 s.brand_soft,
                 s.on_brand,
                 s.warn_mark,
                 s.warn_text,
                 s.good_mark,
                 s.good_text,
                 s.tab_hover,
                 s.tab_pressed,
                 s.tab_selected_bg,
                 s.primary_hover,
                 s.primary_pressed,
                 s.primary_busy,
                 s.primary_disabled_bg,
                 s.primary_disabled_text,
                 s.dark_bar,
                 s.dark_raised,
                 s.dark_pressed,
                 s.dark_text,
                 s.dark_divider,
                 s.dark_on_bg,
                 s.dark_on_text,
                 s.dark_danger})
    EXPECT_TRUE(is_system(c));
  EXPECT_GE(contrast_ratio(s.text, s.surface), 7.0);
  // 보통 때는 시안 색
  EXPECT_FALSE(make_theme(Platform::kWindows, Scheme::kLight).high_contrast);
  EXPECT_EQ(make_theme(Platform::kMacOS, Scheme::kLight).shell.brand, (Rgba{47, 111, 222}));
}

TEST(DesignShell, WorkTabShortcutsAvoidFitShortcuts) {
  for (Platform p : {Platform::kWindows, Platform::kMacOS}) {
    QList<QKeySequence> seen{shortcut(Shortcut::kFitWidth, p), shortcut(Shortcut::kFitPage, p),
                             shortcut(Shortcut::kActualSize, p), shortcut(Shortcut::kCompare, p)};
    for (Shortcut tab :
         {Shortcut::kWorkTab1, Shortcut::kWorkTab2, Shortcut::kWorkTab3, Shortcut::kWorkTab4}) {
      const QKeySequence keys = shortcut(tab, p);
      EXPECT_FALSE(keys.isEmpty());
      EXPECT_FALSE(seen.contains(keys));
      seen.append(keys);
    }
  }
}

// 문서 탭 단축키 (#483): 주 키 + 보조 키, 편집기가 넘길 키 판정
TEST(DesignShell, DocumentTabShortcuts) {
  using enum Platform;
  EXPECT_EQ(shortcuts(Shortcut::kCloseTab, kWindows),
            (QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_W),
                                 QKeySequence(Qt::CTRL | Qt::Key_F4)}));
  EXPECT_EQ(shortcuts(Shortcut::kCloseTab, kMacOS),
            QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_W)});
  EXPECT_EQ(shortcut(Shortcut::kNextTab, kWindows), QKeySequence(Qt::CTRL | Qt::Key_Tab));
  EXPECT_EQ(shortcut(Shortcut::kNextTab, kMacOS), QKeySequence(Qt::META | Qt::Key_Tab));
  EXPECT_TRUE(shortcuts(Shortcut::kNextTab, kWindows)
                  .contains(QKeySequence(Qt::CTRL | Qt::Key_PageDown)));
  EXPECT_TRUE(shortcuts(Shortcut::kNextTab, kMacOS)
                  .contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketRight)));
  EXPECT_TRUE(shortcuts(Shortcut::kPrevTab, kWindows)
                  .contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Backtab)));
  EXPECT_TRUE(shortcuts(Shortcut::kPrevTab, kWindows)
                  .contains(QKeySequence(Qt::CTRL | Qt::Key_PageUp)));
  EXPECT_TRUE(shortcuts(Shortcut::kPrevTab, kMacOS)
                  .contains(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BracketLeft)));
  // ⌘⇧] 는 배열에 따라 `}` 로 온다
  EXPECT_TRUE(is_tab_navigation_key(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BraceRight),
                                    kMacOS));
  EXPECT_TRUE(is_tab_navigation_key(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_BraceLeft),
                                    kMacOS));
  // 한 키가 두 동작에 걸리지 않는다 (표의 다른 단축키 포함)
  for (Platform p : {kWindows, kMacOS}) {
    QList<QKeySequence> seen;
    for (Shortcut which : {Shortcut::kCloseTab, Shortcut::kNextTab, Shortcut::kPrevTab}) {
      for (const QKeySequence& keys : shortcuts(which, p)) {
        EXPECT_FALSE(seen.contains(keys)) << keys.toString().toStdString();
        seen.append(keys);
      }
    }
    for (int i = 0; i <= static_cast<int>(Shortcut::kToggleProperties); ++i)
      EXPECT_FALSE(seen.contains(shortcut(static_cast<Shortcut>(i), p))) << i;
    EXPECT_TRUE(is_tab_navigation_key(shortcut(Shortcut::kNextTab, p), p));
    EXPECT_TRUE(is_tab_navigation_key(shortcut(Shortcut::kCloseTab, p), p));
    EXPECT_FALSE(is_tab_navigation_key(QKeySequence(Qt::Key_Tab), p));
    EXPECT_FALSE(is_tab_navigation_key(QKeySequence(Qt::CTRL | Qt::Key_Z), p));
    EXPECT_FALSE(is_tab_navigation_key(QKeySequence(), p));
  }
}

// 닫은 탭 다시 열기 (#486): 공통 Ctrl/⌘+Shift+T, 표의 다른 키와 겹치지 않고 편집기가 넘긴다
TEST(DesignShell, ReopenClosedTabShortcut) {
  for (Platform p : {Platform::kWindows, Platform::kMacOS}) {
    const QKeySequence keys = shortcut(Shortcut::kReopenClosedTab, p);
    EXPECT_EQ(keys, QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T));
    for (int i = 0; i < static_cast<int>(Shortcut::kReopenClosedTab); ++i) {
      for (const QKeySequence& other : shortcuts(static_cast<Shortcut>(i), p))
        EXPECT_NE(other, keys) << i;
    }
    EXPECT_TRUE(is_tab_navigation_key(keys, p));
  }
}

TEST(DesignShell, FontScalesFromBase) {
  QFont base;
  base.setPointSizeF(13.0);
  const ShellType type;
  EXPECT_NEAR(shell_font(type.logo, base).pointSizeF(), 15.0, 0.01);
  EXPECT_EQ(shell_font(type.logo, base).weight(), QFont::Bold);
  EXPECT_NEAR(shell_font(type.badge, base).pointSizeF(), 11.0, 0.01);
  EXPECT_NEAR(shell_font(type.tab, base).pointSizeF(), 13.0, 0.01);
}

// ---------------------------------------------------------------- 설정

TEST(DesignSettings, AppearanceRoundTripsAndDialogOffersIt) {
  Settings settings;
  settings.reset_all();
  EXPECT_EQ(settings.appearance(), AppearanceChoice::kSystem);
  settings.set_appearance(AppearanceChoice::kDark);
  EXPECT_EQ(Settings().appearance(), AppearanceChoice::kDark);

  SettingsDialog dialog(settings);
  dialog.load();
  auto* combo = dialog.findChild<QComboBox*>(QStringLiteral("settings_appearance"));
  ASSERT_NE(combo, nullptr);
  EXPECT_EQ(combo->count(), 3);
  EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(AppearanceChoice::kDark));
  dialog.load_defaults();
  EXPECT_EQ(combo->currentData().toInt(), static_cast<int>(AppearanceChoice::kSystem));
  dialog.apply();
  EXPECT_EQ(settings.appearance(), AppearanceChoice::kSystem);
  settings.reset_all();
}

}  // namespace
}  // namespace onpdf::app::design

// 디자인 시스템 (app/design): 토큰 대비율(WCAG)·4px 격자·플랫폼별 치수·단축키·창 제목,
// 테마 스냅샷(강조색 보정·글자 단계), 설정의 색 모양 왕복과 설정 화면 항목

#include "design/components.h"
#include "design/platform.h"
#include "design/theme.h"
#include "design/tokens.h"
#include "settings.h"
#include "settings_dialog.h"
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
  EXPECT_EQ(shortcut(Shortcut::kAddBookmark, Platform::kWindows),
            QKeySequence(Qt::CTRL | Qt::Key_B));
  EXPECT_EQ(shortcut(Shortcut::kAddBookmark, Platform::kMacOS), QKeySequence(Qt::CTRL | Qt::Key_D));
  EXPECT_EQ(shortcut(Shortcut::kCompare, Platform::kWindows), QKeySequence(Qt::CTRL | Qt::Key_D));
  EXPECT_EQ(shortcut(Shortcut::kCompare, Platform::kMacOS),
            QKeySequence(Qt::ALT | Qt::CTRL | Qt::Key_D));
  for (Platform p : kPlatforms) {
    EXPECT_EQ(shortcut(Shortcut::kRotateRight, p), QKeySequence(Qt::CTRL | Qt::Key_R));
    EXPECT_EQ(shortcut(Shortcut::kCommandPalette, p), QKeySequence(Qt::CTRL | Qt::Key_K));
    EXPECT_FALSE(shortcut(Shortcut::kQuit, p).isEmpty());
    EXPECT_FALSE(shortcut(Shortcut::kPreferences, p).isEmpty());
  }
}

// ---------------------------------------------------------------- 컴포넌트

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

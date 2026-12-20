#include "design/theme.h"

#include "design/platform.h"
#include <QApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>
#include <QWidget>
#include <QtGlobal>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

namespace onpdf::app::design {

namespace {

// 강조색이 바탕과 너무 비슷하면(회색 강조 등) 선택 테두리가 안 보인다 → 플랫폼 기본 파랑
bool usable_accent(Rgba accent, Scheme scheme) {
  const Rgba bg = scheme == Scheme::kLight ? primitive::kWhite : primitive::kGray12;
  return contrast_ratio(accent.with_alpha(255), bg) >= 3.0;  // WCAG 1.4.11 비글자 대비
}

std::optional<Rgba> system_accent() {
  if (QGuiApplication::instance() == nullptr) return std::nullopt;
  const QPalette pal = QGuiApplication::palette();
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  const QColor accent = pal.color(QPalette::Active, QPalette::Accent);
#else
  const QColor accent = pal.color(QPalette::Active, QPalette::Highlight);
#endif
  if (!accent.isValid()) return std::nullopt;
  return from_qcolor(accent);
}

// 흰 종이 위 3:1 이 될 때까지 검정 쪽으로 섞는다 (색상은 유지). 밝은 다크 모드 강조색
// (Fluent AccentLight2 등)도 문서 위 선택 테두리로 보이게 한다
Rgba document_accent(Rgba accent) {
  Rgba c = accent.with_alpha(255);
  for (int i = 0; i < 20 && contrast_ratio(c, primitive::kWhite) < 3.0; ++i) {
    c = {static_cast<std::uint8_t>(c.r * 0.9), static_cast<std::uint8_t>(c.g * 0.9),
         static_cast<std::uint8_t>(c.b * 0.9), 255};
  }
  return c;
}

// 고대비 모드(Windows 고대비·macOS "대비 증가")면 앱 팔레트의 시스템 색. Qt 6.10 미만은 모른다
std::optional<SystemColors> system_high_contrast() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
  if (QGuiApplication::instance() == nullptr) return std::nullopt;
  const QAccessibilityHints* hints = QGuiApplication::styleHints()->accessibility();
  if (hints == nullptr || hints->contrastPreference() != Qt::ContrastPreference::HighContrast)
    return std::nullopt;
  const QPalette pal = QGuiApplication::palette();
  const auto get = [&pal](QPalette::ColorGroup g, QPalette::ColorRole r) {
    return from_qcolor(pal.color(g, r)).with_alpha(255);
  };
  return SystemColors{.window = get(QPalette::Active, QPalette::Window),
                      .window_text = get(QPalette::Active, QPalette::WindowText),
                      .highlight = get(QPalette::Active, QPalette::Highlight),
                      .highlighted_text = get(QPalette::Active, QPalette::HighlightedText),
                      .mid = get(QPalette::Active, QPalette::WindowText),
                      .disabled_text = get(QPalette::Disabled, QPalette::WindowText)};
#else
  return std::nullopt;
#endif
}

bool same_colors(const std::optional<SystemColors>& a, const std::optional<SystemColors>& b) {
  if (a.has_value() != b.has_value()) return false;
  if (!a) return true;
  return a->window == b->window && a->window_text == b->window_text &&
         a->highlight == b->highlight && a->highlighted_text == b->highlighted_text &&
         a->mid == b->mid && a->disabled_text == b->disabled_text;
}

}  // namespace

Theme make_theme(Platform platform, Scheme scheme, std::optional<Rgba> accent,
                 std::optional<SystemColors> high_contrast) {
  Rgba a = accent.value_or(default_accent(platform, scheme)).with_alpha(255);
  if (!usable_accent(a, scheme)) a = default_accent(platform, scheme);
  return {.platform = platform,
          .scheme = scheme,
          .colors = color_roles(platform, scheme, a, document_accent(a)),
          .elevation = elevation(platform, scheme),
          .metrics = metrics(platform),
          .motion = motion(platform),
          .type = type_ramp(platform),
          .shell = high_contrast ? shell_roles_from_palette(*high_contrast) : shell_roles(scheme),
          .shell_metrics = ShellMetrics{},
          .shell_type = ShellType{},
          .high_contrast = high_contrast.has_value()};
}

Scheme current_scheme() {
  if (QGuiApplication::instance() == nullptr) return Scheme::kLight;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  switch (QGuiApplication::styleHints()->colorScheme()) {
    case Qt::ColorScheme::Dark:
      return Scheme::kDark;
    case Qt::ColorScheme::Light:
      return Scheme::kLight;
    case Qt::ColorScheme::Unknown:
      break;
  }
#endif
  return QGuiApplication::palette().color(QPalette::Window).lightness() < 128 ? Scheme::kDark
                                                                              : Scheme::kLight;
}

const Theme& current() {
  static std::optional<Theme> cached;
  static Scheme cached_scheme = Scheme::kLight;
  static std::optional<Rgba> cached_accent;
  const Scheme scheme = current_scheme();
  static std::optional<SystemColors> cached_contrast;
  const std::optional<Rgba> accent = system_accent();
  const std::optional<SystemColors> contrast = system_high_contrast();
  if (!cached || cached_scheme != scheme || cached_accent != accent ||
      !same_colors(cached_contrast, contrast)) {
    cached = make_theme(host_platform(), scheme, accent, contrast);
    cached_scheme = scheme;
    cached_accent = accent;
    cached_contrast = contrast;
  }
  return *cached;
}

bool preference_supported() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
  return true;
#else
  return false;
#endif
}

bool apply_preference(ThemePreference preference) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
  if (QGuiApplication::instance() == nullptr) return false;
  Qt::ColorScheme scheme = Qt::ColorScheme::Unknown;  // Unknown = 시스템을 따른다
  if (preference == ThemePreference::kLight) scheme = Qt::ColorScheme::Light;
  if (preference == ThemePreference::kDark) scheme = Qt::ColorScheme::Dark;
  QGuiApplication::styleHints()->setColorScheme(scheme);
  return true;
#else
  return preference == ThemePreference::kSystem;
#endif
}

void install(QApplication& app) {
  if (host_platform() == Platform::kWindows) {
    // Windows 11 의 Fluent 글꼴. Windows 10 에는 없으므로 있을 때만. 한글은 Segoe 에 없어
    // 맑은 고딕을 명시한다 (Qt 의 자동 대체가 굴림을 고르는 경우가 있다)
    const QStringList available = QFontDatabase::families();
    QStringList families;
    for (const char* name : {"Segoe UI Variable Text", "Segoe UI", "Malgun Gothic"}) {
      const QString family = QString::fromLatin1(name);
      if (available.contains(family)) families << family;
    }
    if (!families.isEmpty()) {
      QFont f = QApplication::font();
      f.setFamilies(families);
      app.setFont(f);
    }
  }
  // macOS: 시스템 글꼴(.AppleSystemUIFont)이 이미 기본이고 한글 대체도 시스템이 고른다
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
  // 고대비 전환 (#323): current() 는 부를 때마다 다시 판단하므로 셸 위젯을 다시 그리게만 한다
  if (const QAccessibilityHints* hints = QGuiApplication::styleHints()->accessibility()) {
    QObject::connect(hints, &QAccessibilityHints::contrastPreferenceChanged, &app, [] {
      for (QWidget* w : QApplication::allWidgets()) w->update();
    });
  }
#endif
}

QFont font(TextRole role, const QFont& base) {
  const TypeStep& step = current().type.at(role);
  QFont f = base;
  if (base.pointSizeF() > 0)
    f.setPointSizeF(base.pointSizeF() * step.scale);
  else if (base.pixelSize() > 0)
    f.setPixelSize(std::max(1, static_cast<int>(base.pixelSize() * step.scale + 0.5)));
  f.setWeight(static_cast<QFont::Weight>(step.weight));
  return f;
}

QFont shell_font(ShellTypeStep step, const QFont& base) {
  QFont f = base;
  if (base.pointSizeF() > 0)
    f.setPointSizeF(base.pointSizeF() * step.scale);
  else if (base.pixelSize() > 0)
    f.setPixelSize(std::max(1, static_cast<int>(base.pixelSize() * step.scale + 0.5)));
  f.setWeight(static_cast<QFont::Weight>(step.weight));
  return f;
}

}  // namespace onpdf::app::design

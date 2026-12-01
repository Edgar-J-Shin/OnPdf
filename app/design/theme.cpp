#include "design/theme.h"

#include "design/platform.h"
#include <QApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>
#include <QtGlobal>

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

}  // namespace

Theme make_theme(Platform platform, Scheme scheme, std::optional<Rgba> accent) {
  Rgba a = accent.value_or(default_accent(platform, scheme)).with_alpha(255);
  if (!usable_accent(a, scheme)) a = default_accent(platform, scheme);
  return {.platform = platform,
          .scheme = scheme,
          .colors = color_roles(platform, scheme, a, document_accent(a)),
          .elevation = elevation(platform, scheme),
          .metrics = metrics(platform),
          .motion = motion(platform),
          .type = type_ramp(platform)};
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
  const std::optional<Rgba> accent = system_accent();
  if (!cached || cached_scheme != scheme || cached_accent != accent) {
    cached = make_theme(host_platform(), scheme, accent);
    cached_scheme = scheme;
    cached_accent = accent;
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

}  // namespace onpdf::app::design

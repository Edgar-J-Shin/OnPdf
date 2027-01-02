#include "settings.h"

#include "recent_thumbs.h"
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QVariant>
#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace onpdf::app {

namespace {

constexpr int kSchemaVersion = 1;

constexpr const char* kKeySchema = "schema";
constexpr const char* kKeyLanguage = "general/language";
constexpr const char* kKeyAppearance = "general/appearance";
constexpr const char* kKeyStartZoom = "general/start_zoom";
constexpr const char* kKeyLastZoomKind = "general/last_zoom_mode";
constexpr const char* kKeyLastZoom = "general/last_zoom";
constexpr const char* kKeySidebarStart = "general/sidebar";
constexpr const char* kKeyOpenInNewTab = "general/open_in_new_tab";
constexpr const char* kKeyBorderWidth = "edit/border_width";
constexpr const char* kKeyOpacity = "edit/opacity";
constexpr const char* kKeyAnnotationColor = "edit/annotation_color";
constexpr const char* kKeyTextSize = "edit/text_size";
constexpr const char* kKeyTextColor = "edit/text_color";
constexpr const char* kKeyAuthor = "edit/author";
constexpr const char* kKeyFreeTextSize = "edit/freetext_size";  // 텍스트 상자 (#390)
constexpr const char* kKeyFreeTextColor = "edit/freetext_text_color";
constexpr const char* kKeyFreeTextBorder = "edit/freetext_border_width";
constexpr const char* kKeyFreeTextFill = "edit/freetext_fill";  // "" = 채움 없음
constexpr const char* kKeyFreeTextOpacity = "edit/freetext_opacity";
constexpr const char* kKeyArrowEnd = "edit/arrow_end";  // 선·화살표 (#391)
constexpr const char* kKeyLineDashed = "edit/line_dashed";
constexpr const char* kKeyStampOpacity = "edit/stamp_opacity";  // 도장 (#392)
constexpr const char* kKeyStampWithAuthor = "edit/stamp_with_author";
constexpr const char* kKeyStampRecentImages = "edit/stamp_recent_images";
constexpr const char* kKeyRedactionColor = "edit/redaction_color";
constexpr const char* kKeyRedactionRemoveImages = "edit/redaction_remove_images";
constexpr const char* kKeyCacheMb = "advanced/cache_mb";
constexpr const char* kKeyHazardNotice = "advanced/hazard_notice";
constexpr const char* kKeyRepairNotice = "advanced/repair_notice";
constexpr const char* kKeyStallSeconds = "advanced/stall_seconds";
constexpr const char* kKeyCrashNotice = "advanced/crash_notice";
constexpr const char* kKeyRenderProcess = "advanced/render_process";
constexpr const char* kKeyRenderTimeout = "advanced/render_timeout_seconds";
// 세션 표식 목록 (#484): 칸마다 path·stage·since·last_action·version. 옛 단일 키(0.23 이하)는
// 생성자에서 한 칸으로 옮긴다
constexpr const char* kKeySessionDocuments = "session/documents";
constexpr const char* kKeySessionPath = "session/path";
constexpr const char* kKeySessionStage = "session/stage";
constexpr const char* kKeySessionSince = "session/since";
constexpr const char* kKeySessionAction = "session/last_action";
constexpr const char* kKeySessionVersion = "session/version";
constexpr const char* kKeyGeometry = "window/geometry";
constexpr const char* kKeySplitter = "window/splitter";
constexpr const char* kKeyTwoPage = "view/two_page";
constexpr const char* kKeyWorkspace = "view/workspace";  // 옛 키 (#301) — work_tab 으로 옮긴다
constexpr const char* kKeyWorkTab = "general/work_tab";
constexpr const char* kKeyDarkPaper = "view/dark_paper";
constexpr const char* kKeyPropertiesPanel = "view/properties_panel";  // 옛 키 — shell/right_* 로
constexpr const char* kKeyRecent = "files/recent";
constexpr const char* kKeyRecentMeta = "files/recent_meta";  // 경로 → "<ISO 시각>|<쪽 수>" (#338)
constexpr const char* kKeyPinned = "files/pinned";
// 경로 → 보안 범위 북마크(base64) — 샌드박스에서 다시 열기 (#360)
constexpr const char* kKeyBookmarks = "files/bookmarks";
constexpr const char* kKeyStartView = "shell/start_view";
constexpr const char* kKeyCompareView = "shell/compare_view";
constexpr const char* kKeyCompressLevel = "files/compress_level";
constexpr const char* kKeyNewDocument = "files/new_document";
constexpr const char* kKeyPageImages = "files/page_images";

struct RecentMeta {
  QDateTime opened;
  int pages = -1;
  bool locked = false;
};

RecentMeta parse_recent_meta(const QVariant& value) {
  RecentMeta out;
  const QStringList parts = value.toString().split(QLatin1Char('|'));
  if (parts.size() != 2 && parts.size() != 3) return out;
  const QDateTime when = QDateTime::fromString(parts[0], Qt::ISODate);
  if (when.isValid()) out.opened = when;
  bool ok = false;
  const int pages = parts[1].toInt(&ok);
  if (ok && pages >= 0) out.pages = pages;
  out.locked = parts.size() == 3 && parts[2] == QLatin1String("1");
  return out;
}

QString format_recent_meta(const QDateTime& opened, int pages, bool locked) {
  return QStringLiteral("%1|%2|%3")
      .arg(opened.isValid() ? opened.toString(Qt::ISODate) : QString(), QString::number(pages),
           locked ? QStringLiteral("1") : QStringLiteral("0"));
}
constexpr const char* kKeyRecentCommands = "shell/recent_commands";

QString& default_path_storage() {
  static QString path;
  return path;
}

// 허용 목록에서 가장 가까운 값 (중간이면 작은 쪽)
template <class T>
T snap(T value, std::initializer_list<T> allowed) {
  T best = *allowed.begin();
  for (T a : allowed) {
    if (std::abs(static_cast<double>(a) - static_cast<double>(value)) <
        std::abs(static_cast<double>(best) - static_cast<double>(value)))
      best = a;
  }
  return best;
}

const char* dir_key(DirKind kind) {
  switch (kind) {
    case DirKind::kOpen:
      return "files/last_dir/open";
    case DirKind::kSave:
      return "files/last_dir/save";
    case DirKind::kInsert:
      return "files/last_dir/insert";
    case DirKind::kImage:
      return "files/last_dir/image";
    case DirKind::kMerge:
      return "files/last_dir/merge";
    case DirKind::kSplit:
      return "files/last_dir/split";
    case DirKind::kRepair:
      return "files/last_dir/repair";
    case DirKind::kNew:
      return "files/last_dir/new";
    case DirKind::kCompress:
      return "files/last_dir/compress";
  }
  return "files/last_dir/open";
}

}  // namespace

Settings::Settings(QObject* parent) : QObject(parent) {
  const QString path = default_path();
  store_ = path.isEmpty() ? std::make_unique<QSettings>()
                          : std::make_unique<QSettings>(path, QSettings::IniFormat);
  if (!store_->contains(QLatin1String(kKeySchema))) {
    store_->setValue(QLatin1String(kKeySchema), kSchemaVersion);
  }
  // 작업 공간 → 작업 탭 (#323): 옛 키가 있으면 한 번 옮기고 지운다. 값이 이상하면 기본(view)
  if (store_->contains(QLatin1String(kKeyWorkspace))) {
    if (!store_->contains(QLatin1String(kKeyWorkTab))) {
      const QString old = read_string(kKeyWorkspace, QString()).toLower();
      const char* tab = old == QLatin1String("review")                                ? "annotate"
                        : old == QLatin1String("edit") || old == QLatin1String("all") ? "edit"
                                                                                      : "view";
      store_->setValue(QLatin1String(kKeyWorkTab), QString::fromLatin1(tab));
    }
    store_->remove(QLatin1String(kKeyWorkspace));
  }
  // 속성 패널 하나 → 탭별 오른쪽 자리 (#334): 옛 값을 주석·편집 탭에 옮기고 지운다
  if (store_->contains(QLatin1String(kKeyPropertiesPanel))) {
    const bool on = read_bool(kKeyPropertiesPanel, true);
    for (const char* key : {"shell/right_annotate", "shell/right_edit"})
      if (!store_->contains(QLatin1String(key))) store_->setValue(QLatin1String(key), on);
    store_->remove(QLatin1String(kKeyPropertiesPanel));
  }
  // 세션 표식 하나 → 목록 (#484): 0.23 이 남긴 표식도 다음 실행이 안내한다. 반쪽(path 만)이어도
  // 옮긴다 — valid() 가 아닌 칸은 안내가 지운다
  if (store_->contains(QLatin1String(kKeySessionPath)) ||
      store_->contains(QLatin1String(kKeySessionStage))) {
    SessionMarker m;
    m.path = read_string(kKeySessionPath, QString());
    m.stage = read_string(kKeySessionStage, QString());
    m.since = QDateTime::fromString(read_string(kKeySessionSince, QString()), Qt::ISODate);
    m.last_action = read_string(kKeySessionAction, QString());
    m.version = read_string(kKeySessionVersion, QString());
    for (const char* key : {kKeySessionPath, kKeySessionStage, kKeySessionSince,
                            kKeySessionAction, kKeySessionVersion})
      store_->remove(QLatin1String(key));
    QList<SessionMarker> list = read_markers();
    list.append(m);
    write_markers(list);
  }
}

Settings::~Settings() {
  store_->sync();
}

void Settings::set_default_path(const QString& ini_path) {
  default_path_storage() = ini_path;
}

QString Settings::default_path() {
  return default_path_storage();
}

// ---------------------------------------------------------------- 읽기·쓰기

QString Settings::read_string(const char* key, const QString& fallback) const {
  const QVariant v = store_->value(QLatin1String(key));
  return v.isValid() && v.canConvert<QString>() ? v.toString() : fallback;
}

int Settings::read_int(const char* key, int fallback) const {
  const QVariant v = store_->value(QLatin1String(key));
  bool ok = false;
  const int n = v.toInt(&ok);
  return ok ? n : fallback;
}

double Settings::read_double(const char* key, double fallback) const {
  const QVariant v = store_->value(QLatin1String(key));
  bool ok = false;
  const double d = v.toDouble(&ok);
  return ok && std::isfinite(d) ? d : fallback;
}

bool Settings::read_bool(const char* key, bool fallback) const {
  const QVariant v = store_->value(QLatin1String(key));
  if (!v.isValid()) return fallback;
  const QString s = v.toString().trimmed().toLower();
  if (s == QLatin1String("true") || s == QLatin1String("1")) return true;
  if (s == QLatin1String("false") || s == QLatin1String("0")) return false;
  return fallback;
}

template <class T>
void Settings::write(const char* key, const T& value) {
  const QVariant next = QVariant::fromValue(value);
  if (store_->contains(QLatin1String(key)) && store_->value(QLatin1String(key)) == next) return;
  store_->setValue(QLatin1String(key), next);
  emit changed();
}

// ---------------------------------------------------------------- 일반

LanguageChoice Settings::language() const {
  const QString s = read_string(kKeyLanguage, QStringLiteral("system")).toLower();
  if (s == QLatin1String("ko")) return LanguageChoice::kKorean;
  if (s == QLatin1String("en")) return LanguageChoice::kEnglish;
  return LanguageChoice::kSystem;
}

void Settings::set_language(LanguageChoice choice) {
  const char* s = choice == LanguageChoice::kKorean    ? "ko"
                  : choice == LanguageChoice::kEnglish ? "en"
                                                       : "system";
  write(kKeyLanguage, QString::fromLatin1(s));
}

AppearanceChoice Settings::appearance() const {
  const QString s = read_string(kKeyAppearance, QStringLiteral("system")).toLower();
  if (s == QLatin1String("light")) return AppearanceChoice::kLight;
  if (s == QLatin1String("dark")) return AppearanceChoice::kDark;
  return AppearanceChoice::kSystem;
}

void Settings::set_appearance(AppearanceChoice choice) {
  const char* s = choice == AppearanceChoice::kLight  ? "light"
                  : choice == AppearanceChoice::kDark ? "dark"
                                                      : "system";
  write(kKeyAppearance, QString::fromLatin1(s));
}

StartZoom Settings::start_zoom() const {
  // 기본은 실제 크기 100% (#353 — 예전 기본은 폭 맞춤; 저장된 값은 그대로)
  const QString s = read_string(kKeyStartZoom, QStringLiteral("actual")).toLower();
  if (s == QLatin1String("fit_width")) return StartZoom::kFitWidth;
  if (s == QLatin1String("fit_page")) return StartZoom::kFitPage;
  if (s == QLatin1String("last")) return StartZoom::kLast;
  return StartZoom::kActualSize;
}

void Settings::set_start_zoom(StartZoom zoom) {
  const char* s = zoom == StartZoom::kFitPage      ? "fit_page"
                  : zoom == StartZoom::kActualSize ? "actual"
                  : zoom == StartZoom::kLast       ? "last"
                                                   : "fit_width";
  write(kKeyStartZoom, QString::fromLatin1(s));
}

ZoomKind Settings::last_zoom_kind() const {
  const QString s = read_string(kKeyLastZoomKind, QStringLiteral("fit_width")).toLower();
  if (s == QLatin1String("fit_page")) return ZoomKind::kFitPage;
  if (s == QLatin1String("custom")) return ZoomKind::kCustom;
  return ZoomKind::kFitWidth;
}

double Settings::last_zoom() const {
  return std::clamp(read_double(kKeyLastZoom, 1.0), 0.25, 8.0);
}

void Settings::set_last_zoom(ZoomKind kind, double zoom) {
  const char* s = kind == ZoomKind::kFitPage  ? "fit_page"
                  : kind == ZoomKind::kCustom ? "custom"
                                              : "fit_width";
  write(kKeyLastZoomKind, QString::fromLatin1(s));
  if (std::isfinite(zoom)) write(kKeyLastZoom, std::clamp(zoom, 0.25, 8.0));
}

SidebarStart Settings::sidebar_start() const {
  const QString s = read_string(kKeySidebarStart, QStringLiteral("last")).toLower();
  if (s == QLatin1String("visible")) return SidebarStart::kVisible;
  if (s == QLatin1String("hidden")) return SidebarStart::kHidden;
  return SidebarStart::kLast;
}

void Settings::set_sidebar_start(SidebarStart start) {
  const char* s = start == SidebarStart::kVisible  ? "visible"
                  : start == SidebarStart::kHidden ? "hidden"
                                                   : "last";
  write(kKeySidebarStart, QString::fromLatin1(s));
}

QString Settings::work_tab() const {
  const QString s = read_string(kKeyWorkTab, QStringLiteral("view")).toLower();
  for (const char* id : {"view", "annotate", "edit", "pages"})
    if (s == QLatin1String(id)) return s;
  return QStringLiteral("view");
}

void Settings::set_work_tab(const QString& id) {
  write(kKeyWorkTab, id);
}

QString Settings::panel_state(const QString& tab_id) const {
  const QByteArray key = QByteArrayLiteral("shell/panel_") + tab_id.toLatin1();
  return read_string(key.constData(), QString());
}

void Settings::set_panel_state(const QString& tab_id, const QString& state) {
  const QByteArray key = QByteArrayLiteral("shell/panel_") + tab_id.toLatin1();
  write(key.constData(), state);
}

bool Settings::two_page() const {
  return read_bool(kKeyTwoPage, false);
}

void Settings::set_two_page(bool on) {
  write(kKeyTwoPage, on);
}

bool Settings::dark_paper() const {
  return read_bool(kKeyDarkPaper, false);
}

void Settings::set_dark_paper(bool on) {
  write(kKeyDarkPaper, on);
}

bool Settings::right_panel(const QString& tab_id) const {
  const QByteArray key = QByteArrayLiteral("shell/right_") + tab_id.toLatin1();
  return read_bool(key.constData(), true);
}

void Settings::set_right_panel(const QString& tab_id, bool on) {
  const QByteArray key = QByteArrayLiteral("shell/right_") + tab_id.toLatin1();
  write(key.constData(), on);
}

int Settings::page_thumb_width() const {
  return std::clamp(read_int("shell/page_thumb", 160), 112, 240);
}

void Settings::set_page_thumb_width(int width) {
  write("shell/page_thumb", std::clamp(width, 112, 240));
}

// ---------------------------------------------------------------- 편집 기본값

double Settings::border_width() const {
  return snap(read_double(kKeyBorderWidth, kDefaultBorderWidth), {1.0, 2.0, 4.0, 8.0});
}

void Settings::set_border_width(double width) {
  if (!std::isfinite(width)) return;
  write(kKeyBorderWidth, snap(width, {1.0, 2.0, 4.0, 8.0}));
}

int Settings::opacity_percent() const {
  return snap(read_int(kKeyOpacity, kDefaultOpacityPercent), {25, 50, 75, 100});
}

void Settings::set_opacity_percent(int percent) {
  write(kKeyOpacity, snap(percent, {25, 50, 75, 100}));
}

std::uint8_t Settings::opacity_alpha() const {
  return static_cast<std::uint8_t>((opacity_percent() * 255 + 50) / 100);
}

engine::Color Settings::annotation_color() const {
  return color_from_string(read_string(kKeyAnnotationColor, QString()), kDefaultAnnotationColor);
}

void Settings::set_annotation_color(engine::Color color) {
  write(kKeyAnnotationColor, color_to_string(color));
}

double Settings::text_size() const {
  return std::clamp(read_double(kKeyTextSize, kDefaultTextSize), kMinTextSize, kMaxTextSize);
}

void Settings::set_text_size(double size) {
  if (!std::isfinite(size)) return;
  write(kKeyTextSize, std::clamp(size, kMinTextSize, kMaxTextSize));
}

engine::Color Settings::text_color() const {
  return color_from_string(read_string(kKeyTextColor, QString()), kDefaultTextColor);
}

void Settings::set_text_color(engine::Color color) {
  write(kKeyTextColor, color_to_string(color));
}

double Settings::freetext_size() const {
  return std::clamp(read_double(kKeyFreeTextSize, kDefaultFreeTextSize), kMinTextSize,
                    kMaxTextSize);
}

void Settings::set_freetext_size(double size) {
  if (!std::isfinite(size)) return;
  write(kKeyFreeTextSize, std::clamp(size, kMinTextSize, kMaxTextSize));
}

engine::Color Settings::freetext_text_color() const {
  return color_from_string(read_string(kKeyFreeTextColor, QString()), kDefaultTextColor);
}

void Settings::set_freetext_text_color(engine::Color color) {
  write(kKeyFreeTextColor, color_to_string(color));
}

double Settings::freetext_border_width() const {
  return std::clamp(read_double(kKeyFreeTextBorder, kDefaultFreeTextBorderWidth), 0.0,
                    kMaxFreeTextBorderWidth);
}

void Settings::set_freetext_border_width(double width) {
  if (!std::isfinite(width)) return;
  write(kKeyFreeTextBorder, std::clamp(width, 0.0, kMaxFreeTextBorderWidth));
}

std::optional<engine::Color> Settings::freetext_fill() const {
  const QString text = read_string(kKeyFreeTextFill, QString()).trimmed();
  if (text.isEmpty()) return std::nullopt;
  // 깨진 값은 "없음" 으로 — 글자 색과 같은 검정 채움이 기본이 되면 글이 보이지 않는다
  const engine::Color sentinel{1, 2, 3, 4};
  const engine::Color c = color_from_string(text, sentinel);
  if (c == sentinel) return std::nullopt;
  return c;
}

void Settings::set_freetext_fill(std::optional<engine::Color> fill) {
  write(kKeyFreeTextFill, fill ? color_to_string(*fill) : QString());
}

int Settings::freetext_opacity_percent() const {
  return std::clamp(read_int(kKeyFreeTextOpacity, kDefaultFreeTextOpacityPercent), 1, 100);
}

engine::LineEnding Settings::arrow_end() const {
  const std::string name = read_string(kKeyArrowEnd, QString()).trimmed().toStdString();
  const auto ending = engine::line_ending_from_name(name);
  return ending && *ending != engine::LineEnding::kNone ? *ending : engine::LineEnding::kOpenArrow;
}

void Settings::set_arrow_end(engine::LineEnding ending) {
  write(kKeyArrowEnd, QString::fromLatin1(std::string(engine::line_ending_name(ending))));
}

bool Settings::line_dashed() const {
  return read_bool(kKeyLineDashed, false);
}

void Settings::set_line_dashed(bool dashed) {
  write(kKeyLineDashed, dashed);
}

void Settings::set_freetext_opacity_percent(int percent) {
  write(kKeyFreeTextOpacity, std::clamp(percent, 1, 100));
}

// ---------------------------------------------------------------- 도장 (#392)

int Settings::stamp_opacity_percent() const {
  return std::clamp(read_int(kKeyStampOpacity, 100), 1, 100);
}

void Settings::set_stamp_opacity_percent(int percent) {
  write(kKeyStampOpacity, std::clamp(percent, 1, 100));
}

bool Settings::stamp_with_author() const {
  return read_bool(kKeyStampWithAuthor, true);
}

void Settings::set_stamp_with_author(bool with_author) {
  write(kKeyStampWithAuthor, with_author);
}

QStringList Settings::stamp_recent_images() const {
  QStringList list = store_->value(QLatin1String(kKeyStampRecentImages)).toStringList();
  list.erase(std::remove_if(list.begin(), list.end(),
                            [](const QString& path) { return !QFileInfo::exists(path); }),
             list.end());
  return list;
}

void Settings::add_stamp_recent_image(const QString& path) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QStringList list = stamp_recent_images();  // 없어진 파일이 자리를 차지하지 않게 (리뷰)
  list.removeAll(absolute);
  list.prepend(absolute);
  while (list.size() > kMaxStampRecentImages) list.removeLast();
  write(kKeyStampRecentImages, list);
}

void Settings::remove_stamp_recent_image(const QString& path) {
  if (path.isEmpty()) return;
  QStringList list = stamp_recent_images();
  if (list.removeAll(QFileInfo(path).absoluteFilePath()) == 0) return;
  write(kKeyStampRecentImages, list);
}

QString Settings::author() const {
  return read_string(kKeyAuthor, QString()).trimmed().left(256);
}

void Settings::set_author(const QString& author) {
  write(kKeyAuthor, author.trimmed().left(256));
}

// ---------------------------------------------------------------- 고급

int Settings::cache_mb() const {
  return std::clamp(read_int(kKeyCacheMb, kDefaultCacheMb), kMinCacheMb, kMaxCacheMb);
}

void Settings::set_cache_mb(int mb) {
  write(kKeyCacheMb, std::clamp(mb, kMinCacheMb, kMaxCacheMb));
}

bool Settings::hazard_notice() const {
  return read_bool(kKeyHazardNotice, true);
}

void Settings::set_hazard_notice(bool on) {
  write(kKeyHazardNotice, on);
}

bool Settings::repair_notice() const {
  return read_bool(kKeyRepairNotice, true);
}

void Settings::set_repair_notice(bool on) {
  write(kKeyRepairNotice, on);
}

int Settings::stall_seconds() const {
  return std::clamp(read_int(kKeyStallSeconds, kDefaultStallSeconds), kMinStallSeconds,
                    kMaxStallSeconds);
}

void Settings::set_stall_seconds(int seconds) {
  write(kKeyStallSeconds, std::clamp(seconds, kMinStallSeconds, kMaxStallSeconds));
}

bool Settings::render_process() const {
  return read_bool(kKeyRenderProcess, true);  // 기본 켬 (#147; 0.7.0 은 끔) — 설정 > 고급에서 끈다
}

void Settings::set_render_process(bool on) {
  write(kKeyRenderProcess, on);
}

int Settings::render_timeout_seconds() const {
  return std::clamp(read_int(kKeyRenderTimeout, kDefaultRenderTimeoutSeconds),
                    kMinRenderTimeoutSeconds, kMaxRenderTimeoutSeconds);
}

void Settings::set_render_timeout_seconds(int seconds) {
  write(kKeyRenderTimeout, std::clamp(seconds, kMinRenderTimeoutSeconds, kMaxRenderTimeoutSeconds));
}

engine::Color Settings::redaction_color() const {
  auto c = color_from_string(read_string(kKeyRedactionColor, QString()), kDefaultRedactionColor);
  c.a = 255;  // 덮개는 불투명
  return c;
}

void Settings::set_redaction_color(engine::Color color) {
  color.a = 255;
  write(kKeyRedactionColor, color_to_string(color));
}

bool Settings::redaction_remove_images() const {
  return read_bool(kKeyRedactionRemoveImages, true);
}

void Settings::set_redaction_remove_images(bool on) {
  write(kKeyRedactionRemoveImages, on);
}

bool Settings::open_in_new_tab() const {
  return read_bool(kKeyOpenInNewTab, true);
}

void Settings::set_open_in_new_tab(bool on) {
  write(kKeyOpenInNewTab, on);
}

bool Settings::crash_notice() const {
  return read_bool(kKeyCrashNotice, true);
}

void Settings::set_crash_notice(bool on) {
  write(kKeyCrashNotice, on);
}

// ---------------------------------------------------------------- 세션 표식 (#131)

QList<SessionMarker> Settings::read_markers() const {
  QList<SessionMarker> list;
  const int n = store_->beginReadArray(QLatin1String(kKeySessionDocuments));
  for (int i = 0; i < n; ++i) {
    store_->setArrayIndex(i);
    SessionMarker m;
    m.path = store_->value(QStringLiteral("path")).toString();
    m.stage = store_->value(QStringLiteral("stage")).toString();
    m.since = QDateTime::fromString(store_->value(QStringLiteral("since")).toString(), Qt::ISODate);
    m.last_action = store_->value(QStringLiteral("last_action")).toString();
    m.version = store_->value(QStringLiteral("version")).toString();
    list.append(m);
  }
  store_->endArray();
  return list;
}

void Settings::write_markers(const QList<SessionMarker>& list) {
  store_->remove(QLatin1String(kKeySessionDocuments));
  if (list.isEmpty()) return;
  store_->beginWriteArray(QLatin1String(kKeySessionDocuments), int(list.size()));
  for (int i = 0; i < int(list.size()); ++i) {
    const SessionMarker& m = list[i];
    store_->setArrayIndex(i);
    store_->setValue(QStringLiteral("path"), m.path);
    store_->setValue(QStringLiteral("stage"), m.stage);
    store_->setValue(
        QStringLiteral("since"),
        (m.since.isValid() ? m.since : QDateTime::currentDateTime()).toString(Qt::ISODate));
    store_->setValue(QStringLiteral("last_action"), m.last_action);
    store_->setValue(QStringLiteral("version"), m.version);
  }
  store_->endArray();
}

QList<SessionMarker> Settings::session_markers() const {
  return read_markers();
}

SessionMarker Settings::session_marker() const {
  const QList<SessionMarker> list = read_markers();
  return list.isEmpty() ? SessionMarker{} : list.back();
}

void Settings::set_session_marker(const SessionMarker& marker) {
  QList<SessionMarker> list = read_markers();
  SessionMarker m = marker;
  if (!m.since.isValid()) m.since = QDateTime::currentDateTime();
  const auto it = std::find_if(list.begin(), list.end(),
                               [&](const SessionMarker& x) { return x.path == m.path; });
  if (it != list.end()) {
    *it = m;
  } else {
    list.append(m);
  }
  write_markers(list);
  store_->sync();  // 크래시 직전까지 남아야 한다
}

void Settings::set_session_stage(const QString& path, const QString& stage) {
  QList<SessionMarker> list = read_markers();
  for (SessionMarker& m : list) {
    if (m.path != path) continue;
    if (m.stage == stage) return;
    m.stage = stage;
    write_markers(list);
    store_->sync();
    return;
  }
}

void Settings::set_session_last_action(const QString& path, const QString& action) {
  // 쪽 이동마다 온다 — 그 칸의 키 하나만, sync 없이
  const int n = store_->beginReadArray(QLatin1String(kKeySessionDocuments));
  int index = -1;
  for (int i = 0; i < n && index < 0; ++i) {
    store_->setArrayIndex(i);
    if (store_->value(QStringLiteral("path")).toString() == path) index = i;
  }
  const bool same = index >= 0 && [&] {
    store_->setArrayIndex(index);
    return store_->value(QStringLiteral("last_action")).toString() == action;
  }();
  store_->endArray();
  if (index < 0 || same) return;
  store_->setValue(
      QStringLiteral("%1/%2/last_action").arg(QLatin1String(kKeySessionDocuments)).arg(index + 1),
      action);
}

void Settings::remove_session_marker(const QString& path) {
  QList<SessionMarker> list = read_markers();
  const qsizetype before = list.size();
  list.removeIf([&](const SessionMarker& m) { return m.path == path; });
  if (list.size() == before) return;
  write_markers(list);
  prune_bookmarks();
  store_->sync();
}

void Settings::clear_session_marker() {
  store_->beginGroup(QStringLiteral("session"));
  store_->remove(QString());
  store_->endGroup();
  prune_bookmarks();  // 최근 목록에 없던 파일의 북마크 (#360)
  store_->sync();
}

// ---------------------------------------------------------------- 창 상태

QByteArray Settings::window_geometry() const {
  return store_->value(QLatin1String(kKeyGeometry)).toByteArray();
}

void Settings::set_window_geometry(const QByteArray& geometry) {
  write(kKeyGeometry, geometry);
}

QByteArray Settings::splitter_state() const {
  return store_->value(QLatin1String(kKeySplitter)).toByteArray();
}

void Settings::set_splitter_state(const QByteArray& state) {
  write(kKeySplitter, state);
}

// ---------------------------------------------------------------- 파일

QString Settings::last_dir(DirKind kind) const {
  const QString dir = read_string(dir_key(kind), QString());
  return !dir.isEmpty() && QFileInfo(dir).isDir() ? dir : QString();
}

void Settings::set_last_dir(DirKind kind, const QString& dir) {
  if (dir.isEmpty()) return;
  write(dir_key(kind), QDir(dir).absolutePath());
}

QStringList Settings::recent_files() {
  const QStringList stored = store_->value(QLatin1String(kKeyRecent)).toStringList();
  QStringList kept;
  for (const QString& path : stored) {
    if (!path.isEmpty() && available(path) && !kept.contains(path)) kept << path;
    if (kept.size() >= kMaxRecent) break;
  }
  if (kept != stored) {
    write(kKeyRecent, kept);
    prune_bookmarks();
  }
  return kept;
}

void Settings::add_recent(const QString& path) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QStringList list = store_->value(QLatin1String(kKeyRecent)).toStringList();
  list.removeAll(absolute);
  list.prepend(absolute);
  const QStringList pinned = store_->value(QLatin1String(kKeyPinned)).toStringList();
  while (list.size() > kMaxRecent) {
    const QString dropped = list.takeLast();
    if (!pinned.contains(dropped)) forget_recent_meta(dropped);  // 고정은 메타·썸네일 유지
  }
  write(kKeyRecent, list);
  prune_bookmarks();
  // 열어 본 시각 (#338). 쪽 수·암호는 그대로 둔다 (set_recent_info 가 채운다)
  QVariantMap meta = store_->value(QLatin1String(kKeyRecentMeta)).toMap();
  const RecentMeta old = parse_recent_meta(meta.value(absolute));
  meta.insert(absolute, format_recent_meta(QDateTime::currentDateTime(), old.pages, old.locked));
  write(kKeyRecentMeta, meta);
}

void Settings::clear_recent() {
  const QStringList pinned = store_->value(QLatin1String(kKeyPinned)).toStringList();
  for (const QString& path : store_->value(QLatin1String(kKeyRecent)).toStringList()) {
    if (!pinned.contains(path)) forget_recent_meta(path);
  }
  write(kKeyRecent, QStringList{});
  prune_bookmarks();
}

std::vector<RecentEntry> Settings::recent_documents() {
  const QStringList pinned_stored = store_->value(QLatin1String(kKeyPinned)).toStringList();
  QStringList pinned;
  for (const QString& path : pinned_stored) {
    if (!path.isEmpty() && available(path) && !pinned.contains(path)) {
      pinned << path;
    } else if (!path.isEmpty() && !available(path)) {
      forget_recent_meta(path);
    }
  }
  if (pinned != pinned_stored) {
    write(kKeyPinned, pinned);
    prune_bookmarks();
  }
  const QStringList recent = recent_files();
  const QVariantMap meta = store_->value(QLatin1String(kKeyRecentMeta)).toMap();
  std::vector<RecentEntry> out;
  auto add = [&](const QString& path, bool is_pinned) {
    const RecentMeta m = parse_recent_meta(meta.value(path));
    out.push_back(RecentEntry{path, m.opened, m.pages, is_pinned, m.locked});
  };
  for (const QString& path : pinned) add(path, true);
  for (const QString& path : recent) {
    if (!pinned.contains(path)) add(path, false);
  }
  // 목록에 없는 경로의 메타는 버린다 (사라진 파일 — recent_files 가 목록에서만 뺀다)
  QVariantMap kept_meta;
  for (const RecentEntry& entry : out) {
    if (meta.contains(entry.path)) kept_meta.insert(entry.path, meta.value(entry.path));
  }
  if (kept_meta.size() != meta.size()) write(kKeyRecentMeta, kept_meta);
  return out;
}

void Settings::set_recent_info(const QString& path, int pages, bool locked) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QVariantMap meta = store_->value(QLatin1String(kKeyRecentMeta)).toMap();
  const RecentMeta old = parse_recent_meta(meta.value(absolute));
  meta.insert(absolute,
              format_recent_meta(old.opened.isValid() ? old.opened : QDateTime::currentDateTime(),
                                 pages < 0 ? old.pages : pages, locked));
  write(kKeyRecentMeta, meta);
}

void Settings::remove_recent(const QString& path) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QStringList recent = store_->value(QLatin1String(kKeyRecent)).toStringList();
  recent.removeAll(absolute);
  write(kKeyRecent, recent);
  QStringList pinned = store_->value(QLatin1String(kKeyPinned)).toStringList();
  pinned.removeAll(absolute);
  write(kKeyPinned, pinned);
  forget_recent_meta(absolute);
  prune_bookmarks();
}

void Settings::set_recent_pinned(const QString& path, bool on) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QStringList pinned = store_->value(QLatin1String(kKeyPinned)).toStringList();
  if (on == pinned.contains(absolute)) return;
  if (on) {
    if (pinned.size() >= kMaxRecent) return;  // 고정 상한
    pinned << absolute;
  } else {
    pinned.removeAll(absolute);
    // 최근 목록에도 없으면 (오래전에 밀려난 고정) 메타·썸네일도 정리
    if (!store_->value(QLatin1String(kKeyRecent)).toStringList().contains(absolute))
      forget_recent_meta(absolute);
  }
  write(kKeyPinned, pinned);
  if (!on) prune_bookmarks();
}

// ---------------------------------------------------------------- 북마크 (#360)

bool Settings::available(const QString& path) const {
  // 샌드박스에서는 권한 없는 경로의 존재를 볼 수 없다 — 북마크가 있으면 누를 때 판정한다
  return QFileInfo::exists(path) || has_bookmark(path);
}

QByteArray Settings::bookmark(const QString& path) const {
  const QVariantMap map = store_->value(QLatin1String(kKeyBookmarks)).toMap();
  return QByteArray::fromBase64(map.value(QFileInfo(path).absoluteFilePath()).toString().toLatin1());
}

bool Settings::has_bookmark(const QString& path) const {
  return store_->value(QLatin1String(kKeyBookmarks))
      .toMap()
      .contains(QFileInfo(path).absoluteFilePath());
}

void Settings::set_bookmark(const QString& path, const QByteArray& data) {
  if (path.isEmpty()) return;
  const QString absolute = QFileInfo(path).absoluteFilePath();
  QVariantMap map = store_->value(QLatin1String(kKeyBookmarks)).toMap();
  if (data.isEmpty()) {
    map.remove(absolute);
  } else {
    map.insert(absolute, QString::fromLatin1(data.toBase64()));
  }
  write(kKeyBookmarks, map);
}

void Settings::rename_document(const QString& from, const QString& to) {
  if (from.isEmpty() || to.isEmpty()) return;
  const QString a = QFileInfo(from).absoluteFilePath();
  const QString b = QFileInfo(to).absoluteFilePath();
  if (a == b) return;
  auto rename_in = [&](const char* key) {
    QStringList list = store_->value(QLatin1String(key)).toStringList();
    const qsizetype i = list.indexOf(a);
    if (i < 0) return;
    list.removeAll(b);
    list[list.indexOf(a)] = b;
    write(key, list);
  };
  rename_in(kKeyRecent);
  rename_in(kKeyPinned);
  for (const char* key : {kKeyRecentMeta, kKeyBookmarks}) {
    QVariantMap map = store_->value(QLatin1String(key)).toMap();
    if (!map.contains(a)) continue;
    map.insert(b, map.take(a));
    write(key, map);
  }
  QList<SessionMarker> markers = read_markers();
  bool moved = false;
  for (SessionMarker& m : markers) {
    if (m.path != a) continue;
    m.path = b;
    moved = true;
  }
  if (moved) write_markers(markers);
}

void Settings::prune_bookmarks() {
  QVariantMap map = store_->value(QLatin1String(kKeyBookmarks)).toMap();
  if (map.isEmpty()) return;
  const QStringList recent = store_->value(QLatin1String(kKeyRecent)).toStringList();
  const QStringList pinned = store_->value(QLatin1String(kKeyPinned)).toStringList();
  QStringList session;  // 표식의 파일은 충돌 안내가 다시 연다 (#484 — 탭마다)
  for (const SessionMarker& m : read_markers()) session.append(m.path);
  bool changed = false;
  for (auto it = map.begin(); it != map.end();) {
    if (recent.contains(it.key()) || pinned.contains(it.key()) || session.contains(it.key())) {
      ++it;
    } else {
      it = map.erase(it);
      changed = true;
    }
  }
  if (changed) write(kKeyBookmarks, map);
}

StartView Settings::start_view() const {
  return read_string(kKeyStartView, QStringLiteral("cards")).toLower() == QLatin1String("list")
             ? StartView::kList
             : StartView::kCards;
}

void Settings::set_start_view(StartView view) {
  write(kKeyStartView, QString::fromLatin1(view == StartView::kList ? "list" : "cards"));
}

CompareView Settings::compare_view() const {
  const QString value = read_string(kKeyCompareView, QStringLiteral("side")).toLower();
  if (value == QLatin1String("overlay")) return CompareView::kOverlay;
  if (value == QLatin1String("changes")) return CompareView::kChanges;
  return CompareView::kSide;
}

void Settings::set_compare_view(CompareView view) {
  const char* value = view == CompareView::kOverlay   ? "overlay"
                      : view == CompareView::kChanges ? "changes"
                                                      : "side";
  write(kKeyCompareView, QString::fromLatin1(value));
}

engine::CompressLevel Settings::compress_level() const {
  const QString value = read_string(kKeyCompressLevel, QStringLiteral("balanced")).toLower();
  return engine::parse_compress_level(value.toStdString())
      .value_or(engine::CompressLevel::kBalanced);
}

void Settings::set_compress_level(engine::CompressLevel level) {
  const std::string_view name = engine::compress_level_name(level);
  write(kKeyCompressLevel, QString::fromLatin1(name.data(), static_cast<qsizetype>(name.size())));
}

namespace {
constexpr std::pair<edit::Paper, const char*> kPaperNames[] = {{edit::Paper::kA4, "a4"},
                                                               {edit::Paper::kLetter, "letter"},
                                                               {edit::Paper::kLegal, "legal"},
                                                               {edit::Paper::kA5, "a5"},
                                                               {edit::Paper::kA3, "a3"}};
}  // namespace

NewDocumentDefaults Settings::new_document_defaults() const {
  NewDocumentDefaults out;
  for (const QString& part : read_string(kKeyNewDocument, QString()).split(QLatin1Char(';'))) {
    const QString key = part.section(QLatin1Char('='), 0, 0).trimmed();
    const QString value = part.section(QLatin1Char('='), 1).trimmed().toLower();
    if (key == QLatin1String("images")) {
      out.images = value == QLatin1String("1");
    } else if (key == QLatin1String("landscape")) {
      out.landscape = value == QLatin1String("1");
    } else if (key == QLatin1String("fit")) {
      out.fit =
          value == QLatin1String("natural") ? edit::ImageFit::kNatural : edit::ImageFit::kPaper;
    } else if (key == QLatin1String("paper")) {
      for (const auto& [paper, name] : kPaperNames)
        if (value == QLatin1String(name)) out.paper = paper;
    }
  }
  return out;
}

void Settings::set_new_document_defaults(const NewDocumentDefaults& defaults) {
  const char* paper = "a4";
  for (const auto& [p, name] : kPaperNames)
    if (p == defaults.paper) paper = name;
  write(kKeyNewDocument,
        QStringLiteral("images=%1;paper=%2;landscape=%3;fit=%4")
            .arg(defaults.images ? 1 : 0)
            .arg(QLatin1String(paper))
            .arg(defaults.landscape ? 1 : 0)
            .arg(defaults.fit == edit::ImageFit::kNatural ? QStringLiteral("natural")
                                                          : QStringLiteral("paper")));
}

PageImageOptions Settings::page_image_options() const {
  PageImageOptions out;
  for (const QString& part : read_string(kKeyPageImages, QString()).split(QLatin1Char(';'))) {
    const QString key = part.section(QLatin1Char('='), 0, 0).trimmed();
    const QString value = part.section(QLatin1Char('='), 1).trimmed().toLower();
    if (key == QLatin1String("format")) {
      out.format = value == QLatin1String("jpeg") ? PageImageFormat::kJpeg : PageImageFormat::kPng;
    } else if (key == QLatin1String("dpi")) {
      const int dpi = value.toInt();
      if (std::ranges::find(kPageImageDpis, dpi) != std::end(kPageImageDpis)) out.dpi = dpi;
    }
  }
  return out;
}

void Settings::set_page_image_options(const PageImageOptions& options) {
  write(kKeyPageImages, QStringLiteral("format=%1;dpi=%2")
                            .arg(options.format == PageImageFormat::kJpeg ? QStringLiteral("jpeg")
                                                                          : QStringLiteral("png"))
                            .arg(options.dpi));
}

void Settings::forget_recent_meta(const QString& path) {
  QVariantMap meta = store_->value(QLatin1String(kKeyRecentMeta)).toMap();
  if (meta.remove(path) > 0) write(kKeyRecentMeta, meta);
  recent_thumbs::remove(path);
}

QStringList Settings::recent_commands() const {
  return store_->value(QLatin1String(kKeyRecentCommands)).toStringList();
}

void Settings::set_recent_commands(const QStringList& ids) {
  write(kKeyRecentCommands, ids);
}

// ---------------------------------------------------------------- 초기화·동기화

void Settings::reset_preferences() {
  bool any = false;
  for (const char* group : {"general", "edit", "advanced"}) {
    store_->beginGroup(QLatin1String(group));
    if (!store_->allKeys().isEmpty()) {
      store_->remove(QString());
      any = true;
    }
    store_->endGroup();
  }
  if (any) emit changed();
}

void Settings::reset_all() {
  store_->clear();
  store_->setValue(QLatin1String(kKeySchema), kSchemaVersion);
  store_->sync();
  emit changed();
}

void Settings::sync() {
  store_->sync();
}

bool Settings::writable() const {
  return store_->isWritable() && store_->status() == QSettings::NoError;
}

// ---------------------------------------------------------------- 색

QString Settings::color_to_string(engine::Color color) {
  return QColor(color.r, color.g, color.b).name(QColor::HexRgb).toUpper();
}

engine::Color Settings::color_from_string(const QString& text, engine::Color fallback) {
  const QString t = text.trimmed();
  if (t.size() != 7 || !t.startsWith(QLatin1Char('#'))) return fallback;
  const QColor c = QColor::fromString(t);
  if (!c.isValid()) return fallback;
  return engine::Color{static_cast<std::uint8_t>(c.red()), static_cast<std::uint8_t>(c.green()),
                       static_cast<std::uint8_t>(c.blue()), 255};
}

}  // namespace onpdf::app

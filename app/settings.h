#pragma once

// 사용자 설정 저장소 (#129). QSettings 를 감싸 키 스키마(v1)·기본값·범위를 한 곳에 둔다.
//  - getter 는 기본값과 clamp/snap 을 내장하므로 호출자는 값을 검증하지 않는다
//  - setter 는 바로 저장하고 값이 실제로 바뀌었을 때만 changed() 를 낸다
//  - 저장 위치는 Qt 기본(Windows 레지스트리, macOS plist — main 이 조직 이름을 지정). 테스트·이식은
//    set_default_path() 로 INI 파일 경로를 주면 프로세스 안의 모든 Settings 가 그 파일을 쓴다
//  - 창 상태·최근 파일·마지막 폴더는 "설정" 이 아니라 상태라 reset_preferences() 가 지우지 않는다

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/compress_plan.h"
#include "onpdf/edit/new_document.h"

#include "crash_report.h"
#include "page_image_job.h"
#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>
#include <optional>
#include <vector>

class QSettings;

namespace onpdf::app {

enum class LanguageChoice { kSystem, kKorean, kEnglish };
enum class AppearanceChoice { kSystem, kLight, kDark };  // 색 모양 (디자인 시스템 테마)
enum class StartZoom { kFitWidth, kFitPage, kActualSize, kLast };
enum class ZoomKind { kFitWidth, kFitPage, kCustom };  // DocumentView::ZoomMode 와 1:1 (Qt 무관)
enum class SidebarStart { kVisible, kHidden, kLast };
enum class StartView { kCards, kList };  // 시작 화면 최근 문서 (#338)
enum class CompareView { kSide, kOverlay, kChanges };  // 전후 비교 보기 (#344)
enum class DirKind { kOpen, kSave, kInsert, kImage, kMerge, kSplit, kRepair, kNew, kCompress };

// 새 PDF 대화상자의 마지막 선택 (#351)
struct NewDocumentDefaults {
  bool images = false;  // 종류: 빈 쪽 / 이미지
  edit::Paper paper = edit::Paper::kA4;
  bool landscape = false;  // 빈 쪽
  edit::ImageFit fit = edit::ImageFit::kPaper;
  bool operator==(const NewDocumentDefaults&) const = default;
};

// 시작 화면의 최근 문서 한 줄 (#338). 시각·쪽 수는 그 문서를 열거나 저장했을 때 기록한 값
struct RecentEntry {
  QString path;      // 절대 경로
  QDateTime opened;  // 마지막으로 열거나 저장한 시각 (모르면 invalid)
  int pages = -1;    // 쪽 수 (모르면 -1)
  bool pinned = false;
  bool locked = false;  // 열기 암호가 있는 문서 — 썸네일을 남기지 않고 자물쇠로 그린다
};

class Settings : public QObject {
  Q_OBJECT

 public:
  explicit Settings(QObject* parent = nullptr);
  ~Settings() override;

  // 프로세스 전역 기본 경로. 비어 있으면(기본) 네이티브 저장소. 테스트 진입점이 한 번 부른다
  static void set_default_path(const QString& ini_path);
  [[nodiscard]] static QString default_path();

  // ---- 일반 ----
  [[nodiscard]] LanguageChoice language() const;
  void set_language(LanguageChoice choice);
  [[nodiscard]] AppearanceChoice appearance() const;  // 기본 시스템 (design::apply_preference)
  void set_appearance(AppearanceChoice choice);
  [[nodiscard]] StartZoom start_zoom() const;
  void set_start_zoom(StartZoom zoom);
  [[nodiscard]] ZoomKind last_zoom_kind() const;
  [[nodiscard]] double last_zoom() const;  // 0.25~8
  void set_last_zoom(ZoomKind kind, double zoom);
  [[nodiscard]] SidebarStart sidebar_start() const;
  // 파일을 새 탭으로 연다 (#486, 기본 켬). 끄면 지금 탭의 문서를 바꿔 연다
  [[nodiscard]] bool open_in_new_tab() const;
  void set_open_in_new_tab(bool on);
  void set_sidebar_start(SidebarStart start);
  // 보기 설정 (UX 계획 2단계): 두 쪽 보기·어두운 종이. 마지막 상태, 기본은 둘 다 꺼짐
  // 작업 탭 (#323): "view"·"annotate"·"edit"·"pages" (모르는 값은 "view"). 옛 작업 공간 키
  // (view/workspace: all·read·review·edit)는 처음 읽을 때 한 번 옮기고 지운다
  [[nodiscard]] QString work_tab() const;
  void set_work_tab(const QString& id);
  // 작업 탭별 왼쪽 패널 (#326): "<0|1>:<thumbnails|contents|annotations|search>". 없으면 빈 값
  [[nodiscard]] QString panel_state(const QString& tab_id) const;
  void set_panel_state(const QString& tab_id, const QString& state);
  [[nodiscard]] bool two_page() const;
  void set_two_page(bool on);
  [[nodiscard]] bool dark_paper() const;
  void set_dark_paper(bool on);
  // 작업 탭별 오른쪽 자리 (#334): "annotate"·"edit" (기본 켬). 옛 view/properties_panel 은 처음
  // 읽을 때 두 탭에 옮기고 지운다
  [[nodiscard]] bool right_panel(const QString& tab_id) const;
  void set_right_panel(const QString& tab_id, bool on);
  // 페이지 탭 격자 썸네일 폭 (#336, 112~240, 기본 160 — 단계 맞춤은 ThumbnailPanel)
  [[nodiscard]] int page_thumb_width() const;
  void set_page_thumb_width(int width);

  // ---- 편집 기본값 ----
  [[nodiscard]] double border_width() const;  // {1,2,4,8}
  void set_border_width(double width);
  [[nodiscard]] int opacity_percent() const;  // {25,50,75,100}
  void set_opacity_percent(int percent);
  [[nodiscard]] std::uint8_t opacity_alpha() const;  // percent → 0~255 (툴바와 같은 반올림)
  [[nodiscard]] engine::Color annotation_color() const;
  void set_annotation_color(engine::Color color);
  [[nodiscard]] double text_size() const;  // 1~500 (#141: 직접 입력)
  void set_text_size(double size);
  [[nodiscard]] engine::Color text_color() const;
  void set_text_color(engine::Color color);
  // 텍스트 상자(FreeText, #390) 기본값: 글자 크기·글자 색·테두리 두께·채움(없음 = 투명)·불투명도
  [[nodiscard]] double freetext_size() const;  // 1~500
  void set_freetext_size(double size);
  [[nodiscard]] engine::Color freetext_text_color() const;
  void set_freetext_text_color(engine::Color color);
  [[nodiscard]] double freetext_border_width() const;  // 0~20
  void set_freetext_border_width(double width);
  [[nodiscard]] std::optional<engine::Color> freetext_fill() const;
  void set_freetext_fill(std::optional<engine::Color> fill);
  [[nodiscard]] int freetext_opacity_percent() const;  // 1~100
  void set_freetext_opacity_percent(int percent);
  // 선·화살표(#391) 기본값: 화살표 도구의 끝 모양(이름 문자열, 깨진 값 → OpenArrow)·점선 여부. 색·
  // 굵기·불투명도는 도형·펜과 같은 값을 쓴다
  [[nodiscard]] engine::LineEnding arrow_end() const;
  void set_arrow_end(engine::LineEnding ending);
  [[nodiscard]] bool line_dashed() const;
  void set_line_dashed(bool dashed);
  // 도장(#392) 기본값: 새 도장의 불투명도(%), 텍스트 도장의 부제에 작성자·날짜를 넣을지, 최근 쓴
  // 이미지 도장 파일(최근이 앞, 없는 파일은 걸러 낸다, 최대 kMaxStampRecentImages)
  [[nodiscard]] int stamp_opacity_percent() const;  // 1~100
  void set_stamp_opacity_percent(int percent);
  [[nodiscard]] bool stamp_with_author() const;
  void set_stamp_with_author(bool with_author);
  [[nodiscard]] QStringList stamp_recent_images() const;
  void add_stamp_recent_image(const QString& path);
  void remove_stamp_recent_image(const QString& path);  // 못 읽은 파일을 뺀다
  static constexpr int kMaxStampRecentImages = 8;
  [[nodiscard]] QString author() const;  // 앞뒤 공백 제거, 256자
  void set_author(const QString& author);
  [[nodiscard]] engine::Color redaction_color() const;  // 리댁션 덮개 색 (#207)
  void set_redaction_color(engine::Color color);
  [[nodiscard]] bool redaction_remove_images() const;  // 표시와 겹치는 이미지 제거
  void set_redaction_remove_images(bool on);

  // ---- 고급 ----
  [[nodiscard]] int cache_mb() const;  // 64~2048
  void set_cache_mb(int mb);
  [[nodiscard]] bool hazard_notice() const;
  void set_hazard_notice(bool on);
  [[nodiscard]] bool repair_notice() const;  // 손상 문서 열기 때 복구 저장 안내 (#281)
  void set_repair_notice(bool on);
  [[nodiscard]] int stall_seconds() const;  // 10~600
  void set_stall_seconds(int seconds);
  [[nodiscard]] bool crash_notice() const;  // 비정상 종료 안내 (#131)
  void set_crash_notice(bool on);
  [[nodiscard]] bool render_process() const;  // 렌더를 별도 프로세스에서 (#137, 기본 켬 #147)
  void set_render_process(bool on);
  [[nodiscard]] int render_timeout_seconds() const;  // 렌더 한 건 예산 5~120 (#137)
  void set_render_timeout_seconds(int seconds);

  // ---- 세션 표식 (#131): 상태라 changed 를 내지 않고 reset_preferences 도 건드리지 않는다 ----
  // 탭마다 한 칸 (#484, session/documents). path 는 marker_path() 로 적은 절대 경로
  [[nodiscard]] QList<SessionMarker> session_markers() const;  // 연 순서
  [[nodiscard]] SessionMarker session_marker() const;  // 가장 최근 칸, 없으면 valid() == false
  void set_session_marker(const SessionMarker& marker);  // 같은 path 칸을 바꾸거나 뒤에 붙인다
  void set_session_stage(const QString& path, const QString& stage);
  void set_session_last_action(const QString& path, const QString& action);  // sync 없음
  void remove_session_marker(const QString& path);
  void clear_session_marker();  // 전부

  // ---- 창 상태 ----
  [[nodiscard]] QByteArray window_geometry() const;
  void set_window_geometry(const QByteArray& geometry);
  [[nodiscard]] QByteArray splitter_state() const;
  void set_splitter_state(const QByteArray& state);

  // ---- 파일 ----
  [[nodiscard]] QString last_dir(DirKind kind) const;  // 존재하는 폴더만, 없으면 빈 문자열
  void set_last_dir(DirKind kind, const QString& dir);
  [[nodiscard]] QStringList recent_files();  // 없는 파일은 걸러 내고 저장본도 갱신. 최근이 앞
  void add_recent(const QString& path);      // 절대 경로로 정규화, 중복 제거, 최대 10
  void clear_recent();
  static constexpr int kMaxRecent = 10;
  // 시작 화면 (#338): 고정 먼저(고정한 순서), 그다음 최근 순. 없는 파일은 걸러 내고(고정 포함)
  // 저장본·썸네일도 정리한다. 고정은 kMaxRecent 제한에서 밀려나지 않는다 (고정 최대 kMaxRecent)
  [[nodiscard]] std::vector<RecentEntry> recent_documents();
  void set_recent_info(const QString& path, int pages, bool locked);
  void remove_recent(const QString& path);  // 최근·고정·메타·썸네일 모두에서
  void set_recent_pinned(const QString& path, bool pinned);
  // 보안 범위 북마크 (#360, 샌드박스): 경로 → 북마크 바이트. 최근·고정·세션 표식 어디에도 없는
  // 경로의 북마크는 목록이 바뀔 때 지운다. 빈 data 는 지우기
  [[nodiscard]] QByteArray bookmark(const QString& path) const;
  [[nodiscard]] bool has_bookmark(const QString& path) const;
  void set_bookmark(const QString& path, const QByteArray& data);
  // 파일을 옮겼다(북마크가 새 경로로 resolve 됨): 최근·고정·메타·북마크·세션 표식의 경로를 바꾼다
  void rename_document(const QString& from, const QString& to);
  [[nodiscard]] StartView start_view() const;  // shell/start_view, 기본 카드
  void set_start_view(StartView view);
  [[nodiscard]] CompareView compare_view() const;  // shell/compare_view, 기본 나란히
  void set_compare_view(CompareView view);
  // files/new_document (#351): "images=0;paper=a4;landscape=0;fit=paper". 깨진 값은 기본
  [[nodiscard]] NewDocumentDefaults new_document_defaults() const;
  void set_new_document_defaults(const NewDocumentDefaults& defaults);
  // files/compress_level (#473): 용량 줄인 사본의 마지막 단계 이름. 깨진 값은 균형
  [[nodiscard]] engine::CompressLevel compress_level() const;
  void set_compress_level(engine::CompressLevel level);
  // files/page_images (#385): "format=png;dpi=150". 깨진 값은 기본
  [[nodiscard]] PageImageOptions page_image_options() const;
  void set_page_image_options(const PageImageOptions& options);
  // 명령 팔레트의 최근 사용 (#328): 동작 objectName, 최근이 앞. 상태라 "기본값으로" 가 지우지
  // 않는다
  [[nodiscard]] QStringList recent_commands() const;
  void set_recent_commands(const QStringList& ids);

  void reset_preferences();  // 일반·편집·고급 → 기본값 ("기본값으로")
  void reset_all();          // 전부 (테스트)
  void sync();
  [[nodiscard]] bool writable() const;  // 저장소를 열고 쓸 수 있다

  // 기본값 (대화상자 "기본값으로" 가 위젯에 넣는다)
  static constexpr double kDefaultBorderWidth = 2.0;
  static constexpr int kDefaultOpacityPercent = 100;
  static constexpr double kDefaultTextSize = 24.0;
  static constexpr double kMinTextSize = 1.0;
  static constexpr double kMaxTextSize = 500.0;
  static constexpr double kDefaultFreeTextSize = 12.0;
  static constexpr double kDefaultFreeTextBorderWidth = 1.0;
  static constexpr double kMaxFreeTextBorderWidth = 20.0;
  static constexpr int kDefaultFreeTextOpacityPercent = 100;
  static constexpr int kDefaultCacheMb = 256;
  static constexpr int kDefaultStallSeconds = 60;
  static constexpr int kMinCacheMb = 64;
  static constexpr int kMaxCacheMb = 2048;
  static constexpr int kMinStallSeconds = 10;
  static constexpr int kMaxStallSeconds = 600;
  static constexpr int kDefaultRenderTimeoutSeconds = 20;
  static constexpr int kMinRenderTimeoutSeconds = 5;
  static constexpr int kMaxRenderTimeoutSeconds = 120;
  static constexpr engine::Color kDefaultAnnotationColor{255, 255, 0, 255};
  static constexpr engine::Color kDefaultTextColor{0, 0, 0, 255};
  static constexpr engine::Color kDefaultRedactionColor{0, 0, 0, 255};

  // "#RRGGBB" ↔ Color (알파 255). 대화상자·테스트도 쓴다
  [[nodiscard]] static QString color_to_string(engine::Color color);
  [[nodiscard]] static engine::Color color_from_string(const QString& text, engine::Color fallback);

 signals:
  void changed();

 private:
  void forget_recent_meta(const QString& path);  // 메타·썸네일 (#338)
  [[nodiscard]] bool available(const QString& path) const;  // 있거나 북마크가 있다 (#360)
  void prune_bookmarks();
  [[nodiscard]] QList<SessionMarker> read_markers() const;
  void write_markers(const QList<SessionMarker>& list);
  [[nodiscard]] QString read_string(const char* key, const QString& fallback) const;
  [[nodiscard]] int read_int(const char* key, int fallback) const;
  [[nodiscard]] double read_double(const char* key, double fallback) const;
  [[nodiscard]] bool read_bool(const char* key, bool fallback) const;
  template <class T>
  void write(const char* key, const T& value);  // 같으면 쓰지 않는다. 바뀌면 changed()

  std::unique_ptr<QSettings> store_;
};

}  // namespace onpdf::app

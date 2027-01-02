// onpdf_app — Qt 6 Widgets 메인 창.
//   onpdf_app [file.pdf] [--screenshot out.png] [--lang ko|en]
//   onpdf_app --self-test file.pdf   배포물 점검(#90): qpdf·번들 글꼴·PDFium 렌더·플랫폼 플러그인을
//   거쳐 종료 코드로 보고
//                                    0 성공, 1 렌더 실패·시간 초과, 2 번들 글꼴 없음, 3 qpdf 가
//                                    파일을 못 읽음
// 객체 수명 순서(선언 순서의 역순으로 소멸):
//   QApplication → UiDispatcher → PdfiumWorker → MainWindow
// 창이 먼저 죽고(핸들 close), 워커가 join 되고, 그 뒤 디스패처가 미처리 콜백을 버린다.

#include "onpdf/core/engine/pdfium_worker.h"
#include "onpdf/core/engine/qpdf_tools.h"
#include "onpdf/core/engine/render_child.h"
#include "onpdf/core/platform/path.h"

#include "crash_handler.h"
#include "crash_report.h"
#include "design/theme.h"
#include "file_open_filter.h"
#include "i18n.h"
#include "main_window.h"
#include "settings.h"
#include "ui_dispatcher.h"
#include "window_tabbing.h"
#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QLocale>
#include <QString>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

int main(int argc, char** argv) {
  // 렌더 자식 프로세스 (#137): QApplication·설정·GUI 를 건드리지 않고 core 만으로 돈다. 부모가
  // ONPDF_REPORT_DIR 을 주면 자식도 크래시 기록을 남긴다 (render-child 접두)
  if (argc >= 2 && std::strcmp(argv[1], "--render-child") == 0) {
    if (const char* dir = std::getenv("ONPDF_REPORT_DIR"); dir != nullptr && *dir != '\0') {
      onpdf::app::crash::install(
          {onpdf::path_from_utf8(dir), ONPDF_VERSION, onpdf::app::pdfium_version().toStdString()});
    }
    return onpdf::engine::run_render_child(argc, argv);
  }
  QApplication app(argc, argv);
  onpdf::app::disable_automatic_window_tabbing();  // 문서 탭은 창 안에 (#483)
  QApplication::setApplicationName(QStringLiteral("OnPdf"));
  QApplication::setApplicationVersion(QStringLiteral(ONPDF_VERSION));
  // 설정 저장소(QSettings, #129)의 위치를 정한다 — 언어 결정보다 먼저
  QApplication::setOrganizationName(QStringLiteral("OnPdf"));
  QApplication::setOrganizationDomain(QStringLiteral("onpdf.app"));
  // 디자인 시스템: 플랫폼 글꼴 (Windows 11 Segoe UI Variable + 맑은 고딕, macOS 시스템 글꼴)
  onpdf::app::design::install(app);

  // UI 언어 (#8): --lang → ONPDF_LANG → 설정(#129) → 시스템 선호 언어(ko 외에는 영어). 파서의
  // 도움말 문구도 번역되도록 파서보다 먼저 argv 를 훑는다
  std::optional<onpdf::app::Language> forced;
  const QStringList args = QCoreApplication::arguments();
  for (qsizetype i = 0; i < args.size(); ++i) {
    QString value;
    if (args[i] == QLatin1String("--lang") && i + 1 < args.size())
      value = args[i + 1];
    else if (args[i].startsWith(QLatin1String("--lang=")))
      value = args[i].mid(7);
    else
      continue;
    forced = onpdf::app::parse_language(value);
    if (!forced) std::fprintf(stderr, "unsupported --lang %s (use ko or en)\n", qPrintable(value));
    break;
  }
  if (!forced && qEnvironmentVariableIsSet("ONPDF_LANG"))
    forced = onpdf::app::parse_language(qEnvironmentVariable("ONPDF_LANG"));
  if (!forced) {
    switch (onpdf::app::Settings().language()) {
      case onpdf::app::LanguageChoice::kKorean:
        forced = onpdf::app::Language::kKorean;
        break;
      case onpdf::app::LanguageChoice::kEnglish:
        forced = onpdf::app::Language::kEnglish;
        break;
      case onpdf::app::LanguageChoice::kSystem:
        break;
    }
  }
  (void)onpdf::app::set_language(
      app, forced.value_or(onpdf::app::language_from_locale(QLocale::system().uiLanguages())));

  // --help / --version 은 여기서 종료하므로 워커보다 먼저 처리한다
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addPositionalArgument(QStringLiteral("file"),
                               QCoreApplication::translate("main", "PDF file to open"));
  QCommandLineOption screenshot(
      QStringLiteral("screenshot"),
      QCoreApplication::translate("main", "Render the first page, save the window as PNG and exit"),
      QStringLiteral("png"));
  parser.addOption(screenshot);
  QCommandLineOption self_test(
      QStringLiteral("self-test"),
      QCoreApplication::translate("main",
                                  "Release check: open the file, render the first page, report the "
                                  "result as the exit code and quit"));
  parser.addOption(self_test);
  QCommandLineOption lang(QStringLiteral("lang"),
                          QCoreApplication::translate("main", "User interface language (ko or en)"),
                          QStringLiteral("language"));
  parser.addOption(lang);  // 값은 위에서 이미 썼다 — 도움말과 "알 수 없는 옵션" 방지용
  parser.process(app);

  onpdf::app::UiDispatcher dispatcher;

  // 충돌 보고 (#131): 워커(크래시가 날 수 있는 스레드)보다 먼저 설치. 점검·스크린샷 모드는 사용자
  // 폴더를 더럽히지 않게 임시 보고 폴더
  const bool check_mode = parser.isSet(screenshot) || parser.isSet(self_test);
  // 점검·스크린샷 모드는 사용자 설정도 건드리지 않는다 (#213): 파일을 열면 세션 표식·최근 파일·
  // 마지막 폴더를 쓰는데, 점검은 closeEvent 없이 끝나 표식이 남아 다음 실행에 충돌 안내가 뜬다.
  // 실행마다 새 임시 INI (앱 테스트와 같은 방식) — 창보다 먼저 만들어 창이 소멸한 뒤 지워진다
  std::optional<QTemporaryDir> check_settings;
  if (check_mode) {
    onpdf::app::set_report_dir_override(
        QDir::temp().filePath(QStringLiteral("onpdf-check-reports")));
    check_settings.emplace(QDir::temp().filePath(QStringLiteral("onpdf-check-XXXXXX")));
    if (!check_settings->isValid()) {
      std::fprintf(stderr, "cannot create a temporary settings folder: %s\n",
                   qPrintable(check_settings->errorString()));
      return 1;
    }
    onpdf::app::Settings::set_default_path(
        check_settings->filePath(QStringLiteral("settings.ini")));
  }
  {
    const auto dir = onpdf::path_from_utf8(onpdf::app::report_dir().absolutePath().toStdString());
    onpdf::app::crash::install({dir, ONPDF_VERSION, onpdf::app::pdfium_version().toStdString()});
    onpdf::app::crash::prune_reports(dir, 5);
  }

  onpdf::engine::PdfiumWorker::Options options;
  options.use_system_fonts = true;
  onpdf::engine::PdfiumWorker worker(options);

  const QStringList files = parser.positionalArguments();
  if ((parser.isSet(screenshot) || parser.isSet(self_test)) && files.isEmpty()) {
    qWarning("--screenshot / --self-test requires a PDF file argument");
    return 1;
  }

  // qpdf 는 PDFium 과 무관해 메인 스레드에서 바로 확인한다 (vcpkg 공유 라이브러리가 배포물에
  // 들어갔는지)
  int self_test_pages = 0;
  if (parser.isSet(self_test)) {
    const auto pages =
        onpdf::engine::QpdfTools::page_count(onpdf::path_from_utf8(files.first().toStdString()));
    if (!pages) {
      std::fprintf(stderr, "self-test: qpdf cannot read %s: %s\n", qPrintable(files.first()),
                   pages.error().message.c_str());
      return 3;
    }
    self_test_pages = *pages;
  }

  onpdf::app::MainWindow window(worker, dispatcher);
  if (parser.isSet(self_test)) {
    if (!window.has_text_font()) {
      std::fprintf(stderr, "self-test: bundled font not found next to the executable\n");
      return 2;
    }
    window.require_render_process_for_screenshot();  // 자식 경로까지 점검 (#137, 코드 4)
    window.screenshot_after_render(QDir::temp().filePath(QStringLiteral("onpdf-self-test.png")));
  } else if (parser.isSet(screenshot)) {
    window.screenshot_after_render(parser.value(screenshot));
  }
  onpdf::app::FileOpenFilter file_open(window);
  app.installEventFilter(&file_open);
  // 지난 실행이 비정상 종료였으면 먼저 안내 (#131). 점검·스크린샷 모드는 건너뛴다
  const bool open_cli = check_mode || window.maybe_show_crash_notice(files.value(0));
  window.show();
  if (open_cli && !files.isEmpty()) window.open_file(files.first());

  const int code = app.exec();
  if (parser.isSet(self_test) && code == 0) {
    std::printf("self-test ok: OnPdf %s, pages %d\n", ONPDF_VERSION, self_test_pages);
  }
  return code;
}

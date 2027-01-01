#include "design/platform.h"

#include <QMainWindow>

namespace onpdf::app::design {

Platform host_platform() {
#if defined(Q_OS_MACOS)
  return Platform::kMacOS;
#else
  return Platform::kWindows;
#endif
}

QString window_title(const QString& document_name, Platform platform) {
  const QString app = QString::fromUtf8(kAppName.data(), static_cast<qsizetype>(kAppName.size()));
  if (document_name.isEmpty()) return app;
  QString title = document_name + QStringLiteral("[*]");
  if (title_includes_app_name(platform)) {
    const std::string_view sep = title_separator(platform);
    title += QString::fromUtf8(sep.data(), static_cast<qsizetype>(sep.size())) + app;
  }
  return title;
}

void apply_window_chrome(QMainWindow& window) {
  window.setUnifiedTitleAndToolBarOnMac(false);
}

void set_window_document(QMainWindow& window, const QString& path) {
  window.setWindowFilePath(path);
}

QKeySequence shortcut(Shortcut which, Platform platform) {
  // Qt::CTRL 은 macOS 에서 ⌘, Qt::META 는 macOS 에서 ⌃ 이다
  const bool mac = platform == Platform::kMacOS;
  switch (which) {
    case Shortcut::kQuit:
      return QKeySequence(Qt::CTRL | Qt::Key_Q);  // QKeySequence::Quit 은 Windows 에서 비어 있다
    case Shortcut::kPreferences:
      return QKeySequence(Qt::CTRL | Qt::Key_Comma);
    case Shortcut::kToggleSidebar:
      return mac ? QKeySequence(Qt::META | Qt::CTRL | Qt::Key_S) : QKeySequence(Qt::Key_F4);
    case Shortcut::kRotateRight:
      return QKeySequence(Qt::CTRL | Qt::Key_R);
    case Shortcut::kRotateLeft:
      return mac ? QKeySequence(Qt::CTRL | Qt::Key_L)
                 : QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R);
    case Shortcut::kFitWidth:
      return QKeySequence(Qt::CTRL | Qt::Key_1);
    case Shortcut::kFitPage:
      return QKeySequence(Qt::CTRL | Qt::Key_2);
    case Shortcut::kActualSize:
      return QKeySequence(Qt::CTRL | Qt::Key_0);
    case Shortcut::kAddBookmark:
      return mac ? QKeySequence(Qt::CTRL | Qt::Key_D) : QKeySequence(Qt::CTRL | Qt::Key_B);
    case Shortcut::kCommandPalette:
      return QKeySequence(Qt::CTRL | Qt::Key_K);
    case Shortcut::kCompare:
      return mac ? QKeySequence(Qt::ALT | Qt::CTRL | Qt::Key_D)
                 : QKeySequence(Qt::CTRL | Qt::Key_D);
    case Shortcut::kWorkTab1:
      return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_1);
    case Shortcut::kWorkTab2:
      return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_2);
    case Shortcut::kWorkTab3:
      return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_3);
    case Shortcut::kWorkTab4:
      return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_4);
    case Shortcut::kReadingMode:  // Qt 의 CTRL = ⌘, META = ⌃ (macOS)
      return mac ? QKeySequence(Qt::META | Qt::CTRL | Qt::Key_R) : QKeySequence(Qt::Key_F9);
    case Shortcut::kNewDocument:
      return QKeySequence(Qt::CTRL | Qt::Key_N);
    case Shortcut::kReplace:
      return mac ? QKeySequence(Qt::ALT | Qt::CTRL | Qt::Key_F)
                 : QKeySequence(Qt::CTRL | Qt::Key_H);
    case Shortcut::kToggleProperties:  // macOS 에서 CTRL | ALT = ⌥⌘
      return QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_P);
  }
  return {};
}

QString shortcut_text(const QKeySequence& keys) {
  return keys.toString(QKeySequence::NativeText);
}

}  // namespace onpdf::app::design

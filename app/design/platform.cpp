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
    case Shortcut::kCloseTab:
    case Shortcut::kNextTab:
    case Shortcut::kPrevTab:
      return shortcuts(which, platform).value(0);
    case Shortcut::kReopenClosedTab:  // macOS 에서 CTRL = ⌘
      return QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_T);
  }
  return {};
}

QList<QKeySequence> shortcuts(Shortcut which, Platform platform) {
  // macOS 의 Control 키는 Qt::META(MetaModifier), ⌘ 는 ControlModifier 다. Shift+Tab 은
  // Key_Backtab 으로 온다 — 플랫폼마다 Tab 으로 적힌 것도 있어 둘 다 둔다. ⌘⇧] 도 배열에 따라
  // Shift 가 든 글자 `}`(Key_BraceRight)로 와서 둘 다 둔다
  const bool mac = platform == Platform::kMacOS;
  const Qt::KeyboardModifiers control = mac ? Qt::MetaModifier : Qt::ControlModifier;
  const Qt::KeyboardModifiers command = Qt::ControlModifier;  // Windows 는 Ctrl
  const Qt::KeyboardModifiers shift = Qt::ShiftModifier;
  const auto keys = [](Qt::KeyboardModifiers mods, Qt::Key key) {
    return QKeySequence(QKeyCombination(mods, key));
  };
  switch (which) {
    case Shortcut::kCloseTab:
      if (mac) return {keys(command, Qt::Key_W)};
      return {keys(command, Qt::Key_W), keys(command, Qt::Key_F4)};
    case Shortcut::kNextTab:
      if (mac) {
        return {keys(control, Qt::Key_Tab), keys(command | shift, Qt::Key_BracketRight),
                keys(command | shift, Qt::Key_BraceRight)};
      }
      return {keys(control, Qt::Key_Tab), keys(command, Qt::Key_PageDown)};
    case Shortcut::kPrevTab:
      if (mac) {
        return {keys(control | shift, Qt::Key_Backtab), keys(control | shift, Qt::Key_Tab),
                keys(command | shift, Qt::Key_BracketLeft),
                keys(command | shift, Qt::Key_BraceLeft)};
      }
      return {keys(control | shift, Qt::Key_Backtab), keys(control | shift, Qt::Key_Tab),
              keys(command, Qt::Key_PageUp)};
    default:
      return {shortcut(which, platform)};
  }
}

bool is_tab_navigation_key(const QKeySequence& keys, Platform platform) {
  if (keys.isEmpty()) return false;
  for (Shortcut which : {Shortcut::kCloseTab, Shortcut::kNextTab, Shortcut::kPrevTab,
                         Shortcut::kReopenClosedTab}) {
    for (const QKeySequence& candidate : shortcuts(which, platform)) {
      if (candidate.matches(keys) == QKeySequence::ExactMatch) return true;
    }
  }
  return false;
}

QString shortcut_text(const QKeySequence& keys) {
  return keys.toString(QKeySequence::NativeText);
}

}  // namespace onpdf::app::design

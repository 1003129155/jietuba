#pragma once
#include <QString>
#include <QStringList>

namespace jietuba {
QString get_app_data_dir();
QString get_log_dir();
// Where files the user may add are looked for: beside the program; in the data folder on macOS, whose signed
// application bundle takes none.
QString external_files_dir();
// The log folder is shared with the Python version (runtime_YYYYMMDD.log, crash.log,
// faulthandler.log); own names keep two running versions out of each other's files.
inline const QString RUNTIME_LOG_PREFIX = "runtime_cpp_";
inline const QString CRASH_LOG_NAME = "crash_cpp.log";
inline const QString FAULT_LOG_NAME = "faulthandler_cpp.log";
// Set only in the test executables (tests/test_sandbox.cpp). Defaults that would reach the
// user's settings, autostart entry or desktop go into this folder instead.
QString test_sandbox_dir();

// The platform the program is built for. Settings that mean something on only one of them are shown by this.
#ifdef Q_OS_MACOS
inline constexpr bool ON_MAC = true;
#else
inline constexpr bool ON_MAC = false;
#endif

// Every face the program names is named here. A missing face costs a search through all installed ones.
#ifdef Q_OS_MACOS
// The system font; the system picks the face for Chinese, Japanese and Korean text.
inline const QString CSS_FONT_FAMILY = R"(".AppleSystemUIFont", "PingFang SC")";
inline const QString CSS_FONT_FAMILY_UI = CSS_FONT_FAMILY;
// The stack of the application windows' controls.
inline const QString UI_FONT_STACK = CSS_FONT_FAMILY;
inline const QString DEFAULT_FONT_FAMILY = "PingFang SC";
inline const QString DEFAULT_UI_FONT_FAMILY = "PingFang SC";
inline const QStringList PAINTED_FONT_FAMILIES = {".AppleSystemUIFont", "PingFang SC"};
inline const QString MONO_FONT_STACK = "Menlo, Monaco";
// Appended to a style sheet's font list. Empty here: a generic name is looked up as a face, and there is none.
inline const QString CSS_SANS_FALLBACK, CSS_MENU_FALLBACKS;
inline const QStringList COMMON_TEXT_FONTS = {
    "PingFang SC", "Songti SC", "Helvetica Neue", "Arial", "Hiragino Sans", "Apple SD Gothic Neo", "PingFang TC", "Menlo",
};
inline const QString TEXT_FONT_ZH = "PingFang SC", TEXT_FONT_ZH_TW = "PingFang TC", TEXT_FONT_LATIN = "Helvetica Neue",
                     TEXT_FONT_JA = "Hiragino Sans", TEXT_FONT_KO = "Apple SD Gothic Neo";
// Faces for text set in one language, best first.
inline const QStringList ZH_HANT_FONTS = {"PingFang TC"}, ZH_HANS_FONTS = {"PingFang SC"}, JA_FONTS = {"Hiragino Sans"},
                         KO_FONTS = {"Apple SD Gothic Neo"}, LATIN_FONTS = {"Helvetica Neue", "Arial"};
#else
// font-family values for QSS (most widgets) and for system-level UI (tray and context menus).
inline const QString CSS_FONT_FAMILY = R"("Microsoft YaHei", "SimSun", Arial, sans-serif)";
inline const QString CSS_FONT_FAMILY_UI = R"("Microsoft YaHei UI", "Segoe UI", sans-serif)";
// The stack of the application windows' controls: Latin text in Segoe UI, CJK falls through to YaHei UI.
inline const QString UI_FONT_STACK = R"("Segoe UI Variable Text", "Segoe UI", "Microsoft YaHei UI", sans-serif)";
inline const QString DEFAULT_FONT_FAMILY = "Microsoft YaHei";
inline const QString DEFAULT_UI_FONT_FAMILY = "Microsoft YaHei UI";
// For QFont::setFamilies where text is painted by hand.
inline const QStringList PAINTED_FONT_FAMILIES = {"Microsoft YaHei", "SimSun", "Arial"};
inline const QString MONO_FONT_STACK = "Consolas, 'Courier New', monospace";
// Appended to a style sheet's font list.
inline const QString CSS_SANS_FALLBACK = ", sans-serif", CSS_MENU_FALLBACKS = R"(, "Yu Gothic UI", sans-serif)";
// Listed first in the font menus, ahead of every installed family.
inline const QStringList COMMON_TEXT_FONTS = {
    "Microsoft YaHei UI", "SimSun", "Segoe UI", "Arial", "Yu Gothic UI", "Meiryo", "Microsoft JhengHei UI", "PMingLiU",
};
inline const QString TEXT_FONT_ZH = "Microsoft YaHei UI", TEXT_FONT_ZH_TW = "Microsoft JhengHei UI", TEXT_FONT_LATIN = "Segoe UI",
                     TEXT_FONT_JA = "Yu Gothic UI", TEXT_FONT_KO;
// Faces for text set in one language, best first.
inline const QStringList ZH_HANT_FONTS = {"Microsoft JhengHei UI", "Microsoft JhengHei", "PMingLiU"},
                         ZH_HANS_FONTS = {"Microsoft YaHei UI", "Microsoft YaHei", "SimHei"},
                         JA_FONTS = {"Yu Gothic UI", "Meiryo UI", "Meiryo", "MS UI Gothic"}, KO_FONTS = {"Malgun Gothic", "Gulim"},
                         LATIN_FONTS = {"Segoe UI", "Arial"};
#endif

QString get_default_text_font_for_language(const QString *language_code = nullptr);
QString get_system_default_text_font_family();
QStringList get_common_text_fonts();
QString normalize_text_font_family(const QString &font_family, const QString *language_code = nullptr);

inline const QString PROJECT_GITHUB_URL = "https://github.com/1003129155/jietuba";
inline const QString PROJECT_RELEASES_LATEST_URL = PROJECT_GITHUB_URL + "/releases/latest";
inline const QString PROJECT_LATEST_RELEASE_API_URL = "https://api.github.com/repos/1003129155/jietuba/releases/latest";
}

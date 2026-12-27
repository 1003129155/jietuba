#pragma once
#include <QString>

namespace jietuba {
// Where the settings file lives: the settings.ini beside the program when there is one, else
// %APPDATA%\Jietuba\settings.ini. Settings bound to this computer stay in the registry
// (SettingsStore), and the clipboard history keeps its default in %APPDATA%\pyclipboard
// (ClipboardManager), so neither moves with the file. Logs and caches stay in
// %LOCALAPPDATA%\Jietuba (get_app_data_dir). On macOS both stand for ~/Library/Application Support.
struct DataLocation {
    QString dir;
    bool beside_program = false;
    QString settings_file() const;
};
// Whether the settings file can be kept beside the program; a signed application bundle takes no files.
#ifdef Q_OS_WIN
inline constexpr bool GREEN_MODE_AVAILABLE = true;
#else
inline constexpr bool GREEN_MODE_AVAILABLE = false;
#endif
// The clipboard window's geometry, a group of the settings file.
inline const QString CLIPBOARD_WINDOW_SETTINGS_GROUP = "clipboard_window";

DataLocation resolve_data_location(const QString &program_dir, const QString &roaming_dir);
// This process's, fixed by the first call until the settings file moves (set_data_location).
// Inside the test sandbox it is never the test program's folder.
const DataLocation &data_location();
void set_data_location(const DataLocation &location);
// The folder of this program's executable.
QString program_dir();
// %APPDATA%; ~/Library/Application Support on macOS.
QString roaming_app_data_dir();
}

#pragma once
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVersionNumber>
#include <QtGlobal>
#include <Qt>
#include <functional>
#include <optional>
#include <utility>

class QDialog;
class QWidget;

namespace jietuba {
// Memory
void trim_working_set();
// While predicate returns true (e.g. a capture is in progress) a due trim is postponed.
void set_trim_busy_check(std::function<bool()> predicate);
// Debounced: only the last request within delay_ms runs.
void request_trim_working_set(int delay_ms = 1500);
// Replaces what a due trim runs; empty restores trim_working_set.
void set_trim_for_test(std::function<void()> trim);

// DPI: must run before QApplication is created.
void set_dpi_awareness();
// Effective DPI of the primary display. Qt's own scaling is disabled, so
// QScreen::logicalDotsPerInch() is always 96 and cannot be used for this.
double get_system_dpi(double fallback = 96.0);

// Taskbar grouping; must run before QApplication is created.
void set_app_user_model_id(const QString &app_id = "jietuba.app");
// The Start menu shortcut carrying app_id, from which Windows takes the name and icon in the header
// of a desktop program's notifications (otherwise the bare ID and no icon). Creates or repoints the
// shortcut named name in folder, and removes the program's shortcuts under other_names (an earlier
// language); a shortcut there without app_id is left alone.
void ensure_start_menu_shortcut(const QString &folder, const QString &name, const QStringList &other_names, const QString &program,
                                const QString &app_id = "jietuba.app");
// The AppUserModelID a shortcut carries; empty when it has none or cannot be read.
QString shortcut_app_id(const QString &path);
// A one-line notification on the application's tray icon, with no title and no large icon (Qt adds
// one to every message). False when the icon's window is not found.
bool show_one_line_tray_message(const QString &text, int timeout_ms = 10000);

// Processes. PIDs are recycled, so (creation time, image name) identifies a process.
constexpr unsigned PROCESS_TERMINATE = 0x0001;
constexpr unsigned PROCESS_QUERY_LIMITED_INFORMATION = 0x1000;
std::optional<std::pair<quint64, QString>> get_process_identity(qint64 pid);
// Does not check identity; callers must confirm it with get_process_identity first.
bool terminate_process_by_pid(qint64 pid);

// Files and folders copied into folder by Windows' own copy engine, the one the file manager uses: its progress
// window can cancel, and a name already taken gets a new one. Sources that no longer exist are left out. Runs on a
// worker thread, the existence checks too, since a path on a disconnected drive can take seconds to answer. done runs
// on the main thread: whether everything that existed was copied, and the sources that were missing.
void copy_into_folder(const QStringList &sources, const QString &folder, std::function<void(bool, const QStringList &)> done = {});
// Replaces the copy engine, called on the worker thread; empty restores it.
void set_copy_into_folder_for_test(std::function<bool(const QStringList &, const QString &)> copy);

// Executables Windows' game bar has recognized as games, from HKCU\System\GameConfigStore. The key is
// undocumented: missing or changed, the list is empty. children_key is the HKCU path of the entries,
// for tests; empty is Windows' own.
QStringList recognized_game_executables(const QString &children_key = {});
// A game holds the foreground: a recognized game, windowed or not, or any program in exclusive full
// screen. Full-screen video and browsers report the same "busy" state as borderless games, hence the list.
bool is_game_in_foreground();
// macOS: whether an LSApplicationCategoryType names games, and whether a window leaves nothing of a screen
// uncovered below the camera housing, top_inset high.
bool is_game_category(const QString &category);
bool covers_screen_area(const QRectF &window, const QRectF &screen, double top_inset);

// Capture exclusion (Windows 10 2004+): the window stays visible but is absent from screenshots.
// Fails on earlier versions, where the window then shows in captures as before.
constexpr unsigned WDA_NONE = 0x00000000;
constexpr unsigned WDA_EXCLUDEFROMCAPTURE = 0x00000011;
bool set_window_exclude_from_capture(quintptr hwnd, bool exclude);

// Gives every window the behaviour the program expects of its kind where Qt's own differs: on macOS tool
// windows hide while another application is in front, and topmost ones stay below the menu bar and the Dock.
// Call once, right after QApplication is created.
void install_window_behavior();

// A widget property: while a top-level window carrying it is shown, macOS lists the program in the Dock and the
// app switcher; otherwise it lives in the menu bar alone. Set before the window shows. Windows ignores it.
inline constexpr char SHOWS_DOCK_ICON[] = "_jietuba_shows_dock_icon";

// A widget property: whether macOS lets the edges of this frameless top-level window be dragged; without it they
// are ordinary content. Set before the window shows. Windows ignores it.
inline constexpr char RESIZES_BY_EDGES[] = "_jietuba_resizes_by_edges";

// Marks a topmost window that covers the screen for a capture. Topmost windows already cover everything on
// Windows; macOS keeps open menus above them. Call before the window shows.
void set_covers_screen(QWidget &window);

// Showing the window leaves the application in front, and its keys, as they are, as for the controls beside a
// page being scrolled. On macOS it brings the whole program forward otherwise; Windows has no such step and is
// left alone. Call before the window shows.
void set_shows_in_place(QWidget &window);
// Clicking the window leaves the application in front too, as for the controls beside a page being recorded, but
// the keys come to the window; with a focus policy they do so once it shows. Includes set_shows_in_place. Call
// after setting the window flags and the focus policy.
void set_keeps_front(QWidget &window);
// The keys that such a window has taken go back to the application in front; nothing on Windows, where the click
// has brought the program itself to the front.
void give_keys_back();
// A tool window that takes the keys when shown while the application in front stays in front; nothing
// on Windows. Call before the window shows.
void set_keyboard_panel(QWidget &window);
// Call before a file dialog shows. On macOS the keys go to the application in front, and the system's open and
// save panels do not bring the program there. Over a window that shows in place, or none, the front goes back
// when the dialog closes.
void come_forward_for(QDialog &dialog);
// For a topmost window that belongs above the program's other ones, as a toolbar over the layer drawn on. macOS puts
// a clicked window in front of all of its level after the click is handled, so the window gets a level above; on
// Windows raising it again is enough and this does nothing. Call after setting the window flags, before it shows.
void set_above_topmost(QWidget &window);
// raise() for such a window; the widget's own brings the program forward on macOS.
void raise_in_place(QWidget &window);

// The thread's current cursor, which Windows paints the moment one of its windows next appears under
// the mouse. It stays at the last cursor the thread set, so a new window flashes that one for a frame
// (a tool's cursor from the capture before). Only arrow, cross and blank map to a system cursor.
void set_thread_cursor(Qt::CursorShape shape);

// Activates a visible window although another program is in front; false when Windows refused.
bool bring_forward(QWidget *window);

// Changes only the z-order band; toggling WindowStaysOnTopHint would make Qt
// recreate the native window and lose its state.
bool set_window_topmost(quintptr hwnd, bool topmost);

// Sets the owner (0 for none) at once; Qt applies a transient parent only when a window shows.
// An owned window stays above its owner and is destroyed with it.
bool set_window_owner(quintptr hwnd, quintptr owner);

// Clicks and wheel pass through to the window below. Only for layered windows;
// Qt recomputes extended styles when window flags change, so call again afterwards.
bool set_window_click_through(quintptr hwnd, bool enabled);

// Blocks until the desktop has composed the changes made so far, so a capture taken next shows them.
void wait_for_composition();

// Windows 11 corner preference. Without rounding the system shadow goes too.
// DEFAULT does not restore rounding after DONOTROUND, so ROUND is set explicitly.
constexpr int DWMWA_WINDOW_CORNER_PREFERENCE = 33;
constexpr int DWMWCP_DONOTROUND = 1;
constexpr int DWMWCP_ROUND = 2;
bool supports_window_corner_preference();
bool set_window_rounded_corners(quintptr hwnd, bool rounded);
// Takes away the shadow and the corners the system adds, both of which show in captures of what lies beside
// the window. The system adds them again on every show, so call it after the window is shown.
bool drop_window_shadow(quintptr hwnd);
// Turns off the border, rounded corners and shadow DWM adds to a frameless window. Windows 11 sets them
// again on every show, so call it after the window is shown.
void disable_native_frame(quintptr hwnd);

long long get_last_error();
// The HKCU Run entry starting this program at sign-in. Shared with the Python version, like
// the autostart_enabled setting: whichever version last turned it on starts at sign-in.
inline const QString AUTOSTART_APP_NAME = "Jietuba";
inline constexpr wchar_t AUTOSTART_REG_KEY[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run";
bool get_autostart();
// The program the Run entry starts; nullopt without one.
std::optional<QString> get_autostart_program();
// The Run entry's command for program: quoted, so a path with spaces is not read as a shorter
// program followed by arguments.
QString autostart_command(const QString &program);
// The program a Run entry's command starts, quoted or not.
QString autostart_program_of(const QString &command);
// The file version (four numbers) in the executable's version resource; nullopt when the file is
// missing or carries none.
std::optional<QVersionNumber> file_version(const QString &path);
// Writes or removes the Run entry; failures are logged.
void set_autostart(bool enabled);
// Task Manager's Startup apps switch is kept apart from the Run entry, under this key and the
// same value name. Its first byte is odd while the entry is disabled; no value means enabled.
inline constexpr wchar_t STARTUP_APPROVED_REG_KEY[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
bool startup_approved_disabled(const wchar_t *approved_key, const QString &name);
// The Run entry exists but Windows will not start it.
bool autostart_disabled_by_system();
// Tests stand in for Task Manager's switch; nullopt goes back to reading it.
void set_autostart_disabled_by_system_for_test(std::optional<bool> disabled);
}

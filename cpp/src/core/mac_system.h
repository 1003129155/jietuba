#pragma once
#include <QByteArray>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

class QObject;

// macOS services Qt has no equivalent of. Implemented in mac_system.mm.
namespace jietuba::mac {
// Selects the files in Finder.
void reveal_in_finder(const QStringList &paths);
// Copies files and folders into folder, giving a taken name a number; false when one could not be copied.
bool copy_into_folder(const QStringList &sources, const QString &folder);

// Plays the sound without waiting for it, cutting off the one playing. Any thread.
void play_sound(const QByteArray &wave);

enum class LoginItem { Off, On, NeedsApproval, Unavailable };
// The system's "open at login" entry of this application. Each call may wait long on the system.
LoginItem login_item();
// When the user's approval is still needed, opens the system's page of login items.
LoginItem register_login_item();
LoginItem unregister_login_item();

// The application in front, when it is another one.
struct FrontApplication {
    // LSApplicationCategoryType of its Info.plist.
    QString category;
    // Its windows on screen and the screens, in the window server's coordinates.
    QList<QRectF> windows;
    QList<QRectF> screens;
    // How much of the top of each screen the camera housing takes.
    QList<double> top_insets;
};
std::optional<FrontApplication> other_front_application();

// Keeps the system from slowing down the timers of a program without a window in front; hotkeys and pasting wait on
// them. The computer still goes to sleep as usual.
void stay_responsive();
// Command line arguments are read by the program alone; AppKit otherwise opens those that name files.
void keep_arguments_out_of_open_events();
// Files opened with the program from outside (Finder, "open"), and the application opened again while it runs.
void watch_open_requests(QObject *parent, std::function<void(const QString &)> open_file, std::function<void()> reopen);

// A named message port other processes of this user reach this one through. The name goes with the
// process, however it ends. receive runs on the main thread.
void *open_port(const QString &name, std::function<bool(const QByteArray &)> receive);
void close_port(void *port);
enum class PortSend { NoPort, Failed, Delivered };
PortSend send_to_port(const QString &name, const QByteArray &payload, unsigned timeout_ms);

// Where words begin and end, split with the system's dictionaries.
QList<int> word_boundaries(const QString &text);

// Appends the signal, thread and call stack of a native crash to the file, then lets the system handle it.
void install_signal_handlers(const QString &log_file);
}

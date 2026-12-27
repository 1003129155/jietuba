#include "clipboard/controllers/foreground_tracker.h"
#include "core/input_hub.h"
#include "core/logger.h"
#include <QCoreApplication>
#include <QSet>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "core/mac_front_app.h"
#endif

namespace jietuba::clipboard {
namespace {
const QSet<QString> &shell_classes() {
#ifdef Q_OS_WIN
    static const QSet<QString> classes{"Shell_TrayWnd", "NotifyIconOverflowWindow", "TrayNotifyWnd", "Progman", "WorkerW"};
#else
    static const QSet<QString> classes{"com.apple.dock", "com.apple.loginwindow", "com.apple.systemuiserver", "com.apple.controlcenter",
                                       "com.apple.notificationcenterui"};
#endif
    return classes;
}

const QString WATCHER = "clipboard";
}

#ifdef Q_OS_WIN
namespace {
HWND as_hwnd(Hwnd hwnd) { return reinterpret_cast<HWND>(hwnd); }
}

Hwnd get_foreground_hwnd() { return reinterpret_cast<Hwnd>(GetForegroundWindow()); }

bool is_alive(Hwnd hwnd) { return hwnd && IsWindow(as_hwnd(hwnd)) && IsWindowVisible(as_hwnd(hwnd)); }

std::optional<quint32> get_window_pid(Hwnd hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(as_hwnd(hwnd), &pid);
    if (!pid) return std::nullopt;
    return pid;
}

QString get_window_class(Hwnd hwnd) {
    wchar_t buffer[256] = {};
    const int length = GetClassNameW(as_hwnd(hwnd), buffer, 256);
    if (length <= 0) return {};
    return QString::fromWCharArray(buffer, length);
}

bool can_take_focus(Hwnd hwnd) { return !(GetWindowLongW(as_hwnd(hwnd), GWL_EXSTYLE) & WS_EX_NOACTIVATE); }

quint32 get_current_pid() { return GetCurrentProcessId(); }
#else
Hwnd get_foreground_hwnd() { return mac::front_application(); }

bool is_alive(Hwnd hwnd) { return mac::application_alive(hwnd); }

std::optional<quint32> get_window_pid(Hwnd hwnd) {
    if (!hwnd) return std::nullopt;
    return static_cast<quint32>(hwnd);
}

// The bundle identifier stands for the window class.
QString get_window_class(Hwnd hwnd) { return mac::application_bundle_id(hwnd); }

bool can_take_focus(Hwnd hwnd) { return mac::application_takes_keys(hwnd); }

quint32 get_current_pid() { return static_cast<quint32>(QCoreApplication::applicationPid()); }
#endif

bool is_shell_window(Hwnd hwnd) { return shell_classes().contains(get_window_class(hwnd)); }

Hwnd ForegroundWindowTracker::target_hwnd() const { return is_alive(target_hwnd_) ? target_hwnd_ : 0; }

void ForegroundWindowTracker::start() {
    sample();
    if (watching_) return;
#ifdef Q_OS_WIN
    auto *hub = input_hub();
    connection_ = connect(hub, &InputHub::foreground, this, [this](quintptr hwnd) { on_foreground(hwnd); }, Qt::QueuedConnection);
    hub->native->watch_foreground(WATCHER);
#else
    observation_ = mac::watch_front_application([this](quintptr pid) { on_foreground(pid); });
#endif
    watching_ = true;
}

void ForegroundWindowTracker::stop() {
    if (!watching_) return;
    watching_ = false;
#ifdef Q_OS_WIN
    if (auto *hub = existing_input_hub()) hub->native->unwatch_foreground(WATCHER);
    disconnect(connection_);
#else
    observation_.reset();
#endif
}

bool ForegroundWindowTracker::sample() { return consider(get_foreground_hwnd()); }

void ForegroundWindowTracker::on_foreground(Hwnd hwnd) {
    // Switches delivered after stop no longer count.
    if (watching_) consider(hwnd);
}

bool ForegroundWindowTracker::consider(Hwnd hwnd) {
    if (!eligible(hwnd)) return false;
    if (hwnd == target_hwnd_) return false;
    target_hwnd_ = hwnd;
    log_debug(T("粘贴目标更新为 {hwnd} ({cls})", {{"hwnd", static_cast<qulonglong>(hwnd)}, {"cls", get_window_class(hwnd)}}), "Clipboard");
    return true;
}

bool ForegroundWindowTracker::eligible(Hwnd hwnd) const {
    if (!is_alive(hwnd)) return false;
    if (!can_take_focus(hwnd)) return false;
    if (is_shell_window(hwnd)) return false;
    return !is_excluded_ || !is_excluded_(hwnd);
}
}

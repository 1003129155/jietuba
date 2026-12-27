#include "clipboard/controllers/paste_keystroke.h"
#include "core/input_engine.h"
#include "core/logger.h"
#include <QDeadlineTimer>
#include <QTimer>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <imm.h>
#else
#include "core/mac_front_app.h"
#include "core/permissions.h"
#endif

namespace jietuba::clipboard {
namespace {
#ifdef Q_OS_WIN
// About 200 ms in all. A window that still refuses activation (an elevated one, say)
// is not going to accept it; paste into the current focus instead of waiting longer.
constexpr int ACTIVATE_RETRY_MS = 20;
constexpr int ACTIVATE_MAX_ATTEMPTS = 10;
// Counted from when the target is in front: it may still be restoring its focus, and other programs are still
// reading the clipboard just written. A target that opens the clipboard while they hold it pastes nothing.
constexpr int SETTLE_MS = 150;
// Events sent in one burst can reach the target before it has seen Ctrl go down, and it types a bare v.
constexpr int KEY_GAP_MS = 10;
constexpr BYTE MODIFIER_KEYS[] = {VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN};
constexpr std::pair<BYTE, bool> CTRL_V_EVENTS[] = {{VK_CONTROL, false}, {'V', false}, {'V', true}, {VK_CONTROL, true}};
// WM_IME_CONTROL requests, from the input method SDK's ime.h.
constexpr WPARAM IME_GET_OPEN_STATUS = 0x0005;
constexpr WPARAM IME_SET_OPEN_STATUS = 0x0006;
#else
constexpr int ACTIVATE_RETRY_MS = 20;
constexpr int ACTIVATE_MAX_ATTEMPTS = 25;
// Bounds the whole activation: asking a program that does not respond holds the main thread.
constexpr int ACTIVATE_LIMIT_MS = 1000;
// Counted from when the target is in front: it may still be taking the keys back.
constexpr int SETTLE_MS = 100;
// Held modifiers would turn the shortcut into another one; after this long the paste goes anyway.
constexpr int RELEASE_POLL_MS = 10;
constexpr int RELEASE_LIMIT_MS = 1000;
#endif

std::function<void(Hwnd, bool)> &test_handler() {
    static std::function<void(Hwnd, bool)> handler;
    return handler;
}

std::function<void(unsigned char, bool)> &key_sender() {
    static std::function<void(unsigned char, bool)> sender;
    return sender;
}

#ifdef Q_OS_WIN
void send_key(BYTE vk, bool up) {
    if (key_sender()) key_sender()(vk, up);
    else keybd_event(vk, 0, up ? KEYEVENTF_KEYUP : 0, input::OWN_KEYS);
}

void send_ctrl_v_from(size_t index) {
    send_key(CTRL_V_EVENTS[index].first, CTRL_V_EVENTS[index].second);
    if (index + 1 < std::size(CTRL_V_EVENTS)) QTimer::singleShot(KEY_GAP_MS, [index] { send_ctrl_v_from(index + 1); });
}

bool foreground_is_own_process() {
    const Hwnd hwnd = get_foreground_hwnd();
    if (!hwnd) return false;
    return get_window_pid(hwnd) == get_current_pid();
}

void activate_then_paste(Hwnd hwnd, int attempt, bool kept_focus) {
    if (get_foreground_hwnd() == hwnd) {
        if (kept_focus) end_composition(hwnd);
        press_paste_keys();
        return;
    }
    if (attempt >= ACTIVATE_MAX_ATTEMPTS) {
        // Not sent blindly while this process is still in front: this app's own shortcut handlers would take the keys.
        if (foreground_is_own_process()) {
            log_debug(T("目标窗口 {hwnd} 未切到前台，放弃本次补按键", {{"hwnd", static_cast<qulonglong>(hwnd)}}), "Clipboard");
            return;
        }
        log_debug(T("目标窗口 {hwnd} 未切到前台，按当前焦点粘贴", {{"hwnd", static_cast<qulonglong>(hwnd)}}), "Clipboard");
        press_paste_keys();
        return;
    }
    set_foreground_window(hwnd);
    QTimer::singleShot(ACTIVATE_RETRY_MS, [hwnd, attempt, kept_focus] { activate_then_paste(hwnd, attempt + 1, kept_focus); });
}
#else
void post_when_released(QDeadlineTimer deadline) {
    if (mac::modifiers_held() && !deadline.hasExpired()) {
        QTimer::singleShot(RELEASE_POLL_MS, [deadline] { post_when_released(deadline); });
        return;
    }
    if (!mac::post_command_key(u'v')) log_warning(T("发送粘贴按键失败"), "Clipboard");
}

bool foreground_is_own_process() { return get_foreground_hwnd() == get_current_pid(); }

void activate_then_paste(Hwnd hwnd, int attempt, QDeadlineTimer deadline) {
    if (get_foreground_hwnd() == hwnd) {
        press_paste_keys();
        return;
    }
    if (attempt >= ACTIVATE_MAX_ATTEMPTS || deadline.hasExpired()) {
        if (foreground_is_own_process()) {
            log_debug(T("目标窗口 {hwnd} 未切到前台，放弃本次补按键", {{"hwnd", static_cast<qulonglong>(hwnd)}}), "Clipboard");
            return;
        }
        log_debug(T("目标窗口 {hwnd} 未切到前台，按当前焦点粘贴", {{"hwnd", static_cast<qulonglong>(hwnd)}}), "Clipboard");
        press_paste_keys();
        return;
    }
    set_foreground_window(hwnd);
    QTimer::singleShot(ACTIVATE_RETRY_MS, [hwnd, attempt, deadline] { activate_then_paste(hwnd, attempt + 1, deadline); });
}
#endif
}

#ifdef Q_OS_WIN
bool set_foreground_window(Hwnd target) {
    if (!target) return false;
    const auto hwnd = reinterpret_cast<HWND>(target);
    // SetForegroundWindow does not restore a minimized window, so the keys would go nowhere.
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    const DWORD current_thread = GetCurrentThreadId();
    const DWORD target_thread = GetWindowThreadProcessId(hwnd, nullptr);
    // Attaching to the target's input queue lifts the foreground lock; the queues share
    // focus state while attached, so detach right after.
    const bool attached = target_thread && target_thread != current_thread && AttachThreadInput(current_thread, target_thread, TRUE);
    BringWindowToTop(hwnd);
    const bool result = SetForegroundWindow(hwnd);
    if (attached) AttachThreadInput(current_thread, target_thread, FALSE);
    return result;
}

void end_composition(Hwnd target) {
    const HWND ime = ImmGetDefaultIMEWnd(reinterpret_cast<HWND>(target));
    if (!ime) return;
    // Closing the input method and opening it again drops the composition; the conversion mode stays as it was.
    constexpr UINT TIMEOUT_MS = 200;
    DWORD_PTR open = 0;
    if (!SendMessageTimeoutW(ime, WM_IME_CONTROL, IME_GET_OPEN_STATUS, 0, SMTO_ABORTIFHUNG, TIMEOUT_MS, &open) || !open) return;
    SendMessageTimeoutW(ime, WM_IME_CONTROL, IME_SET_OPEN_STATUS, FALSE, SMTO_ABORTIFHUNG, TIMEOUT_MS, nullptr);
    SendMessageTimeoutW(ime, WM_IME_CONTROL, IME_SET_OPEN_STATUS, TRUE, SMTO_ABORTIFHUNG, TIMEOUT_MS, nullptr);
}

void release_modifiers() {
    for (BYTE vk : MODIFIER_KEYS)
        if (GetAsyncKeyState(vk) & 0x8000) send_key(vk, true);
}

void send_ctrl_v() { send_ctrl_v_from(0); }

void press_paste_keys() {
    QTimer::singleShot(SETTLE_MS, [] {
        release_modifiers();
        send_ctrl_v();
    });
}

void paste_to_target(Hwnd hwnd, bool kept_focus) {
    if (test_handler()) {
        test_handler()(hwnd, kept_focus);
        return;
    }
    if (!hwnd) {
        if (!foreground_is_own_process()) press_paste_keys();
        return;
    }
    activate_then_paste(hwnd, 0, kept_focus);
}
#else
bool set_foreground_window(Hwnd hwnd) { return mac::activate_application(hwnd); }

// The picker takes the keys while it is up, and the system ends the program's composition then.
void end_composition(Hwnd) {}

// Held keys cannot be released for the user; the paste waits for them instead.
void release_modifiers() {}

void send_ctrl_v() { post_when_released(QDeadlineTimer(RELEASE_LIMIT_MS)); }

void press_paste_keys() { QTimer::singleShot(SETTLE_MS, [] { send_ctrl_v(); }); }

void paste_to_target(Hwnd hwnd, bool kept_focus) {
    if (test_handler()) {
        test_handler()(hwnd, kept_focus);
        return;
    }
    if (!permissions::ensure(permissions::Kind::Accessibility)) return;
    // A picker left open would take the keys itself.
    mac::yield_keys();
    if (!hwnd) {
        if (!foreground_is_own_process()) press_paste_keys();
        return;
    }
    activate_then_paste(hwnd, 0, QDeadlineTimer(ACTIVATE_LIMIT_MS));
}
#endif

void set_paste_to_target_for_test(std::function<void(Hwnd, bool)> handler) { test_handler() = std::move(handler); }

void set_key_sender_for_test(std::function<void(unsigned char, bool)> sender) { key_sender() = std::move(sender); }
}

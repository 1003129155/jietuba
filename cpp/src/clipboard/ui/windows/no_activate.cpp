#include "clipboard/ui/windows/no_activate.h"
#include "clipboard/controllers/foreground_tracker.h"
#include <QChar>
#include <QCoreApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <vector>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace jietuba::clipboard::no_activate {
namespace {
std::function<std::optional<quintptr>()> &focus_host_probe() {
    static std::function<std::optional<quintptr>()> probe;
    return probe;
}

#ifdef Q_OS_WIN
struct NamedKey {
    quint32 vk;
    int key;
    bool keypad;
};

constexpr NamedKey NAMED_KEYS[] = {
    {VK_BACK, Qt::Key_Backspace, false}, {VK_TAB, Qt::Key_Tab, false}, {VK_RETURN, Qt::Key_Return, false},
    {VK_ESCAPE, Qt::Key_Escape, false}, {VK_SPACE, Qt::Key_Space, false}, {VK_PRIOR, Qt::Key_PageUp, false},
    {VK_NEXT, Qt::Key_PageDown, false}, {VK_END, Qt::Key_End, false}, {VK_HOME, Qt::Key_Home, false},
    {VK_LEFT, Qt::Key_Left, false}, {VK_UP, Qt::Key_Up, false}, {VK_RIGHT, Qt::Key_Right, false},
    {VK_DOWN, Qt::Key_Down, false}, {VK_INSERT, Qt::Key_Insert, false}, {VK_DELETE, Qt::Key_Delete, false},
    {VK_MULTIPLY, Qt::Key_Asterisk, true}, {VK_ADD, Qt::Key_Plus, true}, {VK_SUBTRACT, Qt::Key_Minus, true},
    {VK_DECIMAL, Qt::Key_Period, true}, {VK_DIVIDE, Qt::Key_Slash, true},
};

bool is_punctuation_key(quint32 vk) { return (vk >= VK_OEM_1 && vk <= VK_OEM_3) || (vk >= VK_OEM_4 && vk <= VK_OEM_8) || vk == VK_OEM_102; }

// Everything that types or moves a cursor; function, media and lock keys stay with the program in front.
const std::vector<quint32> &typing_keys() {
    static const std::vector<quint32> keys = [] {
        std::vector<quint32> list;
        for (const NamedKey &named : NAMED_KEYS) list.push_back(named.vk);
        for (quint32 vk = 'A'; vk <= 'Z'; ++vk) list.push_back(vk);
        for (quint32 vk = '0'; vk <= '9'; ++vk) list.push_back(vk);
        for (quint32 vk = VK_NUMPAD0; vk <= VK_NUMPAD9; ++vk) list.push_back(vk);
        for (quint32 vk = VK_OEM_1; vk <= VK_OEM_102; ++vk)
            if (is_punctuation_key(vk)) list.push_back(vk);
        return list;
    }();
    return keys;
}

std::optional<quint32> virtual_key(int key) {
    if (key >= Qt::Key_A && key <= Qt::Key_Z) return 'A' + (key - Qt::Key_A);
    if (key >= Qt::Key_0 && key <= Qt::Key_9) return '0' + (key - Qt::Key_0);
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return VK_F1 + (key - Qt::Key_F1);
    if (key == Qt::Key_Backtab) return VK_TAB;
    if (key == Qt::Key_Enter) return VK_RETURN;
    for (const NamedKey &named : NAMED_KEYS)
        if (named.key == key && !named.keypad) return named.vk;
    return std::nullopt;
}

QStringList modifier_names(Qt::KeyboardModifiers modifiers) {
    QStringList names;
    if (modifiers & Qt::ControlModifier) names << "ctrl";
    if (modifiers & Qt::ShiftModifier) names << "shift";
    if (modifiers & Qt::AltModifier) names << "alt";
    if (modifiers & Qt::MetaModifier) names << "win";
    return names;
}

// The layout of the program in front decides what a key types.
HKL foreground_layout() { return GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr)); }

QString typed_text(quint32 vk, bool shift, HKL layout) {
    BYTE state[256] = {};
    if (shift) state[VK_SHIFT] = 0x80;
    state[VK_CAPITAL] = GetKeyState(VK_CAPITAL) & 1;
    wchar_t buffer[8] = {};
    // Flag 4 leaves the keyboard state alone, so a dead key typed in the program in front is not consumed.
    const int count = ToUnicodeEx(vk, MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, layout), state, buffer, 8, 0x4, layout);
    return count > 0 ? QString::fromWCharArray(buffer, count) : QString();
}

std::optional<DWORD> integrity_level(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return std::nullopt;
    std::optional<DWORD> level;
    DWORD size = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    if (size && GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), size, &size)) {
        const PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(buffer.data())->Label.Sid;
        level = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    }
    CloseHandle(token);
    return level;
}

// A program whose rights cannot be read is taken as higher: its keys may never reach the hook.
bool runs_higher(DWORD pid) {
    const auto own = integrity_level(GetCurrentProcess());
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return true;
    const auto other = integrity_level(process);
    CloseHandle(process);
    return !own || !other || *other > *own;
}
#endif
}

std::optional<quintptr> focus_host() {
    if (focus_host_probe()) return focus_host_probe()();
#ifdef Q_OS_WIN
    const HWND hwnd = GetForegroundWindow();
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId() || runs_higher(pid)) return std::nullopt;
    // Only a window pastes go to keeps the focus, as the paste target tracker decides.
    const auto host = reinterpret_cast<quintptr>(hwnd);
    if (is_shell_window(host) || !can_take_focus(host)) return std::nullopt;
    return host;
#else
    return std::nullopt;
#endif
}

void set_focus_host_for_test(std::function<std::optional<quintptr>()> probe) { focus_host_probe() = std::move(probe); }

bool is_own_window(quintptr hwnd) { return hwnd && get_window_pid(hwnd) == get_current_pid(); }

#ifdef Q_OS_WIN
void set_style(QWidget *window, bool on) {
    if (QGuiApplication::platformName() != QLatin1String("windows")) return;
    const auto hwnd = reinterpret_cast<HWND>(window->winId());
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR wanted = on ? style | WS_EX_NOACTIVATE : style & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE);
    if (wanted == style) return;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, wanted);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

bool bring_forward(QWidget *window) {
    if (QGuiApplication::platformName() != QLatin1String("windows")) return false;
    const auto hwnd = reinterpret_cast<HWND>(window->winId());
    // The keys that asked for it went to the hook, not to this program, so the foreground lock applies;
    // sharing the input state of the program in front lifts it.
    const DWORD current_thread = GetCurrentThreadId();
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const bool attached = foreground_thread && foreground_thread != current_thread && AttachThreadInput(current_thread, foreground_thread, TRUE);
    BringWindowToTop(hwnd);
    const bool result = SetForegroundWindow(hwnd);
    if (attached) AttachThreadInput(current_thread, foreground_thread, FALSE);
    return result;
}

std::vector<std::pair<QStringList, quint32>> claimed_keys(const QList<KeyBinding> &bindings) {
    std::vector<std::pair<QStringList, quint32>> keys;
    for (quint32 vk : typing_keys()) {
        keys.emplace_back(QStringList(), vk);
        keys.emplace_back(QStringList{"shift"}, vk);
    }
    for (const auto &[key, modifiers] : bindings) {
        const auto vk = virtual_key(key);
        if (!vk) continue;
        std::pair<QStringList, quint32> claim(modifier_names(modifiers), *vk);
        if (std::find(keys.begin(), keys.end(), claim) == keys.end()) keys.push_back(std::move(claim));
    }
    return keys;
}

std::unique_ptr<QKeyEvent> key_event(quint32 vk, bool pressed, const QStringList &modifiers, bool repeat) {
    Qt::KeyboardModifiers mods;
    if (modifiers.contains("ctrl")) mods |= Qt::ControlModifier;
    if (modifiers.contains("shift")) mods |= Qt::ShiftModifier;
    if (modifiers.contains("alt")) mods |= Qt::AltModifier;
    if (modifiers.contains("win")) mods |= Qt::MetaModifier;
    const HKL layout = foreground_layout();
    int key = Qt::Key_unknown;
    if (vk >= 'A' && vk <= 'Z') key = Qt::Key_A + static_cast<int>(vk - 'A');
    else if (vk >= '0' && vk <= '9') key = Qt::Key_0 + static_cast<int>(vk - '0');
    else if (vk >= VK_F1 && vk <= VK_F24) key = Qt::Key_F1 + static_cast<int>(vk - VK_F1);
    else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        key = Qt::Key_0 + static_cast<int>(vk - VK_NUMPAD0);
        mods |= Qt::KeypadModifier;
    } else if (const auto *named = std::find_if(std::begin(NAMED_KEYS), std::end(NAMED_KEYS), [vk](const NamedKey &k) { return k.vk == vk; });
               named != std::end(NAMED_KEYS)) {
        key = named->key;
        if (named->keypad) mods |= Qt::KeypadModifier;
    } else if (is_punctuation_key(vk)) {
        // The unshifted character names the key, as Qt does; the high bit marks a dead key.
        const UINT character = MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout) & 0x7FFF;
        if (character) key = QChar(static_cast<char16_t>(character)).toUpper().unicode();
    }
    if (key == Qt::Key_unknown) return nullptr;
    if (key == Qt::Key_Tab && (mods & Qt::ShiftModifier)) key = Qt::Key_Backtab;
    const bool typing = !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
    const QString text = typing ? typed_text(vk, mods & Qt::ShiftModifier, layout) : QString();
    // As Qt does, a typed digit or punctuation key is named by its character: Shift+1 is Key_Exclam on a US layout.
    if (text.size() == 1 && text.at(0).isPrint() && ((vk >= '0' && vk <= '9') || is_punctuation_key(vk))) key = text.at(0).toUpper().unicode();
    return std::make_unique<QKeyEvent>(pressed ? QEvent::KeyPress : QEvent::KeyRelease, key, mods, text, repeat);
}

bool is_mouse_activate(const QByteArray &event_type, void *message) {
    return event_type == "windows_generic_MSG" && message && static_cast<const MSG *>(message)->message == WM_MOUSEACTIVATE;
}

qintptr mouse_activate_result() { return MA_NOACTIVATE; }
#else
// focus_host() finds no window here, so the clipboard window always takes the focus and none of these is reached.
void set_style(QWidget *, bool) {}

bool bring_forward(QWidget *) { return false; }

std::vector<std::pair<QStringList, quint32>> claimed_keys(const QList<KeyBinding> &) { return {}; }

std::unique_ptr<QKeyEvent> key_event(quint32, bool, const QStringList &, bool) { return nullptr; }

bool is_mouse_activate(const QByteArray &, void *) { return false; }

qintptr mouse_activate_result() { return 0; }
#endif

PressFollower::PressFollower(QWidget *window, std::function<void()> callback) : window_(window), callback_(std::move(callback)) {
    QCoreApplication::instance()->installEventFilter(this);
}

PressFollower::~PressFollower() {
    if (auto *app = QCoreApplication::instance()) app->removeEventFilter(this);
}

bool PressFollower::eventFilter(QObject *watched, QEvent *event) {
    const auto type = event->type();
    if ((type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) && window_ && watched->isWidgetType()
        && static_cast<QWidget *>(watched)->window() == window_) {
        // Queued: the press still has to reach the widget.
        QTimer::singleShot(0, window_, callback_);
    }
    return false;
}
}

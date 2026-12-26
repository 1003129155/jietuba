#include "gif/key_tracker.h"
#include "core/input_engine.h"
#include "core/input_hub.h"
#include "core/logger.h"
#include <algorithm>
#include <numeric>
#include <tuple>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "core/permissions.h"
#include "gif/mac_keys.h"
#endif

namespace jietuba {
namespace {
const QString KEY_WATCHER = "recording_keys";
// A key held down is sent again within this time, in milliseconds; later its release was missed. The delay before it
// repeats can be set to 1000 on Windows and longer on a Mac.
constexpr int REPEAT_GAP = 1200, MAC_REPEAT_GAP = 2000;

// Virtual keys, the same on every system.
constexpr quint32 KEY_BACKSPACE = 0x08, KEY_CAPS_LOCK = 0x14, KEY_ESCAPE = 0x1B, KEY_PRINT_SCREEN = 0x2C;
constexpr quint32 KEY_LEFT_CTRL = 0xA2, KEY_RIGHT_CTRL = 0xA3, KEY_LEFT_ALT = 0xA4, KEY_RIGHT_ALT = 0xA5;
constexpr quint32 KEY_F1 = 0x70, KEY_F24 = 0x87;
// Between two looks for keys withheld on a Mac, in milliseconds.
constexpr int WITHHELD_INTERVAL = 1000;

// What a dead key types by itself, and the combining marks it stands for.
constexpr std::pair<char16_t, const char16_t *> ACCENTS[] = {
    {u'`', u"\u0300"}, {u'\u00B4', u"\u0301"}, {u'\'', u"\u0301"}, {u'^', u"\u0302"}, {u'~', u"\u0303"}, {u'\u00AF', u"\u0304"}, {u'\u02D8', u"\u0306"},
    {u'\u02D9', u"\u0307"}, {u'\u00A8', u"\u0308"}, {u'"', u"\u0308"}, {u'\u00B0', u"\u030A"}, {u'\u02DA', u"\u030A"}, {u'\u02DD', u"\u030B"}, {u'\u02C7', u"\u030C"},
    {u'\u00B8', u"\u0327"}, {u'\u02DB', u"\u0328"}, {u'\u0384', u"\u0301"}, {u'\u0385', u"\u0308\u0301"},
    {u'\u02C6', u"\u0302"}, {u'\u02DC', u"\u0303"},
};

constexpr std::pair<quint32, const char *> NAMED_KEYS[] = {
    {KEY_BACKSPACE, "Backspace"}, {0x09, "Tab"}, {0x0D, "Enter"}, {0x13, "Pause"}, {0x03, "Break"}, {KEY_CAPS_LOCK, "Caps Lock"}, {KEY_ESCAPE, "Esc"},
    {0x20, "Space"}, {0x21, "PgUp"}, {0x22, "PgDn"}, {0x23, "End"}, {0x24, "Home"}, {0x25, "\u2190"}, {0x26, "\u2191"}, {0x27, "\u2192"}, {0x28, "\u2193"},
    {KEY_PRINT_SCREEN, "PrtSc"}, {0x2D, "Insert"}, {0x2E, "Delete"}, {0x5D, "Menu"}, {0x6A, "Num *"}, {0x6B, "Num +"}, {0x6D, "Num -"}, {0x6E, "Num ."},
    {0x6F, "Num /"}, {0x90, "Num Lock"}, {0x91, "Scroll Lock"},
};
// Those a Mac names otherwise, by the signs of its menus.
constexpr std::pair<quint32, const char *> MAC_NAMED_KEYS[] = {
    {KEY_BACKSPACE, "\u232B"}, {0x09, "\u21E5"}, {0x0C, "Clear"}, {0x0D, "\u21A9"}, {KEY_CAPS_LOCK, "\u21EA"}, {0x21, "\u21DE"}, {0x22, "\u21DF"},
    {0x23, "\u2198"}, {0x24, "\u2196"}, {0x2D, "Help"}, {0x2E, "\u2326"},
};

// As shown, in this order.
constexpr std::pair<const char *, const char *> MODIFIERS[] = {{"win", "Win"}, {"ctrl", "Ctrl"}, {"alt", "Alt"}, {"shift", "Shift"}};
constexpr std::pair<const char *, const char *> MAC_MODIFIERS[] = {{"win", "\u2303"}, {"alt", "\u2325"}, {"shift", "\u21E7"}, {"ctrl", "\u2318"}};

QStringList modifier_caps(const QStringList &names, bool mac) {
    QStringList caps;
    for (const auto &[name, cap] : mac ? MAC_MODIFIERS : MODIFIERS)
        if (names.contains(QLatin1String(name))) caps << QString::fromUtf8(cap);
    return caps;
}

bool is_shortcut_alone(quint32 vk) { return (vk >= KEY_F1 && vk <= KEY_F24) || vk == KEY_ESCAPE || vk == KEY_PRINT_SCREEN; }

#ifdef Q_OS_WIN
HKL front_layout() {
    const HWND front = GetForegroundWindow();
    const HKL layout = front ? GetKeyboardLayout(GetWindowThreadProcessId(front, nullptr)) : nullptr;
    return layout ? layout : GetKeyboardLayout(0);
}
#endif

bool own_process_in_front() {
#ifdef Q_OS_WIN
    DWORD pid = 0;
    if (const HWND front = GetForegroundWindow()) GetWindowThreadProcessId(front, &pid);
    return pid == GetCurrentProcessId();
#else
    return mac::own_program_has_keys();
#endif
}
}

TypedText typed_text(quint32 vk, bool shift, bool alt_gr, bool caps_lock, int code) {
#ifdef Q_OS_WIN
    Q_UNUSED(code);
    // Keeps the keyboard's state, and with it a dead key the user has just pressed.
    constexpr UINT KEEP_STATE = 1 << 2;
    BYTE keys[256] = {};
    if (shift) keys[VK_SHIFT] = 0x80;
    if (alt_gr) keys[VK_CONTROL] = keys[VK_MENU] = 0x80;
    if (caps_lock) keys[VK_CAPITAL] = 1;
    wchar_t buffer[8] = {};
    const HKL layout = front_layout();
    // Negative for a dead key, whose accent is in the buffer.
    const int count = ToUnicodeEx(vk, MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, layout), keys, buffer, static_cast<int>(std::size(buffer)), KEEP_STATE, layout);
    const QString text = QString::fromWCharArray(buffer, std::abs(count));
    if (!std::all_of(text.begin(), text.end(), [](QChar c) { return c.isPrint() || c.isSurrogate(); })) return {};
    return {text, count < 0};
#else
    Q_UNUSED(vk);
    const auto typed = mac::typed_by_key(code, shift, alt_gr, caps_lock);
    return {typed.text, typed.accent};
#endif
}

QString with_accent(const QString &accent, const QString &text) {
    if (accent.isEmpty() || (text.size() > 1 && text.startsWith(accent))) return text;
    // Space types the accent itself.
    if (text == " " || text == accent) return accent;
    // On this key a cedilla, not the acute it is with other letters.
    if (const auto cedilla = QString::fromUtf8("\u00E7"); accent == "'") {
        if (text == "c" || text == cedilla) return cedilla;
        if (text == "C" || text == cedilla.toUpper()) return cedilla.toUpper();
    }
    for (const auto &[alone, marks] : ACCENTS) {
        if (accent != QChar(alone)) continue;
        const auto mark = QString::fromUtf16(marks);
        if (text.normalized(QString::NormalizationForm_D).endsWith(mark)) return text;
        if (const auto letter = (text + mark).normalized(QString::NormalizationForm_C); letter.size() == text.size()) return letter;
    }
    return accent + text;
}

QString key_label(quint32 vk, int code, bool command, bool mac) {
    if (mac) {
        for (const auto &[key, name] : MAC_NAMED_KEYS)
            if (key == vk) return QString::fromUtf8(name);
    }
    for (const auto &[key, name] : NAMED_KEYS)
        if (key == vk) return QString::fromUtf8(name);
    if (vk >= KEY_F1 && vk <= KEY_F24) return QString("F%1").arg(vk - KEY_F1 + 1);
    if (vk >= 0x60 && vk <= 0x69) return QString("Num %1").arg(vk - 0x60);
    if (vk >= '0' && vk <= '9') return QString(QChar(vk));
#ifndef Q_OS_WIN
    if (const QString character = mac::key_character(code, command); !character.isEmpty()) return character;
#else
    Q_UNUSED(code);
    Q_UNUSED(command);
#endif
    if (vk >= 'A' && vk <= 'Z') return QString(QChar(vk));
#ifdef Q_OS_WIN
    // Punctuation, without its accent if it is a dead key.
    const QChar character(static_cast<ushort>(MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, front_layout()) & 0x7FFF));
    if (character.isPrint() && !character.isSpace()) return character.toUpper();
#endif
    return {};
}

KeyTracker::KeyTracker(QObject *parent) : QObject(parent), own_window_in_front(own_process_in_front) {
    connect(&admin_watch_, &AdminFrontWatch::found, this, &KeyTracker::admin_in_front);
#ifndef Q_OS_WIN
    withheld_watch_.setInterval(WITHHELD_INTERVAL);
    connect(&withheld_watch_, &QTimer::timeout, this, [this] {
        if (paused_ || (permissions::allowed(permissions::Kind::Accessibility) && !mac::keys_withheld())) return;
        withheld_watch_.stop();
        emit admin_in_front();
    });
#endif
}

KeyTracker::~KeyTracker() { stop(); }

void KeyTracker::reset(KeyDisplay wanted) {
    wanted_ = wanted;
    strokes_.clear();
    paused_ = false;
    down_.clear();
    accent_.clear();
    hold_.reset();
    last_key_ = 0;
    last_stroke_.reset();
}

void KeyTracker::start(KeyDisplay wanted, std::function<int()> clock) {
    stop();
    reset(wanted);
    if (wanted == KeyDisplay::Off) return;
    clock_ = std::move(clock);
#ifdef Q_OS_WIN
    caps_lock_ = GetKeyState(VK_CAPITAL) & 1;
#endif
    try {
        auto *hub = input_hub();
        connection_ = connect(hub, &InputHub::key, this, &KeyTracker::on_key, Qt::QueuedConnection);
        std::vector<quint32> every_key(254);
        std::iota(every_key.begin(), every_key.end(), 1);
        hub->native->watch_keys(KEY_WATCHER, every_key);
        input_hub_ = hub;
#ifdef Q_OS_WIN
        admin_watch_.start();
#else
        withheld_watch_.start();
#endif
    } catch (const std::exception &e) {
        log_error(QString("Listening for keys failed: %1").arg(QString::fromUtf8(e.what())), "GIF");
    }
}

void KeyTracker::stop() {
    admin_watch_.stop();
    withheld_watch_.stop();
    const auto hub = std::exchange(input_hub_, nullptr);
    if (!hub) return;
    end_all(clock_());
    disconnect(connection_);
    try {
        hub->native->unwatch_keys(KEY_WATCHER);
    } catch (const std::exception &e) {
        log_exception(e, "No longer listening for keys");
    }
}

void KeyTracker::set_paused(bool paused) {
    if (paused && !paused_ && input_hub_) end_all(clock_());
    paused_ = paused;
    admin_watch_.set_paused(paused);
}

void KeyTracker::on_key(const QString &watcher, int vk, bool pressed, const QStringList &held, int code) {
    // A key may still be on its way when listening ends.
    if (watcher != KEY_WATCHER || !input_hub_) return;
#ifndef Q_OS_WIN
    // It may have been turned while keys were withheld.
    if (pressed && vk != int(KEY_CAPS_LOCK)) caps_lock_ = mac::caps_lock_on();
#endif
    add(clock_(), static_cast<quint32>(vk), pressed, held, code);
}

bool KeyTracker::alt_gr_down() const {
    return down_.count(KEY_RIGHT_ALT) && !down_.count(KEY_LEFT_ALT) && !down_.count(KEY_LEFT_CTRL) && !down_.count(KEY_RIGHT_CTRL);
}

QStringList KeyTracker::without_alt_gr_ctrl(QStringList held) const {
    if (!mac && alt_gr_down()) held.removeAll("ctrl");
    return held;
}

bool KeyTracker::only_typing(const QStringList &held) const {
    if (mac) return !held.contains("ctrl") && !held.contains("win");
    return held == QStringList{"shift"} || alt_gr_down();
}

bool KeyTracker::for_own_window(const QStringList &held) const {
    return (mac || (!held.contains("win") && !held.contains("alt"))) && own_window_in_front();
}

void KeyTracker::drop_released(const QStringList &held) {
    for (const auto &[name, left, right] : {std::tuple("ctrl", KEY_LEFT_CTRL, KEY_RIGHT_CTRL), std::tuple("alt", KEY_LEFT_ALT, KEY_RIGHT_ALT)}) {
        if (held.contains(QLatin1String(name))) continue;
        down_.erase(left);
        down_.erase(right);
    }
}

void KeyTracker::add(int time, quint32 vk, bool pressed, const QStringList &held, int code) {
    if (pressed) drop_released(held);
    const auto modifier = input::Modifiers::of_key(vk);
    if (modifier) {
        const QString name = QString::fromStdString(modifier->names().front());
        // Told by the system rather than by down_, which keeps a key whose release was missed.
        const bool repeat = held.contains(name);
        if (pressed) down_.insert(vk);
        else down_.erase(vk);
        if (paused_) return;
        if (!pressed) end_hold(time, true);
        else if (!repeat) add_modifier(time, name, without_alt_gr_ctrl(held));
        return;
    }
    if (!pressed) {
        if (vk != last_key_) return;
        if (last_stroke_) strokes_[*last_stroke_].end = time;
        last_key_ = 0;
        last_stroke_.reset();
        return;
    }
    if (vk == KEY_CAPS_LOCK && vk != last_key_) caps_lock_ = !caps_lock_;
    if (!paused_) add_press(time, vk, without_alt_gr_ctrl(held), code);
}

void KeyTracker::add_modifier(int time, const QString &name, const QStringList &held) {
    end_hold(time, false);
    const auto names = held + QStringList{name};
    if (!only_typing(names) && !for_own_window(names)) hold_ = Hold{time, modifier_caps(names, mac)};
}

void KeyTracker::end_hold(int time, bool released) {
    const auto hold = std::exchange(hold_, std::nullopt);
    if (!hold) return;
    // Win does something by itself.
    const bool win_tapped = released && hold->caps == QStringList{"Win"};
    if (time - hold->start < HOLD_MS && !win_tapped) return;
    KeyStroke stroke;
    stroke.start = std::min(hold->start + HOLD_MS, time);
    stroke.end = time;
    stroke.caps = hold->caps;
    stroke.only_modifiers = true;
    strokes_.push_back(stroke);
}

void KeyTracker::add_press(int time, quint32 vk, const QStringList &held, int code) {
    end_hold(time, false);
    const bool repeat = vk == last_key_ && time - last_time_ < (mac ? MAC_REPEAT_GAP : REPEAT_GAP);
    const auto before = std::exchange(last_stroke_, std::nullopt);
    last_key_ = vk;
    last_time_ = time;
    const auto accent = std::exchange(accent_, {});
    if (for_own_window(held)) return;

    const bool shift = held.contains("shift"), alt = held.contains("alt"), win = held.contains("win");
    const bool command = alt || win || held.contains("ctrl");
    KeyStroke stroke;
    stroke.start = stroke.end = time;
    stroke.repeat = repeat;
    TypedText text;
    if (!command) text = typed(vk, shift, false, caps_lock_, code);
    else if (alt && !win && only_typing(held)) text = typed(vk, shift, true, caps_lock_, code);
    if (text.accent && accent.isEmpty()) {
        accent_ = text.text;
        return;
    }
    if (!text.text.isEmpty()) {
        // Two dead keys type both accents.
        stroke.text = text.accent ? accent + text.text : with_accent(accent, text.text);
        if (wanted_ == KeyDisplay::All && !own_window_in_front()) strokes_.push_back(stroke);
        return;
    }
    const QString label = key_label(vk, code, mac && held.contains("ctrl"), mac);
    if (label.isEmpty()) return;
    stroke.deletes = vk == KEY_BACKSPACE && !command;
    // It takes back the accent, which was not shown yet.
    if (stroke.deletes && !accent.isEmpty()) return;
    if (wanted_ != KeyDisplay::All && !command && !is_shortcut_alone(vk) && (!shift || stroke.deletes)) return;
    stroke.caps = modifier_caps(held, mac) + QStringList{label};
    // Held down it stays as it is; Backspace goes on deleting.
    if (repeat && before && !stroke.deletes && strokes_[*before].caps == stroke.caps) {
        strokes_[*before].end = time;
        last_stroke_ = before;
        return;
    }
    strokes_.push_back(stroke);
    last_stroke_ = strokes_.size() - 1;
}

void KeyTracker::end_all(int time) {
    end_hold(time, false);
    if (last_stroke_) strokes_[*last_stroke_].end = time;
    last_key_ = 0;
    last_stroke_.reset();
}

void KeyTracker::shift(int ms, int since) {
    for (auto &stroke : strokes_) {
        if (stroke.end < since) continue;
        stroke.end += ms;
        if (stroke.start >= since) stroke.start += ms;
    }
    if (hold_ && hold_->start >= since) hold_->start += ms;
    last_time_ += ms;
}
}

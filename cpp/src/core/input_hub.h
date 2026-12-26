#pragma once
#include <QObject>
#include <QRect>
#include <QStringList>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace jietuba {
namespace input {
struct Event;
}

// One event from the hook thread. text: the gesture phase (start/finish/cancel), the side button
// (x1/x2), the hotkey or watcher name, the "+"-joined modifiers of a captured key, or the failure
// message; value: the wheel delta, the virtual key, or a mouse button (input::Button); flag: horizontal or
// pressed.
struct InputHubEvent {
    enum Kind { Gesture, Moved, Side, Hotkey, Wheel, Key, Foreground, Failure, Captured, MouseButton, Pointer, MouseCaptured, ClaimedKey } kind = Failure;
    QString text;
    quint64 id = 0;
    int x = 0, y = 0, value = 0;
    int code = -1;  // Key, its macOS key code
    bool flag = false;
    bool repeat = false;  // ClaimedKey auto-repeat
    quintptr hwnd = 0;
    QStringList modifiers;  // MouseCaptured, held when its press was consumed; ClaimedKey, held with the key; Key, held before its press.
};

// Whether the system lets the program take gestures and side buttons; where it does not yet, explains how
// to allow it and returns false. GUI thread, and only as the user binds one.
bool ensure_input_permission();

// What the engine's event is to the UI side.
InputHubEvent to_hub_event(const input::Event &event);

// (left, top, right, bottom) in physical pixels.
struct InputHubRect {
    int left, top, right, bottom;
};

struct InputHubMouseCapture {
    InputHubRect rect;
    std::vector<InputHubRect> excluded;
    std::vector<std::pair<QStringList, QString>> bindings;
};

// The hook thread's operations with Qt types (core/input_hooks in production).
class InputHubNative {
public:
    virtual ~InputHubNative() = default;
    // Blocks until an event arrives; nullopt once closed and drained.
    virtual std::optional<InputHubEvent> next_event() = 0;
    virtual void close() = 0;
    // bindings: (modifier names, button name); returns whether the configuration is valid.
    virtual bool configure_gestures(const std::vector<std::pair<QStringList, QString>> &bindings, bool enabled) = 0;
    virtual void set_blocked(bool blocked) = 0;
    virtual void cancel_gesture() = 0;
    virtual std::optional<QPoint> take_position(quint64 gesture_id) = 0;
    virtual bool dragging() = 0;
    virtual bool accepts(quint64 gesture_id) = 0;
    virtual std::optional<std::pair<QStringList, QString>> gesture_binding(quint64 gesture_id) = 0;
    // Throws std::invalid_argument for a name that is not a side button.
    virtual void configure_side_buttons(bool enabled, const QStringList &suppressed, bool capture_all = false) = 0;
    // Throws std::invalid_argument for an unknown modifier.
    virtual bool bind_hotkey(const QString &name, const QStringList &modifiers, quint32 vk) = 0;
    virtual void unbind_hotkey(const QString &name) = 0;
    // While recording: keys pressed with Win held, and PrtSc, are swallowed and reported as Captured.
    virtual void configure_key_capture(bool enabled) = 0;
    // nullopt watches the whole desktop.
    virtual void watch_wheel(const QString &watcher, const std::optional<InputHubRect> &rect = std::nullopt) = 0;
    virtual void unwatch_wheel(const QString &watcher) = 0;
    virtual void watch_keys(const QString &watcher, const std::vector<quint32> &keys) = 0;
    virtual void unwatch_keys(const QString &watcher) = 0;
    // Keys (modifier names, virtual key) taken from the foreground program for a window that shows without
    // the focus, reported as claimed_key; no keys end the claim. Throws std::invalid_argument for an unknown modifier.
    virtual void claim_keys(const QString &, const std::vector<std::pair<QStringList, quint32>> &) {}
    // Every mouse button press and release that no gesture or side-button hotkey took, with where it
    // happened; moves are announced once until take_pointer collects the latest position.
    virtual void watch_mouse(const QString &watcher) = 0;
    virtual void unwatch_mouse(const QString &watcher) = 0;
    // Optional on test backends; the native backend supports scoped mouse capture.
    virtual bool capture_mouse(const QString &, const std::optional<InputHubMouseCapture> &) { return false; }
    virtual std::optional<QPoint> take_pointer(const QString &watcher) = 0;
    virtual void watch_foreground(const QString &watcher) = 0;
    virtual void unwatch_foreground(const QString &watcher) = 0;
    // The low-level hooks install on the native thread after a feature asks for them.
    virtual bool hooks_installed() = 0;
    virtual void set_test_marker(quintptr marker) = 0;
};

// The low-level mouse and keyboard hooks and their state machine run on their own
// native thread (core/input_hooks) and decide on the spot whether to swallow an event,
// so a busy GUI thread never holds up system input. Events the UI needs are turned
// into signals by an event thread; receivers use queued connections.
class InputHub : public QObject {
    Q_OBJECT
public:
    explicit InputHub(std::unique_ptr<InputHubNative> native, QObject *parent = nullptr);
    ~InputHub() override;
    void start();
    void dispatch(const InputHubEvent &event);
    // Removes the hooks and ends both threads; no signals afterwards.
    void close();
    std::unique_ptr<InputHubNative> native;
signals:
    void gesture(const QString &phase, int gesture_id, int x, int y);  // start / finish / cancel, physical pixels
    void moved(int gesture_id);  // once until take_position collects it
    void side_button(const QString &name);  // x1 / x2
    void hotkey(const QString &name);  // the name given to bind_hotkey
    void captured(const QStringList &modifiers, int vk);  // a key taken while recording
    void wheel(const QString &watcher, int x, int y, int delta, bool horizontal);  // delta in WHEEL_DELTA multiples
    // modifiers: held before a press; code: the macOS key code, -1 elsewhere
    void key(const QString &watcher, int vk, bool pressed, const QStringList &modifiers, int code = -1);
    void claimed_key(const QString &watcher, int vk, bool pressed, const QStringList &modifiers, bool repeat);
    void mouse_button(const QString &watcher, const QString &button, bool pressed, int x, int y);  // left / middle / right / x1 / x2, physical pixels
    void mouse_captured(const QString &watcher, const QStringList &modifiers, const QString &button, bool pressed, int x, int y, quint64 timestamp);
    void pointer_moved(const QString &watcher);  // once until take_pointer collects it
    void foreground(quintptr hwnd);
    void failure(const QString &message);
private:
    void run();
    std::thread thread_;
    bool closed_ = false;
};

// Created on first call, GUI thread only; hooks install only once a feature uses them.
InputHub *input_hub();
// The hub if already created; never creates it.
InputHub *existing_input_hub();
void close_input_hub();
}

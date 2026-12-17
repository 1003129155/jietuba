#pragma once
#include "core/input_hub.h"
#include <QPoint>
#include <QStringList>
#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

// A hub whose native side does nothing but remember what was watched, so the tests feed the events.
class StubHubNative : public jietuba::InputHubNative {
public:
    QStringList mouse_watchers;
    QStringList foreground_watchers;
    // The current key claim: who holds it and the (modifiers, virtual key) pairs.
    QString key_claimant;
    std::vector<std::pair<QStringList, quint32>> claimed_keys;
    int claims_made = 0;
    std::optional<QPoint> pointer;
    std::optional<jietuba::InputHubEvent> next_event() override { return std::nullopt; }
    void close() override {}
    bool configure_gestures(const std::vector<std::pair<QStringList, QString>> &, bool) override { return true; }
    void set_blocked(bool) override {}
    void cancel_gesture() override {}
    std::optional<QPoint> take_position(quint64) override { return std::nullopt; }
    bool dragging() override { return false; }
    bool accepts(quint64) override { return false; }
    std::optional<std::pair<QStringList, QString>> gesture_binding(quint64) override { return std::nullopt; }
    void configure_side_buttons(bool, const QStringList &, bool) override {}
    bool bind_hotkey(const QString &, const QStringList &, quint32) override { return true; }
    void unbind_hotkey(const QString &) override {}
    void configure_key_capture(bool) override {}
    void watch_wheel(const QString &, const std::optional<jietuba::InputHubRect> &) override {}
    void unwatch_wheel(const QString &) override {}
    void watch_keys(const QString &, const std::vector<quint32> &) override {}
    void unwatch_keys(const QString &) override {}
    void claim_keys(const QString &watcher, const std::vector<std::pair<QStringList, quint32>> &keys) override {
        key_claimant = keys.empty() ? QString() : watcher;
        claimed_keys = keys;
        if (!keys.empty()) ++claims_made;
    }
    bool claims(const QStringList &modifiers, quint32 vk) const {
        return std::find(claimed_keys.begin(), claimed_keys.end(), std::make_pair(modifiers, vk)) != claimed_keys.end();
    }
    void watch_mouse(const QString &watcher) override {
        if (!mouse_watchers.contains(watcher)) mouse_watchers << watcher;
    }
    void unwatch_mouse(const QString &watcher) override { mouse_watchers.removeAll(watcher); }
    std::optional<QPoint> take_pointer(const QString &) override { return std::exchange(pointer, std::nullopt); }
    void watch_foreground(const QString &watcher) override {
        if (!foreground_watchers.contains(watcher)) foreground_watchers << watcher;
    }
    void unwatch_foreground(const QString &watcher) override { foreground_watchers.removeAll(watcher); }
    bool hooks_installed() override { return false; }
    void set_test_marker(quintptr) override {}
};

// What the hook thread would send to `watcher` unless another watcher is named.
struct StubHub {
    StubHubNative *native = nullptr;
    std::unique_ptr<jietuba::InputHub> hub;
    QString watcher;
    explicit StubHub(QString watcher) : watcher(std::move(watcher)) {
        auto stub = std::make_unique<StubHubNative>();
        native = stub.get();
        hub = std::make_unique<jietuba::InputHub>(std::move(stub));
    }
    // The pointer moved to at.
    void move_to(const QPoint &at) {
        native->pointer = at;
        jietuba::InputHubEvent event;
        event.kind = jietuba::InputHubEvent::Pointer;
        event.text = watcher;
        hub->dispatch(event);
    }
    // A button pressed or released; button is an input::Button: 0 left, 1 middle, 2 right.
    void button(int button, bool pressed, const QPoint &at, const QString &to = {}) {
        jietuba::InputHubEvent event;
        event.kind = jietuba::InputHubEvent::MouseButton;
        event.text = to.isEmpty() ? watcher : to;
        event.value = button;
        event.flag = pressed;
        event.x = at.x();
        event.y = at.y();
        hub->dispatch(event);
    }
    // A key the claim took; vk is a Windows virtual key.
    void claimed_key(quint32 vk, bool pressed, const QStringList &modifiers = {}, bool repeat = false, const QString &to = {}) {
        jietuba::InputHubEvent event;
        event.kind = jietuba::InputHubEvent::ClaimedKey;
        event.text = to.isEmpty() ? watcher : to;
        event.value = static_cast<int>(vk);
        event.flag = pressed;
        event.modifiers = modifiers;
        event.repeat = repeat;
        hub->dispatch(event);
    }
    // A press and its release.
    void tap(quint32 vk, const QStringList &modifiers = {}) {
        claimed_key(vk, true, modifiers);
        claimed_key(vk, false, modifiers);
    }
    void foreground(quintptr hwnd) {
        jietuba::InputHubEvent event;
        event.kind = jietuba::InputHubEvent::Foreground;
        event.hwnd = hwnd;
        hub->dispatch(event);
    }
};

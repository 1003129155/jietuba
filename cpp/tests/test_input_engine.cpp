#include "core/input_engine.h"
#include "core/input_hub.h"
#include "core/mac_input_map.h"
#include "logic_tests.h"
#include <QTest>
#include <algorithm>
#include <map>
#include <set>

using namespace jietuba::input;

namespace {
constexpr uint32_t LCTRL = 0xA2;
constexpr uint32_t RCTRL = 0xA3;
constexpr uint32_t LSHIFT = 0xA0;
constexpr uint32_t LALT = 0xA4;
constexpr uint32_t LWIN = 0x5B;
constexpr uint32_t RWIN = 0x5C;
constexpr uint32_t KEY_V = 0x56;
constexpr uint32_t KEY_S = 0x53;
constexpr uint32_t KEY_J = 0x4A;
constexpr uint32_t KEY_DOWN = 0x28;
constexpr uint32_t KEY_RETURN = 0x0D;

struct FakePlatform : Platform {
    std::set<uint32_t> held;
    int masks = 0;
    std::optional<std::string> mask_error;
    bool own_foreground = false;
    bool key_held(uint32_t vk) const override { return held.count(vk) != 0; }
    bool foreground_is_own() const override { return own_foreground; }
    std::optional<std::string> mask_menu() override {
        ++masks;
        return mask_error;
    }
};

using Result = std::pair<bool, Events>;

struct Rig {
    Engine engine;
    FakePlatform platform;

    explicit Rig(const std::vector<std::pair<Modifiers, Button>> &bindings = {}) {
        Events ignored;
        if (!bindings.empty() && !engine.configure_gestures(bindings, true, ignored)) qFatal("invalid bindings");
    }
    void hold(uint32_t vk) { platform.held.insert(vk); }
    void release(uint32_t vk) { platform.held.erase(vk); }
    Result mouse(MouseInput input) {
        Events events;
        const bool suppress = engine.on_mouse(input, platform, events);
        return {suppress, events};
    }
    // Real key order: the hook runs before the key's asynchronous state updates.
    Result key(uint32_t vk, bool pressed) {
        Events events;
        const bool suppress = engine.on_key(KeyInput{vk, pressed, false}, platform, events);
        if (pressed) hold(vk);
        else release(vk);
        return {suppress, events};
    }
    Result raw_key(KeyInput input) {
        Events events;
        const bool suppress = engine.on_key(input, platform, events);
        return {suppress, events};
    }
    template <class F>
    Events with(F f) {
        Events events;
        f(engine, events);
        return events;
    }
    uint64_t start_ctrl_left() {
        hold(LCTRL);
        auto [suppress, events] = mouse(MouseInput::down(Button::Left, 10, 20));
        if (!suppress || events.size() != 1 || events[0].kind != Event::Kind::GestureStart || events[0].x != 10 || events[0].y != 20)
            qFatal("expected a start");
        return events[0].id;
    }
};

Modifiers ctrl() { return Modifiers::CTRL; }
Modifiers ctrl_alt() { return *Modifiers::parse({"ctrl", "alt"}); }
Event start(uint64_t id, int x, int y) { return Event::gesture(Event::Kind::GestureStart, id, x, y); }
Event finish(uint64_t id, int x, int y) { return Event::gesture(Event::Kind::GestureFinish, id, x, y); }
Event cancel(uint64_t id, int x, int y) { return Event::gesture(Event::Kind::GestureCancel, id, x, y); }
Event clipboard_hotkey() { return Event::hotkey("clipboard"); }
MouseInput injected(MouseInput input) {
    input.injected = true;
    return input;
}

Rig side_rig(const std::vector<Button> &suppressed, bool capture_all) {
    Rig rig;
    rig.engine.configure_side_buttons(true, suppressed, capture_all);
    return rig;
}

Rig hotkey_rig() {
    Rig rig;
    if (!rig.engine.bind_hotkey("clipboard", Modifiers::WIN, KEY_V)) qFatal("bind failed");
    return rig;
}

// The clipboard window's claim: Down alone and with Shift, Enter alone.
Rig claim_rig() {
    Rig rig;
    rig.engine.claim_keys("clipboard", {{Modifiers(), KEY_DOWN}, {Modifiers::SHIFT, KEY_DOWN}, {Modifiers(), KEY_RETURN}});
    return rig;
}

Event claimed(uint32_t vk, bool pressed, Modifiers modifiers = {}, bool repeat = false) {
    return Event::claimed_key("clipboard", vk, pressed, modifiers, repeat);
}

Rig capture_rig() {
    Rig rig = hotkey_rig();
    rig.engine.configure_key_capture(true);
    return rig;
}

std::string describe(const Events &events) {
    std::string out = "[";
    for (const Event &e : events) {
        out += " kind=" + std::to_string(static_cast<int>(e.kind)) + " id=" + std::to_string(e.id) + " x=" + std::to_string(e.x)
            + " y=" + std::to_string(e.y) + " text=" + e.text + " vk=" + std::to_string(e.vk) + ";";
    }
    return out + " ]";
}

bool kinds(const Events &events, std::initializer_list<Event::Kind> expected) {
    if (events.size() != expected.size()) return false;
    auto it = expected.begin();
    for (const Event &e : events) {
        if (e.kind != *it++) return false;
    }
    return true;
}
}

#define CHECK_RESULT(actual, suppress, ...)                                                                                     \
    do {                                                                                                                        \
        const Result result_ = (actual);                                                                                        \
        const Events expected_{__VA_ARGS__};                                                                                    \
        QVERIFY2(result_.first == (suppress), "swallow decision");                                                             \
        QVERIFY2(result_.second == expected_, ("got " + describe(result_.second) + " expected " + describe(expected_)).c_str()); \
    } while (false)

#define CHECK_EVENTS(actual, ...)                                                                                     \
    do {                                                                                                              \
        const Events actual_ = (actual);                                                                              \
        const Events expected_{__VA_ARGS__};                                                                          \
        QVERIFY2(actual_ == expected_, ("got " + describe(actual_) + " expected " + describe(expected_)).c_str()); \
    } while (false)

// Ported from the Rust state machine's tests when it moved to C++.
class InputEngineTests : public QObject {
    Q_OBJECT
private slots:
    void scopedMouseCaptureLeavesOtherInputAloneAndDrainsReleases() {
        Rig rig;
        MouseCapture capture{"long", {10, 20, 110, 120}, {{30, 40, 50, 60}}, {{ctrl(), Button::Middle}}};
        rig.engine.capture_mouse("long", capture);
        QVERIFY(rig.engine.hooks_needed());
        QVERIFY(!rig.mouse(MouseInput::down(Button::Middle, 70, 80)).first);
        rig.hold(LCTRL);
        QVERIFY(!rig.mouse(MouseInput::down(Button::Middle, 9, 80)).first);
        QVERIFY(!rig.mouse(MouseInput::down(Button::Middle, 35, 45)).first);
        QVERIFY(!rig.mouse(MouseInput::down(Button::Left, 70, 80)).first);
        QVERIFY(!rig.mouse(MouseInput::wheel(-120, false, 70, 80)).first);
        QVERIFY(!rig.mouse(MouseInput::move(70, 80)).first);
        auto press = MouseInput::down(Button::Middle, 70, 80);
        press.timestamp = 123;
        const auto [taken, events] = rig.mouse(press);
        QVERIFY(taken);
        QCOMPARE(events.size(), size_t(1));
        QCOMPARE(events[0].kind, Event::Kind::MouseCaptured);
        QCOMPARE(events[0].text, std::string("long"));
        QCOMPARE(events[0].modifiers, ctrl());
        QCOMPARE(events[0].id, uint64_t(123));
        rig.engine.capture_mouse("long", std::nullopt);
        QVERIFY(rig.engine.hooks_needed());
        rig.release(LCTRL);
        const auto released = rig.mouse(MouseInput::up(Button::Middle, 800, 900));
        QVERIFY(released.first);
        QCOMPARE(released.second[0].modifiers, ctrl());
        QVERIFY(!rig.engine.hooks_needed());
        QVERIFY(!rig.mouse(MouseInput::down(Button::Middle, 70, 80)).first);
    }

    void capturedAltClickMasksTheMenuAndFailureReleasesTheCapture() {
        Rig rig;
        MouseCapture capture{"long", {0, 0, 100, 100}, {}, {{Modifiers::ALT, Button::Right}}};
        rig.engine.capture_mouse("long", capture);
        rig.hold(LALT);
        QVERIFY(rig.mouse(MouseInput::down(Button::Right, 10, 10)).first);
        QVERIFY(rig.mouse(MouseInput::up(Button::Right, 10, 10)).first);
        QVERIFY(!rig.key(LALT, false).first);
        QCOMPARE(rig.platform.masks, 1);
        rig.with([](Engine &engine, Events &events) { engine.fail("test", events); });
        QVERIFY(!rig.engine.hooks_needed());
        rig.hold(LALT);
        QVERIFY(!rig.mouse(MouseInput::down(Button::Right, 10, 10)).first);
    }
    // ------------------------------------------------------------ gesture start and finish

    void a_gesture_starts_only_when_held_modifiers_match_exactly() {
        Rig rig({{ctrl(), Button::Left}});
        rig.hold(LCTRL);
        rig.hold(LALT);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::Left, 0, 0)), false);
        rig.release(LALT);
        rig.hold(RCTRL);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::Left, 1, 2)), true, start(1, 1, 2));
    }

    void press_and_release_are_swallowed_as_a_pair_and_release_finishes() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t id = rig.start_ctrl_left();
        rig.release(LCTRL);
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Left, 30, 40)), true, finish(id, 30, 40));
        QVERIFY(!rig.engine.dragging());
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Left, 0, 0)), false);
    }

    // ------------------------------------------------------------ while dragging

    void other_clicks_during_a_drag_are_swallowed_with_their_release() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t id = rig.start_ctrl_left();
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::Right, 0, 0)), true);
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Left, 5, 5)), true, finish(id, 5, 5));
        // The right button released after the gesture is still swallowed, so nothing underneath gets a lone release.
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Right, 0, 0)), true);
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Right, 0, 0)), false);
    }

    // ------------------------------------------------------------ cancelling

    void escape_cancels_and_both_its_press_and_release_are_swallowed() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t id = rig.start_ctrl_left();
        CHECK_RESULT(rig.key(VK_ESCAPE_KEY, true), true, cancel(id, 10, 20));
        // Its auto-repeat too.
        CHECK_RESULT(rig.key(VK_ESCAPE_KEY, true), true);
        CHECK_RESULT(rig.key(VK_ESCAPE_KEY, false), true);
        CHECK_RESULT(rig.key(VK_ESCAPE_KEY, true), false);
    }

    void releasing_the_gesture_modifier_cancels_unless_the_other_side_is_held() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t id = rig.start_ctrl_left();
        rig.hold(RCTRL);
        CHECK_RESULT(rig.key(LCTRL, false), false);
        QVERIFY(rig.engine.dragging());
        // The real release must reach Windows.
        CHECK_RESULT(rig.key(RCTRL, false), false, cancel(id, 10, 20));
    }

    void cancel_invalidates_queued_events_of_earlier_gestures() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t first = rig.start_ctrl_left();
        rig.mouse(MouseInput::up(Button::Left, 0, 0));
        QVERIFY2(rig.engine.accepts(first), "a finished gesture stays valid until something invalidates it");
        // Nothing is dragging, so no cancel event.
        CHECK_EVENTS(rig.with([](Engine &e, Events &out) { e.cancel(out); }));
        QVERIFY(!rig.engine.accepts(first));
        const uint64_t second = rig.start_ctrl_left();
        QVERIFY(rig.engine.accepts(second));
        QVERIFY(!rig.engine.accepts(second + 1));
    }

    // ------------------------------------------------------------ Win/Alt menu masking

    void releasing_win_after_a_win_gesture_masks_the_start_menu_once() {
        Rig rig({{Modifiers::WIN, Button::Left}});
        rig.hold(LWIN);
        const auto [suppress, events] = rig.mouse(MouseInput::down(Button::Left, 0, 0));
        QVERIFY(suppress && kinds(events, {Event::Kind::GestureStart}));
        const uint64_t id = events[0].id;
        rig.mouse(MouseInput::up(Button::Left, 0, 0));
        // Win released after the gesture ended is still masked; the real release passes on.
        CHECK_RESULT(rig.key(LWIN, false), false);
        QCOMPARE(rig.platform.masks, 1);
        QVERIFY(!rig.key(LWIN, false).first);
        QCOMPARE(rig.platform.masks, 1);
        QVERIFY(rig.engine.accepts(id));
    }

    void a_failed_mask_is_reported_without_swallowing_the_release() {
        Rig rig({{Modifiers::ALT, Button::Left}});
        rig.platform.mask_error = "boom";
        rig.hold(LALT);
        rig.mouse(MouseInput::down(Button::Left, 0, 0));
        const auto [suppress, events] = rig.key(LALT, false);
        QVERIFY(!suppress);
        QVERIFY(std::find(events.begin(), events.end(), Event::failure("boom")) != events.end());
    }

    // ------------------------------------------------------------ configuration

    void blocking_prevents_new_gestures_and_cancels_the_current_one() {
        Rig rig({{ctrl(), Button::Left}});
        const uint64_t id = rig.start_ctrl_left();
        CHECK_EVENTS(rig.with([](Engine &e, Events &out) { e.set_blocked(true, out); }), cancel(id, 10, 20));
        // The swallowed press still has its release swallowed.
        QVERIFY(rig.mouse(MouseInput::up(Button::Left, 0, 0)).first);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::Left, 0, 0)), false);
        rig.with([](Engine &e, Events &out) { e.set_blocked(false, out); });
        QVERIFY(rig.mouse(MouseInput::down(Button::Left, 0, 0)).first);
    }

    void bindings_need_one_or_two_modifiers() {
        Engine engine;
        Events ignored;
        QVERIFY(!engine.configure_gestures({}, true, ignored));
        QVERIFY(!engine.configure_gestures({{Modifiers(), Button::Left}}, true, ignored));
        QVERIFY(!engine.configure_gestures({{*Modifiers::parse({"ctrl", "alt", "shift"}), Button::Left}}, true, ignored));
        QVERIFY2(!engine.hooks_needed(), "an invalid configuration never enables the hooks");
        QVERIFY(engine.configure_gestures({{ctrl_alt(), Button::Middle}}, true, ignored));
        QVERIFY(engine.hooks_needed());
        QVERIFY(!Modifiers::parse({"ctrl", "hyper"}));
    }

    // ------------------------------------------------------------ simulated input

    void injected_input_drives_gestures_and_escape_cancels() {
        Rig rig({{ctrl(), Button::Left}});
        rig.hold(LCTRL);
        const auto [swallowed, events] = rig.mouse(injected(MouseInput::down(Button::Left, 0, 0)));
        QVERIFY(swallowed);
        QCOMPARE(events.size(), size_t(1));
        const uint64_t id = rig.engine.gesture_id();
        QVERIFY(rig.engine.accepts(id) && rig.engine.dragging());
        QVERIFY(rig.raw_key(KeyInput{VK_ESCAPE_KEY, true, true}).first);
        QVERIFY(!rig.engine.accepts(id) && !rig.engine.dragging());
    }

    // ------------------------------------------------------------ side-button hotkeys

    void side_buttons_are_reported_and_only_bound_ones_are_swallowed() {
        Rig rig = side_rig({Button::X1}, false);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::X1, 0, 0)), true, Event::side_button(Button::X1));
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::X1, 0, 0)), true);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::X2, 0, 0)), false, Event::side_button(Button::X2));
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::X2, 0, 0)), false);
        CHECK_RESULT(rig.mouse(MouseInput::down(Button::Middle, 0, 0)), false);
    }

    void injected_side_buttons_still_count() {
        // Mouse driver software sends remapped buttons as simulated input.
        Rig rig = side_rig({Button::X1}, false);
        CHECK_RESULT(rig.mouse(injected(MouseInput::down(Button::X1, 0, 0))), true, Event::side_button(Button::X1));
    }

    // ------------------------------------------------------------ keyboard hotkeys

    void a_hotkey_swallows_press_repeats_and_release_and_reports_once() {
        Rig rig = hotkey_rig();
        rig.key(LWIN, true);
        CHECK_RESULT(rig.key(KEY_V, true), true, clipboard_hotkey());
        CHECK_RESULT(rig.key(KEY_V, true), true);  // auto-repeat
        CHECK_RESULT(rig.key(KEY_V, false), true);
        CHECK_RESULT(rig.key(KEY_V, true), true, clipboard_hotkey());
        rig.key(KEY_V, false);
    }

    void releasing_win_after_a_hotkey_masks_the_start_menu_without_swallowing() {
        Rig rig = hotkey_rig();
        rig.key(RWIN, true);
        rig.key(KEY_V, true);
        rig.key(KEY_V, false);
        QCOMPARE(rig.platform.masks, 0);
        CHECK_RESULT(rig.key(RWIN, false), false);
        QCOMPARE(rig.platform.masks, 1);
    }

    void releasing_win_before_the_key_still_masks_and_swallows_the_release() {
        Rig rig = hotkey_rig();
        rig.key(LWIN, true);
        rig.key(KEY_V, true);
        QVERIFY(!rig.key(LWIN, false).first);
        QCOMPARE(rig.platform.masks, 1);
        CHECK_RESULT(rig.key(KEY_V, false), true);
        QVERIFY2(!rig.key(KEY_V, true).first, "plain V after Win is released");
    }

    void hotkeys_need_exactly_their_modifiers() {
        Rig rig = hotkey_rig();
        CHECK_RESULT(rig.key(KEY_V, true), false);
        rig.key(KEY_V, false);
        rig.key(LWIN, true);
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(KEY_V, true), false);
        rig.key(KEY_V, false);
        rig.key(LWIN, false);
        QVERIFY2(rig.platform.masks == 0, "nothing was swallowed");
    }

    void a_key_held_before_the_modifiers_is_left_alone() {
        Rig rig = hotkey_rig();
        rig.key(KEY_V, true);
        rig.key(LWIN, true);
        CHECK_RESULT(rig.key(KEY_V, true), false);  // auto-repeat
        QVERIFY(!rig.key(KEY_V, false).first);
    }

    void injected_keys_trigger_hotkeys_once_and_swallow_release() {
        Rig rig = hotkey_rig();
        rig.key(LWIN, true);
        const KeyInput press{KEY_V, true, true};
        CHECK_RESULT(rig.raw_key(press), true, clipboard_hotkey());
        CHECK_RESULT(rig.raw_key(press), true);
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_V, false, true}), true);
    }

    void unbinding_keeps_swallowing_the_pending_release() {
        Rig rig = hotkey_rig();
        rig.key(LWIN, true);
        rig.key(KEY_V, true);
        rig.key(LWIN, false);
        rig.engine.unbind_hotkey("clipboard");
        QVERIFY(rig.engine.hooks_needed());
        QVERIFY(rig.key(KEY_V, false).first);
        QVERIFY(!rig.engine.hooks_needed());
        rig.key(LWIN, true);
        CHECK_RESULT(rig.key(KEY_V, true), false);
    }

    void print_screen_and_function_keys_bind_without_modifiers() {
        Rig rig;
        QVERIFY(rig.engine.bind_hotkey("capture", Modifiers(), VK_PRINT_SCREEN));
        CHECK_RESULT(rig.key(VK_PRINT_SCREEN, true), true, Event::hotkey("capture"));
        CHECK_RESULT(rig.key(VK_PRINT_SCREEN, false), true);
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(VK_PRINT_SCREEN, true), false);  // Shift+PrtSc is another combination
        rig.key(VK_PRINT_SCREEN, false);
        rig.key(LSHIFT, false);
        QVERIFY(!rig.engine.bind_hotkey("bare", Modifiers(), KEY_V));
        constexpr uint32_t F1 = 0x70, F12 = 0x7B, F24 = 0x87;
        QVERIFY(rig.engine.bind_hotkey("full", Modifiers(), F12));
        CHECK_RESULT(rig.key(F12, true), true, Event::hotkey("full"));
        CHECK_RESULT(rig.key(F12, false), true);
        rig.key(LCTRL, true);
        CHECK_RESULT(rig.key(F12, true), false);
        rig.key(F12, false);
        rig.key(LCTRL, false);
        QVERIFY(rig.engine.bind_hotkey("first", Modifiers(), F1));
        QVERIFY(rig.engine.bind_hotkey("last", Modifiers(), F24));
        QVERIFY(!rig.engine.bind_hotkey("past", Modifiers(), F24 + 1));
    }

    void recording_swallows_win_combinations_and_reports_them_once() {
        Rig rig = capture_rig();
        const Modifiers win_shift = *Modifiers::parse({"win", "shift"});
        CHECK_RESULT(rig.key(LWIN, true), false);  // Win itself reaches the edit
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(KEY_S, true), true, Event::captured(win_shift, KEY_S));
        CHECK_RESULT(rig.key(KEY_S, true), true);  // auto-repeat
        CHECK_RESULT(rig.key(KEY_S, false), true);
        rig.key(LSHIFT, false);
        QVERIFY(!rig.key(LWIN, false).first);
        QVERIFY2(rig.platform.masks == 1, "the Start menu stays closed");
    }

    // ------------------------------------------------------------ watchers

    void wheel_watchers_hear_only_their_area_and_never_swallow() {
        Rig rig;
        rig.engine.watch_wheel("stitch", Rect{0, 0, 100, 100});
        rig.engine.watch_wheel("gif", std::nullopt);
        const auto [suppress, events] = rig.mouse(MouseInput::wheel(-240, false, 50, 50));
        QVERIFY(!suppress);
        QCOMPARE(events.size(), size_t(2));
        CHECK_RESULT(rig.mouse(MouseInput::wheel(-240, false, 150, 50)), false, Event::wheel("gif", 150, 50, -240, false));
        rig.engine.unwatch_wheel("gif");
        CHECK_RESULT(rig.mouse(MouseInput::wheel(-240, false, 150, 50)), false);
    }

    void key_watchers_hear_presses_and_releases_without_swallowing() {
        Rig rig;
        rig.engine.watch_keys("stitch", {0x10, LSHIFT});
        CHECK_RESULT(rig.key(LSHIFT, true), false, Event::key("stitch", LSHIFT, true));
        QCOMPARE(rig.key(LSHIFT, false).second.size(), size_t(1));
        CHECK_RESULT(rig.key(0x41, true), false);
    }

    // What was held before the press: a release the hook never heard cannot leave a modifier behind.
    void key_watchers_are_told_the_modifiers_of_a_press() {
        Rig rig;
        rig.engine.watch_keys("keys", {LSHIFT, KEY_V});
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(KEY_V, true), false, Event::key("keys", KEY_V, true, Modifiers::SHIFT));
        CHECK_RESULT(rig.key(LSHIFT, true), false, Event::key("keys", LSHIFT, true, Modifiers::SHIFT));
        CHECK_RESULT(rig.key(KEY_V, false), false, Event::key("keys", KEY_V, false));
        rig.release(LSHIFT);
        CHECK_RESULT(rig.key(KEY_V, true), false, Event::key("keys", KEY_V, true));
    }

    void key_watchers_do_not_hear_keys_nobody_pressed() {
        Rig rig;
        rig.engine.watch_keys("keys", {KEY_V});
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_V, true, true, true}), false);
        // Another program's are heard, such as those of a remote desktop.
        QCOMPARE(rig.raw_key(KeyInput{KEY_V, true, true}).second.size(), size_t(1));
    }

    // ------------------------------------------------------------ lifetime

    void hooks_are_needed_only_while_something_listens_or_waits_for_a_release() {
        Rig rig({{ctrl(), Button::Left}});
        rig.start_ctrl_left();
        rig.with([](Engine &e, Events &out) { e.configure_gestures({{ctrl(), Button::Left}}, false, out); });
        QVERIFY2(rig.engine.hooks_needed(), "the swallowed press still waits for its release");
        rig.mouse(MouseInput::up(Button::Left, 0, 0));
        QVERIFY(!rig.engine.hooks_needed());
        QVERIFY(rig.engine.take_sync_request());
        QVERIFY(!rig.engine.take_sync_request());
        rig.engine.watch_keys("stitch", {0x10});
        QVERIFY(rig.engine.hooks_needed());
    }

    void a_failure_disables_everything_and_releases_claims() {
        Rig rig({{ctrl(), Button::Left}});
        rig.engine.configure_side_buttons(true, {Button::X2}, false);
        const uint64_t id = rig.start_ctrl_left();
        CHECK_EVENTS(rig.with([](Engine &e, Events &out) { e.fail("hook lost", out); }), cancel(id, 10, 20),
            Event::failure("hook lost"));
        QVERIFY(!rig.engine.hooks_needed());
        CHECK_RESULT(rig.mouse(MouseInput::up(Button::Left, 0, 0)), false);
    }

    void claimedKeysGoToTheWindowWithTheirRepeatAndRelease() {
        Rig rig = claim_rig();
        QVERIFY(rig.engine.hooks_needed());
        CHECK_RESULT(rig.key(KEY_DOWN, true), true, claimed(KEY_DOWN, true));
        CHECK_RESULT(rig.key(KEY_DOWN, true), true, claimed(KEY_DOWN, true, {}, true));
        CHECK_RESULT(rig.key(KEY_DOWN, false), true, claimed(KEY_DOWN, false));
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(KEY_DOWN, true), true, claimed(KEY_DOWN, true, Modifiers::SHIFT));
        CHECK_RESULT(rig.key(KEY_DOWN, false), true, claimed(KEY_DOWN, false, Modifiers::SHIFT));
        rig.key(LSHIFT, false);
        // Only the exact combinations: Ctrl+Down and other keys stay with the foreground program.
        rig.key(LCTRL, true);
        CHECK_RESULT(rig.key(KEY_DOWN, true), false);
        CHECK_RESULT(rig.key(KEY_DOWN, false), false);
        rig.key(LCTRL, false);
        CHECK_RESULT(rig.key(KEY_J, true), false);
        CHECK_RESULT(rig.key(KEY_J, false), false);
        rig.engine.claim_keys("clipboard", {});
        QVERIFY(!rig.engine.hooks_needed());
        CHECK_RESULT(rig.key(KEY_DOWN, true), false);
    }

    void theClaimTakesInjectedKeysButLeavesEarlierAndOwnKeys() {
        Rig rig = claim_rig();
        // Remote-control tools inject what is typed.
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_RETURN, true, true}), true, claimed(KEY_RETURN, true));
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_RETURN, false, true}), true, claimed(KEY_RETURN, false));
        // The paste's Ctrl+V is no claimed combination.
        rig.key(LCTRL, true);
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_V, true, true}), false);
        CHECK_RESULT(rig.raw_key(KeyInput{KEY_V, false, true}), false);
        rig.key(LCTRL, false);
        // Down before the claim: its press went to the foreground program, which keeps its repeat and release.
        rig.engine.claim_keys("clipboard", {});
        rig.key(KEY_DOWN, true);
        rig.engine.claim_keys("clipboard", {{Modifiers(), KEY_DOWN}});
        CHECK_RESULT(rig.key(KEY_DOWN, true), false);
        CHECK_RESULT(rig.key(KEY_DOWN, false), false);
        // A window of this process in front gets its keys itself.
        rig.platform.own_foreground = true;
        CHECK_RESULT(rig.key(KEY_DOWN, true), false);
        CHECK_RESULT(rig.key(KEY_DOWN, false), false);
    }

    void endingTheClaimStillSwallowsThePendingRelease() {
        Rig rig = claim_rig();
        CHECK_RESULT(rig.key(KEY_RETURN, true), true, claimed(KEY_RETURN, true));
        rig.engine.claim_keys("clipboard", {});
        QVERIFY2(rig.engine.hooks_needed(), "the release is still due");
        CHECK_RESULT(rig.key(KEY_RETURN, true), true);
        CHECK_RESULT(rig.key(KEY_RETURN, false), true);
        QVERIFY(!rig.engine.hooks_needed());
        // Failure drops the claim and anything pending.
        Rig failing = claim_rig();
        failing.key(KEY_DOWN, true);
        failing.with([](Engine &engine, Events &events) { engine.fail("test", events); });
        QVERIFY(!failing.engine.hooks_needed());
        CHECK_RESULT(failing.key(KEY_DOWN, false), false);
        CHECK_RESULT(failing.key(KEY_DOWN, true), false);
    }

    void aClaimedKeyKeepsItsModifiersFromActingAlone() {
        // A lone Shift or Ctrl would switch the input method of the program in front.
        Rig rig;
        rig.engine.claim_keys("clipboard", {{Modifiers::SHIFT, KEY_DOWN}, {Modifiers::CTRL, KEY_J}});
        rig.key(LSHIFT, true);
        CHECK_RESULT(rig.key(KEY_DOWN, true), true, claimed(KEY_DOWN, true, Modifiers::SHIFT));
        CHECK_RESULT(rig.key(KEY_DOWN, false), true, claimed(KEY_DOWN, false, Modifiers::SHIFT));
        QVERIFY(!rig.key(LSHIFT, false).first);
        QCOMPARE(rig.platform.masks, 1);
        rig.key(LCTRL, true);
        rig.key(KEY_J, true);
        rig.key(KEY_J, false);
        QVERIFY(!rig.key(LCTRL, false).first);
        QCOMPARE(rig.platform.masks, 2);
        // A Shift tap of the user's own stays as it is.
        rig.key(LSHIFT, true);
        rig.key(LSHIFT, false);
        QCOMPARE(rig.platform.masks, 2);
    }

    void macModifiersFollowTheFlagsOfEachEvent() {
        using namespace mac_map;
        HeldModifiers held;
        std::vector<std::pair<uint32_t, bool>> seen;
        const auto update = [&](uint64_t flags) {
            seen.clear();
            held.update(flags, [&](uint32_t vk, bool pressed) {
                // Still answers as before the change.
                QCOMPARE(held.held(vk), !pressed);
                seen.emplace_back(vk, pressed);
            });
        };
        using Seen = std::vector<std::pair<uint32_t, bool>>;
        // Right Control with its device bit, then left Option named by no side bit.
        update(FLAG_CONTROL | 0x2000);
        QCOMPARE(seen, (Seen{{RWIN, true}}));
        update(FLAG_CONTROL | 0x2000 | FLAG_OPTION);
        QCOMPARE(seen, (Seen{{LALT, true}}));
        // Both sides of Command, one released.
        update(FLAG_COMMAND | 0x18);
        QCOMPARE(seen, (Seen{{RWIN, false}, {LALT, false}, {LCTRL, true}, {RCTRL, true}}));
        update(FLAG_COMMAND | 0x10);
        QCOMPARE(seen, (Seen{{LCTRL, false}}));
        // A release that went unreported shows in the next event's flags.
        update(0);
        QCOMPARE(seen, (Seen{{RCTRL, false}}));
        QVERIFY(!held.held(RCTRL));
    }

    void macScrollingMakesWheelNotches() {
        using mac_map::ScrollNotches;
        ScrollNotches scroll;
        QCOMPARE(scroll.wheel(1, 10), 120);
        QCOMPARE(scroll.wheel(-3, -90), -360);
        QCOMPARE(scroll.wheel(0, -2), -120);
        QCOMPARE(scroll.wheel(0, 0), 0);
        // A trackpad's stream: nothing until a notch's worth has passed, the rest carried on.
        QCOMPARE(scroll.continuous(60), 0);
        QCOMPARE(scroll.continuous(60), 120);
        QCOMPARE(scroll.continuous(80), 120);
        QCOMPARE(scroll.continuous(90), 0);
        QCOMPARE(scroll.continuous(-40), 0);
        QCOMPARE(scroll.continuous(-60), -120);
        QCOMPARE(scroll.continuous(250), 240);
    }
};

LOGIC_SUITE(InputEngineTests)
#include "test_input_engine.moc"

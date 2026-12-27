#include "core/mac_input_hooks.h"
#include "core/logger.h"
#include "core/mac_hotkeys.h"
#include "core/mac_input_map.h"
#include "core/permissions.h"
#include <array>
#include <atomic>
#include <cmath>
#include <future>
#include <pthread.h>
#include <set>
#include <thread>
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

namespace jietuba::mac {
namespace {
using input::Button;
using input::MouseInput;
namespace map = input::mac_map;

// How often a refused tap is tried again and an installed one checks that it may stay.
constexpr CFTimeInterval RETRY_SECONDS = 1.0;

// A tap left in place after the permission is taken away can hold up all input, so it goes then.
bool permitted() { return permissions::allowed(permissions::Kind::Accessibility); }

uint8_t bit(Button button) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(button)); }

CGMouseButton button_number(Button button) {
    switch (button) {
    case Button::Left: return kCGMouseButtonLeft;
    case Button::Right: return kCGMouseButtonRight;
    case Button::Middle: return kCGMouseButtonCenter;
    case Button::X1: return static_cast<CGMouseButton>(3);
    case Button::X2: return static_cast<CGMouseButton>(4);
    }
    return kCGMouseButtonLeft;
}

struct Scroll {
    map::ScrollNotches vertical, horizontal;
};

// The wheel notches of a scroll event, vertical then horizontal; the sideways sign is turned to Windows'.
std::pair<int32_t, int32_t> notches(CGEventRef event, Scroll &scroll) {
    const auto field = [event](CGEventField name) { return CGEventGetIntegerValueField(event, name); };
    if (field(kCGScrollWheelEventIsContinuous))
        return {scroll.vertical.continuous(field(kCGScrollWheelEventPointDeltaAxis1)), scroll.horizontal.continuous(-field(kCGScrollWheelEventPointDeltaAxis2))};
    return {scroll.vertical.wheel(field(kCGScrollWheelEventDeltaAxis1), field(kCGScrollWheelEventPointDeltaAxis1)),
            scroll.horizontal.wheel(-field(kCGScrollWheelEventDeltaAxis2), -field(kCGScrollWheelEventPointDeltaAxis2))};
}

// The mouse input of an event, without the button of a scroll or a move.
MouseInput mouse_input(CGEventRef event) {
    const CGPoint at = CGEventGetLocation(event);
    // Screen points, as Qt names positions here.
    auto input = MouseInput::move(static_cast<int32_t>(std::floor(at.x)), static_cast<int32_t>(std::floor(at.y)));
    input.timestamp = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000;
    return input;
}

std::optional<Button> event_button(CGEventRef event) {
    return map::button_of_number(CGEventGetIntegerValueField(event, kCGMouseEventButtonNumber));
}

struct EventPlatform final : input::Platform {
    const map::HeldModifiers &modifiers;
    // The key this event repeats, which was therefore down before it.
    uint32_t repeating = 0;
    bool own = false;
    explicit EventPlatform(const map::HeldModifiers &modifiers) : modifiers(modifiers) {}
    bool key_held(uint32_t vk) const override { return modifiers.held(vk) || (vk && vk == repeating); }
    // Releasing a modifier opens no menu here.
    std::optional<std::string> mask_menu() override { return std::nullopt; }
    bool foreground_is_own() const override { return own; }
};
}

struct InputTap::Impl : std::enable_shared_from_this<InputTap::Impl> {
    WithEngine with_engine;
    std::atomic<uintptr_t> marker{0};
    std::atomic<bool> installed{false};
    // Virtual keys by key code, read on the tap thread; the layout may be asked only on the main one.
    std::array<std::atomic<int>, 128> keys{};

    // The tap thread's own.
    std::thread thread;
    CFRunLoopRef loop = nullptr;
    CFRunLoopSourceRef wake = nullptr;
    std::atomic<bool> quit{false};
    CFMachPortRef tap = nullptr;
    CFRunLoopSourceRef tap_source = nullptr;
    CFRunLoopTimerRef timer = nullptr;
    bool refusal_logged = false;
    map::HeldModifiers modifiers;
    std::set<uint32_t> keys_down;
    bool caps_lock = false;
    // Buttons the engine was told are down, and those whose press it swallowed.
    uint8_t down = 0, swallowed = 0;
    Scroll scroll;

    // The main thread's own.
    bool alive = true;
    id global_monitor = nil, local_monitor = nil, observer = nil;
    Scroll watched_scroll;

    bool own(CGEventRef event) const {
        if (CGEventGetIntegerValueField(event, kCGEventSourceUnixProcessID) != getpid()) return false;
        const uintptr_t test = marker.load(std::memory_order_acquire);
        return !test || static_cast<uintptr_t>(CGEventGetIntegerValueField(event, kCGEventSourceUserData)) != test;
    }

    void read_layout() {
        for (size_t code = 0; code < keys.size(); ++code) keys[code].store(virtual_key(static_cast<quint32>(code)), std::memory_order_relaxed);
    }

    static void layout_changed(CFNotificationCenterRef, void *impl, CFNotificationName, const void *, CFDictionaryRef) {
        @autoreleasepool {
            static_cast<Impl *>(impl)->read_layout();
        }
    }

    void update_modifiers(CGEventFlags flags, input::Engine &engine, EventPlatform &platform, input::Events &out) {
        modifiers.update(flags, [&](uint32_t vk, bool pressed) { engine.on_key({vk, pressed}, platform, out); });
    }

    // Whether the event is kept from the other programs.
    bool handle(CGEventType type, CGEventRef event) {
        const CGEventFlags flags = CGEventGetFlags(event);
        EventPlatform platform(modifiers);
        platform.own = CGEventGetIntegerValueField(event, kCGEventTargetUnixProcessID) == getpid();
        bool swallow = false;
        const auto run = [&](const auto &body) {
            with_engine([&](input::Engine &engine, input::Events &out) {
                update_modifiers(flags, engine, platform, out);
                body(engine, out);
            }, false);
        };
        switch (type) {
        case kCGEventFlagsChanged: {
            // Caps Lock tells only that it turned on or off.
            const bool on = flags & map::FLAG_CAPS_LOCK;
            const bool turned = CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode) == map::CODE_CAPS_LOCK && on != std::exchange(caps_lock, on);
            run([&](input::Engine &engine, input::Events &out) {
                if (!turned) return;
                for (const bool pressed : {true, false}) engine.on_key({map::VK_CAPS_LOCK, pressed, false, false, true, map::CODE_CAPS_LOCK}, platform, out);
            });
            break;
        }
        case kCGEventKeyDown:
        case kCGEventKeyUp: {
            const auto code = static_cast<size_t>(CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode));
            const uint32_t named = code < keys.size() ? keys[code].load(std::memory_order_relaxed) : 0;
            const uint32_t vk = named ? named : map::unnamed_key(code);
            if (!vk) break;
            const auto key = [&](bool down) { return input::KeyInput{vk, down, false, false, !named, static_cast<int32_t>(code)}; };
            const bool pressed = type == kCGEventKeyDown;
            const bool repeat = pressed && CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
            run([&](input::Engine &engine, input::Events &out) {
                // A release nobody reported, as during secure input.
                if (pressed && !repeat && keys_down.count(vk)) engine.on_key(key(false), platform, out);
                platform.repeating = repeat ? vk : 0;
                swallow = engine.on_key(key(pressed), platform, out);
                if (pressed) keys_down.insert(vk);
                else keys_down.erase(vk);
            });
            break;
        }
        case kCGEventLeftMouseDown:
        case kCGEventRightMouseDown:
        case kCGEventOtherMouseDown:
        case kCGEventLeftMouseUp:
        case kCGEventRightMouseUp:
        case kCGEventOtherMouseUp: {
            const auto button = event_button(event);
            if (!button) break;
            const bool pressed = type == kCGEventLeftMouseDown || type == kCGEventRightMouseDown || type == kCGEventOtherMouseDown;
            auto input = mouse_input(event);
            input.button = *button;
            run([&](input::Engine &engine, input::Events &out) {
                if (pressed && (down & bit(*button))) {
                    engine.cancel(out);
                    input.action = MouseInput::Action::Up;
                    engine.on_mouse(input, platform, out);
                }
                input.action = pressed ? MouseInput::Action::Down : MouseInput::Action::Up;
                swallow = engine.on_mouse(input, platform, out);
                down = static_cast<uint8_t>(pressed ? down | bit(*button) : down & ~bit(*button));
                swallowed = static_cast<uint8_t>(pressed && swallow ? swallowed | bit(*button) : swallowed & ~bit(*button));
            });
            break;
        }
        case kCGEventMouseMoved:
        case kCGEventLeftMouseDragged:
        case kCGEventRightMouseDragged:
        case kCGEventOtherMouseDragged: {
            const auto input = mouse_input(event);
            run([&](input::Engine &engine, input::Events &out) { engine.on_mouse(input, platform, out); });
            // Nobody else saw this button go down: the pointer still moves, as with no button.
            const auto button = event_button(event);
            if (type != kCGEventMouseMoved && button && (swallowed & bit(*button))) CGEventSetType(event, kCGEventMouseMoved);
            break;
        }
        case kCGEventScrollWheel: {
            const auto [vertical, horizontal] = notches(event, scroll);
            auto input = mouse_input(event);
            input.action = MouseInput::Action::Wheel;
            run([&](input::Engine &engine, input::Events &out) {
                // Part of a trackpad's stream that makes no notch yet is still kept while a selection is dragged.
                swallow = engine.dragging();
                if (vertical) {
                    input.delta = vertical;
                    swallow = engine.on_mouse(input, platform, out) || swallow;
                }
                if (horizontal) {
                    input.delta = horizontal;
                    input.horizontal = true;
                    swallow = engine.on_mouse(input, platform, out) || swallow;
                }
            });
            break;
        }
        default: break;
        }
        return swallow;
    }

    // Tells the engine that everything it believes down is up, so that nothing stays claimed or held.
    void release_all(bool only_released_buttons) {
        with_engine([&](input::Engine &engine, input::Events &out) {
            EventPlatform platform(modifiers);
            engine.cancel(out);
            for (const Button button : input::ALL_BUTTONS) {
                if (!(down & bit(button))) continue;
                if (only_released_buttons && CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState, button_number(button))) continue;
                engine.on_mouse(MouseInput::up(button, 0, 0), platform, out);
                down = static_cast<uint8_t>(down & ~bit(button));
                swallowed = static_cast<uint8_t>(swallowed & ~bit(button));
            }
            for (const uint32_t vk : keys_down) engine.on_key({vk, false}, platform, out);
            keys_down.clear();
            update_modifiers(0, engine, platform, out);
        }, true);
    }

    static CGEventRef callback(CGEventTapProxy, CGEventType type, CGEventRef event, void *impl) {
        @autoreleasepool {
            auto *self = static_cast<Impl *>(impl);
            try {
                if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
                    // What happened meanwhile went unseen.
                    self->release_all(true);
                    if (self->tap && permitted()) CGEventTapEnable(self->tap, true);
                    else self->sync_tap();
                    return event;
                }
                if (self->own(event)) return event;
                return self->handle(type, event) ? nullptr : event;
            } catch (...) {
                return event;
            }
        }
    }

    bool install() {
        if (tap) return true;
        CGEventMask mask = 0;
        for (const CGEventType type : {kCGEventKeyDown, kCGEventKeyUp, kCGEventFlagsChanged, kCGEventMouseMoved, kCGEventScrollWheel, kCGEventLeftMouseDown,
                                       kCGEventLeftMouseUp, kCGEventLeftMouseDragged, kCGEventRightMouseDown, kCGEventRightMouseUp, kCGEventRightMouseDragged,
                                       kCGEventOtherMouseDown, kCGEventOtherMouseUp, kCGEventOtherMouseDragged})
            mask |= CGEventMaskBit(type);
        // At the session, where what remote control and other programs post arrives along with the hardware's.
        tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, mask, callback, this);
        if (!tap) return false;
        tap_source = CFMachPortCreateRunLoopSource(nullptr, tap, 0);
        CFRunLoopAddSource(loop, tap_source, kCFRunLoopCommonModes);
        caps_lock = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kCGEventFlagMaskAlphaShift;
        CGEventTapEnable(tap, true);
        installed.store(true, std::memory_order_release);
        return true;
    }

    void remove() {
        if (!tap) return;
        CGEventTapEnable(tap, false);
        CFRunLoopRemoveSource(loop, tap_source, kCFRunLoopCommonModes);
        CFMachPortInvalidate(tap);
        CFRelease(std::exchange(tap_source, nullptr));
        CFRelease(std::exchange(tap, nullptr));
        installed.store(false, std::memory_order_release);
        release_all(false);
    }

    void set_timer(bool on) {
        if (on == (timer != nullptr)) return;
        if (on) {
            CFRunLoopTimerContext context{0, this, nullptr, nullptr, nullptr};
            timer = CFRunLoopTimerCreate(
                nullptr, CFAbsoluteTimeGetCurrent() + RETRY_SECONDS, RETRY_SECONDS, 0, 0,
                [](CFRunLoopTimerRef, void *impl) {
                    @autoreleasepool {
                        auto *self = static_cast<Impl *>(impl);
                        // The notice that the system disabled the tap only comes with further input.
                        if (self->tap && !CGEventTapIsEnabled(self->tap)) {
                            self->release_all(true);
                            CGEventTapEnable(self->tap, true);
                        }
                        // Only a change needs a look at the engine.
                        if (permitted() != (self->tap != nullptr)) self->sync_tap();
                    }
                },
                &context);
            CFRunLoopAddTimer(loop, timer, kCFRunLoopCommonModes);
        } else {
            CFRunLoopTimerInvalidate(timer);
            CFRelease(std::exchange(timer, nullptr));
        }
    }

    // Tap thread.
    void sync_tap() {
        try {
            bool intercept = false, watched = false, foreground = false;
            with_engine([&](input::Engine &engine, input::Events &) {
                intercept = engine.interception_needed();
                watched = engine.mouse_watched();
                foreground = engine.foreground_needed();
            }, true);
            const bool allowed = intercept && permitted();
            const bool tapped = allowed && install();
            if (!tapped) remove();
            if (intercept && !tapped && !std::exchange(refusal_logged, true)) {
                if (allowed) log_warning(T("无法监听系统输入，鼠标手势和侧键暂不可用，稍后重试"), "Input");
                else log_info(T("没有辅助功能权限，鼠标手势和侧键未启用，授权后自动启用"), "Input");
            }
            if (tapped && std::exchange(refusal_logged, false)) log_info(T("鼠标手势和侧键已启用"), "Input");
            set_timer(intercept);
            // Held by the block: it may run after the tap is gone.
            const std::shared_ptr<Impl> self = shared_from_this();
            const bool monitors = watched && !tapped;
            dispatch_async(dispatch_get_main_queue(), ^{
                @autoreleasepool {
                    sync_main(self, monitors, foreground);
                }
            });
        } catch (...) {
            // Out of memory; the tap stays as it is until the next request.
        }
    }

    // Mouse events that are only watched, on the main thread.
    void observe(NSEvent *event) {
        CGEventRef cg = event.CGEvent;
        if (!cg || own(cg)) return;
        std::array<MouseInput, 2> inputs{mouse_input(cg), mouse_input(cg)};
        int count = 1;
        switch (event.type) {
        case NSEventTypeLeftMouseDown:
        case NSEventTypeRightMouseDown:
        case NSEventTypeOtherMouseDown:
        case NSEventTypeLeftMouseUp:
        case NSEventTypeRightMouseUp:
        case NSEventTypeOtherMouseUp: {
            const auto button = event_button(cg);
            if (!button) return;
            const bool pressed = event.type == NSEventTypeLeftMouseDown || event.type == NSEventTypeRightMouseDown || event.type == NSEventTypeOtherMouseDown;
            inputs[0].action = pressed ? MouseInput::Action::Down : MouseInput::Action::Up;
            inputs[0].button = *button;
            break;
        }
        case NSEventTypeScrollWheel: {
            const auto [vertical, horizontal] = notches(cg, watched_scroll);
            count = 0;
            for (const bool sideways : {false, true}) {
                const int32_t delta = sideways ? horizontal : vertical;
                if (!delta) continue;
                inputs[count].action = MouseInput::Action::Wheel;
                inputs[count].delta = delta;
                inputs[count].horizontal = sideways;
                ++count;
            }
            break;
        }
        default: break;
        }
        with_engine([&](input::Engine &engine, input::Events &out) {
            for (int i = 0; i < count; ++i) engine.observe(inputs[i], out);
        }, true);
    }

    static void sync_main(const std::shared_ptr<Impl> &self, bool monitors, bool foreground) {
        if (!self->alive) return;
        if (monitors && !self->global_monitor) {
            const NSEventMask mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown | NSEventMaskRightMouseUp
                | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp | NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged
                | NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged | NSEventMaskScrollWheel;
            Impl *impl = self.get();
            // One sees the other programs' events, the other this one's.
            self->global_monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:mask handler:^(NSEvent *event) { impl->observe(event); }];
            self->local_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                                        handler:^NSEvent *(NSEvent *event) {
                                                                            impl->observe(event);
                                                                            return event;
                                                                        }];
        } else if (!monitors) {
            self->remove_monitors();
        }
        if (foreground && !self->observer) {
            Impl *impl = self.get();
            self->observer = [NSWorkspace.sharedWorkspace.notificationCenter
                addObserverForName:NSWorkspaceDidActivateApplicationNotification
                            object:nil
                             queue:nil
                        usingBlock:^(NSNotification *notification) {
                            // The window handle of a foreground change is the application's process.
                            const pid_t process = static_cast<NSRunningApplication *>(notification.userInfo[NSWorkspaceApplicationKey]).processIdentifier;
                            impl->with_engine([&](input::Engine &engine, input::Events &out) { engine.on_foreground(process, out); }, true);
                        }];
        } else if (!foreground) {
            self->remove_observer();
        }
    }

    void remove_monitors() {
        if (global_monitor) [NSEvent removeMonitor:global_monitor];
        if (local_monitor) [NSEvent removeMonitor:local_monitor];
        global_monitor = local_monitor = nil;
    }

    void remove_observer() {
        if (observer) [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer];
        observer = nil;
    }

    void run(std::promise<void> &ready) {
        // Every input event of the session waits for this thread.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        @autoreleasepool {
            loop = CFRunLoopGetCurrent();
            CFRetain(loop);
            CFRunLoopSourceContext context{};
            context.info = this;
            context.perform = [](void *impl) {
                @autoreleasepool {
                    auto *self = static_cast<Impl *>(impl);
                    if (self->quit.load()) CFRunLoopStop(self->loop);
                    else self->sync_tap();
                }
            };
            wake = CFRunLoopSourceCreate(nullptr, 0, &context);
            CFRunLoopAddSource(loop, wake, kCFRunLoopCommonModes);
            ready.set_value();
            CFRunLoopRun();
            set_timer(false);
            remove();
        }
    }

    void signal() {
        CFRunLoopSourceSignal(wake);
        CFRunLoopWakeUp(loop);
    }
};

InputTap::InputTap(WithEngine with_engine) : impl_(std::make_shared<Impl>()) {
    @autoreleasepool {
        impl_->with_engine = std::move(with_engine);
        impl_->read_layout();
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), impl_.get(), Impl::layout_changed,
                                        kTISNotifySelectedKeyboardInputSourceChanged, nullptr, CFNotificationSuspensionBehaviorDeliverImmediately);
        std::promise<void> ready;
        auto started = ready.get_future();
        impl_->thread = std::thread([impl = impl_.get(), ready = std::move(ready)]() mutable { impl->run(ready); });
        started.wait();
    }
}

InputTap::~InputTap() {
    @autoreleasepool {
        impl_->alive = false;
        impl_->remove_monitors();
        impl_->remove_observer();
        CFNotificationCenterRemoveEveryObserver(CFNotificationCenterGetDistributedCenter(), impl_.get());
        impl_->quit.store(true);
        impl_->signal();
        impl_->thread.join();
        CFRelease(impl_->wake);
        CFRelease(impl_->loop);
        impl_->wake = nullptr;
        impl_->loop = nullptr;
    }
}

void InputTap::sync() { impl_->signal(); }

void InputTap::set_test_marker(uintptr_t marker) { impl_->marker.store(marker, std::memory_order_release); }

bool InputTap::installed() const { return impl_->installed.load(std::memory_order_acquire); }
}

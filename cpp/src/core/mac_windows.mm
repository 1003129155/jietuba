#include "core/mac_windows.h"
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QWindow>
#include <algorithm>
#include <mutex>
#include <set>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
namespace {
constexpr char COVERS_SCREEN[] = "_jietuba_covers_screen";

// Above the menu bar and the Dock, below open menus.
NSInteger topmost_level() { return NSStatusWindowLevel; }
// Above open menus. The input method's candidate window is lower than the screen saver's level.
NSInteger covering_level() { return NSPopUpMenuWindowLevel + 2; }

NSWindow *native_window(quintptr view) {
    if (QGuiApplication::platformName() != "cocoa") return nil;
    return ((__bridge NSView *)reinterpret_cast<void *>(view)).window;
}

NSWindow *native_window(const QWindow *window) {
    return window && window->handle() ? native_window(quintptr(window->winId())) : nil;
}

bool covers_screen(const QWindow *window) { return window && window->property(COVERS_SCREEN).toBool(); }

bool owned_by(const QWindow *window, const QWindow *owner) {
    for (; window; window = window->transientParent())
        if (window == owner) return true;
    return false;
}

void settle(QWindow *window) {
    NSWindow *native = native_window(window);
    if (!native || window->parent()) return;
    const auto type = window->type();
    NSInteger level = native.level;
    if (type == Qt::Tool) {
        native.hidesOnDeactivate = NO;
        native.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
        if (window->flags().testFlag(Qt::WindowStaysOnTopHint)) level = std::max(level, topmost_level());
    }
    const QWindow *owner = window->transientParent();
    if (covers_screen(window)) {
        level = covering_level();
        native.animationBehavior = NSWindowAnimationBehaviorNone;
        native.styleMask |= NSWindowStyleMaskNonactivatingPanel;
    } else if (!owner && type == Qt::Popup) {
        // A menu opened without an owner belongs over the capture it was opened from.
        for (const auto *other : QGuiApplication::topLevelWindows())
            if (covers_screen(other) && other->isVisible()) owner = other;
    }
    // Clicking a window puts it above the others of its level, the ones it owns too.
    if (NSWindow *above = native_window(owner); above && above.level > NSNormalWindowLevel) level = std::max(level, above.level + 1);
    if (native.level != level) native.level = level;
}

// The window covering the screen now, and where the keys go when it hides.
struct Cover {
    QPointer<QWindow> window;
    NSRunningApplication *previous = nil;
    bool holds_keys = true;
};

Cover &cover() {
    static Cover current;
    return current;
}

void begin_cover(QWindow *window) {
    if (window->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) return;
    NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
    const bool ours = front.processIdentifier == NSRunningApplication.currentApplication.processIdentifier;
    cover() = Cover{window, ours ? nil : front, true};
}

void end_cover(QWindow *window) {
    if (cover().window != window) return;
    NSRunningApplication *previous = cover().previous;
    const bool give_back = cover().holds_keys && previous && !previous.terminated && NSApp.active;
    cover() = Cover();
    if (!give_back) return;
    [NSApp yieldActivationToApplication:previous];
    [previous activateFromApplication:NSRunningApplication.currentApplication options:0];
}

// Hiding the window makes the system pick another of the program's windows for the keys; the window is no
// longer visible by then, so only what took them before counts.
void follow_keys(QWindow *focus) {
    if (focus && cover().window && cover().window->isVisible()) cover().holds_keys = owned_by(focus, cover().window);
}

// Whether showing the window brings the program to the front, as for a dialog or the settings. The property
// is what Qt::WA_ShowWithoutActivating becomes on the window.
bool wants_front(const QWindow *window) {
    const auto type = window->type();
    return (type == Qt::Window || type == Qt::Dialog) && !window->parent() && !covers_screen(window)
        && !window->flags().testFlag(Qt::WindowDoesNotAcceptFocus) && !window->property("_q_showWithoutActivating").toBool();
}

class WindowBehavior : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched, QEvent *event) override {
        if ((event->type() != QEvent::Show && event->type() != QEvent::Hide) || !watched->isWindowType()) return false;
        auto *window = static_cast<QWindow *>(watched);
        if (event->type() == QEvent::Hide) {
            end_cover(window);
            return false;
        }
        if (covers_screen(window)) begin_cover(window);
        settle(window);
        // Showing can replace the native window, as when the window has become modal since it was created.
        QMetaObject::invokeMethod(window, [window] {
            if (!window->isVisible()) return;
            settle(window);
            if (wants_front(window) && !NSApp.active) [NSApp activateIgnoringOtherApps:YES];
        }, Qt::QueuedConnection);
        return false;
    }
};

std::mutex excluded_mutex;
std::set<quint32> excluded;
}

void install_window_behavior() {
    qGuiApp->installEventFilter(new WindowBehavior(qGuiApp));
    QObject::connect(qGuiApp, &QGuiApplication::focusWindowChanged, qGuiApp, follow_keys);
}

void set_covers_screen(QWindow &window) { window.setProperty(COVERS_SCREEN, true); }

bool set_topmost(quintptr view, bool topmost) {
    NSWindow *window = native_window(view);
    window.level = topmost ? topmost_level() : NSNormalWindowLevel;
    return window != nil;
}

bool set_click_through(quintptr view, bool enabled) {
    NSWindow *window = native_window(view);
    window.ignoresMouseEvents = enabled;
    return window != nil;
}

bool set_exclude_from_capture(quintptr view, bool exclude) {
    NSWindow *window = native_window(view);
    if (!window) return false;
    window.sharingType = exclude ? NSWindowSharingNone : NSWindowSharingReadOnly;
    // Some macOS versions ignore the sharing type in captures of the whole screen, so the program's own leave the window out by its number.
    const std::lock_guard lock(excluded_mutex);
    if (exclude) excluded.insert(static_cast<quint32>(window.windowNumber));
    else excluded.erase(static_cast<quint32>(window.windowNumber));
    return true;
}

std::vector<quint32> windows_excluded_from_capture() {
    const std::lock_guard lock(excluded_mutex);
    return {excluded.begin(), excluded.end()};
}
}

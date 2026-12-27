#include "core/mac_windows.h"
#include "core/platform_utils.h"
#include <QApplication>
#include <QWidget>
#include <QEvent>
#include <QGuiApplication>
#include <QPointer>
#include <QWindow>
#include <algorithm>
#include <mutex>
#include <set>
#import <AppKit/AppKit.h>
#import <objc/runtime.h>

@interface NSWindow (JietubaPreventsActivation)
- (void)_setPreventsActivation:(BOOL)prevents;
@end

namespace jietuba::mac {
namespace {
constexpr char COVERS_SCREEN[] = "_jietuba_covers_screen";
constexpr char KEEPS_FRONT[] = "_jietuba_keeps_front";
constexpr char TAKES_KEYS[] = "_jietuba_takes_keys";
constexpr char ABOVE_TOPMOST[] = "_jietuba_above_topmost";
// Set on a window shown while another application was in front.
constexpr char CAME_OVER[] = "_jietuba_came_over";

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

void keep_front(NSWindow *native, bool takes_keys) {
    native.styleMask |= NSWindowStyleMaskNonactivatingPanel;
    // The window server learns of the mask only as a window is created, and Qt adds none then.
    if ([native respondsToSelector:@selector(_setPreventsActivation:)]) [native _setPreventsActivation:YES];
    if ([native isKindOfClass:NSPanel.class]) static_cast<NSPanel *>(native).becomesKeyOnlyIfNeeded = !takes_keys;
}

bool keyboard_panel(const QWindow *window) { return window->property(KEEPS_FRONT).toBool() && window->property(TAKES_KEYS).toBool(); }

// Whether the window belongs to a panel that takes the keys without bringing the program forward, so it
// has to do the same. A menu without an owner belongs to the panel on screen.
bool of_keyboard_panel(const QWindow *window) {
    for (const QWindow *owner = window->transientParent(); owner; owner = owner->transientParent())
        if (keyboard_panel(owner)) return true;
    if (window->type() == Qt::Popup && !window->transientParent())
        for (const auto *other : QGuiApplication::topLevelWindows())
            if (other->isVisible() && keyboard_panel(other)) return true;
    return false;
}

bool resizes_by_edges(const QWindow *window) {
    for (const auto *widget : QApplication::topLevelWidgets())
        if (widget->windowHandle() == window) return widget->property(RESIZES_BY_EDGES).toBool();
    return false;
}

void settle(QWindow *window) {
    NSWindow *native = native_window(window);
    if (!native || window->parent()) return;
    const auto type = window->type();
    // Qt makes every window resizable, and the system then takes the presses on the edges of a frameless one too.
    if (window->flags().testFlag(Qt::FramelessWindowHint) && !resizes_by_edges(window)) native.styleMask &= ~NSWindowStyleMaskResizable;
    NSInteger level = native.level;
    if (type == Qt::Tool) {
        native.hidesOnDeactivate = NO;
        native.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
        if (window->flags().testFlag(Qt::WindowStaysOnTopHint)) level = std::max(level, topmost_level() + (window->property(ABOVE_TOPMOST).toBool() ? 1 : 0));
        if (window->property(KEEPS_FRONT).toBool()) keep_front(native, window->property(TAKES_KEYS).toBool());
    }
    if (of_keyboard_panel(window)) keep_front(native, true);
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
    cover() = Cover{window, program_in_front() ? nil : NSWorkspace.sharedWorkspace.frontmostApplication, true};
}

void bring_front(NSRunningApplication *application) {
    if (!application || application.terminated || !NSApp.active) return;
    [NSApp yieldActivationToApplication:application];
    [application activateFromApplication:NSRunningApplication.currentApplication options:0];
}

void end_cover(QWindow *window) {
    if (cover().window != window) return;
    NSRunningApplication *previous = cover().previous;
    const bool give_back = cover().holds_keys;
    cover() = Cover();
    if (give_back) bring_front(previous);
}

// The window the user last had the keys in, and the last application in front that is not this one.
QPointer<QWindow> &keys_window() {
    static QPointer<QWindow> window;
    return window;
}

NSRunningApplication *__strong &other_application() {
    static NSRunningApplication *application = nil;
    return application;
}

// How many windows that take the front have been shown.
int &front_windows_shown() {
    static int count = 0;
    return count;
}

// What Qt::WA_ShowWithoutActivating becomes on the window.
bool shows_in_place(const QWindow *window) { return window->property("_q_showWithoutActivating").toBool(); }

// Qt shows a dialog that blocks its owner as a sheet: over the top of the owner wherever the dialog was placed,
// and fixed there. The program's become windows of their own above the owner; the system's panels stay sheets.
void show_dialogs_as_windows() {
    using Begin = void (*)(NSWindow *, SEL, NSWindow *, void (^)(NSModalResponse));
    for (NSString *name in @[@"QNSWindow", @"QNSPanel"]) {
        for (const SEL selector : {@selector(beginSheet:completionHandler:), @selector(beginCriticalSheet:completionHandler:)}) {
            const auto begin_sheet = reinterpret_cast<Begin>([NSWindow instanceMethodForSelector:selector]);
            const auto begin = ^(NSWindow *owner, NSWindow *dialog, void (^done)(NSModalResponse)) {
                if (![NSStringFromClass(dialog.class) hasPrefix:@"QNS"]) return begin_sheet(owner, selector, dialog, done);
                [owner addChildWindow:dialog ordered:NSWindowAbove];
                [dialog makeKeyAndOrderFront:nil];
            };
            class_addMethod(NSClassFromString(name), selector, imp_implementationWithBlock(begin),
                            method_getTypeEncoding(class_getInstanceMethod(NSWindow.class, selector)));
        }
    }
}

// The dialog that blocks the window, if any.
QWindow *blocking_dialog(const QWindow *window) {
    for (auto *other : QGuiApplication::topLevelWindows())
        if (other != window && other->isVisible() && other->modality() == Qt::WindowModal && owned_by(other, window)) return other;
    return nullptr;
}

// Hiding the window makes the system pick another of the program's windows for the keys; the window is no
// longer visible by then, so only what took them before counts.
void follow_keys(QWindow *focus) {
    while (focus && focus->parent()) focus = focus->parent();
    // None has them for a moment while windows close one after another; the last to have had them still counts.
    if (!focus && NSApp.active) return;
    if (!keys_window() || keys_window()->isVisible()) keys_window() = focus;
    // The system keeps the keys from the owner of a sheet only.
    if (auto *dialog = focus ? blocking_dialog(focus) : nullptr) QMetaObject::invokeMethod(dialog, [dialog] { dialog->requestActivate(); }, Qt::QueuedConnection);
    // The system gives them to a window that shows in place too, as to one a capture opens before it hides.
    if (focus && !shows_in_place(focus) && cover().window && cover().window->isVisible()) cover().holds_keys = owned_by(focus, cover().window);
}

// Whether showing the window brings the program to the front, as for a dialog or the settings.
bool wants_front(const QWindow *window) {
    const auto type = window->type();
    return (type == Qt::Window || type == Qt::Dialog) && !window->parent() && !covers_screen(window)
        && !window->flags().testFlag(Qt::WindowDoesNotAcceptFocus) && !shows_in_place(window);
}

// Queued: another window may be about to take the place of the one that closes.
void go_back_unless_replaced(bool came_over) {
    QMetaObject::invokeMethod(qGuiApp, [came_over, shown = front_windows_shown()] {
        if (front_windows_shown() != shown) return;
        for (const auto *other : QGuiApplication::topLevelWindows())
            if (!came_over && other->isVisible() && (covers_screen(other) || wants_front(other))) return;
        bring_front(other_application());
    }, Qt::QueuedConnection);
}

// Closing the window the user typed in leaves the program in front, with nothing or only pinned images to
// take the keys. They go back to the application the window came up over.
void leave_front(QWindow *window) {
    if (keys_window() != window) return;
    QWindow *focus = QGuiApplication::focusWindow(), *owner = window->transientParent();
    // A toolbar without the keys has no use for those of a dialog over it.
    while (owner && owner->property(KEEPS_FRONT).toBool() && !owner->property(TAKES_KEYS).toBool()) owner = owner->transientParent();
    if (window->modality() == Qt::WindowModal) {
        QWindow *next = owner;
        while (next && next->flags().testFlag(Qt::WindowDoesNotAcceptFocus)) next = next->transientParent();
        if (next && next->isVisible()) next->requestActivate();
    }
    // Closed before its owner, it leaves the keys to that one.
    keys_window() = focus && focus->isVisible() ? focus : owner && owner->isVisible() ? owner : nullptr;
    const auto type = window->type();
    if (covers_screen(window) || (type != Qt::Window && type != Qt::Dialog && type != Qt::Tool) || (owner && owner->isVisible())) return;
    go_back_unless_replaced(window->property(CAME_OVER).toBool());
}

// On the first key the system fills the Services menu to look for its shortcuts, and waits seconds for
// another process.
void drop_services_menu() {
    NSMenu *services = NSApp.servicesMenu, *menu = services.supermenu;
    NSApp.servicesMenu = nil;
    const NSInteger index = menu && services ? [menu indexOfItemWithSubmenu:services] : -1;
    if (index < 0) return;
    if (index + 1 < menu.numberOfItems && [menu itemAtIndex:index + 1].separatorItem) [menu removeItemAtIndex:index + 1];
    [menu removeItemAtIndex:index];
}

// A Dock icon while a window that asks for one is shown. A minimized window counts as shown.
void update_dock_icon() {
    bool wanted = false;
    for (const auto *widget : QApplication::topLevelWidgets())
        wanted = wanted || (widget->isVisible() && widget->property(SHOWS_DOCK_ICON).toBool());
    const auto policy = wanted ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
    if (NSApp.activationPolicy != policy) [NSApp setActivationPolicy:policy];
}

class WindowBehavior : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched, QEvent *event) override {
        // Layouts take a control for smaller than its widget, by the shadow of a native one. The ones here fill theirs and would be cut off.
        if (event->type() == QEvent::Polish && watched->isWidgetType()) static_cast<QWidget *>(watched)->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        if ((event->type() != QEvent::Show && event->type() != QEvent::Hide) || !watched->isWindowType()) return false;
        auto *window = static_cast<QWindow *>(watched);
        if (event->type() == QEvent::Hide) {
            if (NSWindow *native = native_window(window); native.parentWindow) [native.parentWindow removeChildWindow:native];
            end_cover(window);
            leave_front(window);
            // Queued: another window may be about to take its place.
            QMetaObject::invokeMethod(qGuiApp, update_dock_icon, Qt::QueuedConnection);
            return false;
        }
        window->setProperty(CAME_OVER, !program_in_front());
        if (covers_screen(window) || wants_front(window)) ++front_windows_shown();
        if (covers_screen(window)) begin_cover(window);
        settle(window);
        // Showing can replace the native window, as when the window has become modal since it was created.
        QMetaObject::invokeMethod(window, [window] {
            if (!window->isVisible()) return;
            settle(window);
            update_dock_icon();
            if (wants_front(window) && !of_keyboard_panel(window) && !program_in_front()) [NSApp activateIgnoringOtherApps:YES];
        }, Qt::QueuedConnection);
        return false;
    }
};

std::mutex excluded_mutex;
std::set<quint32> excluded;
}

bool program_in_front() {
    return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == NSProcessInfo.processInfo.processIdentifier;
}

void install_window_behavior() {
    drop_services_menu();
    show_dialogs_as_windows();
    qGuiApp->installEventFilter(new WindowBehavior(qGuiApp));
    QObject::connect(qGuiApp, &QGuiApplication::focusWindowChanged, qGuiApp, follow_keys);
    const pid_t own = NSRunningApplication.currentApplication.processIdentifier;
    const auto remember = [own](NSRunningApplication *application) {
        if (application && application.processIdentifier != own) other_application() = application;
    };
    remember(NSWorkspace.sharedWorkspace.frontmostApplication);
    [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification object:nil queue:nil
                                                            usingBlock:^(NSNotification *notification) { remember(notification.userInfo[NSWorkspaceApplicationKey]); }];
}

bool come_forward() {
    if (program_in_front()) return false;
    [NSApp activateIgnoringOtherApps:YES];
    return true;
}

void go_back() { go_back_unless_replaced(true); }

void set_covers_screen(QWindow &window) { window.setProperty(COVERS_SCREEN, true); }

void set_keeps_front(QWindow &window, bool takes_keys) {
    window.setProperty(KEEPS_FRONT, true);
    window.setProperty(TAKES_KEYS, takes_keys);
}

void set_above_topmost(QWindow &window) { window.setProperty(ABOVE_TOPMOST, true); }

bool set_topmost(quintptr view, bool topmost) {
    NSWindow *window = native_window(view);
    window.level = topmost ? topmost_level() : NSNormalWindowLevel;
    return window != nil;
}

bool set_click_through(quintptr view, bool enabled) {
    NSWindow *window = native_window(view);
    if (window.ignoresMouseEvents != enabled) window.ignoresMouseEvents = enabled;
    return window != nil;
}

bool is_click_through(quintptr view) { return native_window(view).ignoresMouseEvents; }

void raise_in_place(quintptr view) { [native_window(view) orderFrontRegardless]; }

std::vector<quintptr> views_front_to_back() {
    std::vector<quintptr> views;
    for (NSNumber *number in [NSWindow windowNumbersWithOptions:0])
        if (NSView *view = [NSApp windowWithWindowNumber:number.integerValue].contentView) views.push_back(reinterpret_cast<quintptr>((__bridge void *)view));
    return views;
}

std::shared_ptr<void> watch_edge_resize(std::function<quintptr()> view, std::function<void()> resized) {
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    id observer = [center addObserverForName:NSWindowDidEndLiveResizeNotification object:nil queue:nil usingBlock:^(NSNotification *notification) {
        const quintptr current = view();
        if (current && native_window(current) == notification.object) resized();
    }];
    return std::shared_ptr<void>(const_cast<void *>(CFBridgingRetain(observer)), [](void *handle) {
        [NSNotificationCenter.defaultCenter removeObserver:CFBridgingRelease(handle)];
    });
}

bool drop_shadow(quintptr view) {
    NSWindow *window = native_window(view);
    window.hasShadow = NO;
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

quint32 window_number(quintptr view) {
    NSWindow *window = native_window(view);
    return window ? static_cast<quint32>(window.windowNumber) : 0;
}

std::vector<quint32> windows_excluded_from_capture() {
    const std::lock_guard lock(excluded_mutex);
    return {excluded.begin(), excluded.end()};
}
}

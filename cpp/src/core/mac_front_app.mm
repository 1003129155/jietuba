#include "core/mac_front_app.h"
#include "core/logger.h"
#include "core/mac_windows.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

namespace jietuba::mac {
namespace {
NSRunningApplication *application(quintptr pid) {
    return pid ? [NSRunningApplication runningApplicationWithProcessIdentifier:static_cast<pid_t>(pid)] : nil;
}

quintptr own_pid() { return static_cast<quintptr>(NSProcessInfo.processInfo.processIdentifier); }

// The key that types the letter with Command held in the layout in use: layouts move it, and some switch back to
// another arrangement while Command is down. Layouts without the letter leave shortcuts to the ASCII one.
CGKeyCode command_key_code(QChar letter) {
    for (const bool ascii : {false, true}) {
        TISInputSourceRef source = ascii ? TISCopyCurrentASCIICapableKeyboardLayoutInputSource() : TISCopyCurrentKeyboardLayoutInputSource();
        if (!source) continue;
        const auto data = static_cast<CFDataRef>(TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData));
        int code = -1;
        if (data) {
            const auto *layout = reinterpret_cast<const UCKeyboardLayout *>(CFDataGetBytePtr(data));
            code = key_code_typing(letter, [layout](int key) {
                UInt32 dead_keys = 0;
                UniChar characters[4] = {};
                UniCharCount length = 0;
                const auto status = UCKeyTranslate(layout, static_cast<UInt16>(key), kUCKeyActionDisplay, (cmdKey >> 8) & 0xFF, LMGetKbdType(),
                                                   kUCKeyTranslateNoDeadKeysMask, &dead_keys, 4, &length, characters);
                return status == noErr ? QString(reinterpret_cast<const QChar *>(characters), static_cast<qsizetype>(length)) : QString();
            });
        }
        CFRelease(source);
        if (code >= 0) return static_cast<CGKeyCode>(code);
    }
    return letter == u'c' ? kVK_ANSI_C : kVK_ANSI_V;
}
}

quintptr front_application() {
    @autoreleasepool {
        NSRunningApplication *front = NSWorkspace.sharedWorkspace.frontmostApplication;
        return front ? static_cast<quintptr>(front.processIdentifier) : 0;
    }
}

bool application_alive(quintptr pid) {
    @autoreleasepool {
        NSRunningApplication *target = application(pid);
        return target && !target.terminated;
    }
}

QString application_bundle_id(quintptr pid) {
    @autoreleasepool {
        return QString::fromNSString(application(pid).bundleIdentifier);
    }
}

bool application_takes_keys(quintptr pid) {
    @autoreleasepool {
        if (pid == own_pid()) {
            NSWindow *key = NSApp.keyWindow;
            return NSApp.mainWindow != nil || (key && !(key.styleMask & NSWindowStyleMaskNonactivatingPanel));
        }
        NSRunningApplication *target = application(pid);
        return target && target.activationPolicy != NSApplicationActivationPolicyProhibited;
    }
}

std::shared_ptr<void> watch_front_application(std::function<void(quintptr)> callback) {
    @autoreleasepool {
        NSNotificationCenter *center = NSWorkspace.sharedWorkspace.notificationCenter;
        id token = [center addObserverForName:NSWorkspaceDidActivateApplicationNotification object:nil queue:NSOperationQueue.mainQueue
                                   usingBlock:^(NSNotification *notification) {
            NSRunningApplication *activated = notification.userInfo[NSWorkspaceApplicationKey];
            if (!activated) return;
            try {
                callback(static_cast<quintptr>(activated.processIdentifier));
            } catch (const std::exception &e) {
                log_exception(e, T("前台程序切换回调失败"));
            }
        }];
        return std::shared_ptr<void>(const_cast<void *>(CFBridgingRetain(token)), [](void *handle) {
            @autoreleasepool {
                id observer = CFBridgingRelease(handle);
                [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer];
            }
        });
    }
}

bool activate_application(quintptr pid) {
    @autoreleasepool {
        NSRunningApplication *target = application(pid);
        if (!target || target.terminated) return false;
        if (pid == own_pid()) {
            [NSApp activateIgnoringOtherApps:YES];
            return true;
        }
        if (NSApp.active) [NSApp yieldActivationToApplication:target];
        const bool asked = [target activateWithOptions:0];
        // A program that is not in front may be refused that; the accessibility interface is not.
        AXUIElementRef element = AXUIElementCreateApplication(static_cast<pid_t>(pid));
        if (!element) return asked;
        AXUIElementSetMessagingTimeout(element, 0.25f);
        const AXError error = AXUIElementSetAttributeValue(element, kAXFrontmostAttribute, kCFBooleanTrue);
        CFRelease(element);
        return asked || error == kAXErrorSuccess;
    }
}

void yield_keys() {
    @autoreleasepool {
        NSWindow *key = NSApp.keyWindow;
        if (program_in_front() || !key || !key.visible) return;
        // Off the screen and back: the keys return to the program in front, and the panel does not take them again.
        [key orderOut:nil];
        [key orderFrontRegardless];
    }
}

bool modifiers_held() {
    constexpr CGEventFlags MODIFIERS = kCGEventFlagMaskCommand | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift;
    return CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & MODIFIERS;
}

bool post_command_key(QChar letter) {
    @autoreleasepool {
        const CGKeyCode code = command_key_code(letter);
        const CGEventFlags held = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState);
        struct Key { CGKeyCode code; bool down; CGEventFlags flags; };
        // The system takes Command for held until an event says otherwise: the next click would be a Command-click.
        const Key keys[] = {{kVK_Command, true, kCGEventFlagMaskCommand}, {code, true, kCGEventFlagMaskCommand},
                            {code, false, kCGEventFlagMaskCommand}, {kVK_Command, false, held}};
        // A private source: keys still held do not join the events' modifiers.
        CGEventSourceRef source = CGEventSourceCreate(kCGEventSourceStatePrivate);
        bool posted = true;
        for (const auto &key : keys) {
            CGEventRef event = CGEventCreateKeyboardEvent(source, key.code, key.down);
            if (!event) {
                posted = false;
                continue;
            }
            CGEventSetFlags(event, key.flags);
            CGEventPost(kCGHIDEventTap, event);
            CFRelease(event);
        }
        if (source) CFRelease(source);
        return posted;
    }
}

std::shared_ptr<void> watch_outside_press(std::function<void()> callback) {
    @autoreleasepool {
        // Mouse events need no permission, and this monitor sees only those sent to other programs.
        id monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown | NSEventMaskOtherMouseDown
                                                            handler:^(NSEvent *) {
            try {
                callback();
            } catch (const std::exception &e) {
                log_exception(e, T("剪贴板外部点击回调失败"));
            }
        }];
        if (!monitor) return {};
        return std::shared_ptr<void>(const_cast<void *>(CFBridgingRetain(monitor)), [](void *handle) {
            @autoreleasepool {
                [NSEvent removeMonitor:CFBridgingRelease(handle)];
            }
        });
    }
}
}

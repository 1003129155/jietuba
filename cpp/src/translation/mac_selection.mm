#include "translation/mac_selection.h"
#include "core/mac_clipboard.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

namespace jietuba::mac {
namespace {
// How long one question may take; the other program may be busy or stuck.
constexpr float AX_TIMEOUT_SECONDS = 0.3f;

id copy_attribute(AXUIElementRef element, CFStringRef attribute) {
    CFTypeRef value = nullptr;
    if (AXUIElementCopyAttributeValue(element, attribute, &value) != kAXErrorSuccess) return nil;
    return CFBridgingRelease(value);
}
}

FocusSelection focused_selection(qint64 process) {
    FocusSelection selection;
    @autoreleasepool {
        AXUIElementRef application = AXUIElementCreateApplication(static_cast<pid_t>(process));
        if (!application) return selection;
        AXUIElementSetMessagingTimeout(application, AX_TIMEOUT_SECONDS);
        id focused = copy_attribute(application, kAXFocusedUIElementAttribute);
        CFRelease(application);
        if (!focused || CFGetTypeID((__bridge CFTypeRef)focused) != AXUIElementGetTypeID()) return selection;
        AXUIElementRef element = (__bridge AXUIElementRef)focused;
        AXUIElementSetMessagingTimeout(element, AX_TIMEOUT_SECONDS);
        id subrole = copy_attribute(element, kAXSubroleAttribute);
        if ([subrole isEqual:(__bridge NSString *)kAXSecureTextFieldSubrole]) {
            selection.secure = true;
            return selection;
        }
        id text = copy_attribute(element, kAXSelectedTextAttribute);
        if ([text isKindOfClass:NSString.class]) selection.text = QString::fromNSString(text);
    }
    return selection;
}

namespace {
// How far after the snapshot the program's own copy shortcut may be taken in.
constexpr double OWN_KEY_SECONDS = 0.1;

bool input_since(double seconds_ago) {
    for (const CGEventType type : {kCGEventKeyDown, kCGEventLeftMouseDown, kCGEventRightMouseDown, kCGEventOtherMouseDown})
        if (CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, type) < seconds_ago - OWN_KEY_SECONDS) return true;
    return false;
}
}

struct PasteboardSnapshot::Impl {
    NSTimeInterval made = NSProcessInfo.processInfo.systemUptime;
    NSInteger count = 0;
    NSMutableArray<NSPasteboardItem *> *items = nil;
};

PasteboardSnapshot::PasteboardSnapshot() : impl_(std::make_unique<Impl>()) {
    const PasteboardTurn turn;
    @autoreleasepool {
        NSPasteboard *clipboard = NSPasteboard.generalPasteboard;
        impl_->count = clipboard.changeCount;
        impl_->items = [NSMutableArray array];
        for (NSPasteboardItem *item in clipboard.pasteboardItems) {
            // An item read from the clipboard cannot be written back itself.
            NSPasteboardItem *kept = [NSPasteboardItem new];
            for (NSPasteboardType type in item.types)
                if (NSData *data = [item dataForType:type]) [kept setData:data forType:type];
            if (kept.types.count) [impl_->items addObject:kept];
        }
        // Writing it back is no new copy: clipboard histories skip what carries this mark.
        [impl_->items.firstObject setData:NSData.data forType:@"org.nspasteboard.TransientType"];
    }
}

PasteboardSnapshot::~PasteboardSnapshot() = default;

bool PasteboardSnapshot::changed() const {
    const PasteboardTurn turn;
    @autoreleasepool {
        return NSPasteboard.generalPasteboard.changeCount != impl_->count;
    }
}

QString PasteboardSnapshot::text() const {
    const PasteboardTurn turn;
    @autoreleasepool {
        NSPasteboard *clipboard = NSPasteboard.generalPasteboard;
        // A copied file also offers its name as text.
        if ([clipboard.types containsObject:NSPasteboardTypeFileURL]) return {};
        return QString::fromNSString([clipboard stringForType:NSPasteboardTypeString]);
    }
}

void PasteboardSnapshot::restore() {
    const PasteboardTurn turn;
    @autoreleasepool {
        NSPasteboard *clipboard = NSPasteboard.generalPasteboard;
        // This program marks what it writes with its bundle.
        NSString *source = [clipboard stringForType:@"org.nspasteboard.source"];
        if (input_since(NSProcessInfo.processInfo.systemUptime - impl_->made)
            || (source && [source isEqualToString:NSBundle.mainBundle.bundleIdentifier])) return;
        [clipboard clearContents];
        if (impl_->items.count) [clipboard writeObjects:impl_->items];
        impl_->count = clipboard.changeCount;
        // An item can be written only once.
        impl_->items = nil;
    }
}
}

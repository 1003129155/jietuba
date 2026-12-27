#include "annotation/mac_pointer_events.h"
#include <cmath>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
std::shared_ptr<void> watch_pointer(std::function<void(const QPoint &)> moved,
                                    std::function<void(const QString &, bool, const QPoint &)> button) {
    @autoreleasepool {
        const NSEventMask mask = NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged
            | NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown | NSEventMaskRightMouseUp
            | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp;
        void (^handle)(NSEvent *) = ^(NSEvent *event) {
            const CGPoint location = CGEventGetLocation(event.CGEvent);
            const QPoint at(static_cast<int>(std::floor(location.x)), static_cast<int>(std::floor(location.y)));
            // An exception must not cross into AppKit.
            try {
                switch (event.type) {
                case NSEventTypeLeftMouseDown: button(QStringLiteral("left"), true, at); break;
                case NSEventTypeLeftMouseUp: button(QStringLiteral("left"), false, at); break;
                case NSEventTypeRightMouseDown: button(QStringLiteral("right"), true, at); break;
                case NSEventTypeRightMouseUp: button(QStringLiteral("right"), false, at); break;
                case NSEventTypeOtherMouseDown: if (event.buttonNumber == 2) button(QStringLiteral("middle"), true, at); break;
                case NSEventTypeOtherMouseUp: if (event.buttonNumber == 2) button(QStringLiteral("middle"), false, at); break;
                default: moved(at); break;
                }
            } catch (...) {}
        };
        // One monitor sees what goes to other programs, the other what comes to this one.
        NSMutableArray *monitors = [NSMutableArray array];
        if (id global = [NSEvent addGlobalMonitorForEventsMatchingMask:mask handler:handle]) [monitors addObject:global];
        if (id local = [NSEvent addLocalMonitorForEventsMatchingMask:mask handler:^NSEvent *(NSEvent *event) {
                handle(event);
                return event;
            }]) [monitors addObject:local];
        return std::shared_ptr<void>(const_cast<void *>(CFBridgingRetain(monitors)), [](void *retained) {
            @autoreleasepool {
                for (id monitor in (NSArray *)CFBridgingRelease(retained)) [NSEvent removeMonitor:monitor];
            }
        });
    }
}
}

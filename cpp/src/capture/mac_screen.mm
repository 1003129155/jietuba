#include "capture/mac_screen.h"
#include "capture/mac_capture_kit.h"
#include "capture/mac_element_finder.h"
#include "core/mac_windows.h"
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
namespace {
QImage to_qimage(CGImageRef source, qreal ratio) {
    const size_t width = CGImageGetWidth(source), height = CGImageGetHeight(source);
    QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGB32);
    if (image.isNull()) throw std::runtime_error("Not enough memory for the captured image");
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef context = CGBitmapContextCreate(image.bits(), width, height, 8, static_cast<size_t>(image.bytesPerLine()), srgb,
                                                 static_cast<uint32_t>(kCGImageAlphaNoneSkipFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Host));
    CGColorSpaceRelease(srgb);
    if (!context) throw std::runtime_error("The captured image could not be read");
    CGContextSetBlendMode(context, kCGBlendModeCopy);
    CGContextDrawImage(context, CGRectMake(0, 0, static_cast<CGFloat>(width), static_cast<CGFloat>(height)), source);
    CGContextRelease(context);
    // The bitmap leaves the unused byte as it likes; Format_RGB32 promises 0xff.
    for (int y = 0; y < image.height(); ++y) {
        auto *row = reinterpret_cast<quint32 *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) row[x] |= 0xff000000u;
    }
    image.setDevicePixelRatio(ratio);
    return image;
}

// area is in screen points and lies on the display.
QImage capture_display(SCShareableContent *content, SCDisplay *display, const QRect &area) {
    const auto left_out = windows_excluded_from_capture();
    NSMutableArray<SCWindow *> *excluded = [NSMutableArray array];
    for (SCWindow *window in content.windows)
        if (std::find(left_out.begin(), left_out.end(), window.windowID) != left_out.end()) [excluded addObject:window];
    SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display excludingWindows:excluded];
    filter.includeMenuBar = YES;
    const qreal ratio = filter.pointPixelScale;
    SCStreamConfiguration *configuration = [[SCStreamConfiguration alloc] init];
    configuration.sourceRect = CGRectMake(area.x() - display.frame.origin.x, area.y() - display.frame.origin.y, area.width(), area.height());
    configuration.width = static_cast<size_t>(std::lround(area.width() * ratio));
    configuration.height = static_cast<size_t>(std::lround(area.height() * ratio));
    configuration.captureResolution = SCCaptureResolutionBest;
    configuration.colorSpaceName = kCGColorSpaceSRGB;
    configuration.showsCursor = NO;
    // Its default leaves the shadows of windows out, and macOS 26 follows it for displays too.
    configuration.ignoreShadowsSingleWindow = NO;
    // The image is released with the object wrapping it.
    id image = wait_for<id>(^(void (^done)(id, NSError *)) {
        [SCScreenshotManager captureImageWithFilter:filter configuration:configuration completionHandler:^(CGImageRef captured, NSError *error) {
            done((__bridge id)captured, error);
        }];
    });
    return to_qimage((__bridge CGImageRef)image, ratio);
}

QPoint pointer_position() {
    CGEventRef event = CGEventCreate(nullptr);
    if (!event) return {};
    const CGPoint at = CGEventGetLocation(event);
    CFRelease(event);
    return QPoint(static_cast<int>(std::floor(at.x)), static_cast<int>(std::floor(at.y)));
}
}

std::pair<QImage, QRect> capture_pointer_display() {
    @autoreleasepool {
        SCShareableContent *content = screen_content();
        SCDisplay *display = content.displays.firstObject;
        const auto pointer = pointer_position();
        for (SCDisplay *candidate in content.displays)
            if (to_qrect(candidate.frame).contains(pointer)) display = candidate;
        if (!display) throw std::runtime_error("No display to capture");
        const auto rect = to_qrect(display.frame);
        return {capture_display(content, display, rect), rect};
    }
}

QImage capture_region(const QRect &region) {
    @autoreleasepool {
        SCShareableContent *content = screen_content();
        std::vector<std::pair<QImage, QRect>> parts;
        qreal ratio = 1.0;
        for (SCDisplay *display in content.displays) {
            const auto area = to_qrect(display.frame).intersected(region);
            if (area.isEmpty()) continue;
            parts.emplace_back(capture_display(content, display, area), area);
            ratio = std::max(ratio, parts.back().first.devicePixelRatio());
        }
        if (parts.empty()) throw std::runtime_error("The region is on no display");
        if (parts.size() == 1 && parts.front().second == region) return parts.front().first;
        QImage image((QSizeF(region.size()) * ratio).toSize(), QImage::Format_RGB32);
        if (image.isNull()) throw std::runtime_error("Not enough memory for the captured image");
        image.setDevicePixelRatio(ratio);
        image.fill(Qt::black);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        for (const auto &[part, area] : parts) painter.drawImage(area.topLeft() - region.topLeft(), part);
        return image;
    }
}

std::pair<QImage, QPoint> pointer_image() {
    @autoreleasepool {
        NSCursor *cursor = NSCursor.currentSystemCursor;
        if (!cursor || cursor.image.size.width <= 0) return {};
        const NSSize size = cursor.image.size;
        NSRect proposed = NSMakeRect(0, 0, size.width * 2, size.height * 2);
        CGImageRef source = [cursor.image CGImageForProposedRect:&proposed context:nil hints:nil];
        if (!source) return {};
        const size_t width = CGImageGetWidth(source), height = CGImageGetHeight(source);
        QImage image(static_cast<int>(width), static_cast<int>(height), QImage::Format_ARGB32_Premultiplied);
        if (image.isNull()) return {};
        image.fill(Qt::transparent);
        CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef context = CGBitmapContextCreate(image.bits(), width, height, 8, static_cast<size_t>(image.bytesPerLine()), srgb,
                                                     static_cast<uint32_t>(kCGImageAlphaPremultipliedFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Host));
        CGColorSpaceRelease(srgb);
        if (!context) return {};
        CGContextDrawImage(context, CGRectMake(0, 0, static_cast<CGFloat>(width), static_cast<CGFloat>(height)), source);
        CGContextRelease(context);
        image.setDevicePixelRatio(static_cast<qreal>(width) / size.width);
        const NSPoint hot = cursor.hotSpot;
        return {image, pointer_position() - QPoint(static_cast<int>(std::lround(hot.x)), static_cast<int>(std::lround(hot.y)))};
    }
}

namespace {
bool covers_a_display(const QRect &rect) {
    for (NSScreen *screen in NSScreen.screens) {
        const auto bounds = to_qrect(CGDisplayBounds([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]));
        if (rect.contains(bounds)) return true;
    }
    return false;
}

// The Dock's own window spans the display. Its bar is read through the accessibility interface; without that,
// the strip of the screen kept free for it stands in. Empty while the Dock hides.
QRect dock_rect(pid_t pid, const QRect &window) {
    if (const auto bar = dock_bar(pid); !bar.isEmpty()) return bar;
    for (NSScreen *screen in NSScreen.screens) {
        const auto bounds = to_qrect(CGDisplayBounds([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]));
        if (bounds != window) continue;
        const NSRect frame = screen.frame, visible = screen.visibleFrame;
        const int below = static_cast<int>(std::lround(NSMinY(visible) - NSMinY(frame)));
        const int left = static_cast<int>(std::lround(NSMinX(visible) - NSMinX(frame)));
        const int right = static_cast<int>(std::lround(NSMaxX(frame) - NSMaxX(visible)));
        if (below > 0) return {bounds.x(), bounds.y() + bounds.height() - below, bounds.width(), below};
        if (left > 0) return {bounds.x(), bounds.y(), left, bounds.height()};
        if (right > 0) return {bounds.x() + bounds.width() - right, bounds.y(), right, bounds.height()};
    }
    return {};
}
}

std::vector<ScreenWindow> windows_on_screen(const std::vector<quint32> &own) {
    @autoreleasepool {
        std::vector<ScreenWindow> windows;
        NSArray<NSDictionary *> *list = CFBridgingRelease(
            CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
        for (NSDictionary *window in list) {
            CGRect bounds;
            const int layer = [window[(__bridge NSString *)kCGWindowLayer] intValue];
            // Above open menus are other capture overlays, the cursor and system indicators.
            if (layer < 0 || layer > kCGPopUpMenuWindowLevel || [window[(__bridge NSString *)kCGWindowAlpha] doubleValue] <= 0) continue;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)window[(__bridge NSString *)kCGWindowBounds], &bounds)) continue;
            const pid_t pid = [window[(__bridge NSString *)kCGWindowOwnerPID] intValue];
            NSString *owner = window[(__bridge NSString *)kCGWindowOwnerName];
            const quint32 number = [window[(__bridge NSString *)kCGWindowNumber] unsignedIntValue];
            QRect rect = to_qrect(bounds);
            if (layer != 0) {
                const bool wanted = std::find(own.begin(), own.end(), number) != own.end();
                if (!wanted && pid == NSProcessInfo.processInfo.processIdentifier) continue;
                if (layer == kCGDockWindowLevel && [owner isEqualToString:@"Dock"]) rect = dock_rect(pid, rect);
                if (rect.isEmpty() || (!wanted && covers_a_display(rect))) continue;
            }
            NSString *title = window[(__bridge NSString *)kCGWindowName] ?: owner;
            windows.push_back({number, rect, QString::fromNSString(title ?: @""), layer});
        }
        return windows;
    }
}

std::shared_ptr<void> watch_screens_woke(std::function<void()> woke) {
    @autoreleasepool {
        id observer = [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil
            queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *) { woke(); }];
        return std::shared_ptr<void>(const_cast<void *>(CFBridgingRetain(observer)), [](void *retained) {
            @autoreleasepool {
                [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:CFBridgingRelease(retained)];
            }
        });
    }
}

bool screen_recording_allowed() { return CGPreflightScreenCaptureAccess(); }

void ask_for_screen_recording() {
    CGRequestScreenCaptureAccess();
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture"]];
}
}

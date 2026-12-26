#include "core/permissions.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

namespace jietuba::permissions {
bool system_allowed(Kind kind) {
    switch (kind) {
    case Kind::ScreenRecording: return CGPreflightScreenCaptureAccess();
    case Kind::Accessibility: return AXIsProcessTrusted();
    }
    return false;
}

void ask_system(Kind kind) {
    @autoreleasepool {
        switch (kind) {
        case Kind::ScreenRecording: CGRequestScreenCaptureAccess(); break;
        case Kind::Accessibility:
            AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef) @{(__bridge NSString *)kAXTrustedCheckOptionPrompt : @YES});
            break;
        }
    }
}

void open_settings(Kind kind) {
    @autoreleasepool {
        NSString *page = @"Privacy_ScreenCapture";
        if (kind == Kind::Accessibility) page = @"Privacy_Accessibility";
        NSString *url = [@"x-apple.systempreferences:com.apple.preference.security?" stringByAppendingString:page];
        [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:url]];
    }
}
}

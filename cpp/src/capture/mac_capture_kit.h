#pragma once
#include <QRect>
#include <stdexcept>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

// What the ScreenCaptureKit code shares. For Objective-C++ sources only.
namespace jietuba::mac {
// Runs start, which gets the handler to call with a result or an error on whichever thread, and waits for that call.
template <class Result>
Result wait_for(void (^start)(void (^)(Result, NSError *))) {
    // The handler may still come after the wait has given up, so it writes to blocks' own storage.
    __block Result result = nil;
    __block NSError *failure = nil;
    const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
    start(^(Result value, NSError *error) {
        result = value;
        failure = error;
        dispatch_semaphore_signal(answered);
    });
    if (dispatch_semaphore_wait(answered, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) throw std::runtime_error("The system did not answer the capture in time");
    if (!result) throw std::runtime_error(failure ? failure.localizedDescription.UTF8String : "The system returned no picture");
    return result;
}

// The displays, programs and windows now on screen.
inline SCShareableContent *screen_content() {
    return wait_for<SCShareableContent *>(^(void (^done)(SCShareableContent *, NSError *)) {
        [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES completionHandler:done];
    });
}

inline QRect to_qrect(CGRect rect) { return QRectF(rect.origin.x, rect.origin.y, rect.size.width, rect.size.height).toRect(); }
}

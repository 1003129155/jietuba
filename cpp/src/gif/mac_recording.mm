#include "gif/mac_recording.h"
#include "capture/mac_screen_stream.h"
#include "core/logger.h"
#include "core/native.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <unistd.h>
#import <AppKit/AppKit.h>

namespace jietuba::mac {
namespace {
void *open_screen(int32_t left, int32_t top, int32_t width, int32_t height, uint32_t fps, char *error, size_t error_len) {
    try {
        StreamSettings settings;
        settings.region = QRect(left, top, width, height);
        // Twice as often as the pictures are taken, so none is older than half a frame.
        settings.rate = std::min<int>(static_cast<int>(fps) * 2, 60);
        settings.program = getpid();
        return new ScreenStream(settings);
    } catch (const std::exception &e) {
        log_error(T("RecordSession 启动失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
        strlcpy(error, e.what(), error_len);
        return nullptr;
    }
}

bool grab_picture(void *source, uint8_t *bgra, size_t len) {
    const auto *stream = static_cast<const ScreenStream *>(source);
    if (stream->ended()) return false;
    const CVPixelBufferRef picture = stream->copy_picture();
    const size_t height = CVPixelBufferGetHeight(picture), row = CVPixelBufferGetWidth(picture) * 4;
    const bool read = row * height == len && CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess;
    if (read) {
        const auto *from = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(picture));
        const size_t stride = CVPixelBufferGetBytesPerRow(picture);
        for (size_t y = 0; y < height; ++y) memcpy(bgra + y * row, from + y * stride, row);
        CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
    }
    CVPixelBufferRelease(picture);
    return read;
}

void close_screen(void *source) { delete static_cast<ScreenStream *>(source); }
}

void provide_recording_frames() {
    static std::once_flag once;
    std::call_once(once, [] { jb_record_set_screen_source({open_screen, grab_picture, close_screen}); });
}

Qt::MouseButtons pressed_mouse_buttons() {
    const NSUInteger down = NSEvent.pressedMouseButtons;
    Qt::MouseButtons buttons;
    buttons.setFlag(Qt::LeftButton, down & 1);
    buttons.setFlag(Qt::RightButton, down & 2);
    return buttons;
}

WheelMonitor::WheelMonitor(std::function<void(int)> turned) {
    // Unlike keys, the wheel may be watched without the accessibility permission.
    id monitor = [NSEvent addGlobalMonitorForEventsMatchingMask:NSEventMaskScrollWheel
                                                        handler:^(NSEvent *event) {
                                                            if (event.scrollingDeltaY != 0) turned(event.scrollingDeltaY > 0 ? 1 : -1);
                                                        }];
    monitor_ = const_cast<void *>(CFBridgingRetain(monitor));
}

WheelMonitor::~WheelMonitor() {
    if (monitor_) [NSEvent removeMonitor:CFBridgingRelease(monitor_)];
}
}

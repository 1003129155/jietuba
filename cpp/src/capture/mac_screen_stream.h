#pragma once
#include <QRect>
#include <QSize>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

// For Objective-C++ sources only.
namespace jietuba::mac {
struct StreamSettings {
    // In screen points; what lies beyond the display holding most of it is black.
    QRect region;
    // The size to deliver, given the region's size in the display's own pixels. Unset: one pixel per point.
    std::function<QSize(QSize)> sized;
    // How often the picture may change.
    int rate = 60;
    bool pointer = false;
    bool sound = false;
    // The windows of this process are left out, but for those that may be captured (set_exclude_from_capture).
    pid_t program = 0;
};

// The picture of a screen region, kept up to date by the system. Safe on any thread.
class ScreenStream {
public:
    // Returns once the first picture is there; throws std::runtime_error. heard gets the system's sound,
    // timed by the host clock, on a thread of its own until the stream is destroyed.
    explicit ScreenStream(const StreamSettings &settings, std::function<void(CMSampleBufferRef)> heard = {});
    ~ScreenStream();
    ScreenStream(const ScreenStream &) = delete;
    ScreenStream &operator=(const ScreenStream &) = delete;
    // In pixels.
    QSize size() const;
    // The newest picture, BGRA; the caller releases it.
    CVPixelBufferRef copy_picture() const;
    struct End {
        // Stopped by the user from the system's own controls, rather than by a failure.
        bool by_user = false;
        std::string reason;
    };
    // Set once the system has ended the stream; the last picture stays.
    std::optional<End> ended() const;
private:
    struct Running;
    std::shared_ptr<Running> running_;
};
}

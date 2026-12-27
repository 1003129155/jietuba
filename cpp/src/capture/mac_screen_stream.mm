#include "capture/mac_screen_stream.h"
#include "capture/mac_capture_kit.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <mutex>
#include <vector>
#import <AppKit/AppKit.h>

@interface JietubaStreamReceiver : NSObject <SCStreamOutput, SCStreamDelegate>
@property(copy) void (^beat)(void);
@property(copy) void (^pictured)(CVPixelBufferRef);
@property(copy) void (^heard)(CMSampleBufferRef);
@property(copy) void (^ended)(NSError *);
@end

@implementation JietubaStreamReceiver
- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)buffer ofType:(SCStreamOutputType)type {
    if (type == SCStreamOutputTypeAudio) {
        if (CMSampleBufferDataIsReady(buffer) && self.heard) self.heard(buffer);
        return;
    }
    if (self.beat) self.beat();
    NSArray<NSDictionary *> *notes = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(buffer, false);
    if ([notes.firstObject[SCStreamFrameInfoStatus] integerValue] != SCFrameStatusComplete) return;
    if (CVPixelBufferRef picture = CMSampleBufferGetImageBuffer(buffer); picture && self.pictured) self.pictured(picture);
}
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    if (self.ended) self.ended(error);
}
@end

namespace jietuba::mac {
namespace {
constexpr int64_t CHECK_NS = 100 * NSEC_PER_MSEC;
// Opened windows of the program show in the picture this many checks late at most.
constexpr int WINDOWS_CHECKS = 2;
// A stream reports at its rate even while nothing changes, so one quiet for this long, or for three pictures, has missed
// changes. It may also bring no first picture while the screen stands still.
constexpr int64_t QUIET_NS = 100 * NSEC_PER_MSEC;

// The numbers of the program's windows on screen that captures may show, sorted.
std::vector<CGWindowID> shown_windows(pid_t program) {
    std::vector<CGWindowID> shown;
    NSArray<NSDictionary *> *list = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
    for (NSDictionary *window in list)
        if ([window[(__bridge NSString *)kCGWindowOwnerPID] intValue] == program && [window[(__bridge NSString *)kCGWindowSharingState] intValue] != kCGWindowSharingNone)
            shown.push_back([window[(__bridge NSString *)kCGWindowNumber] unsignedIntValue]);
    std::sort(shown.begin(), shown.end());
    return shown;
}

SCDisplay *display_of(SCShareableContent *content, const QRect &region) {
    SCDisplay *best = nil;
    qint64 most = 0;
    for (SCDisplay *display in content.displays) {
        const auto part = to_qrect(display.frame).intersected(region);
        if (const auto area = static_cast<qint64>(part.width()) * part.height(); !part.isEmpty() && area > most) {
            most = area;
            best = display;
        }
    }
    return best;
}

SCContentFilter *filter_of(SCShareableContent *content, SCDisplay *display, pid_t program, const std::vector<CGWindowID> &shown) {
    NSMutableArray<SCRunningApplication *> *left_out = [NSMutableArray array];
    for (SCRunningApplication *application in content.applications)
        if (application.processID == program) [left_out addObject:application];
    NSMutableArray<SCWindow *> *kept = [NSMutableArray array];
    for (SCWindow *window in content.windows)
        if (std::binary_search(shown.begin(), shown.end(), window.windowID)) [kept addObject:window];
    // A window opened later is left out until it is known to be one of those shown, so no panel appears even briefly.
    SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:display excludingApplications:left_out exceptingWindows:kept];
    filter.includeMenuBar = YES;
    return filter;
}
}

struct ScreenStream::Running {
    std::mutex mutex;
    std::condition_variable pictured;
    CVPixelBufferRef picture = nullptr;
    bool started = false, filling = false;
    // Counts what the stream delivered; the time is that of its last report, or of the start until a picture is there.
    quint64 delivered = 0;
    std::chrono::steady_clock::time_point reported;
    std::optional<End> end;
    QSize size;
    std::function<void(CMSampleBufferRef)> heard;
    SCStream *stream = nil;
    JietubaStreamReceiver *receiver = nil;
    dispatch_queue_t sound_queue = nil;
    dispatch_source_t check_timer = nil;
    id<NSObject> activity = nil;
    std::chrono::nanoseconds quiet{};
    // Used by the timer alone once it runs.
    SCContentFilter *filter = nil;
    SCStreamConfiguration *configuration = nil;
    std::vector<CGWindowID> shown;
    int checks = 0;

    ~Running() {
        if (picture) CVPixelBufferRelease(picture);
        if (activity) [NSProcessInfo.processInfo endActivity:activity];
    }
    void begin() {
        {
            const std::lock_guard lock(mutex);
            started = true;
            reported = std::chrono::steady_clock::now();
        }
        pictured.notify_all();
    }
    bool begun() {
        const std::lock_guard lock(mutex);
        return started;
    }
    void report() {
        const std::lock_guard lock(mutex);
        if (picture) reported = std::chrono::steady_clock::now();
    }
    // A picture taken apart from the stream counts only when the stream delivered none since.
    void take(CVPixelBufferRef next, std::optional<quint64> after = std::nullopt) {
        CVPixelBufferRetain(next);
        {
            const std::lock_guard lock(mutex);
            if (!after || *after == delivered) std::swap(picture, next);
            if (!after) ++delivered;
        }
        pictured.notify_all();
        if (next) CVPixelBufferRelease(next);
    }
    void finish(End how) {
        {
            const std::lock_guard lock(mutex);
            if (!end) end = std::move(how);
        }
        pictured.notify_all();
    }
    void close() {
        if (check_timer) dispatch_source_cancel(check_timer);
        const dispatch_semaphore_t stopped = dispatch_semaphore_create(0);
        [stream stopCaptureWithCompletionHandler:^(NSError *) { dispatch_semaphore_signal(stopped); }];
        if (stream) dispatch_semaphore_wait(stopped, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
        // A buffer may still be on its way to the listener.
        if (sound_queue) dispatch_sync(sound_queue, ^{ this->heard = nullptr; });
    }
    void follow_windows(SCDisplay *display, pid_t program) {
        auto now = shown_windows(program);
        if (now == shown) return;
        SCShareableContent *content = nil;
        try {
            content = screen_content();
        } catch (const std::exception &) {
            return;
        }
        filter = filter_of(content, display, program, now);
        [stream updateContentFilter:filter completionHandler:nil];
        shown = std::move(now);
    }
    // Takes the picture on its own while the stream is quiet.
    static void fill_silence(const std::shared_ptr<Running> &running) {
        quint64 delivered = 0;
        {
            const std::lock_guard lock(running->mutex);
            if (running->end || running->filling || std::chrono::steady_clock::now() - running->reported < running->quiet) return;
            delivered = running->delivered;
            running->filling = true;
        }
        const std::weak_ptr<Running> state = running;
        [SCScreenshotManager captureSampleBufferWithFilter:running->filter
                                             configuration:running->configuration
                                         completionHandler:^(CMSampleBufferRef still, NSError *) {
                                             const auto alive = state.lock();
                                             if (!alive) return;
                                             if (const CVPixelBufferRef picture = still ? CMSampleBufferGetImageBuffer(still) : nullptr) alive->take(picture, delivered);
                                             const std::lock_guard lock(alive->mutex);
                                             alive->filling = false;
                                         }];
    }
};

ScreenStream::ScreenStream(const StreamSettings &settings, std::function<void(CMSampleBufferRef)> heard) : running_(std::make_shared<Running>()) {
    @autoreleasepool {
        auto &running = *running_;
        running.heard = std::move(heard);
        // Keeps the Mac awake, and the program's timers from being slowed while it is in the background.
        running.activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical reason:@"Screen recording"];
        running.shown = shown_windows(settings.program);
        SCShareableContent *content = screen_content();
        SCDisplay *display = display_of(content, settings.region);
        if (!display) throw std::runtime_error("The region is on no display");
        SCContentFilter *filter = filter_of(content, display, settings.program, running.shown);
        running.filter = filter;
        const QSize size = settings.sized ? settings.sized((QSizeF(settings.region.size()) * filter.pointPixelScale).toSize()) : settings.region.size();
        running.size = size;

        const QRect screen = to_qrect(display.frame), part = screen.intersected(settings.region);
        SCStreamConfiguration *configuration = [[SCStreamConfiguration alloc] init];
        running.configuration = configuration;
        running.quiet = std::max(std::chrono::nanoseconds(QUIET_NS), std::chrono::nanoseconds(3 * static_cast<int64_t>(NSEC_PER_SEC) / settings.rate));
        configuration.sourceRect = CGRectMake(part.x() - screen.x(), part.y() - screen.y(), part.width(), part.height());
        configuration.width = static_cast<size_t>(size.width());
        configuration.height = static_cast<size_t>(size.height());
        if (part != settings.region) {
            const CGFloat across = static_cast<CGFloat>(size.width()) / settings.region.width(), down = static_cast<CGFloat>(size.height()) / settings.region.height();
            configuration.destinationRect = CGRectMake((part.x() - settings.region.x()) * across, (part.y() - settings.region.y()) * down, part.width() * across, part.height() * down);
            configuration.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        }
        configuration.pixelFormat = kCVPixelFormatType_32BGRA;
        configuration.colorSpaceName = kCGColorSpaceSRGB;
        configuration.captureResolution = SCCaptureResolutionBest;
        configuration.minimumFrameInterval = CMTimeMake(1, settings.rate);
        // One picture is held here and a few by the encoder while the next is drawn.
        configuration.queueDepth = 6;
        configuration.showsCursor = settings.pointer;
        if (settings.sound) {
            configuration.capturesAudio = YES;
            configuration.sampleRate = 48000;
            configuration.channelCount = 2;
        }

        // The blocks hold the state weakly: they may still be called while the stream is being taken down.
        const std::weak_ptr<Running> state = running_;
        JietubaStreamReceiver *receiver = [[JietubaStreamReceiver alloc] init];
        receiver.beat = ^{
            if (const auto alive = state.lock()) alive->report();
        };
        receiver.pictured = ^(CVPixelBufferRef picture) {
            if (const auto alive = state.lock()) alive->take(picture);
        };
        receiver.heard = ^(CMSampleBufferRef sound) {
            if (const auto alive = state.lock(); alive && alive->heard) alive->heard(sound);
        };
        receiver.ended = ^(NSError *error) {
            if (const auto alive = state.lock()) alive->finish({error.code == SCStreamErrorUserStopped, error.localizedDescription.UTF8String ?: ""});
        };
        running.receiver = receiver;
        SCStream *stream = [[SCStream alloc] initWithFilter:filter configuration:configuration delegate:receiver];
        running.stream = stream;
        NSError *error = nil;
        const auto user_interactive = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
        if (settings.sound) running.sound_queue = dispatch_queue_create("jietuba.stream.sound", user_interactive);
        if (![stream addStreamOutput:receiver type:SCStreamOutputTypeScreen sampleHandlerQueue:dispatch_queue_create("jietuba.stream.picture", user_interactive) error:&error]
            || (settings.sound
                && ![stream addStreamOutput:receiver type:SCStreamOutputTypeAudio sampleHandlerQueue:running.sound_queue error:&error]))
            throw std::runtime_error(error.localizedDescription.UTF8String ?: "The capture could not be set up");
        [stream startCaptureWithCompletionHandler:^(NSError *failure) {
            const auto alive = state.lock();
            if (!alive) return;
            if (failure) return alive->finish({false, failure.localizedDescription.UTF8String ?: ""});
            alive->begin();
        }];

        running.check_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_queue_create("jietuba.stream.check", DISPATCH_QUEUE_SERIAL));
        dispatch_source_set_timer(running.check_timer, dispatch_time(DISPATCH_TIME_NOW, CHECK_NS), CHECK_NS, CHECK_NS / 4);
        const pid_t program = settings.program;
        dispatch_source_set_event_handler(running.check_timer, ^{
            @autoreleasepool {
                const auto alive = state.lock();
                if (!alive || !alive->begun()) return;
                if (program && alive->checks++ % WINDOWS_CHECKS == 0) alive->follow_windows(display, program);
                Running::fill_silence(alive);
            }
        });
        dispatch_resume(running.check_timer);

        std::unique_lock lock(running.mutex);
        // Pictures may come before the sound is ready, and the sound may still fail then.
        running.pictured.wait_for(lock, std::chrono::seconds(10), [&running] { return (running.picture && running.started) || running.end; });
        const bool ready = running.picture && running.started && !running.end;
        const std::string reason = running.end ? running.end->reason : std::string();
        lock.unlock();
        if (!ready) {
            running.close();
            throw std::runtime_error(reason.empty() ? "The system returned no picture" : reason);
        }
    }
}

ScreenStream::~ScreenStream() {
    @autoreleasepool {
        running_->close();
    }
}

QSize ScreenStream::size() const { return running_->size; }

CVPixelBufferRef ScreenStream::copy_picture() const {
    const std::lock_guard lock(running_->mutex);
    return CVPixelBufferRetain(running_->picture);
}

std::optional<ScreenStream::End> ScreenStream::ended() const {
    const std::lock_guard lock(running_->mutex);
    return running_->end;
}
}

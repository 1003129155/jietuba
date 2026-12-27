#include "capture/mac_camera.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>
#import <AVFoundation/AVFoundation.h>

namespace jietuba::mac {
struct CameraReader::Source {
    virtual ~Source() = default;
    virtual QImage read() = 0;
};

namespace {
// The most pictures a second that are of use.
constexpr double WANTED_FPS = 30;

AVAuthorizationStatus permission() { return [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo]; }

QImage picture_of(CMSampleBufferRef sample) {
    const CVPixelBufferRef buffer = CMSampleBufferGetImageBuffer(sample);
    if (!buffer || CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return {};
    QImage picture(static_cast<int>(CVPixelBufferGetWidth(buffer)), static_cast<int>(CVPixelBufferGetHeight(buffer)), QImage::Format_RGB32);
    const auto *lines = static_cast<const uchar *>(CVPixelBufferGetBaseAddress(buffer));
    const size_t stride = CVPixelBufferGetBytesPerRow(buffer), wanted = size_t(picture.width()) * 4;
    if (lines && stride >= wanted)
        for (int y = 0; y < picture.height(); ++y) std::memcpy(picture.scanLine(y), lines + size_t(y) * stride, wanted);
    else picture = {};
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    return picture;
}

const char *error_code(NSError *error) {
    if ([error.domain isEqualToString:AVFoundationErrorDomain]) {
        switch (error.code) {
        case AVErrorApplicationIsNotAuthorizedToUseDevice: return "camera_denied";
        case AVErrorDeviceNotConnected:
        case AVErrorDeviceWasDisconnected: return "camera_missing";
        case AVErrorDeviceAlreadyUsedByAnotherSession:
        case AVErrorDeviceInUseByAnotherApplication:
        case AVErrorDeviceLockedForConfigurationByAnotherProcess: return "camera_busy";
        default: break;
        }
    }
    return "camera";
}

CameraError camera_error(NSError *error, const char *otherwise) { return {error_code(error), error.description.UTF8String ?: otherwise}; }

NSDictionary *bgra() { return @{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)}; }

// What the capture's threads leave for the one that reads.
struct Inbox {
    std::mutex mutex;
    bool wanted = false;
    QImage picture;
    std::unique_ptr<CameraError> failure;
    // Ends the wait of the reading thread.
    CFRunLoopRef loop = nullptr;
    CFRunLoopSourceRef wake = nullptr;

    Inbox() : loop(CFRunLoopGetCurrent()) {
        CFRetain(loop);
        CFRunLoopSourceContext context{};
        context.perform = [](void *) {};
        wake = CFRunLoopSourceCreate(nullptr, 0, &context);
        CFRunLoopAddSource(loop, wake, kCFRunLoopDefaultMode);
    }
    ~Inbox() {
        CFRunLoopSourceInvalidate(wake);
        CFRelease(wake);
        CFRelease(loop);
    }
    void signal() {
        CFRunLoopSourceSignal(wake);
        CFRunLoopWakeUp(loop);
    }
    void take(CMSampleBufferRef sample) {
        {
            const std::lock_guard lock(mutex);
            if (!wanted) return;
        }
        QImage taken = picture_of(sample);
        if (taken.isNull()) return;
        {
            const std::lock_guard lock(mutex);
            picture = std::move(taken);
            wanted = false;
        }
        signal();
    }
    void fail(const CameraError &error) {
        {
            const std::lock_guard lock(mutex);
            if (!failure) failure = std::make_unique<CameraError>(error);
        }
        signal();
    }
};
}
}

@interface JietubaCameraReceiver : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@end

@implementation JietubaCameraReceiver {
    std::shared_ptr<jietuba::mac::Inbox> _inbox;
}
- (instancetype)initWithInbox:(std::shared_ptr<jietuba::mac::Inbox>)inbox {
    if ((self = [super init])) _inbox = std::move(inbox);
    return self;
}
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection {
    @autoreleasepool {
        try {
            _inbox->take(sample);
        } catch (const std::exception &) {
            // Out of memory for this picture; the next one may do.
        }
    }
}
@end

namespace jietuba::mac {
namespace {
struct LiveCamera final : CameraReader::Source {
    std::shared_ptr<Inbox> inbox = std::make_shared<Inbox>();
    AVCaptureSession *session = [AVCaptureSession new];
    AVCaptureVideoDataOutput *output = [AVCaptureVideoDataOutput new];
    JietubaCameraReceiver *receiver = [[JietubaCameraReceiver alloc] initWithInbox:inbox];
    NSMutableArray *observers = [NSMutableArray array];

    LiveCamera(const QString &id, const std::function<std::vector<int>(const std::vector<CameraMode> &)> &choose) {
        if (const auto status = permission(); status != AVAuthorizationStatusAuthorized) throw CameraError("camera_denied", "Camera permission: " + std::to_string(status));
        AVCaptureDevice *device = [AVCaptureDevice deviceWithUniqueID:id.toNSString()];
        if (!device) throw CameraError("camera_missing", "Camera not connected");
        NSError *error = nil;
        AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&error];
        if (!input) throw camera_error(error, "The camera cannot be opened");
        if (![session canAddInput:input] || ![session canAddOutput:output]) throw CameraError("camera", "The camera cannot be read");
        output.videoSettings = bgra();
        output.alwaysDiscardsLateVideoFrames = YES;
        [output setSampleBufferDelegate:receiver queue:dispatch_queue_create("jietuba.camera", DISPATCH_QUEUE_SERIAL)];
        [session beginConfiguration];
        [session addInput:input];
        [session addOutput:output];
        [session commitConfiguration];
        watch(device);
        // Without the lock on the device the session would start in a mode of its own choice.
        const bool locked = [device lockForConfiguration:nil];
        if (locked) set_mode(device, choose);
        [session startRunning];
        if (locked) [device unlockForConfiguration];
    }

    ~LiveCamera() override {
        @autoreleasepool {
            for (id observer in observers) [NSNotificationCenter.defaultCenter removeObserver:observer];
            [session stopRunning];
            [output setSampleBufferDelegate:nil queue:nil];
        }
    }

    void watch(AVCaptureDevice *device) {
        on(AVCaptureDeviceWasDisconnectedNotification, device, [](NSNotification *) { return CameraError("camera_missing", "The camera was disconnected"); });
        on(AVCaptureSessionRuntimeErrorNotification, session, [](NSNotification *notification) { return camera_error(notification.userInfo[AVCaptureSessionErrorKey], "The camera stopped"); });
    }

    void on(NSNotificationName name, id sender, CameraError (*failure)(NSNotification *)) {
        const auto inbox = this->inbox;
        [observers addObject:[NSNotificationCenter.defaultCenter addObserverForName:name object:sender queue:nil usingBlock:^(NSNotification *notification) {
                       @autoreleasepool {
                           try {
                               inbox->fail(failure(notification));
                           } catch (const std::exception &) {
                               // Out of memory; without pictures the program that shows them gives up by itself.
                           }
                       }
                   }]];
    }

    static void set_mode(AVCaptureDevice *device, const std::function<std::vector<int>(const std::vector<CameraMode> &)> &choose) {
        std::vector<CameraMode> modes;
        NSMutableArray<AVFrameRateRange *> *rates = [NSMutableArray array];
        NSMutableArray<AVCaptureDeviceFormat *> *formats = [NSMutableArray array];
        for (AVCaptureDeviceFormat *format in device.formats) {
            AVFrameRateRange *best = nil;
            const auto rate = [](AVFrameRateRange *range) { return std::clamp(WANTED_FPS, range.minFrameRate, range.maxFrameRate); };
            for (AVFrameRateRange *range in format.videoSupportedFrameRateRanges)
                if (!best || std::abs(rate(range) - WANTED_FPS) < std::abs(rate(best) - WANTED_FPS)) best = range;
            if (!best) continue;
            const auto size = CMVideoFormatDescriptionGetDimensions(format.formatDescription);
            const FourCharCode kind = CMFormatDescriptionGetMediaSubType(format.formatDescription);
            const int compression = kind == kCMVideoCodecType_JPEG || kind == kCMVideoCodecType_JPEG_OpenDML ? 1 : kind == kCMVideoCodecType_H264 || kind == kCMVideoCodecType_HEVC ? 2 : 0;
            modes.push_back({size.width, size.height, rate(best), compression});
            [rates addObject:best];
            [formats addObject:format];
        }
        const auto order = choose(modes);
        if (order.empty()) return;
        const auto chosen = static_cast<NSUInteger>(order.front());
        AVFrameRateRange *range = rates[chosen];
        const CMTime duration = range.maxFrameRate < WANTED_FPS ? range.minFrameDuration : range.minFrameRate > WANTED_FPS ? range.maxFrameDuration : CMTimeMake(1, int32_t(WANTED_FPS));
        @try {
            device.activeFormat = formats[chosen];
            device.activeVideoMinFrameDuration = duration;
            device.activeVideoMaxFrameDuration = duration;
        } @catch (NSException *) {
            // Some drivers list modes they refuse; the camera then keeps its own.
        }
    }

    QImage read() override {
        {
            const std::lock_guard lock(inbox->mutex);
            inbox->wanted = true;
        }
        while (true) {
            {
                const std::lock_guard lock(inbox->mutex);
                if (inbox->failure) throw CameraError(*inbox->failure);
                if (!inbox->picture.isNull()) return std::exchange(inbox->picture, {});
            }
            // The system tells of a disconnected camera through the run loop.
            @autoreleasepool {
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1, true);
            }
        }
    }
};

struct VideoFile final : CameraReader::Source {
    AVAssetReader *reader = nil;
    AVAssetReaderTrackOutput *output = nil;

    explicit VideoFile(const QString &path) {
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path.toNSString()] options:nil];
        __block AVAssetTrack *track = nil;
        const dispatch_semaphore_t loaded = dispatch_semaphore_create(0);
        [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
            track = tracks.firstObject;
            dispatch_semaphore_signal(loaded);
        }];
        dispatch_semaphore_wait(loaded, DISPATCH_TIME_FOREVER);
        NSError *error = nil;
        if (track) reader = [AVAssetReader assetReaderWithAsset:asset error:&error];
        if (!reader) throw camera_error(error, "The file holds no video");
        output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:bgra()];
        [reader addOutput:output];
        if (![reader startReading]) throw camera_error(reader.error, "The video cannot be read");
    }

    QImage read() override {
        const CMSampleBufferRef sample = [output copyNextSampleBuffer];
        if (!sample && reader.status == AVAssetReaderStatusFailed) throw camera_error(reader.error, "The video cannot be read");
        if (!sample) throw CameraError("camera_missing", "The video ended");
        const QImage picture = picture_of(sample);
        CFRelease(sample);
        if (picture.isNull()) throw CameraError("camera", "A picture of the video cannot be read");
        return picture;
    }
};
}

std::vector<CameraDevice> cameras() {
    @autoreleasepool {
        std::vector<CameraDevice> found;
        AVCaptureDeviceDiscoverySession *search = [AVCaptureDeviceDiscoverySession
            discoverySessionWithDeviceTypes:@[AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal, AVCaptureDeviceTypeContinuityCamera]
                                  mediaType:AVMediaTypeVideo
                                   position:AVCaptureDevicePositionUnspecified];
        for (AVCaptureDevice *device in search.devices)
            // As the built-in one is behind a closed lid.
            if (!device.suspended) found.push_back({QString::fromNSString(device.uniqueID), QString::fromNSString(device.localizedName)});
        return found;
    }
}

void ask_for_camera(std::function<void()> answered) {
    @autoreleasepool {
        // The system ends a program that asks without saying what for.
        const bool explained = [NSBundle.mainBundle objectForInfoDictionaryKey:@"NSCameraUsageDescription"] != nil;
        if (permission() != AVAuthorizationStatusNotDetermined || !explained) return answered();
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL) {
            @autoreleasepool {
                try {
                    answered();
                } catch (const std::exception &) {
                    // Out of memory; the camera then stays off.
                }
            }
        }];
    }
}

CameraReader::CameraReader(const QString &source, const std::function<std::vector<int>(const std::vector<CameraMode> &)> &choose) {
    @autoreleasepool {
        if (source.startsWith('/')) source_ = std::make_unique<VideoFile>(source);
        else source_ = std::make_unique<LiveCamera>(source, choose);
    }
}

CameraReader::~CameraReader() = default;

QImage CameraReader::read() {
    @autoreleasepool {
        return source_->read();
    }
}
}

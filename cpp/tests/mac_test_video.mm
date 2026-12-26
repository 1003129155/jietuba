#include "mac_test_video.h"
#include <cstring>
#import <AVFoundation/AVFoundation.h>

namespace mac_test {
bool write_video(const QString &path, const QImage &picture, int frames) {
    @autoreleasepool {
        const QImage image = picture.convertToFormat(QImage::Format_RGB32);
        AVAssetWriter *writer = [AVAssetWriter assetWriterWithURL:[NSURL fileURLWithPath:path.toNSString()] fileType:AVFileTypeQuickTimeMovie error:nil];
        AVAssetWriterInput *input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
                                                                       outputSettings:@{AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey: @(image.width()), AVVideoHeightKey: @(image.height())}];
        AVAssetWriterInputPixelBufferAdaptor *adaptor = [AVAssetWriterInputPixelBufferAdaptor
            assetWriterInputPixelBufferAdaptorWithAssetWriterInput:input
                                       sourcePixelBufferAttributes:@{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)}];
        [writer addInput:input];
        if (![writer startWriting]) return false;
        [writer startSessionAtSourceTime:kCMTimeZero];
        for (int frame = 0; frame < frames; ++frame) {
            for (int waited = 0; !input.readyForMoreMediaData && waited < 5000; ++waited) usleep(1000);
            CVPixelBufferRef buffer = nullptr;
            if (CVPixelBufferCreate(nullptr, size_t(image.width()), size_t(image.height()), kCVPixelFormatType_32BGRA, nullptr, &buffer) != kCVReturnSuccess) return false;
            CVPixelBufferLockBaseAddress(buffer, 0);
            for (int y = 0; y < image.height(); ++y)
                std::memcpy(static_cast<uchar *>(CVPixelBufferGetBaseAddress(buffer)) + size_t(y) * CVPixelBufferGetBytesPerRow(buffer), image.constScanLine(y), size_t(image.width()) * 4);
            CVPixelBufferUnlockBaseAddress(buffer, 0);
            const bool added = [adaptor appendPixelBuffer:buffer withPresentationTime:CMTimeMake(frame, 30)];
            CVPixelBufferRelease(buffer);
            if (!added) return false;
        }
        [input markAsFinished];
        const dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        return writer.status == AVAssetWriterStatusCompleted;
    }
}
}

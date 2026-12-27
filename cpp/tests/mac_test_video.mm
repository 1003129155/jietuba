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

Video read_video(const QString &path) {
    @autoreleasepool {
        const auto ticks = [](CMTime time) { return CMTimeConvertScale(time, 10'000'000, kCMTimeRoundingMethod_Default).value; };
        Video video;
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path.toNSString()] options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
        NSDictionary *bgra = @{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)};
        NSDictionary *pcm = @{AVFormatIDKey: @(kAudioFormatLinearPCM), AVSampleRateKey: @48000, AVNumberOfChannelsKey: @2, AVLinearPCMBitDepthKey: @16, AVLinearPCMIsFloatKey: @NO,
                              AVLinearPCMIsBigEndianKey: @NO, AVLinearPCMIsNonInterleaved: @NO};
        for (AVMediaType type in @[AVMediaTypeVideo, AVMediaTypeAudio]) {
            __block AVAssetTrack *track = nil;
            const dispatch_semaphore_t loaded = dispatch_semaphore_create(0);
            [asset loadTracksWithMediaType:type
                         completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
                             track = tracks.firstObject;
                             dispatch_semaphore_signal(loaded);
                         }];
            dispatch_semaphore_wait(loaded, DISPATCH_TIME_FOREVER);
            if (!track) continue;
            AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
            AVAssetReaderTrackOutput *output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:type == AVMediaTypeVideo ? bgra : pcm];
            [reader addOutput:output];
            [reader startReading];
            while (CMSampleBufferRef sample = [output copyNextSampleBuffer]) {
                if (type == AVMediaTypeAudio) {
                    video.sound_frames += CMSampleBufferGetNumSamples(sample);
                } else if (const auto picture = CMSampleBufferGetImageBuffer(sample)) {
                    CVPixelBufferLockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
                    const QImage pixels(static_cast<const uchar *>(CVPixelBufferGetBaseAddress(picture)), int(CVPixelBufferGetWidth(picture)), int(CVPixelBufferGetHeight(picture)),
                                        qsizetype(CVPixelBufferGetBytesPerRow(picture)), QImage::Format_RGB32);
                    video.pictures.emplace_back(ticks(CMSampleBufferGetPresentationTimeStamp(sample)), pixels.copy());
                    CVPixelBufferUnlockBaseAddress(picture, kCVPixelBufferLock_ReadOnly);
                }
                CFRelease(sample);
            }
        }
        video.duration = ticks(asset.duration);
        return video;
    }
}
}

#include "video/mac_writer.h"
#include "video/worker_pipe.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <utility>
#import <VideoToolbox/VideoToolbox.h>

namespace jietuba::video {
namespace {
[[noreturn]] void writer_failed(NSError *error) {
    const bool full = [error.domain isEqual:AVFoundationErrorDomain] && error.code == AVErrorDiskFull;
    throw WorkerError(full ? "disk_full" : "encoding", error.description.UTF8String ?: "The video writer stopped");
}
}

NSDictionary *encoder_specification(bool hardware) {
    return @{(__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: hardware ? @YES : @NO};
}

OutputFile::OutputFile(const std::string &path) : path_(path) {
    // The writer creates the file itself, so this one only shows that it can be.
    const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (file < 0) throw WorkerError(errno == EEXIST ? "output_exists" : errno == ENOSPC ? "disk_full" : "output", std::strerror(errno));
    close(file);
    remove();
}

void OutputFile::remove() const { unlink(path_.c_str()); }

MacWriter::MacWriter(const MacWriterOptions &options) {
    NSError *error = nil;
    writer_ = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:@(options.output.c_str())] fileType:AVFileTypeMPEG4 error:&error];
    if (!writer_) writer_failed(error);
    NSDictionary *video = @{
        AVVideoCodecKey: AVVideoCodecTypeH264,
        AVVideoWidthKey: @(options.size.width()),
        AVVideoHeightKey: @(options.size.height()),
        // The pictures' own transfer function: another one would have the encoder change every colour.
        AVVideoColorPropertiesKey: @{
            AVVideoColorPrimariesKey: AVVideoColorPrimaries_ITU_R_709_2,
            AVVideoTransferFunctionKey: (__bridge NSString *)kCVImageBufferTransferFunction_sRGB,
            AVVideoYCbCrMatrixKey: AVVideoYCbCrMatrix_ITU_R_709_2,
        },
        AVVideoEncoderSpecificationKey: encoder_specification(options.hardware),
        AVVideoCompressionPropertiesKey: @{
            AVVideoAverageBitRateKey: @(options.bitrate),
            AVVideoProfileLevelKey: AVVideoProfileLevelH264HighAutoLevel,
            AVVideoExpectedSourceFrameRateKey: @(options.fps),
            AVVideoMaxKeyFrameIntervalDurationKey: @2,
            AVVideoAllowFrameReorderingKey: @NO,
        },
    };
    pictures_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:video];
    pictures_.expectsMediaDataInRealTime = options.live;
    // Another speed puts the pictures between the places of the frame rate.
    if (!options.live) pictures_.mediaTimeScale = 90000;
    adaptor_ = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:pictures_ sourcePixelBufferAttributes:nil];
    [writer_ addInput:pictures_];
    if (options.sound) {
        NSDictionary *audio = @{AVFormatIDKey: @(kAudioFormatMPEG4AAC), AVSampleRateKey: @(SOUND_RATE), AVNumberOfChannelsKey: @2, AVEncoderBitRateKey: @192000};
        sound_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:audio];
        sound_.expectsMediaDataInRealTime = options.live;
        [writer_ addInput:sound_];
        AudioStreamBasicDescription pcm{};
        pcm.mSampleRate = SOUND_RATE;
        pcm.mFormatID = kAudioFormatLinearPCM;
        pcm.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        pcm.mBitsPerChannel = 16;
        pcm.mChannelsPerFrame = 2;
        pcm.mFramesPerPacket = 1;
        pcm.mBytesPerFrame = pcm.mBytesPerPacket = 4;
        CMAudioFormatDescriptionCreate(nullptr, &pcm, 0, nullptr, 0, nullptr, nullptr, &sound_format_);
    }
    if (![writer_ startWriting]) writer_failed(writer_.error);
    [writer_ startSessionAtSourceTime:kCMTimeZero];
}

MacWriter::~MacWriter() {
    if (writer_.status == AVAssetWriterStatusWriting) [writer_ cancelWriting];
    if (sound_format_) CFRelease(sound_format_);
}

void MacWriter::throw_if_failed() const {
    if (writer_.status != AVAssetWriterStatusWriting) writer_failed(writer_.error);
}

bool MacWriter::takes_picture() const {
    throw_if_failed();
    return pictures_.readyForMoreMediaData;
}

void MacWriter::add_picture(CVPixelBufferRef picture, CMTime at) {
    if (![adaptor_ appendPixelBuffer:picture withPresentationTime:at]) writer_failed(writer_.error);
}

void MacWriter::end_pictures() {
    if (!std::exchange(pictures_ended_, true)) [pictures_ markAsFinished];
}

bool MacWriter::takes_sound() const { return writer_.status == AVAssetWriterStatusWriting && sound_.readyForMoreMediaData; }

void MacWriter::add_sound(std::span<const int16_t> samples, int64_t start) {
    const size_t bytes = samples.size_bytes();
    CMBlockBufferRef block = nullptr;
    CMSampleBufferRef sample = nullptr;
    if (CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes, nullptr, nullptr, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block) == noErr
        && CMBlockBufferReplaceDataBytes(samples.data(), block, 0, bytes) == noErr
        && CMAudioSampleBufferCreateReadyWithPacketDescriptions(nullptr, block, sound_format_, static_cast<CMItemCount>(samples.size() / 2), CMTimeMake(start, SOUND_RATE), nullptr, &sample)
               == noErr)
        [sound_ appendSampleBuffer:sample];
    if (sample) CFRelease(sample);
    if (block) CFRelease(block);
}

void MacWriter::end_sound() {
    if (!std::exchange(sound_ended_, true)) [sound_ markAsFinished];
}

void MacWriter::finish(CMTime end) {
    throw_if_failed();
    [writer_ endSessionAtSourceTime:end];
    end_pictures();
    end_sound();
    const dispatch_semaphore_t finished = dispatch_semaphore_create(0);
    [writer_ finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(finished); }];
    dispatch_semaphore_wait(finished, DISPATCH_TIME_FOREVER);
    if (writer_.status != AVAssetWriterStatusCompleted) writer_failed(writer_.error);
}
}

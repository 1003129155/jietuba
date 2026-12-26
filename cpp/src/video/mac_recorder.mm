#include "video/mac_recorder.h"
#include "capture/mac_screen_stream.h"
#include "video/mac_sound.h"
#include "video/worker.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <pthread.h>
#include <thread>
#include <unistd.h>
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

namespace jietuba::video {
namespace {
// What every H.264 encoder of the supported Macs takes.
constexpr QSize SAFE_SIZE(4096, 2304);
// The size the player shows stays the region's shape: a side is even and at least two pixels.
QSize even(QSize size) { return {std::max(size.width() & ~1, 2), std::max(size.height() & ~1, 2)}; }

NSDictionary *encoder_specification(bool hardware) {
    return @{(__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: hardware ? @YES : @NO};
}

bool encoder_takes(QSize size, bool hardware) {
    VTCompressionSessionRef session = nullptr;
    if (VTCompressionSessionCreate(nullptr, size.width(), size.height(), kCMVideoCodecType_H264, (__bridge CFDictionaryRef)encoder_specification(hardware), nullptr, nullptr, nullptr,
                                   nullptr, &session)
        != noErr)
        return false;
    const bool ready = VTCompressionSessionPrepareToEncodeFrames(session) == noErr;
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    return ready;
}

QSize video_size(QSize dense, bool hardware) {
    const QSize full = even(dense);
    if (encoder_takes(full, hardware)) return full;
    return even(full.scaled(full.boundedTo(SAFE_SIZE), Qt::KeepAspectRatio));
}

// The new file at the output path, removed again unless it is kept.
class OutputFile {
public:
    explicit OutputFile(const std::string &path) : path_(path) {
        // The writer creates the file itself, so this one only shows that it can be.
        const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (file < 0) throw WorkerError(errno == EEXIST ? "output_exists" : errno == ENOSPC ? "disk_full" : "output", std::strerror(errno));
        close(file);
        unlink(path.c_str());
    }
    ~OutputFile() {
        if (!kept_) unlink(path_.c_str());
    }
    OutputFile(const OutputFile &) = delete;
    OutputFile &operator=(const OutputFile &) = delete;
    void keep() { kept_ = true; }
private:
    const std::string path_;
    bool kept_ = false;
};

[[noreturn]] void writer_failed(NSError *error) {
    const bool full = [error.domain isEqual:AVFoundationErrorDomain] && error.code == AVErrorDiskFull;
    throw WorkerError(full ? "disk_full" : "encoding", error.description.UTF8String ?: "The video writer stopped");
}

// The times count from the start of the video.
class Writer {
public:
    Writer(const MacRecorderOptions &options, QSize size) {
        NSError *error = nil;
        writer_ = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:@(options.output.c_str())] fileType:AVFileTypeMPEG4 error:&error];
        if (!writer_) writer_failed(error);
        NSDictionary *video = @{
            AVVideoCodecKey: AVVideoCodecTypeH264,
            AVVideoWidthKey: @(size.width()),
            AVVideoHeightKey: @(size.height()),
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
        pictures_.expectsMediaDataInRealTime = YES;
        adaptor_ = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:pictures_ sourcePixelBufferAttributes:nil];
        [writer_ addInput:pictures_];
        if (options.sound || options.microphone) {
            NSDictionary *audio = @{AVFormatIDKey: @(kAudioFormatMPEG4AAC), AVSampleRateKey: @48000, AVNumberOfChannelsKey: @2, AVEncoderBitRateKey: @192000};
            sound_ = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:audio];
            sound_.expectsMediaDataInRealTime = YES;
            [writer_ addInput:sound_];
            AudioStreamBasicDescription pcm{};
            pcm.mSampleRate = mac::MicrophoneSource::RATE;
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
    ~Writer() {
        if (writer_.status == AVAssetWriterStatusWriting) [writer_ cancelWriting];
        if (sound_format_) CFRelease(sound_format_);
    }
    Writer(const Writer &) = delete;
    Writer &operator=(const Writer &) = delete;

    // False when the encoder is still busy with earlier pictures.
    bool add_picture(CVPixelBufferRef picture, CMTime at) {
        if (writer_.status != AVAssetWriterStatusWriting) writer_failed(writer_.error);
        if (!pictures_.readyForMoreMediaData) return false;
        if (![adaptor_ appendPixelBuffer:picture withPresentationTime:at]) writer_failed(writer_.error);
        return true;
    }
    // False without a sound track, or while the encoder is still busy with earlier sound.
    bool takes_sound() const { return writer_.status == AVAssetWriterStatusWriting && sound_.readyForMoreMediaData; }
    void add_sound(const MacSound::Chunk &sound) {
        const size_t bytes = sound.samples.size() * sizeof(int16_t);
        CMBlockBufferRef block = nullptr;
        CMSampleBufferRef sample = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes, nullptr, nullptr, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block) == noErr
            && CMBlockBufferReplaceDataBytes(sound.samples.data(), block, 0, bytes) == noErr
            && CMAudioSampleBufferCreateReadyWithPacketDescriptions(nullptr, block, sound_format_, sound.frames(), CMTimeMake(sound.start, mac::MicrophoneSource::RATE), nullptr, &sample) == noErr)
            // A failure shows with the next picture.
            [sound_ appendSampleBuffer:sample];
        if (sample) CFRelease(sample);
        if (block) CFRelease(block);
    }
    // The last picture lasts until the end. No sound may be added from now on.
    void finish(CMTime end) {
        if (writer_.status != AVAssetWriterStatusWriting) writer_failed(writer_.error);
        [writer_ endSessionAtSourceTime:end];
        [pictures_ markAsFinished];
        [sound_ markAsFinished];
        const dispatch_semaphore_t finished = dispatch_semaphore_create(0);
        [writer_ finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(finished); }];
        dispatch_semaphore_wait(finished, DISPATCH_TIME_FOREVER);
        if (writer_.status != AVAssetWriterStatusCompleted) writer_failed(writer_.error);
    }
private:
    AVAssetWriter *writer_ = nil;
    AVAssetWriterInput *pictures_ = nil, *sound_ = nil;
    AVAssetWriterInputPixelBufferAdaptor *adaptor_ = nil;
    CMAudioFormatDescriptionRef sound_format_ = nullptr;
};

CMTime clock_now() { return CMClockGetTime(CMClockGetHostTimeClock()); }

int64_t nanoseconds(CMTime time) { return CMTimeConvertScale(time, NSEC_PER_SEC, kCMTimeRoundingMethod_Default).value; }

// The time recorded so far: from the start to now without the pauses.
class Timeline {
public:
    void start(CMTime now) { start_ = now; }
    bool paused() const { return paused_since_.has_value(); }
    void pause(CMTime now) { paused_since_ = now; }
    void resume(CMTime now) {
        left_out_ = CMTimeAdd(left_out_, CMTimeSubtract(now, *paused_since_));
        paused_since_.reset();
    }
    CMTime elapsed(CMTime now) const { return CMTimeSubtract(CMTimeSubtract(paused_since_.value_or(now), start_), left_out_); }
private:
    CMTime start_ = kCMTimeZero, left_out_ = kCMTimeZero;
    std::optional<CMTime> paused_since_;
};

void validate(const MacRecorderOptions &options) {
    if (options.region.width() < 2 || options.region.height() < 2) throw WorkerError("arguments", "The region is too small");
    if (options.fps < 1 || options.fps > 60 || options.bitrate < 500000 || options.bitrate > 50000000) throw WorkerError("arguments", "FPS must be 1..60 and bitrate 500000..50000000");
    NSString *output = @(options.output.c_str());
    if (!output.absolutePath || ![output.pathExtension.lowercaseString isEqual:@"mp4"]) throw WorkerError("arguments", "Output must be an absolute MP4 path");
}

struct Statistics {
    qint64 frames = 0, dropped = 0;
    CMTime elapsed = kCMTimeZero;
    QJsonObject json() const { return {{"frames", frames}, {"elapsed_ms", static_cast<qint64>(CMTimeGetSeconds(elapsed) * 1000)}, {"dropped", dropped}}; }
};
}

void MacRecorder::run(const Listener &listener) {
    @autoreleasepool {
        const auto emit_event = [&listener](const char *name, const QJsonObject &data) {
            if (!listener(name, QJsonDocument(data).toJson(QJsonDocument::Compact))) throw WorkerError("process_io", "The recording's listener is gone");
        };
        Statistics so_far;
        validate(options_);
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        if (stopped_) return emit_event("cancelled", so_far.json());
        OutputFile output(options_.output);

        std::optional<MacSound> sound;
        if (options_.sound || options_.microphone) sound.emplace(MacSoundOptions{options_.sound, options_.sound_gain, options_.microphone_gain, options_.microphone});
        mac::StreamSettings settings;
        settings.region = options_.region;
        settings.sized = [this](QSize dense) { return video_size(dense, options_.hardware); };
        settings.rate = options_.fps;
        settings.pointer = options_.pointer;
        settings.sound = options_.sound;
        settings.program = options_.program;
        std::optional<mac::ScreenStream> stream;
        try {
            stream.emplace(settings, options_.sound ? [&sound](CMSampleBufferRef heard) { sound->hear(heard); } : std::function<void(CMSampleBufferRef)>());
        } catch (const std::exception &error) {
            throw WorkerError("capture", error.what());
        }
        if (stopped_) return emit_event("cancelled", so_far.json());

        Timeline timeline;
        std::optional<Writer> writer;
        const auto finish = [&](CMTime end) {
            if (sound) {
                sound->collect(nanoseconds(end));
                // The encoder may need a moment for the rest.
                for (int waits = 0; waits < 200;) {
                    if (!writer->takes_sound()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        ++waits;
                    } else if (const auto chunk = sound->before(nanoseconds(end))) writer->add_sound(*chunk);
                    else break;
                }
                sound->log();
            }
            writer->finish(so_far.elapsed);
        };
        try {
            writer.emplace(options_, stream->size());
            const CMTime start = clock_now();
            timeline.start(start);
            if (sound) sound->start(nanoseconds(start));
            emit_event("ready", {{"width", stream->size().width()}, {"height", stream->size().height()}, {"fps", options_.fps}, {"bitrate", options_.bitrate},
                                 {"audio", options_.sound ? "system" : "none"}});
            qint64 next = 0, next_progress = 0;
            while (!stopped_) {
                @autoreleasepool {
                    const CMTime now = clock_now();
                    if (sound) {
                        while (writer->takes_sound()) {
                            const auto chunk = sound->next(nanoseconds(now));
                            if (!chunk) break;
                            writer->add_sound(*chunk);
                        }
                        if (const auto microphone = sound->microphone(nanoseconds(now)))
                            emit_event("microphone", {{"level", microphone->level}, {"connected", microphone->connected}, {"lost_ms", static_cast<qint64>(microphone->lost_ms)}});
                    }
                    if (const bool wanted = paused_; wanted != timeline.paused()) {
                        wanted ? timeline.pause(now) : timeline.resume(now);
                        if (sound) wanted ? sound->pause(nanoseconds(now)) : sound->resume(nanoseconds(now));
                        so_far.elapsed = timeline.elapsed(now);
                        emit_event(wanted ? "paused" : "resumed", so_far.json());
                    }
                    if (const auto ended = stream->ended()) {
                        // The system's own stop control counts as a stop.
                        if (ended->by_user) break;
                        throw WorkerError("capture", ended->reason);
                    }
                    const double active = CMTimeGetSeconds(timeline.elapsed(now)), wait = static_cast<double>(next) / options_.fps - active;
                    if (timeline.paused() || wait > 0) {
                        std::this_thread::sleep_for(std::chrono::duration<double>(timeline.paused() ? 0.01 : std::min(wait, 0.01)));
                        continue;
                    }
                    // Pictures keep to the frame rate's grid; the places missed stay empty.
                    const qint64 place = std::max(next, static_cast<qint64>(active * options_.fps));
                    so_far.dropped += place - next;
                    next = place + 1;
                    const CVPixelBufferRef picture = stream->copy_picture();
                    bool added = false;
                    try {
                        added = writer->add_picture(picture, CMTimeMake(place, options_.fps));
                    } catch (...) {
                        CVPixelBufferRelease(picture);
                        throw;
                    }
                    CVPixelBufferRelease(picture);
                    ++(added ? so_far.frames : so_far.dropped);
                    so_far.elapsed = timeline.elapsed(now);
                    if (active >= static_cast<double>(next_progress)) {
                        emit_event("progress", so_far.json());
                        next_progress = static_cast<qint64>(active) + 1;
                    }
                }
            }
            const CMTime end = clock_now();
            so_far.elapsed = timeline.elapsed(end);
            if (cancelled_ || so_far.frames == 0) return emit_event("cancelled", so_far.json());
            finish(end);
        } catch (const std::exception &) {
            // What was recorded until then stays when it can be played.
            if (writer && so_far.frames > 0 && !cancelled_) {
                try {
                    const CMTime end = clock_now();
                    so_far.elapsed = timeline.elapsed(end);
                    finish(end);
                    output.keep();
                } catch (const std::exception &) {
                }
            }
            throw;
        }
        output.keep();
        auto done = so_far.json();
        done.insert("output", QString::fromStdString(options_.output));
        done.insert("finalized", true);
        emit_event("complete", done);
    }
}
}

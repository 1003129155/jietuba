#include "video/mac_recorder.h"
#include "capture/mac_screen_stream.h"
#include "video/mac_sound.h"
#include "video/mac_writer.h"
#include "video/worker.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <chrono>
#include <optional>
#include <pthread.h>
#include <thread>
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

namespace jietuba::video {
namespace {
static_assert(MacWriter::SOUND_RATE == mac::MicrophoneSource::RATE);

// What every H.264 encoder of the supported Macs takes.
constexpr QSize SAFE_SIZE(4096, 2304);
// The size the player shows stays the region's shape: a side is even and at least two pixels.
QSize even(QSize size) { return {std::max(size.width() & ~1, 2), std::max(size.height() & ~1, 2)}; }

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
        std::optional<MacWriter> writer;
        const auto finish = [&](CMTime end) {
            if (sound) {
                sound->collect(nanoseconds(end));
                // The encoder may need a moment for the rest.
                for (int waits = 0; waits < 200;) {
                    if (!writer->takes_sound()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        ++waits;
                    } else if (const auto chunk = sound->before(nanoseconds(end))) writer->add_sound(chunk->samples, chunk->start);
                    else break;
                }
                sound->log();
            }
            writer->finish(so_far.elapsed);
        };
        try {
            writer.emplace(MacWriterOptions{options_.output, stream->size(), options_.fps, options_.bitrate, sound.has_value(), options_.hardware});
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
                            writer->add_sound(chunk->samples, chunk->start);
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
                        added = writer->takes_picture();
                        if (added) writer->add_picture(picture, CMTimeMake(place, options_.fps));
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

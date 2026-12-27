#include "video/mac_exporter.h"
#include "video/mac_writer.h"
#include "video/worker_pipe.h"
#include <QPainter>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <thread>
#import <AVFoundation/AVFoundation.h>

namespace jietuba::video {
namespace {
constexpr int64_t TICKS = 10'000'000;
// Rounded times are a frame or two off; only past a millisecond is there a gap or an overlap.
constexpr int64_t SOUND_JITTER = MacWriter::SOUND_RATE / 1000;

CMTime at(int64_t ticks) { return CMTimeMake(ticks, TICKS); }
int64_t ticks_of(CMTime time) { return CMTimeConvertScale(time, TICKS, kCMTimeRoundingMethod_Default).value; }
int64_t sound_frames(int64_t ticks) { return std::llround(static_cast<double>(ticks) * MacWriter::SOUND_RATE / TICKS); }

[[noreturn]] void reader_failed(NSError *error) { throw WorkerError("playback", error.description.UTF8String ?: "The video cannot be read"); }

// Nil when the file has none.
AVAssetTrack *first_track(AVAsset *asset, AVMediaType type) {
    __block AVAssetTrack *track = nil;
    __block NSError *failure = nil;
    const dispatch_semaphore_t loaded = dispatch_semaphore_create(0);
    [asset loadTracksWithMediaType:type
                 completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *error) {
                     track = tracks.firstObject;
                     failure = error;
                     dispatch_semaphore_signal(loaded);
                 }];
    dispatch_semaphore_wait(loaded, DISPATCH_TIME_FOREVER);
    if (failure) reader_failed(failure);
    return track;
}

struct Release {
    void operator()(CMSampleBufferRef samples) const { CFRelease(samples); }
};
using Samples = std::unique_ptr<opaqueCMSampleBuffer, Release>;

// Decodes the part of a track in a range.
class TrackReader {
public:
    TrackReader(AVAsset *asset, AVAssetTrack *track, NSDictionary *format, CMTimeRange range) {
        NSError *error = nil;
        reader_ = [[AVAssetReader alloc] initWithAsset:asset error:&error];
        if (!reader_) reader_failed(error);
        output_ = [[AVAssetReaderTrackOutput alloc] initWithTrack:track outputSettings:format];
        [reader_ addOutput:output_];
        reader_.timeRange = range;
        if (![reader_ startReading]) reader_failed(reader_.error);
    }
    ~TrackReader() { [reader_ cancelReading]; }
    TrackReader(const TrackReader &) = delete;
    TrackReader &operator=(const TrackReader &) = delete;
    // Nothing after the last ones.
    Samples next() {
        Samples samples([output_ copyNextSampleBuffer]);
        if (!samples && reader_.status == AVAssetReaderStatusFailed) reader_failed(reader_.error);
        return samples;
    }
private:
    AVAssetReader *reader_ = nil;
    AVAssetReaderTrackOutput *output_ = nil;
};

// The sound of a range at another speed.
class Sound {
public:
    Sound(int64_t start, int64_t end, double rate) : start_(start), wanted_(sound_frames(end - start)), tempo_(jb_sound_tempo_new(rate), jb_sound_tempo_free) {}
    // Silence fills a gap, and what overlaps is left out.
    void add(CMSampleBufferRef sound, MacWriter &writer) {
        const auto block = CMSampleBufferGetDataBuffer(sound);
        std::vector<int16_t> samples(block ? CMBlockBufferGetDataLength(block) / sizeof(int16_t) : 0);
        if (samples.empty() || CMBlockBufferCopyDataBytes(block, 0, samples.size() * sizeof(int16_t), samples.data()) != noErr) return;
        int64_t missing = sound_frames(ticks_of(CMSampleBufferGetPresentationTimeStamp(sound)) - start_) - received_;
        if (std::abs(missing) <= SOUND_JITTER) missing = 0;
        const int64_t left = wanted_ - received_;
        if (missing > 0) samples.insert(samples.begin(), static_cast<size_t>(2 * std::min(missing, left)), 0);
        else samples.erase(samples.begin(), samples.begin() + std::min<std::ptrdiff_t>(2 * -missing, std::ssize(samples)));
        samples.resize(std::min(samples.size(), static_cast<size_t>(2 * left)));
        if (samples.empty()) return;
        received_ += static_cast<int64_t>(samples.size() / 2);
        size_t count = 0;
        const auto *ready = jb_sound_tempo_push(tempo_.get(), samples.data(), samples.size() / 2, &count);
        write(ready, count, writer);
    }
    void finish(MacWriter &writer) {
        size_t count = 0;
        const auto *ready = jb_sound_tempo_finish(tempo_.get(), &count);
        write(ready, count, writer);
    }
private:
    void write(const int16_t *samples, size_t frames, MacWriter &writer) {
        if (!frames) return;
        writer.add_sound({samples, 2 * frames}, written_);
        written_ += static_cast<int64_t>(frames);
    }
    // In frames: what came in and what the range holds, then what went out.
    const int64_t start_, wanted_;
    int64_t received_ = 0, written_ = 0;
    const std::unique_ptr<JbSoundTempo, void (*)(JbSoundTempo *)> tempo_;
};

// A picture without any stays out of this memory.
void draw_marks(CVPixelBufferRef picture, int64_t time, const std::vector<JbVideoMark> &marks, const std::vector<QImage> &images) {
    const auto shown = [time](const JbVideoMark &mark) { return mark.start <= time && time < mark.end; };
    if (std::none_of(marks.begin(), marks.end(), shown) || CVPixelBufferLockBaseAddress(picture, 0) != kCVReturnSuccess) return;
    {
        QImage target(static_cast<uchar *>(CVPixelBufferGetBaseAddress(picture)), static_cast<int>(CVPixelBufferGetWidth(picture)), static_cast<int>(CVPixelBufferGetHeight(picture)),
                      static_cast<qsizetype>(CVPixelBufferGetBytesPerRow(picture)), QImage::Format_RGB32);
        QPainter painter(&target);
        for (const auto &mark : marks)
            if (shown(mark)) painter.drawImage(mark.x, mark.y, images[mark.image]);
    }
    CVPixelBufferUnlockBaseAddress(picture, 0);
}
}

MacExporter::MacExporter(const JbVideoExportTask &task)
    : source_(task.source), output_(task.output), start_(task.start), end_(task.end), rate_(task.rate), fps_(static_cast<int>(task.fps)), bitrate_(static_cast<int>(task.bitrate)),
      audio_(task.audio), hardware_(task.hardware), marks_(task.marks, task.marks + task.mark_count) {
    if (!std::isfinite(rate_) || rate_ < 0.1 || rate_ > 10 || start_ < 0 || end_ <= start_
        || std::any_of(marks_.begin(), marks_.end(), [&task](const JbVideoMark &mark) { return mark.image >= task.image_count; }))
        throw WorkerError("arguments", "Invalid export range, speed or marks");
    for (size_t i = 0; i < task.image_count; ++i) {
        const auto &image = task.images[i];
        const int width = static_cast<int>(image.width), height = static_cast<int>(image.height);
        // Converting copies the pixels.
        images_.push_back(QImage(image.rgba, width, height, 4 * width, QImage::Format_RGBA8888_Premultiplied).convertToFormat(QImage::Format_ARGB32_Premultiplied));
    }
}

bool MacExporter::write(bool hardware, const Listener &listener) const {
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(source_.c_str())] options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
    AVAssetTrack *seen = first_track(asset, AVMediaTypeVideo), *heard = audio_ ? first_track(asset, AVMediaTypeAudio) : nil;
    if (!seen) throw WorkerError("playback", "The file has no video");
    const int64_t end = std::min(end_, ticks_of(asset.duration));
    if (start_ >= end) throw WorkerError("arguments", "The range is outside the video");

    const CMTimeRange range = CMTimeRangeFromTimeToTime(at(start_), at(end));
    TrackReader pictures(asset, seen, @{(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA)}, range);
    std::optional<TrackReader> sounds;
    if (heard) {
        NSDictionary *pcm = @{
            AVFormatIDKey: @(kAudioFormatLinearPCM),
            AVSampleRateKey: @(MacWriter::SOUND_RATE),
            AVNumberOfChannelsKey: @2,
            AVLinearPCMBitDepthKey: @16,
            AVLinearPCMIsFloatKey: @NO,
            AVLinearPCMIsBigEndianKey: @NO,
            AVLinearPCMIsNonInterleaved: @NO,
        };
        sounds.emplace(asset, heard, pcm, range);
    }
    const CGSize size = seen.naturalSize;
    MacWriter writer({output_, QSize(static_cast<int>(std::lround(size.width)), static_cast<int>(std::lround(size.height))), fps_, bitrate_, heard != nil, hardware, false});
    Sound sound(start_, end, rate_);

    const auto output_time = [this](int64_t time) { return static_cast<int64_t>(std::llround(static_cast<double>(time - start_) / rate_)); };
    const auto progress = [&listener](double part) { listener("progress", R"({"part":)" + QByteArray::number(part, 'f', 4) + "}"); };
    // Played faster there are more pictures in a second, of which as many are kept as before.
    const double interval = rate_ > 1 ? static_cast<double>(TICKS) / fps_ : 0;
    double due = 0, reported = 0;
    bool any = false, pictures_done = false, sound_done = !sounds;
    while (!pictures_done || !sound_done) {
        @autoreleasepool {
            if (cancelled_) return false;
            const bool takes_picture = !pictures_done && writer.takes_picture(), takes_sound = !sound_done && writer.takes_sound();
            if (takes_picture) {
                const auto next = pictures.next();
                if (!next) {
                    writer.end_pictures();
                    pictures_done = true;
                } else if (const auto picture = CMSampleBufferGetImageBuffer(next.get())) {
                    // The first is the one on screen at the start.
                    const int64_t time = std::max(ticks_of(CMSampleBufferGetPresentationTimeStamp(next.get())), start_), to = output_time(time);
                    if (const auto place = static_cast<double>(to); place + 1 >= due) {
                        draw_marks(picture, time, marks_, images_);
                        writer.add_picture(picture, at(to));
                        any = true;
                        due = (place > due + interval ? place : due) + interval;
                        if (const double part = static_cast<double>(time - start_) / static_cast<double>(end - start_); part >= reported + 0.01) {
                            reported = part;
                            progress(part);
                        }
                    }
                }
            }
            if (takes_sound) {
                if (const auto next = sounds->next()) {
                    sound.add(next.get(), writer);
                } else {
                    sound.finish(writer);
                    writer.end_sound();
                    sound_done = true;
                }
            }
            if (takes_picture || takes_sound) continue;
            writer.throw_if_failed();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    if (!any) throw WorkerError("playback", "No picture in the range");
    writer.finish(at(output_time(end)));
    if (cancelled_) return false;
    progress(1);
    return true;
}

void MacExporter::run(const Listener &listener) {
    @autoreleasepool {
        OutputFile output(output_);
        bool done = false;
        try {
            done = write(hardware_, listener);
        } catch (const WorkerError &error) {
            if (!hardware_ || error.code != "encoding") throw;
            std::fprintf(stderr, "Exporting in software: %s\n", error.what());
            output.remove();
            done = write(false, listener);
        }
        if (done) output.keep();
        listener(done ? "complete" : "cancelled", "{}");
    }
}
}

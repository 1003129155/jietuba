#pragma once
#include "capture/mac_microphone.h"
#include "core/native.h"
#include <memory>
#include <mutex>
#include <optional>
#include <vector>
#import <CoreMedia/CoreMedia.h>

// For Objective-C++ sources only.
namespace jietuba::video {
struct MacSoundOptions {
    bool system = true;
    // 1 leaves a sound as it is.
    float system_gain = 1, microphone_gain = 1;
    std::optional<mac::MicrophoneDevice> microphone;
};

// The system's sound and a microphone, mixed into one track without the pauses. Times are those of mac::host_now().
class MacSound {
public:
    // Opens the microphone; throws WorkerError.
    explicit MacSound(const MacSoundOptions &options);
    // The system's sound as ScreenStream delivers it; any thread.
    void hear(CMSampleBufferRef sound);
    // Everything heard before is left out.
    void start(int64_t now);
    void pause(int64_t now);
    void resume(int64_t now);

    struct Chunk {
        std::vector<int16_t> samples;
        // In frames since the start, without the pauses.
        int64_t start;
        int frames() const { return static_cast<int>(samples.size() / 2); }
    };
    // The next sound to write at that moment. It stays a little behind, as sound arrives late.
    std::optional<Chunk> next(int64_t now) { return before(now - WRITE_DELAY); }
    // Waits for the sound heard until end, though not for long; before(end) then gives the rest.
    void collect(int64_t end);
    std::optional<Chunk> before(int64_t until);
    void log() const;

    struct Microphone {
        double level;
        bool connected;
        int64_t lost_ms;
    };
    // The microphone's state, each time it is due.
    std::optional<Microphone> microphone(int64_t now);
private:
    static constexpr int64_t MS = 1'000'000;
    static constexpr int64_t WRITE_DELAY = 250 * MS;
    double position(int64_t time) const { return static_cast<double>(time - origin_) * mac::MicrophoneSource::RATE / 1e9; }
    void place(size_t lane, const float *samples, int frames, std::optional<int64_t> begin, int64_t arrived, bool reopened);

    const MacSoundOptions options_;
    const size_t lanes_;
    const std::unique_ptr<JbSoundMixer, void (*)(JbSoundMixer *)> mixer_;
    // Guards the mixer and what follows.
    mutable std::mutex mutex_;
    int64_t origin_ = 0;
    bool started_ = false, paused_ = false;
    std::vector<int64_t> heard_at_;
    float level_ = 0;
    int64_t lost_ = 0, seen_ = 0, reported_ = 0;
    // Last: its thread uses the rest.
    std::unique_ptr<mac::MicrophoneSource> source_;
};
}

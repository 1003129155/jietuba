#include "video/mac_sound.h"
#include "video/worker.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <thread>
#include <utility>
#import <CoreAudio/CoreAudio.h>

namespace jietuba::video {
namespace {
// Waiting for the last sound: this long at most, and no longer than this once none arrives any more.
constexpr int64_t COLLECT_NS = 300'000'000, IDLE_NS = 100'000'000;
constexpr int64_t REPORT_NS = 100'000'000;

// Empty when the format is not the one asked for.
std::vector<float> interleaved(CMSampleBufferRef sound) {
    const auto *format = CMAudioFormatDescriptionGetStreamBasicDescription(CMSampleBufferGetFormatDescription(sound));
    if (!format || format->mFormatID != kAudioFormatLinearPCM || !(format->mFormatFlags & kAudioFormatFlagIsFloat) || format->mBitsPerChannel != 32) return {};
    size_t size = 0;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sound, &size, nullptr, 0, nullptr, nullptr, 0, nullptr) != noErr) return {};
    std::vector<AudioBufferList> memory(size / sizeof(AudioBufferList) + 1);
    CMBlockBufferRef held = nullptr;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sound, nullptr, memory.data(), size, nullptr, nullptr, 0, &held) != noErr) return {};
    const auto frames = static_cast<size_t>(CMSampleBufferGetNumSamples(sound));
    const AudioBuffer *buffers = memory[0].mBuffers;
    const bool apart = format->mFormatFlags & kAudioFormatFlagIsNonInterleaved;
    const size_t channels = apart ? memory[0].mNumberBuffers : buffers[0].mNumberChannels, step = apart ? 1 : channels;
    std::vector<float> stereo;
    if (channels > 0 && buffers[0].mData && buffers[0].mDataByteSize >= frames * step * sizeof(float)) {
        const auto *left = static_cast<const float *>(buffers[0].mData);
        const auto *right = channels == 1 ? left : apart ? static_cast<const float *>(buffers[1].mData) : left + 1;
        stereo.resize(frames * 2);
        for (size_t i = 0; i < frames; ++i) {
            stereo[2 * i] = left[i * step];
            stereo[2 * i + 1] = right[i * step];
        }
    }
    CFRelease(held);
    return stereo;
}

JbSoundMixer *new_mixer(const MacSoundOptions &options) {
    std::vector<float> gains;
    if (options.system) gains.push_back(options.system_gain);
    if (options.microphone) gains.push_back(options.microphone_gain);
    return jb_sound_mixer_new(gains.data(), gains.size());
}
}

MacSound::MacSound(const MacSoundOptions &options)
    : options_(options), lanes_((options.system ? 1 : 0) + (options.microphone ? 1 : 0)), mixer_(new_mixer(options), jb_sound_mixer_free), heard_at_(lanes_) {
    if (!options.microphone) return;
    try {
        source_ = std::make_unique<mac::MicrophoneSource>(*options.microphone, [this](const mac::MicrophoneSource::Packet &packet) {
            const std::lock_guard lock(mutex_);
            // Both sides are the same.
            for (int i = 0; i < packet.frames; ++i) level_ = std::max(level_, std::abs(packet.samples[2 * i]));
            place(lanes_ - 1, packet.samples, packet.frames, packet.begin, packet.arrived, packet.reopened);
        });
    } catch (const mac::MicrophoneError &error) {
        throw WorkerError(error.code, error.what());
    }
}

void MacSound::place(size_t lane, const float *samples, int frames, std::optional<int64_t> begin, int64_t arrived, bool reopened) {
    if (!started_) return;
    heard_at_[lane] = mac::host_now();
    jb_sound_mixer_place(mixer_.get(), lane, samples, static_cast<size_t>(frames), begin ? position(*begin) : std::numeric_limits<double>::quiet_NaN(), position(arrived), reopened);
}

void MacSound::hear(CMSampleBufferRef sound) {
    const auto stereo = interleaved(sound);
    if (stereo.empty()) return;
    const int frames = static_cast<int>(stereo.size() / 2);
    const CMTime at = CMTimeConvertScale(CMSampleBufferGetPresentationTimeStamp(sound), NSEC_PER_SEC, kCMTimeRoundingMethod_Default);
    const int64_t arrived = mac::host_now() - frames * int64_t{NSEC_PER_SEC} / mac::MicrophoneSource::RATE;
    const std::lock_guard lock(mutex_);
    place(0, stereo.data(), frames, CMTIME_IS_NUMERIC(at) ? std::optional<int64_t>(at.value) : std::nullopt, arrived, false);
}

void MacSound::start(int64_t now) {
    const std::lock_guard lock(mutex_);
    origin_ = seen_ = reported_ = now;
    level_ = 0;
    started_ = true;
}

void MacSound::pause(int64_t now) {
    const std::lock_guard lock(mutex_);
    paused_ = true;
    jb_sound_mixer_pause(mixer_.get(), static_cast<int64_t>(position(now)));
}

void MacSound::resume(int64_t now) {
    const std::lock_guard lock(mutex_);
    paused_ = false;
    jb_sound_mixer_resume(mixer_.get(), static_cast<int64_t>(position(now)));
}

std::optional<MacSound::Chunk> MacSound::before(int64_t until) {
    Chunk chunk{std::vector<int16_t>(JB_SOUND_CHUNK * 2), 0};
    const std::lock_guard lock(mutex_);
    const size_t frames = jb_sound_mixer_next(mixer_.get(), static_cast<int64_t>(position(until)), chunk.samples.data(), &chunk.start);
    if (frames == 0) return std::nullopt;
    chunk.samples.resize(frames * 2);
    return chunk;
}

void MacSound::collect(int64_t end) {
    const int64_t started = mac::host_now();
    while (true) {
        {
            const std::lock_guard lock(mutex_);
            const int64_t now = mac::host_now();
            bool complete = true;
            for (size_t lane = 0; lane < lanes_; ++lane)
                complete &= jb_sound_mixer_complete(mixer_.get(), lane, static_cast<int64_t>(position(end))) || now - std::max(started, heard_at_[lane]) >= IDLE_NS;
            if (complete || now - started >= COLLECT_NS) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

std::optional<MacSound::Microphone> MacSound::microphone(int64_t now) {
    if (!source_) return std::nullopt;
    const bool connected = source_->connected();
    const std::lock_guard lock(mutex_);
    if (!connected && !paused_) lost_ += now - seen_;
    seen_ = now;
    if (now - reported_ < REPORT_NS) return std::nullopt;
    reported_ = now;
    // Nothing is recorded during a pause, so nothing shows either.
    const float level = std::exchange(level_, 0.0F) * (paused_ ? 0 : options_.microphone_gain);
    return Microphone{std::min(level, 1.0F), connected, lost_ / MS};
}

void MacSound::log() const {
    const std::lock_guard lock(mutex_);
    for (size_t lane = 0; lane < lanes_; ++lane) {
        char counts[512] = {};
        jb_sound_mixer_counts(mixer_.get(), lane, counts, sizeof counts);
        std::fprintf(stderr, "audio_stopped: \"source\":\"%s\",%s\n", lane == 0 && options_.system ? "system" : "microphone", counts);
    }
}
}

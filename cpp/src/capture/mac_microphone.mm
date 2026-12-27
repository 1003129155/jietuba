#include "capture/mac_microphone.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <future>
#include <mutex>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <utility>
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>

namespace jietuba::mac {
namespace {
using namespace std::chrono_literals;
constexpr auto CHECK = 100ms;
// How often the system's default microphone is looked up.
constexpr auto DEVICE_CHECK = 1s;
// A microphone delivers silence too, so one that delivers nothing for this long is gone.
constexpr int64_t SILENT_NS = 3'000'000'000;
// Waits before opening it again; the last one repeats.
constexpr std::chrono::milliseconds RETRY[] = {100ms, 1s, 2s, 3s};
// The user's answer to the system's question, within the time the recording has to start.
constexpr int64_t ANSWER_NS = 25'000'000'000;
constexpr int BUFFER_FRAMES = 480;
// One second, for a busy moment.
constexpr int BUFFERS = 100;

[[noreturn]] void failed(const char *what, OSStatus status) { throw MicrophoneError("microphone", std::string(what) + ": " + std::to_string(status)); }

constexpr AudioObjectPropertyAddress of(AudioObjectPropertySelector selector, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template <class T>
std::optional<T> property(AudioObjectID object, const AudioObjectPropertyAddress &address) {
    T value{};
    UInt32 size = sizeof value;
    if (AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) != noErr) return std::nullopt;
    return value;
}

std::string text(AudioObjectID object, AudioObjectPropertySelector selector) {
    const auto value = property<CFStringRef>(object, of(selector));
    if (!value || !*value) return {};
    NSString *string = CFBridgingRelease(*value);
    return string.UTF8String ?: "";
}

UInt32 input_channels(AudioObjectID device) {
    const auto address = of(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) return 0;
    std::vector<AudioBufferList> memory(size / sizeof(AudioBufferList) + 1);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, memory.data()) != noErr) return 0;
    UInt32 channels = 0;
    for (UInt32 i = 0; i < memory[0].mNumberBuffers; ++i) channels += memory[0].mBuffers[i].mNumberChannels;
    return channels;
}

std::vector<AudioObjectID> input_devices() {
    const auto address = of(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (const auto status = AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size); status != noErr) failed("Audio devices", status);
    std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
    if (const auto status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, devices.data()); status != noErr) failed("Audio devices", status);
    devices.resize(size / sizeof(AudioObjectID));
    std::erase_if(devices, [](AudioObjectID device) { return input_channels(device) == 0 || property<UInt32>(device, of(kAudioDevicePropertyIsHidden)).value_or(0); });
    return devices;
}

struct Found {
    AudioObjectID device;
    std::string id;
};

Found find(const MicrophoneDevice &wanted) {
    if (wanted.id == "default") {
        const auto device = property<AudioObjectID>(kAudioObjectSystemObject, of(kAudioHardwarePropertyDefaultInputDevice)).value_or(kAudioObjectUnknown);
        if (device == kAudioObjectUnknown) throw MicrophoneError("microphone_missing", "No default microphone");
        return {device, text(device, kAudioDevicePropertyDeviceUID)};
    }
    std::optional<Found> same_name;
    for (const auto device : input_devices()) {
        const auto id = text(device, kAudioDevicePropertyDeviceUID);
        if (id == wanted.id) return {device, id};
        if (!same_name && !wanted.name.empty() && text(device, kAudioObjectPropertyName) == wanted.name) same_name = Found{device, id};
    }
    if (!same_name) throw MicrophoneError("microphone_missing", "Microphone not connected: " + wanted.name);
    return *same_name;
}

AVAuthorizationStatus permission() { return [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]; }

void need_permission() {
    @autoreleasepool {
        if (permission() == AVAuthorizationStatusNotDetermined) {
            const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
            ask_for_microphone([answered] { dispatch_semaphore_signal(answered); });
            dispatch_semaphore_wait(answered, dispatch_time(DISPATCH_TIME_NOW, ANSWER_NS));
        }
        // Without it the system would deliver silence.
        if (const auto status = permission(); status != AVAuthorizationStatusAuthorized) throw MicrophoneError("microphone_denied", "Microphone permission: " + std::to_string(status));
    }
}

class Device {
public:
    Device(const MicrophoneDevice &wanted, const std::function<void(const MicrophoneSource::Packet &)> &heard) : heard_(heard) {
        const auto [device, id] = find(wanted);
        device_ = device;
        id_ = id;
        // The further channels of an audio interface are other inputs.
        channels_ = std::clamp<UInt32>(input_channels(device), 1, 2);
        AudioStreamBasicDescription format{};
        format.mSampleRate = MicrophoneSource::RATE;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
        format.mBitsPerChannel = 32;
        format.mChannelsPerFrame = channels_;
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = format.mBytesPerPacket = channels_ * sizeof(float);
        check("Microphone queue", AudioQueueNewInput(&format, &Device::filled, this, nullptr, nullptr, 0, &queue_));
        try {
            const CFStringRef uid = (__bridge CFStringRef)@(id_.c_str());
            check("Microphone device", AudioQueueSetProperty(queue_, kAudioQueueProperty_CurrentDevice, &uid, sizeof uid));
            for (int i = 0; i < BUFFERS; ++i) {
                AudioQueueBufferRef buffer = nullptr;
                check("Microphone buffer", AudioQueueAllocateBuffer(queue_, BUFFER_FRAMES * format.mBytesPerFrame, &buffer));
                check("Microphone buffer", AudioQueueEnqueueBuffer(queue_, buffer, 0, nullptr));
            }
            check("Microphone start", AudioQueueStart(queue_, nullptr));
        } catch (...) {
            AudioQueueDispose(queue_, true);
            throw;
        }
        last_ = host_now();
    }
    ~Device() {
        AudioQueueStop(queue_, true);
        AudioQueueDispose(queue_, true);
    }
    Device(const Device &) = delete;
    Device &operator=(const Device &) = delete;
    const std::string &id() const { return id_; }
    bool lost() const { return property<UInt32>(device_, of(kAudioDevicePropertyDeviceIsAlive)).value_or(0) == 0 || host_now() - last_ > SILENT_NS; }
private:
    void check(const char *what, OSStatus status) const {
        if (status == noErr) return;
        const auto owner = property<pid_t>(device_, of(kAudioDevicePropertyHogMode)).value_or(-1);
        if (owner != -1 && owner != getpid()) throw MicrophoneError("microphone_busy", std::string(what) + ": used by process " + std::to_string(owner));
        failed(what, status);
    }
    static void filled(void *user, AudioQueueRef queue, AudioQueueBufferRef buffer, const AudioTimeStamp *start, UInt32, const AudioStreamPacketDescription *) {
        try {
            static_cast<Device *>(user)->take(*buffer, start);
        } catch (const std::exception &error) {
            std::fprintf(stderr, "microphone: %s\n", error.what());
        }
        AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
    }
    void take(const AudioQueueBuffer &buffer, const AudioTimeStamp *start) {
        const int frames = static_cast<int>(buffer.mAudioDataByteSize / (channels_ * sizeof(float)));
        if (frames == 0) return;
        const int64_t now = host_now();
        last_ = now;
        const auto *samples = static_cast<const float *>(buffer.mAudioData);
        stereo_.resize(static_cast<size_t>(frames) * 2);
        // Some microphones have sound on one side only.
        for (int i = 0; i < frames; ++i) stereo_[2 * i] = stereo_[2 * i + 1] = channels_ == 1 ? samples[i] : (samples[2 * i] + samples[2 * i + 1]) / 2;
        std::optional<int64_t> begin;
        if (start && start->mFlags & kAudioTimeStampHostTimeValid) begin = static_cast<int64_t>(AudioConvertHostTimeToNanos(start->mHostTime));
        heard_({stereo_.data(), frames, begin, now - frames * int64_t{1'000'000'000} / MicrophoneSource::RATE, !opened_});
        opened_ = true;
    }

    const std::function<void(const MicrophoneSource::Packet &)> &heard_;
    AudioObjectID device_ = kAudioObjectUnknown;
    std::string id_;
    UInt32 channels_ = 1;
    AudioQueueRef queue_ = nullptr;
    std::atomic<int64_t> last_{0};
    // Used by the queue's thread alone.
    std::vector<float> stereo_;
    bool opened_ = false;
};
}

int64_t host_now() { return static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

std::vector<MicrophoneDevice> microphones() {
    @autoreleasepool {
        std::vector<MicrophoneDevice> found;
        for (const auto device : input_devices()) found.push_back({text(device, kAudioDevicePropertyDeviceUID), text(device, kAudioObjectPropertyName)});
        return found;
    }
}

void ask_for_microphone(std::function<void()> answered) {
    @autoreleasepool {
        // The system ends a program that asks without saying what for.
        const bool explained = [NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"] != nil;
        if (permission() != AVAuthorizationStatusNotDetermined || !explained) return answered();
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL) { answered(); }];
    }
}

struct MicrophoneSource::Running {
    const MicrophoneDevice wanted;
    const std::function<void(const Packet &)> heard;
    std::atomic<bool> connected{false};
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::thread thread;

    Running(MicrophoneDevice wanted, std::function<void(const Packet &)> heard) : wanted(std::move(wanted)), heard(std::move(heard)) {}
    // True when it is to stop.
    bool wait(std::chrono::milliseconds duration) {
        std::unique_lock lock(mutex);
        return wake.wait_for(lock, duration, [this] { return stopping; });
    }
    void run(std::promise<void> opened) {
        bool waited_for = true;
        size_t failures = 0;
        while (!wait(0ms)) {
            @autoreleasepool {
                const auto since = std::chrono::steady_clock::now();
                try {
                    if (waited_for) need_permission();
                    const Device device(wanted, heard);
                    connected = true;
                    if (std::exchange(waited_for, false)) opened.set_value();
                    if (failures > 0) std::fprintf(stderr, "audio_reconnected: microphone: %s\n", device.id().c_str());
                    follow(device);
                    failures = 0;
                } catch (const std::exception &error) {
                    connected = false;
                    if (waited_for) return opened.set_exception(std::current_exception());
                    // One that is lost again right away does not count as back, so it is not opened over and over.
                    if (std::chrono::steady_clock::now() - since > 5s) failures = 0;
                    if (failures == 0) std::fprintf(stderr, "audio_lost: microphone: %s\n", error.what());
                    wait(RETRY[std::min(failures, std::size(RETRY) - 1)]);
                    ++failures;
                }
                connected = false;
            }
        }
    }
    // Returns when it is to stop or another device is to be used; throws once the device is gone.
    void follow(const Device &device) {
        auto checked = std::chrono::steady_clock::now();
        while (!wait(CHECK)) {
            @autoreleasepool {
                if (device.lost()) throw MicrophoneError("microphone", "The microphone stopped");
                if (std::chrono::steady_clock::now() - checked < DEVICE_CHECK) continue;
                checked = std::chrono::steady_clock::now();
                try {
                    if (find(wanted).id != device.id()) return;
                } catch (const MicrophoneError &) {
                    // It keeps recording until it is really gone.
                }
            }
        }
    }
};

MicrophoneSource::MicrophoneSource(MicrophoneDevice wanted, std::function<void(const Packet &)> heard)
    : running_(std::make_unique<Running>(std::move(wanted), std::move(heard))) {
    std::promise<void> opened;
    auto result = opened.get_future();
    running_->thread = std::thread([running = running_.get(), opened = std::move(opened)]() mutable { running->run(std::move(opened)); });
    try {
        result.get();
    } catch (...) {
        running_->thread.join();
        throw;
    }
}

MicrophoneSource::~MicrophoneSource() {
    {
        const std::lock_guard lock(running_->mutex);
        running_->stopping = true;
    }
    running_->wake.notify_all();
    running_->thread.join();
}

bool MicrophoneSource::connected() const { return running_->connected; }
}

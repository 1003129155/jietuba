#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Microphones through Core Audio. Times are the host clock's nanoseconds.
namespace jietuba::mac {
struct MicrophoneDevice {
    std::string id, name;
};
// The connected ones; throws MicrophoneError.
std::vector<MicrophoneDevice> microphones();

// The code is one of microphone_missing, microphone_denied, microphone_busy and microphone.
class MicrophoneError : public std::runtime_error {
public:
    MicrophoneError(const char *code, const std::string &message) : std::runtime_error(message), code(code) {}
    const char *const code;
};

int64_t host_now();

// Has the system ask the user when it never did; answered runs once that is settled, whatever the answer, on any thread.
void ask_for_microphone(std::function<void()> answered);

// Records a microphone on a thread of its own; one that is unplugged is opened again once it is back.
class MicrophoneSource {
public:
    static constexpr int RATE = 48000;
    struct Packet {
        // Interleaved stereo, the same on both sides.
        const float *samples;
        int frames;
        // Where the device says it begins, and where it does going by its arrival.
        std::optional<int64_t> begin;
        int64_t arrived;
        // The device was just opened, so nothing ties this to what came before.
        bool reopened;
    };
    // Returns once it is open; throws MicrophoneError. The id "default" follows the system's choice, and the name finds
    // a device whose id has changed. heard runs on a thread of the system until this is destroyed.
    MicrophoneSource(MicrophoneDevice wanted, std::function<void(const Packet &)> heard);
    ~MicrophoneSource();
    MicrophoneSource(const MicrophoneSource &) = delete;
    MicrophoneSource &operator=(const MicrophoneSource &) = delete;
    bool connected() const;
private:
    struct Running;
    const std::unique_ptr<Running> running_;
};
}

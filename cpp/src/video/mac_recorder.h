#pragma once
#include <QByteArray>
#include <QRect>
#include <atomic>
#include <functional>
#include <string>

namespace jietuba::video {
struct MacRecorderOptions {
    std::string output;
    // In screen points; the video has as many pixels as the display shows there, when the encoder takes them.
    QRect region;
    int fps = 30;
    int bitrate = 4000000;
    bool sound = true;
    bool hardware = true;
    bool pointer = true;
    // The program whose own windows are left out, but for those captures may show.
    int program = 0;
};

// Records a screen region to an MP4 file. Run once; the controls work from any thread and only the latest counts.
class MacRecorder {
public:
    // The event's name and its data as JSON; false when nobody listens any more.
    using Listener = std::function<bool(const char *, const QByteArray &)>;
    explicit MacRecorder(MacRecorderOptions options) : options_(std::move(options)) {}
    void pause() { paused_ = true; }
    void resume() { paused_ = false; }
    void stop() { stopped_ = true; }
    void cancel() {
        cancelled_ = true;
        stopped_ = true;
    }
    // Returns once the file is complete or removed; throws WorkerError. After a failure the file stays when it holds pictures.
    void run(const Listener &listener);
private:
    const MacRecorderOptions options_;
    std::atomic<bool> paused_{false}, stopped_{false}, cancelled_{false};
};
}

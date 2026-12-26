#pragma once
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <memory>
#include <optional>
#include <vector>

// The mouse during a recording, sampled on the recording's own clock.
namespace jietuba {
class InputHub;
namespace mac {
class WheelMonitor;
}

// The mouse at one moment, relative to the recorded area's top-left.
struct CursorSnapshot {
    int x = 0;
    int y = 0;
    // 0 none, 1 left button, 2 right button.
    int press = 0;
    // Whether the cursor is inside the recorded area.
    bool visible = true;
    // 0 none, 1 up, -1 down.
    int scroll = 0;
};

struct CursorSample {
    int elapsed_ms = 0;
    CursorSnapshot cursor;
};

// The mouse for each frame: where it was when the frame was captured, with any click or wheel turn since the
// frame before. Both lists are in time order.
std::vector<std::optional<CursorSnapshot>> cursors_at(const std::vector<int> &frame_times, const std::vector<CursorSample> &samples);

// Collects the samples of one recording; whoever runs its clock asks for each.
class CursorTracker : public QObject {
    Q_OBJECT
public:
    // Milliseconds between samples, shorter than a frame at the highest rate.
    static constexpr int INTERVAL = 10;
    explicit CursorTracker(QObject *parent = nullptr);
    ~CursorTracker() override;
    // Drops the samples of the last recording. area is what is recorded, in the units of the cursor's position.
    // clicks_only keeps no more than clicks, wheel turns and the sample that ends them, however long it runs.
    void start(const QRect &area, bool clicks_only = false);
    // Keeps the samples.
    void stop();
    void sample(int elapsed_ms);
    // Takes a sample; sample() reads it from the mouse.
    void add(const CursorSample &sample);
    // Moves what was sampled from since on by ms, once the clock turns out to have been wrong.
    void shift(int ms, int since = 0);
    const std::vector<CursorSample> &samples() const { return samples_; }
private:
    void on_wheel(const QString &watcher, int x, int y, int delta, bool horizontal);

    QRect area_;
    bool clicks_only_ = false;
    std::vector<CursorSample> samples_;
    // The wheel anywhere on the screen since the last sample.
    int scroll_ = 0;
    QPointer<InputHub> input_hub_;
    QMetaObject::Connection wheel_connection_;
#ifndef Q_OS_WIN
    std::unique_ptr<mac::WheelMonitor> wheel_monitor_;
#endif
};

// The clock of a recording made by another process, which reports its time now and then, always a little late.
class ReportedClock {
public:
    // A report this far behind means that the recording has started over, as it may in its first seconds.
    static constexpr int RESTARTED = 150;
    void start();
    void pause();
    void resume();
    int elapsed() const { return base_ + (running_.isValid() ? static_cast<int>(running_.elapsed()) : 0); }
    // Follows a reported time; returns by how much the times read from since() on were wrong.
    int report(int elapsed_ms);
    int since() const { return since_; }
private:
    int base_ = 0;
    // When it last went on.
    int since_ = 0;
    QElapsedTimer running_;
};
}

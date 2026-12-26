#pragma once
#include <QImage>
#include <QObject>
#include <QRect>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// Change watching for long screenshots: a background thread captures the region every
// CHANGE_WATCH_INTERVAL_MS and tells the window to capture when it differs from the last look.
//
// It only decides whether the picture moved; the frames for stitching are still
// captured by the window. The screen DC BitBlt and the comparison stay off the UI
// thread. It does not look less often while idle: the first frame after a pause is the
// one furthest from the last, and a quick scroll would carry it past a whole frame.
// Each wait starts after the look finishes, so a slow machine looks less often instead
// of piling up. The app's own toolbar and preview inside the region also trigger
// captures; stitching then only records the position.
namespace jietuba {
#ifdef Q_OS_MACOS
// A look takes the system longer here, while a trackpad's flick carries the page further than a wheel does.
constexpr int CHANGE_WATCH_INTERVAL_MS = 30;
#else
constexpr int CHANGE_WATCH_INTERVAL_MS = 100;
#endif

// A region to compare against its previous capture.
class ChangeRegion {
public:
    virtual ~ChangeRegion() = default;
    // Captures once; whether it differs from the previous capture. The first capture
    // and failed captures count as unchanged.
    virtual bool changed() = 0;
};

#ifdef Q_OS_WIN
// A screen region (physical pixels) captured alternately into two buffers. GDI handles
// belong to the creating thread and are released on it by the destructor.
class ScreenRegion : public ChangeRegion {
public:
    explicit ScreenRegion(const QRect &rect);
    ~ScreenRegion() override;
    bool changed() override;
private:
    struct Buffer {
        void *dc;
        void *bitmap;
        void *old;
        void *bits;
    };
    int x_, y_, w_, h_;
    size_t size_;
    void *screen_;
    Buffer buffers_[2];
    int current_ = 0;
    bool filled_ = false;
};
#else
class ScreenRegion : public ChangeRegion {
public:
    explicit ScreenRegion(const QRect &rect) : rect_(rect) {}
    bool changed() override;
private:
    QRect rect_;
    QImage last_;
};
#endif

using ChangeRegionFactory = std::function<std::unique_ptr<ChangeRegion>(const QRect &)>;

// Watches the region in the background and emits changed when the picture moves. The
// signal comes from the background thread; receivers must connect queued.
class ChangeWatch : public QObject {
    Q_OBJECT
public:
    explicit ChangeWatch(const QRect &rect, ChangeRegionFactory region = {}, QObject *parent = nullptr);
    ~ChangeWatch() override;
    void start();
    // Stops and waits for the background thread; no changed signals follow.
    void stop();
signals:
    void changed();
private:
    void run();
    QRect rect_;
    ChangeRegionFactory region_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::thread thread_;
};
}

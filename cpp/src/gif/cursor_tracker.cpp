#include "gif/cursor_tracker.h"
#include "core/input_hub.h"
#include "core/logger.h"
#include <QCursor>
#include <utility>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "gif/mac_recording.h"
#endif

namespace jietuba {
namespace {
const QString WHEEL_WATCHER = "gif";
}

std::vector<std::optional<CursorSnapshot>> cursors_at(const std::vector<int> &frame_times, const std::vector<CursorSample> &samples) {
    std::vector<std::optional<CursorSnapshot>> cursors;
    cursors.reserve(frame_times.size());
    size_t next = 0;
    for (const int time : frame_times) {
        int press = 0, scroll = 0;
        for (; next < samples.size() && samples[next].elapsed_ms <= time; ++next) {
            if (samples[next].cursor.press) press = samples[next].cursor.press;
            if (samples[next].cursor.scroll) scroll = samples[next].cursor.scroll;
        }
        if (samples.empty()) {
            cursors.emplace_back();
            continue;
        }
        // Frames before the first sample show it already.
        auto cursor = samples[next ? next - 1 : 0].cursor;
        cursor.press = press;
        cursor.scroll = scroll;
        cursors.emplace_back(cursor);
    }
    return cursors;
}

CursorTracker::CursorTracker(QObject *parent) : QObject(parent) {}

CursorTracker::~CursorTracker() { stop(); }

void CursorTracker::start(const QRect &area, bool clicks_only) {
    area_ = area;
    clicks_only_ = clicks_only;
    samples_.clear();
    scroll_ = 0;
#ifndef Q_OS_WIN
    wheel_monitor_ = std::make_unique<mac::WheelMonitor>([this](int turned) { scroll_ = turned; });
#else
    if (input_hub_) return;
    try {
        auto *hub = input_hub();
        wheel_connection_ = connect(hub, &InputHub::wheel, this, &CursorTracker::on_wheel, Qt::QueuedConnection);
        hub->native->watch_wheel(WHEEL_WATCHER);
        input_hub_ = hub;
    } catch (const std::exception &e) {
        log_error(T("滚轮监听启动失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "GIF");
    }
#endif
}

void CursorTracker::stop() {
#ifndef Q_OS_WIN
    wheel_monitor_.reset();
#endif
    auto hub = input_hub_;
    input_hub_ = nullptr;
    if (hub) {
        try {
            hub->native->unwatch_wheel(WHEEL_WATCHER);
            disconnect(wheel_connection_);
        } catch (const std::exception &e) {
            log_exception(e, T("停止滚轮监听"));
        }
    }
    scroll_ = 0;
}

void CursorTracker::on_wheel(const QString &watcher, int, int, int delta, bool horizontal) {
    if (watcher == WHEEL_WATCHER && !horizontal && delta) scroll_ = delta > 0 ? 1 : -1;
}

void CursorTracker::sample(int elapsed_ms) {
#ifdef Q_OS_WIN
    POINT point{};
    GetCursorPos(&point);
    const QPoint pos(point.x, point.y);
    const bool left_down = GetAsyncKeyState(VK_LBUTTON) & 0x8000, right_down = GetAsyncKeyState(VK_RBUTTON) & 0x8000;
#else
    const QPoint pos = QCursor::pos();
    const auto buttons = mac::pressed_mouse_buttons();
    const bool left_down = buttons & Qt::LeftButton, right_down = buttons & Qt::RightButton;
#endif
    // Left button first, then right.
    const int press = left_down ? 1 : right_down ? 2 : 0;
    add({elapsed_ms, {pos.x() - area_.x(), pos.y() - area_.y(), press, area_.contains(pos), std::exchange(scroll_, 0)}});
}

void CursorTracker::add(const CursorSample &sample) {
    const auto idle = [](const CursorSnapshot &c) { return !c.press && !c.scroll; };
    if (clicks_only_ && idle(sample.cursor) && (samples_.empty() || idle(samples_.back().cursor))) return;
    samples_.push_back(sample);
}

void CursorTracker::shift(int ms, int since) {
    for (auto &sample : samples_)
        if (sample.elapsed_ms >= since) sample.elapsed_ms += ms;
}

void ReportedClock::start() {
    base_ = since_ = 0;
    running_.start();
}

void ReportedClock::resume() {
    since_ = base_;
    running_.start();
}

void ReportedClock::pause() {
    base_ = elapsed();
    running_.invalidate();
}

int ReportedClock::report(int elapsed_ms) {
    const int off = elapsed_ms - elapsed();
    // Being late is the delay of the report itself, which says nothing about the time before. Once the
    // recording stands still the report is exact, and the clock ran on for as long as that delay.
    const bool late = off <= 0 && (!running_.isValid() || off > -RESTARTED);
    if (!late || !running_.isValid()) base_ += off;
    // Started over: everything before was on the old time.
    if (off <= -RESTARTED && !late) since_ = 0;
    return late ? 0 : off;
}
}

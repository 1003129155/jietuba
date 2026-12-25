#include "gif/admin_front_watch.h"
#include "core/crash_handler.h"
#include "core/elevation.h"
#include "core/logger.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace jietuba {
namespace {
// Slower looks are logged, in milliseconds.
constexpr int SLOW_LOOK = 50;

quint32 process_in_front() {
#ifdef Q_OS_WIN
    DWORD pid = 0;
    if (const HWND front = GetForegroundWindow()) GetWindowThreadProcessId(front, &pid);
    return pid;
#else
    return 0;
#endif
}
}

struct AdminFrontWatch::State {
    // Never held during a look, so that taking it does not wait for one.
    std::mutex mutex;
    std::condition_variable changed;
    bool over = false;
    bool paused = false;
};

AdminFrontWatch::AdminFrontWatch(QObject *parent) : QObject(parent), front_process(process_in_front), is_elevated(elevation::process_is_elevated) {}

AdminFrontWatch::~AdminFrontWatch() { stop(); }

void AdminFrontWatch::start() {
    stop();
    state_ = std::make_shared<State>();
    std::thread([this, state = state_, front_process = front_process, is_elevated = is_elevated, interval = std::chrono::milliseconds(interval)] {
        run_thread_guarded("AdminFrontWatch", [&] {
            if (is_elevated(static_cast<quint32>(QCoreApplication::applicationPid()))) return;
            quint32 seen = 0;
            bool slow = false;
            std::unique_lock lock(state->mutex);
            while (!state->changed.wait_for(lock, interval, [&state] { return state->over; })) {
                if (state->paused) continue;
                lock.unlock();
                QElapsedTimer took;
                took.start();
                const quint32 front = front_process();
                const bool elevated = front && front != seen && is_elevated(front);
                const qint64 ms = took.elapsed();
                if (ms > SLOW_LOOK && !std::exchange(slow, true)) log_warning(T("查询前台程序是不是管理员用了 {ms} 毫秒", {{"ms", ms}}), "GIF");
                lock.lock();
                // Paused during the look: it is looked at again afterwards.
                if (state->paused) continue;
                seen = front;
                if (!elevated) continue;
                // Until it is over, and that needs the lock, this object is there.
                if (!state->over)
                    QMetaObject::invokeMethod(this, [this, state] {
                        if (state == state_) emit found();
                    }, Qt::QueuedConnection);
                return;
            }
        });
    }).detach();
}

void AdminFrontWatch::set_paused(bool paused) {
    if (!state_) return;
    const std::lock_guard lock(state_->mutex);
    state_->paused = paused;
}

void AdminFrontWatch::stop() {
    const auto state = std::exchange(state_, nullptr);
    if (!state) return;
    {
        const std::lock_guard lock(state->mutex);
        state->over = true;
    }
    state->changed.notify_all();
}
}

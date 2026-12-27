#pragma once
#include <QCoreApplication>
#include <QPointer>
#include <QString>
#include <exception>
#include <functional>
#include <memory>

namespace jietuba {
// Tracks detached worker threads so an update can wait until none are running.
namespace background_tasks {
bool busy();
// Blocks new tasks if none are running; returns false while any task runs.
bool pause_if_idle();
void resume();
// Waits until no task runs; false when the time ran out first.
bool wait_idle(double timeout_seconds);
// Runs target on a detached thread, holding the application (QEventLoopLocker) until it ends. Throws
// std::runtime_error while paused.
void start_thread(std::function<void()> target, const QString &name = {});

// Runs work on a background thread and hands its result to done on the application's thread, unless guard is gone by
// then. While new tasks are paused it runs at once; where it throws, the result is an empty one.
template <typename Result>
void run_async(QObject *guard, const QString &name, std::function<Result()> work, std::function<void(const Result &)> done) {
    const auto guarded = [work = std::move(work)]() -> Result {
        try {
            return work();
        } catch (const std::exception &) {
            return Result{};
        }
    };
    const QPointer<QObject> alive(guard);
    try {
        start_thread(
            [guarded, alive, handed = std::make_shared<std::function<void(const Result &)>>(done)]() mutable {
                const auto result = std::make_shared<Result>(guarded());
                // done moves along: it may hold objects of the interface, which must not be let go on this thread.
                // As a pointer: a moved-from std::function may still hold what it captured.
                QMetaObject::invokeMethod(qApp, [alive, handed = std::move(handed), result] {
                    if (alive) (*handed)(*result);
                }, Qt::QueuedConnection);
            },
            name);
    } catch (const std::exception &) {
        done(guarded());
    }
}
}
}

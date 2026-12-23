#pragma once
#include "core/background_tasks.h"
#include <QCoreApplication>
#include <QPointer>
#include <exception>
#include <functional>
#include <memory>

// 拼图的界面线程一次最多占一帧（16 ms）：读图、解码和处理大图都经这里放到后台。
namespace jietuba::collage {

// 要处理的像素不超过这么多就当场做完（几毫秒），免得小图也多等一轮事件循环。
constexpr qint64 INLINE_PIXELS = 4000000;

// 在后台线程跑 work，结果回到界面线程交给 done；guard 那时已经销毁就丢弃。
// 后台任务被暂停（正在更新）时当场做完。work 抛异常按空结果处理。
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
        background_tasks::start_thread(
            [guarded, alive, handed = std::make_shared<std::function<void(const Result &)>>(done)]() mutable {
                const auto result = std::make_shared<Result>(guarded());
                // 回调整个交出去：它可能抓着场景之类的界面对象，后台线程留一份，最后一次释放就会落在这里。
                // 交的是指针：移动 std::function 之后，原来那份可能还抓着东西。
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

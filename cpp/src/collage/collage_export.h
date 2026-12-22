#pragma once
#include "collage/collage_compose.h"
#include "collage/collage_snapshot.h"
#include <atomic>
#include <functional>
#include <memory>

class QObject;

namespace jietuba::collage {
// 按图层顺序从底到顶画出整张拼图：图片在后台画，标注在界面线程分块画，每次只占几毫秒。
// 整个过程只有一张成品大小的图。完成、失败或取消后在界面线程调一次 done；guard 先销毁就不再调。
void render_collage(QObject *guard, Snapshot snapshot, std::shared_ptr<const std::atomic<bool>> cancel, std::function<void(const QImage &, ComposeError)> done);
}

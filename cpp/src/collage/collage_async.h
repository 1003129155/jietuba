#pragma once
#include "core/background_tasks.h"
#include <QtTypes>

// 拼图的界面线程一次最多占一帧（16 ms）：读图、解码和处理大图都经这里放到后台。
namespace jietuba::collage {

// 要处理的像素不超过这么多就当场做完（几毫秒），免得小图也多等一轮事件循环。
constexpr qint64 INLINE_PIXELS = 4000000;

using background_tasks::run_async;
}

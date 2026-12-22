#pragma once
#include "collage/collage_compose.h"

namespace jietuba::collage {
// 只有图片时一次画完整张拼图，供对照。失败或取消时返回空图，原因写进 error。
inline QImage compose(const CollageState &state, const Layout &layout, const std::atomic<bool> *cancel = nullptr, ComposeError *error = nullptr) {
    ComposeError result = ComposeError::None;
    QImage canvas = blank_canvas(state, layout, &result);
    if (result == ComposeError::None) {
        QList<int> order;
        for (int i = int(state.images.size()) - 1; i >= 0; --i) order.append(i);
        result = draw_images(canvas, state, layout, order, cancel);
    }
    if (error) *error = result;
    return result == ComposeError::None ? canvas : QImage();
}
}

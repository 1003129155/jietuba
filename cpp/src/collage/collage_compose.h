#pragma once
#include "collage/collage_document.h"
#include <QColor>
#include <QImage>
#include <atomic>

// 拼图的合成：把文档按布局画成一张图。
namespace jietuba::collage {

// 各图最外一圈不透明像素里最常见的颜色（相近的颜色算一类，取该类的平均）；没有不透明像素时是白色。
QColor dominant_edge_color(const QList<QImage> &images);
// 放掉各图边缘颜色的缓存，关窗时调用。
void forget_edge_colors();
// 到现在为止读过多少张图的边（缓存命中不算），测试用。
int edge_scan_count();
// 状态的背景色：透明背景是全透明，「自动」取各图的边缘主色。
QColor background_color(const CollageState &state);

enum class ComposeError { None, Canceled, TooLarge, OutOfMemory, Invalid };

// 一张图合成后最多这么多字节，QImage 放不下更大的。
constexpr qint64 MAX_COMPOSE_BYTES = 2147483647;

// 只铺了背景的画布，背景不透明时没有 alpha；放不下时返回空图，原因写进 error。
QImage blank_canvas(const CollageState &state, const Layout &layout, ComposeError *error);
// 把 order 里的图（state.images 的下标）按顺序画上去，隐藏的跳过。cancel 在每张图之前查看一次。
ComposeError draw_images(QImage &canvas, const CollageState &state, const Layout &layout, const QList<int> &order, const std::atomic<bool> *cancel = nullptr);

// 把一张拼图里的图画在 painter 上的 rect 位置（rect 已是目标尺寸）；缩放用平滑过滤。
// 缩放时放不下内存返回 false，什么也没画。
bool draw_scaled(QPainter &painter, const QImage &image, const QRect &rect);
}

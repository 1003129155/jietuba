#pragma once
#include <QList>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>

// 自由模式画布上的几何：手柄命中、等比缩放、移动吸附、多选对齐和分布。都是纯函数，坐标是文档坐标（整数像素）。
namespace jietuba::collage {

enum class Handle { None, TopLeft, Top, TopRight, Right, BottomRight, Bottom, BottomLeft, Left };

// frame 的边和角上，离 pos 在 radius 以内的手柄；角优先于边，框内部和框外都是 None。
Handle hit_handle(const QRectF &frame, const QPointF &pos, double radius);

// 把同属一个选中框的各矩形按手柄等比缩放：角手柄以对角为锚点、按位移在对角线上的投影定比例，
// 边手柄以对边为锚点、另一方向以选框中线为锚点。delta 是手柄的位移。缩不到短边比 min_edge 更小；
// 短边本来就小于 min_edge 的图只会保持原样、不会被放大。
// 各矩形的边各自四舍五入，所以原来贴着的边缩放后仍贴着。
// 分三步：先按整个选中框定比例和不动的那一点，再按各图的最小边收住，最后换算各矩形。选中的标注层用同一个比例。
struct GroupScale {
    double factor = 1.0;
    QPointF anchor;
};
GroupScale group_scale(const QRectF &frame, Handle handle, const QPointF &delta);
double limit_scale(double factor, const QList<QRect> &rects, int min_edge);
QList<QRect> scale_rects(const QList<QRect> &rects, const GroupScale &scale, int min_edge);

struct SnapResult {
    // 要加到 moving 上的位移。
    QPoint offset;
    // 吸附后对齐到别的图的竖线（x）和横线（y）的位置，画辅助线用。
    QList<int> x_guides;
    QList<int> y_guides;
};

// moving 是拖动中选中图的外框（已带上鼠标位移），others 是没选中的图。moving 的左边、中线、右边
// 靠近 others 的左边、中线、右边 threshold 以内时吸过去，x、y 各自取最近的一处；竖直方向同理。
SnapResult snap_move(const QRect &moving, const QList<QRect> &others, int threshold);

enum class AlignKind { Left, HCenter, Right, Top, VCenter, Bottom };

// 对齐到这些矩形的外框；返回顺序与输入一致。
QList<QRect> align_rects(const QList<QRect> &rects, AlignKind kind);
// 等距分布：左右（上下）两端的图不动，其余按左（上）边的先后让缝隙相等，余数从后面的缝隙分起。
// 少于三张时原样返回。
QList<QRect> distribute_rects(const QList<QRect> &rects, bool horizontal);
}

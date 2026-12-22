#pragma once
#include "collage/collage_async.h"
#include <QImage>
#include <QRect>
#include <QSize>

class QPainter;

namespace jietuba::collage {

inline qint64 pixel_count(const QSize &size) { return qint64(size.width()) * size.height(); }

// 一次刷新里当场缩图的额度；用完之后的交给后台，当前先画未平滑的。
class InlineBudget {
public:
    explicit InlineBudget(qint64 pixels = 4 * INLINE_PIXELS) : left_(pixels) {}
    // 从 source 平滑缩到 target 的开销：读源像素的一半加上写出的像素，每百万约半毫秒。
    bool take(const QSize &source, const QSize &target) {
        const qint64 cost = pixel_count(source) / 2 + pixel_count(target);
        if (cost > left_) return false;
        left_ -= cost;
        return true;
    }

private:
    qint64 left_;
};

// 缩略图铺满 box 时取原图的哪一块：太高的取顶部，太宽的取中间。
QRect cover_source(const QSize &source, const QSize &box);
// 按上面的取法缩成正好 pixels 大小。
QImage cover_thumb(const QImage &image, const QSize &pixels);
// 在圆角矩形里画图，外面一圈细边；透明处透出 fill。
void paint_rounded_image(QPainter &painter, const QRectF &box, double radius, const QImage &image, const QRect &source, const QColor &border, const QColor &fill = Qt::white);
}

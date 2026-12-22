#include "collage/collage_edit.h"
#include "collage/collage_layout.h"
#include <QTransform>
#include <algorithm>

namespace jietuba::collage {

QImage transformed(const QImage &image, Transform transform) {
    if (image.isNull()) return image;
    switch (transform) {
    case Transform::RotateLeft: return image.transformed(QTransform().rotate(-90));
    case Transform::RotateRight: return image.transformed(QTransform().rotate(90));
    case Transform::FlipHorizontal: return image.flipped(Qt::Horizontal);
    case Transform::FlipVertical: return image.flipped(Qt::Vertical);
    }
    return image;
}

QImage cropped(const QImage &image, const QMargins &trim) {
    if (image.isNull() || trim.left() < 0 || trim.top() < 0 || trim.right() < 0 || trim.bottom() < 0) return {};
    // 什么都不裁时原样返回，哪怕图本身比最小边还小。
    if (trim.isNull()) return image;
    const int width = image.width() - trim.left() - trim.right();
    const int height = image.height() - trim.top() - trim.bottom();
    if (width < MIN_EDGE || height < MIN_EDGE) return {};
    return image.copy(trim.left(), trim.top(), width, height);
}

int max_trim(const QSize &size, const QMargins &trim, Qt::Edge edge) {
    const bool horizontal = edge == Qt::LeftEdge || edge == Qt::RightEdge;
    const int others = horizontal ? (edge == Qt::LeftEdge ? trim.right() : trim.left()) : (edge == Qt::TopEdge ? trim.bottom() : trim.top());
    return std::max(0, (horizontal ? size.width() : size.height()) - others - MIN_EDGE);
}
}

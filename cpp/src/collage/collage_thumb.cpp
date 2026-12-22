#include "collage/collage_thumb.h"
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace jietuba::collage {

QRect cover_source(const QSize &source, const QSize &box) {
    if (source.isEmpty() || box.isEmpty()) return {};
    const double scale = std::max(double(box.width()) / source.width(), double(box.height()) / source.height());
    const int width = std::clamp(int(std::lround(box.width() / scale)), 1, source.width());
    const int height = std::clamp(int(std::lround(box.height() / scale)), 1, source.height());
    return QRect((source.width() - width) / 2, 0, width, height);
}

QImage cover_thumb(const QImage &image, const QSize &pixels) {
    const QRect source = cover_source(image.size(), pixels);
    if (source.isEmpty()) return {};
    const QImage part = source == image.rect() ? image : image.copy(source);
    return part.scaled(pixels, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

void paint_rounded_image(QPainter &painter, const QRectF &box, double radius, const QImage &image, const QRect &source, const QColor &border, const QColor &fill) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shape;
    shape.addRoundedRect(box, radius, radius);
    painter.setClipPath(shape);
    painter.fillRect(box, fill);
    if (!image.isNull()) painter.drawImage(box, image, source);
    painter.setClipping(false);
    painter.setPen(QPen(border, 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(box.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    painter.restore();
}
}

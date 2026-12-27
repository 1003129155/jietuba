#include "canvas/export.h"
#include "canvas/items/background_item.h"
#include "canvas/scene.h"
#include "core/qt_utils.h"
#include <QPainter>
#include <QGraphicsItem>
#include <algorithm>

namespace jietuba {
ExportService::ExportService(CanvasScene *canvas) : ExportService(*canvas, *canvas->selection_model, canvas->background) {}
QPixmap ExportService::get_result_pixmap() {
    auto selection_rect = selection_model.rect();
    if (selection_rect.isEmpty()) selection_rect = scene.sceneRect();
    return QPixmap::fromImage(export_image(selection_rect));
}
QImage ExportService::render(const QRectF &selection_rect) {
    const auto *screen = dynamic_cast<BackgroundItem *>(background);
    const qreal ratio = screen ? screen->pixel_ratio() : 1.0;
    const int w = std::max(1, int(selection_rect.width() * ratio));
    const int h = std::max(1, int(selection_rect.height() * ratio));
    QImage out(w, h, QImage::Format_ARGB32_Premultiplied);
    out.fill(0);
    out.setDevicePixelRatio(ratio);
    QPainter painter(&out);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    scene.render(&painter, QRectF(0, 0, w / ratio, h / ratio), selection_rect);
    painter.end();
    return out;
}
QImage ExportService::export_image(const QRectF &selection_rect) {
    if (selection_rect.isNull() || selection_rect.isEmpty()) return {};
    auto out = render(selection_rect);
    for (const auto &hook : export_hooks.callbacks()) out = hook(out, selection_rect);
    return as_pixels(std::move(out));
}
QImage ExportService::export_base_image_only(const QRectF &selection_rect) {
    if (selection_rect.isNull() || selection_rect.isEmpty()) return {};
    QVector<std::pair<QGraphicsItem *, bool>> old_visible_states;
    for (auto *item : scene.items()) if (item != background) {
        old_visible_states.push_back({item, item->isVisible()});
        item->setVisible(false);
    }
    auto out = render(selection_rect);
    for (const auto &[item, visible] : old_visible_states) item->setVisible(visible);
    return as_pixels(std::move(out));
}
}

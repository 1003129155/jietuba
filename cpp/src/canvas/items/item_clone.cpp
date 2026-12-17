#include "canvas/items/item_clone.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "core/logger.h"
#include <typeinfo>

namespace jietuba {
QGraphicsItem *clone_graphics_item(QGraphicsItem *item, QGraphicsScene *target_scene) {
    if (auto *watermark = dynamic_cast<WatermarkItem *>(item)) {
        // No range to move: in the target scene it follows that scene's selection.
        return new WatermarkItem(watermark->template_text(), watermark->style(), watermark->created_at());
    }
    if (auto *line = dynamic_cast<LineItem *>(item)) return new LineItem(line->start_pos, line->end_pos, QPen(line->pen()), line->is_highlighter);
    if (auto *stroke = dynamic_cast<StrokeItem *>(item)) return new StrokeItem(stroke->path(), QPen(stroke->pen()), stroke->is_highlighter);
    if (auto *mosaic = dynamic_cast<MosaicItem *>(item))
        return new MosaicItem(mosaic->path(), mosaic->brush_width(), mosaic->block_size(), mosaic->reduced_image(), mosaic->background_rect(), mosaic->fill_mode(),
                              mosaic->kind());
    // Before RectItem: a hole is a rectangle too and would become a plain one. The
    // darkness belongs to the whole curtain, so it moves to the target scene's curtain.
    if (auto *spotlight = dynamic_cast<SpotlightItem *>(item)) {
        SpotlightCurtain::of(target_scene)->setOpacity(spotlight->get_visual_opacity().value_or(1.0));
        return new SpotlightItem(QRectF(spotlight->rect()), spotlight->get_corner_radius());
    }
    if (auto *rect = dynamic_cast<RectItem *>(item)) {
        auto *cloned = new RectItem(QRectF(rect->rect()), QPen(rect->pen()), rect->get_corner_radius());
        cloned->setBrush(rect->brush());
        // Keeps the highlighter-rectangle marker and layer.
        if (rect->is_highlighter_rect) {
            cloned->is_highlighter = true;
            cloned->is_highlighter_rect = true;
            cloned->setZValue(10);
        }
        return cloned;
    }
    if (auto *ellipse = dynamic_cast<EllipseItem *>(item)) return new EllipseItem(QRectF(ellipse->rect()), QPen(ellipse->pen()));
    if (auto *arrow = dynamic_cast<ArrowItem *>(item)) {
        const QPen pen(QColor(arrow->color), arrow->base_width);
        const auto arrow_style = arrow->_arrow_style.isEmpty() ? QString("single") : arrow->_arrow_style;
        auto *cloned = new ArrowItem(arrow->start_pos, arrow->end_pos, pen, arrow_style);
        // A pen carries a rounded width; a toolbar-scaled arrow has a fractional one.
        cloned->set_stroke_width(arrow->base_width);
        // Only a moved control point carries a curve.
        if (arrow->_control_modified) cloned->set_control_point(arrow->control_pos());
        if (arrow->has_bend_points()) cloned->set_bend_points(arrow->_bend_points);
        return cloned;
    }
    if (auto *polyline = dynamic_cast<PolylineItem *>(item)) {
        auto *cloned = new PolylineItem(polyline->points(), QPen(QColor(polyline->color), polyline->base_width), polyline->_arrow_style);
        cloned->set_stroke_width(polyline->base_width);
        return cloned;
    }
    if (auto *text = dynamic_cast<TextItem *>(item)) {
        auto *cloned = new TextItem(text->toPlainText(), text->pos(), QFont(text->font()), QColor(text->defaultTextColor()), text->always_on_top);
        // The source's layout width, so the text does not unfold into one line.
        if (text->textWidth() >= 0) cloned->setTextWidth(text->textWidth());
        const auto [outline_on, outline_color, outline_width] = text->outline_state();
        cloned->set_outline(outline_on, outline_color, QVariant(outline_width));
        const auto [shadow_on, shadow_color] = text->shadow_state();
        cloned->set_shadow(shadow_on, shadow_color);
        cloned->has_background = text->has_background;
        cloned->background_color = QColor(text->background_color);
        return cloned;
    }
    if (auto *number = dynamic_cast<NumberItem *>(item)) {
        auto *cloned = new NumberItem(number->number, number->pos(), number->radius, QColor(number->color), number->style);
        cloned->number_order = number->number_order;
        cloned->copy_extras_from(*number);
        return cloned;
    }
    log_warning(T("不支持的item类型: {item_type}", {{"item_type", QString::fromUtf8(typeid(*item).name())}}), "ItemClone");
    return nullptr;
}

void apply_static_item_state(QGraphicsItem *source, QGraphicsItem *cloned, const QPointF &offset) {
    cloned->setPos(source->pos() + offset);
    if (auto *mosaic = dynamic_cast<MosaicItem *>(cloned)) mosaic->translate_background_anchor(offset.x(), offset.y());
    cloned->setZValue(source->zValue());
    cloned->setOpacity(source->opacity());
}
}

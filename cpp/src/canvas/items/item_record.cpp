#include "canvas/items/item_record.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/layers.h"
#include <QPolygonF>
#include <algorithm>

namespace jietuba {
namespace {
using K = AnnotationKind;

void record_arrow_style(const ArrowStyledItem &item, QVariantMap &values) {
    values["color"] = QColor(item.color);
    values["width"] = item.base_width;
    values["style"] = item._arrow_style.isEmpty() ? QString("single") : item._arrow_style;
}
}

std::optional<ItemRecord> record_item(const QGraphicsItem *item) {
    if (!item) return std::nullopt;
    ItemRecord record;
    auto &values = record.values;
    if (const auto *watermark = dynamic_cast<const WatermarkItem *>(item)) {
        record.kind = WATERMARK_RECORD;
        values["template"] = watermark->template_text();
        values["style"] = watermark->style().to_values();
        values["created_at"] = watermark->created_at();
    } else if (const auto *info = annotation_info(item)) {
        record.kind = info->name;
        switch (info->kind) {
        case K::PenStroke:
        case K::HighlighterStroke: {
            const auto *stroke = dynamic_cast<const StrokeItem *>(item);
            record.path = stroke->path();
            values["pen"] = stroke->pen();
            break;
        }
        case K::PenLine:
        case K::HighlighterLine: {
            const auto *line = dynamic_cast<const LineItem *>(item);
            values["start"] = line->start_pos;
            values["end"] = line->end_pos;
            values["pen"] = line->pen();
            break;
        }
        case K::HighlighterRect:
        case K::Rect:
        case K::Spotlight: {
            const auto *rect = dynamic_cast<const RectItem *>(item);
            values["rect"] = rect->rect();
            values["corner_radius"] = rect->get_corner_radius();
            if (info->kind == K::Spotlight) {
                // The darkness belongs to the whole curtain.
                values["darkness"] = rect->get_visual_opacity().value_or(1.0);
            } else {
                values["pen"] = rect->pen();
                values["brush"] = rect->brush();
            }
            break;
        }
        case K::Ellipse: {
            const auto *ellipse = dynamic_cast<const EllipseItem *>(item);
            values["rect"] = ellipse->rect();
            values["pen"] = ellipse->pen();
            break;
        }
        case K::Arrow: {
            const auto *arrow = dynamic_cast<const ArrowItem *>(item);
            record_arrow_style(*arrow, values);
            values["start"] = arrow->start_pos;
            values["end"] = arrow->end_pos;
            // Only a moved control point carries a curve.
            if (arrow->_control_modified) values["control"] = arrow->control_pos();
            if (arrow->_bend_points) values["bends"] = QPolygonF({arrow->_bend_points->front(), arrow->_bend_points->back()});
            break;
        }
        case K::Polyline: {
            const auto *polyline = dynamic_cast<const PolylineItem *>(item);
            record_arrow_style(*polyline, values);
            values["points"] = QPolygonF(polyline->points());
            break;
        }
        case K::Text: {
            const auto *text = dynamic_cast<const TextItem *>(item);
            values["text"] = text->toPlainText();
            values["font"] = text->font();
            values["color"] = text->defaultTextColor();
            values["always_on_top"] = text->always_on_top;
            values["text_width"] = text->textWidth();
            values["outline"] = text->has_outline;
            values["outline_color"] = text->outline_color;
            values["outline_width"] = text->outline_width;
            values["shadow"] = text->has_shadow;
            values["shadow_color"] = text->shadow_color;
            values["background"] = text->has_background;
            values["background_color"] = text->background_color;
            break;
        }
        case K::Number: {
            const auto *number = dynamic_cast<const NumberItem *>(item);
            values["number"] = number->number;
            values["radius"] = number->radius;
            values["color"] = number->color;
            values["style"] = number->style;
            if (number->number_order) values["order"] = *number->number_order;
            if (const auto &tip = number->parked_arrow_tip()) values["parked_arrow_tip"] = *tip;
            values["extras"] = number->extras_state();
            break;
        }
        case K::MosaicStroke:
        case K::MosaicBox: {
            const auto *mosaic = dynamic_cast<const MosaicItem *>(item);
            record.path = mosaic->path();
            record.reduced_image = mosaic->reduced_image();
            record.background_rect = mosaic->background_rect();
            values["width"] = mosaic->brush_width();
            values["block"] = mosaic->block_size();
            values["ink"] = int(mosaic->kind());
            break;
        }
        }
    } else {
        return std::nullopt;
    }
    values["pos"] = item->pos();
    values["transform_origin"] = item->transformOriginPoint();
    values["rotation"] = item->rotation();
    values["scale"] = item->scale();
    values["transform"] = item->transform();
    values["opacity"] = item->opacity();
    values["z"] = item_local_z(item);
    return record;
}

QGraphicsItem *create_item(const ItemRecord &record) {
    const auto &values = record.values;
    const auto real = [&values](const char *key) { return values.value(key).toDouble(); };
    const auto point = [&values](const char *key) { return values.value(key).toPointF(); };
    const auto color = [&values](const char *key) { return values.value(key).value<QColor>(); };
    const auto pen = [&values] { return values.value("pen").value<QPen>(); };
    if (record.kind == QLatin1String(WATERMARK_RECORD))
        // No range: in the target scene it follows that scene's selection.
        return new WatermarkItem(values.value("template").toString(), WatermarkStyle::from_values(values.value("style").toMap()), values.value("created_at").toDateTime());
    const auto *info = annotation_info(record.kind);
    if (!info) return nullptr;
    switch (info->kind) {
    case K::PenStroke:
    case K::HighlighterStroke: return new StrokeItem(record.path, pen(), info->kind == K::HighlighterStroke);
    case K::PenLine:
    case K::HighlighterLine: return new LineItem(point("start"), point("end"), pen(), info->kind == K::HighlighterLine);
    case K::Spotlight: {
        auto *spotlight = new SpotlightItem(values.value("rect").toRectF(), real("corner_radius"));
        spotlight->set_darkness_on_entry(real("darkness"));
        return spotlight;
    }
    case K::HighlighterRect:
    case K::Rect: {
        auto *rect = new RectItem(values.value("rect").toRectF(), pen(), real("corner_radius"));
        rect->setBrush(values.value("brush").value<QBrush>());
        if (info->kind == K::HighlighterRect) {
            rect->is_highlighter = true;
            rect->is_highlighter_rect = true;
            rect->setZValue(10);
        }
        return rect;
    }
    case K::Ellipse: return new EllipseItem(values.value("rect").toRectF(), pen());
    case K::Arrow: {
        auto *arrow = new ArrowItem(point("start"), point("end"), QPen(color("color"), real("width")), values.value("style").toString());
        // A pen carries a rounded width; a toolbar-scaled arrow has a fractional one.
        arrow->set_stroke_width(real("width"));
        if (values.contains("control")) arrow->set_control_point(point("control"));
        if (const auto bends = values.value("bends").value<QPolygonF>(); bends.size() == 2) arrow->set_bend_points(std::array{bends[0], bends[1]});
        return arrow;
    }
    case K::Polyline: {
        auto *polyline = new PolylineItem(values.value("points").value<QPolygonF>(), QPen(color("color"), real("width")), values.value("style").toString());
        polyline->set_stroke_width(real("width"));
        return polyline;
    }
    case K::Text: {
        auto *text = new TextItem(values.value("text").toString(), point("pos"), values.value("font").value<QFont>(), color("color"), values.value("always_on_top", true).toBool());
        // The width it was laid out to, so the text does not unfold into one line.
        if (const auto width = values.value("text_width", -1.0).toDouble(); width >= 0) text->setTextWidth(width);
        text->set_outline(values.value("outline").toBool(), color("outline_color"), values.value("outline_width"));
        text->set_shadow(values.value("shadow").toBool(), color("shadow_color"));
        text->has_background = values.value("background").toBool();
        text->background_color = color("background_color");
        return text;
    }
    case K::Number: {
        auto *number = new NumberItem(values.value("number").toInt(), point("pos"), real("radius"), color("color"), values.value("style").toString());
        if (values.contains("order")) number->number_order = values.value("order").toInt();
        if (values.contains("parked_arrow_tip")) number->set_parked_arrow_tip(point("parked_arrow_tip"));
        number->apply_extras_state(values.value("extras").toMap());
        return number;
    }
    case K::MosaicStroke:
    case K::MosaicBox:
        return new MosaicItem(record.path, real("width"), values.value("block").toInt(), record.reduced_image, record.background_rect, info->kind == K::MosaicBox,
                              MosaicKind(std::clamp(values.value("ink").toInt(), 0, int(MosaicKind::SmartErase))));
    }
    return nullptr;
}

void place_item(QGraphicsItem *item, const ItemRecord &record) {
    const auto &values = record.values;
    item->setPos(values.value("pos").toPointF());
    item->setTransformOriginPoint(values.value("transform_origin").toPointF());
    item->setRotation(values.value("rotation").toDouble());
    item->setScale(values.value("scale", 1.0).toDouble());
    item->setTransform(values.value("transform").value<QTransform>());
    item->setOpacity(values.value("opacity", 1.0).toDouble());
    if (values.contains("z")) item->setZValue(values.value("z").toDouble());
}
}

#include "canvas/items/item_record.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/line_item.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/layers.h"
#include "core/save.h"
#include <QDataStream>
#include <QIODevice>
#include <QPolygonF>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
using K = AnnotationKind;

constexpr quint8 RECORDS_VERSION = 1;
constexpr auto STREAM_VERSION = QDataStream::Qt_6_0;

void record_arrow_style(const ArrowStyledItem &item, QVariantMap &values) {
    values["color"] = QColor(item.color);
    values["width"] = item.base_width;
    values["style"] = item._arrow_style.isEmpty() ? QString("single") : item._arrow_style;
}

// What create_item cannot do without, by the type it is stored as.
QList<std::pair<const char *, QMetaType::Type>> required_values(const QString &kind) {
    if (kind == QLatin1String(WATERMARK_RECORD))
        return {{"template", QMetaType::QString}, {"style", QMetaType::QVariantMap}, {"created_at", QMetaType::QDateTime}};
    switch (annotation_info(kind)->kind) {
    case K::PenStroke:
    case K::HighlighterStroke: return {{"pen", QMetaType::QPen}};
    case K::PenLine:
    case K::HighlighterLine: return {{"start", QMetaType::QPointF}, {"end", QMetaType::QPointF}, {"pen", QMetaType::QPen}};
    case K::HighlighterRect:
    case K::Rect: return {{"rect", QMetaType::QRectF}, {"pen", QMetaType::QPen}, {"brush", QMetaType::QBrush}};
    case K::Ellipse: return {{"rect", QMetaType::QRectF}, {"pen", QMetaType::QPen}};
    case K::Spotlight: return {{"rect", QMetaType::QRectF}, {"darkness", QMetaType::Double}};
    case K::Arrow: return {{"start", QMetaType::QPointF}, {"end", QMetaType::QPointF}, {"color", QMetaType::QColor}, {"width", QMetaType::Double}};
    case K::Polyline: return {{"points", QMetaType::QPolygonF}, {"color", QMetaType::QColor}, {"width", QMetaType::Double}};
    case K::Text: return {{"text", QMetaType::QString}, {"font", QMetaType::QFont}, {"color", QMetaType::QColor}};
    case K::Number: return {{"number", QMetaType::Int}, {"radius", QMetaType::Double}, {"color", QMetaType::QColor}};
    case K::MosaicStroke:
    case K::MosaicBox: return {{"width", QMetaType::Double}, {"block", QMetaType::Int}, {"ink", QMetaType::Int}};
    }
    return {};
}

bool readable(const ItemRecord &record) {
    if (record.kind != QLatin1String(WATERMARK_RECORD) && !annotation_info(record.kind)) return false;
    const auto required = required_values(record.kind);
    return std::all_of(required.begin(), required.end(), [&](const auto &entry) { return record.values.value(entry.first).metaType().id() == entry.second; });
}

// The blocks of a reduced image that lie in area, still with one block around them; rect becomes
// where they lie.
QImage ink_within(const QImage &image, qreal block, const QRectF &area, QRectF &rect) {
    const auto first = [block](qreal from, qreal start) { return std::max(0, int(std::floor((from - start) / block)) - 1); };
    const auto last = [block](qreal to, qreal start, int count) { return std::min(count, int(std::ceil((to - start) / block)) + 1); };
    const int left = first(area.left(), rect.left()), right = last(area.right(), rect.left(), image.width() - 2);
    const int top = first(area.top(), rect.top()), bottom = last(area.bottom(), rect.top(), image.height() - 2);
    if (left >= right || top >= bottom) return {};
    const QPointF origin = rect.topLeft();
    rect &= QRectF(origin + QPointF(left, top) * block, origin + QPointF(right, bottom) * block);
    return image.copy(left, top, right - left + 2, bottom - top + 2);
}

struct StoredImage {
    qint32 format = 0;
    QByteArray png;
};
QDataStream &operator<<(QDataStream &stream, const StoredImage &image) { return stream << image.format << image.png; }
QDataStream &operator>>(QDataStream &stream, StoredImage &image) { return stream >> image.format >> image.png; }

StoredImage store_image(const QImage &image) {
    // The least compression: these are written again after every edit.
    SaveOptions options;
    options.png = SaveOptions::PngCompression::Low;
    return {image.format(), SaveService::encode_image(image, "PNG", options)};
}

QImage load_image(const StoredImage &stored) {
    const auto image = QImage::fromData(stored.png, "png");
    const auto format = QImage::Format(stored.format);
    return image.isNull() || format <= QImage::Format_Invalid || format >= QImage::NImageFormats ? image : image.convertToFormat(format);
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
            if (const auto *fill = mosaic->smart_erase_fill(); fill && fill->ready() && fill->patch()) {
                record.patch = fill->patch()->image;
                record.patch_rect = fill->patch()->scene_rect;
            }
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

QByteArray records_to_bytes(const QList<ItemRecord> &records, const QRectF &area) {
    struct Ink {
        qint64 key;
        QRectF from, rect;
        qint32 index;
    };
    QList<Ink> inks;
    QList<StoredImage> images;
    const auto keep = [&images](const QImage &image) {
        if (image.isNull()) return qint32(-1);
        images.append(store_image(image));
        return qint32(images.size() - 1);
    };
    QList<QByteArray> stored;
    for (const auto &record : records) {
        Ink ink{record.reduced_image.cacheKey(), record.background_rect, record.background_rect, -1};
        if (!record.reduced_image.isNull()) {
            const auto known = std::find_if(inks.cbegin(), inks.cend(), [&](const Ink &other) { return other.key == ink.key && other.from == ink.from; });
            if (known != inks.cend()) {
                ink = *known;
            } else {
                ink.index = keep(ink_within(record.reduced_image, std::max(2, record.values.value("block").toInt()), area, ink.rect));
                inks.append(ink);
            }
        }
        QByteArray bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        stream.setVersion(STREAM_VERSION);
        stream << record.kind << record.values << record.path << ink.index << ink.rect << keep(record.patch) << record.patch_rect;
        stored.append(bytes);
    }
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setVersion(STREAM_VERSION);
    stream << RECORDS_VERSION << images << stored;
    return bytes;
}

std::optional<QList<ItemRecord>> records_from_bytes(const QByteArray &bytes) {
    QDataStream stream(bytes);
    stream.setVersion(STREAM_VERSION);
    quint8 version = 0;
    QList<StoredImage> images;
    QList<QByteArray> stored;
    stream >> version;
    if (version != RECORDS_VERSION) return std::nullopt;
    stream >> images >> stored;
    if (stream.status() != QDataStream::Ok) return std::nullopt;
    QList<QImage> loaded;
    for (const auto &image : images) loaded.append(load_image(image));
    QList<ItemRecord> records;
    for (const auto &entry : stored) {
        QDataStream fields(entry);
        fields.setVersion(STREAM_VERSION);
        ItemRecord record;
        qint32 ink = -1, patch = -1;
        fields >> record.kind >> record.values >> record.path >> ink >> record.background_rect >> patch >> record.patch_rect;
        if (fields.status() != QDataStream::Ok || !readable(record)) continue;
        record.reduced_image = loaded.value(ink);
        record.patch = loaded.value(patch);
        records.append(std::move(record));
    }
    return records;
}
}

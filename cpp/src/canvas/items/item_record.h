#pragma once
#include <QByteArray>
#include <QImage>
#include <QList>
#include <QPainterPath>
#include <QRectF>
#include <QString>
#include <QVariantMap>
#include <optional>

class QGraphicsItem;

namespace jietuba {
// An annotation as plain values: enough to draw it again and go on editing it. Safe to pass between threads.
struct ItemRecord {
    // AnnotationInfo::name, or WATERMARK_RECORD.
    QString kind;
    QVariantMap values;
    QPainterPath path;
    // A mosaic's ink and where it is anchored. They belong to the scene the item is in.
    QImage reduced_image;
    QRectF background_rect;
    // The pixels a smart erase shows and where they lie in the scene; null while they are still to come.
    QImage patch;
    QRectF patch_rect;
    // The ink and the patch are left out.
    bool operator==(const ItemRecord &other) const { return kind == other.kind && values == other.values && path == other.path; }
};
inline constexpr auto WATERMARK_RECORD = "Watermark";

// nullopt for an item that is not an annotation or a watermark.
std::optional<ItemRecord> record_item(const QGraphicsItem *item);
// A new item drawing the same, in no scene yet. It stands at its kind's Z value; place_item puts it
// where the recorded one stood.
QGraphicsItem *create_item(const ItemRecord &record);
// Position, transforms, opacity and Z value, the last within its layer.
void place_item(QGraphicsItem *item, const ItemRecord &record);

// Records as bytes for a file, and back. Mosaics sharing one ink have it written once, and only what
// lies within area, the part of the scene that shows. Both run on any thread.
QByteArray records_to_bytes(const QList<ItemRecord> &records, const QRectF &area);
// A record that cannot be read is left out; nullopt when bytes are not records of this version.
std::optional<QList<ItemRecord>> records_from_bytes(const QByteArray &bytes);
}

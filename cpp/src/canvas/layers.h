#pragma once
#include <QGraphicsItem>
#include <QVariant>
#include <optional>

namespace jietuba {
class MosaicItem;
struct MosaicInk;
struct SmartEraseInput;

// The layer an annotation is on and its z within that layer; unset on a canvas without layers.
inline constexpr int ITEM_LAYER = 0x4C01;
inline constexpr int ITEM_LOCAL_Z = 0x4C02;
inline quint64 item_layer(const QGraphicsItem *item) { return item ? item->data(ITEM_LAYER).toULongLong() : 0; }
inline qreal item_local_z(const QGraphicsItem *item) {
    const auto z = item->data(ITEM_LOCAL_Z);
    return z.isValid() ? z.toDouble() : item->zValue();
}

// Sorts a scene's annotations into layers. A scene without one has every annotation on the same level.
class CanvasLayers {
public:
    virtual ~CanvasLayers() = default;
    // An annotation is about to enter the scene, for the first time or again through undo.
    virtual void adopt(QGraphicsItem *item) = 0;
    // A stroke is about to start; false refuses it.
    virtual bool begin_stroke(bool erasing) = 0;
    virtual bool can_edit(const QGraphicsItem *item) const = 0;
    virtual bool can_erase(const QGraphicsItem *item) const = 0;
    // The layer a new annotation joins; 0 when there is none it could.
    virtual quint64 current_layer() const = 0;
    // A mosaic covers what lies below its layer: the averaged pixels for it, at its place and block size.
    virtual MosaicInk mosaic_ink(const MosaicItem &item) = 0;
    // The same pixels unreduced, as far around the item as smart erase looks.
    virtual std::optional<SmartEraseInput> smart_erase_input(const MosaicItem &item) = 0;
    // The item hides the annotations below it from the mouse.
    virtual bool covers(const QGraphicsItem *item) const = 0;
};
}

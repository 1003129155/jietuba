#pragma once
#include <QPointF>

class QGraphicsItem;

namespace jietuba {
// A new item drawing the same as item, in the item's own coordinates, in no scene yet; null
// for an item that cannot be copied. It stands at its layer's Z value; position, opacity and transforms are left to
// the caller.
QGraphicsItem *clone_graphics_item(QGraphicsItem *item);
// Position (moved by offset), Z value and opacity of source. A mosaic's background anchor lies in
// scene coordinates and ignores the item's own transform, so it moves with the offset.
void apply_static_item_state(QGraphicsItem *source, QGraphicsItem *cloned, const QPointF &offset);
}

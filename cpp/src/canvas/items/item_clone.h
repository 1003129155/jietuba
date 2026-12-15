#pragma once
#include <QPointF>

class QGraphicsItem;
class QGraphicsScene;

namespace jietuba {
// A new item drawing the same as item, in the item's own coordinates, for target_scene: the scene
// it will be added to, the source's own or another one. Not added to it; null for an item that
// cannot be copied. It stands at its layer's Z value; position, opacity and transforms are left to
// the caller.
QGraphicsItem *clone_graphics_item(QGraphicsItem *item, QGraphicsScene *target_scene);
// Position (moved by offset), Z value and opacity of source. A mosaic's background anchor lies in
// scene coordinates and ignores the item's own transform, so it moves with the offset.
void apply_static_item_state(QGraphicsItem *source, QGraphicsItem *cloned, const QPointF &offset);
}

#include "canvas/items/item_clone.h"
#include "canvas/items/item_record.h"
#include "canvas/items/mosaic_item.h"
#include "core/logger.h"
#include <typeinfo>

namespace jietuba {
QGraphicsItem *clone_graphics_item(QGraphicsItem *item) {
    if (const auto record = record_item(item)) return create_item(*record);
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

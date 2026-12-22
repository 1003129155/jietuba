#pragma once
#include "canvas/items/item_record.h"
#include "collage/collage_document.h"
#include <QHash>
#include <QList>

namespace jietuba::collage {
// 某一刻的整张拼图：文档加各绘制层里的标注，都是数值，可以交给别的线程。
struct Snapshot : CollageState {
    Snapshot() = default;
    Snapshot(CollageState state) : CollageState(std::move(state)) {}
    // 图层 id → 层里的标注，从下到上。
    QHash<quint64, QList<ItemRecord>> drawings;
    bool operator==(const Snapshot &) const = default;
};

// 快照去掉像素，只记各图像素的缓存键：只为比较改没改过，不让已经删掉的图一直占着内存。
struct SnapshotMark {
    Snapshot shape;
    QList<qint64> pixels;
    explicit SnapshotMark(Snapshot snapshot) : shape(std::move(snapshot)) {
        for (auto &image : shape.images) {
            pixels << image.pixels.cacheKey() << image.original.cacheKey();
            image.pixels = QImage();
            image.original = QImage();
        }
    }
    bool operator==(const SnapshotMark &) const = default;
};
}

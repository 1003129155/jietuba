#pragma once
#include "canvas/items/item_record.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "collage/collage_layout.h"
#include <QBitArray>
#include <QColor>
#include <QGraphicsScene>
#include <QHash>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

// 马赛克、模糊和智能消除盖住的是所在图层下面的一切。这里负责取出那些像素。
namespace jietuba::collage {

// 画布按块取平均后的样子，从左上角排起，用到哪里算到哪里。只存算过的那片，不按整张画布分配。
class BlockGrid {
public:
    // 画布上的一块像素，坐标和大小都是画布像素。
    using Pixels = std::function<QImage(const QRect &)>;
    BlockGrid() = default;
    BlockGrid(const QSize &canvas, int block);
    // 图元的块大小换成画布像素，至少 2。
    static int block_on_canvas(int block_size, const Layout &layout);
    int block() const { return block_; }
    // 把 area 压到的块连同外面一圈都算好；放不下内存时返回 false。
    bool cover(const QRect &area, const Pixels &pixels);
    // area 里的内容变了。
    void forget(const QRect &area);
    // 只留 area 用得到的块，其余放掉；area 为空时全部放掉。
    void keep(const QRect &area);
    // 还没算过任何块时图为空。
    MosaicInk ink(const Layout &layout, bool transparent) const;
private:
    // area 用得到的取样块，单位是取样块。
    QRect tiles_for(const QRect &area) const;
    // 按取样块对齐的画布范围。
    QRect pixels_of(const QRect &tiles) const;
    bool reserve(const QRect &tiles);
    QSize canvas_;
    int block_ = 2;
    int tile_ = 0;
    int columns_ = 0;
    QBitArray done_;
    // blocks_ 存的取样块，四周各多一圈。
    QRect tiles_;
    QImage blocks_;
};

// 一个图层下面的内容，按画布像素取。
class LayersBelow {
public:
    struct Part {
        // 图片和标注二选一。
        QImage image;
        std::optional<ItemRecord> drawing;
        quint64 layer = 0;
        // 场景坐标里画到的范围。
        QRectF area;
        // 智能消除已经算好的结果。
        std::optional<SmartErasePatch> patch;
        const MosaicItem *mosaic = nullptr;
        bool operator==(const Part &other) const;
    };
    using InkOf = std::function<MosaicInk(const Part &)>;
    // 换成现在的内容，从下到上；返回变了的范围（场景坐标），没变时为空。
    QRectF update(const std::vector<Part> &parts, const QColor &background, const Layout &layout, const InkOf &ink_of);
    MosaicInk ink(const MosaicItem &item);
    std::optional<SmartEraseInput> smart_erase_input(const MosaicItem &item);
    // 这一层的马赛克现在盖住的块之外，算好的都放掉。
    void keep_for(const std::vector<MosaicItem *> &mosaics);
private:
    QImage pixels(const QRect &area);
    QGraphicsItem *add(const Part &part, const QRectF &everything);
    std::vector<Part> parts_;
    // 临时场景里对应 parts_ 的图元；建不出来的为空。
    std::vector<QGraphicsItem *> items_;
    QColor background_;
    Layout layout_;
    std::unique_ptr<QGraphicsScene> scene_;
    // 每个马赛克各算各的：两个隔得远的不会连成一大片。
    std::map<const MosaicItem *, BlockGrid> grids_;
};

// 图元在画布上占的范围，已裁到画布里。
QRect canvas_area(const QRectF &scene_area, const Layout &layout);
}

#include "collage/collage_effects.h"
#include "canvas/items/background_item.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/layers.h"
#include "canvas/smart_erase.h"
#include "collage/collage_canvas.h"
#include <QPainter>
#include <QSet>
#include <algorithm>

namespace jietuba::collage {
namespace {
// 一次取样的边长，按整块凑。
constexpr int SAMPLE_EDGE = 256;

QRectF scene_area_of(const QRectF &canvas_area, const Layout &layout) { return layout.scene_to_canvas.inverted().mapRect(canvas_area); }
}

QRect canvas_area(const QRectF &scene_area, const Layout &layout) {
    return layout.scene_to_canvas.mapRect(scene_area).toAlignedRect().intersected(QRect(QPoint(), layout.canvas));
}

BlockGrid::BlockGrid(const QSize &canvas, int block)
    : canvas_(canvas), block_(std::max(2, block)), tile_(block_ * std::max(1, SAMPLE_EDGE / block_)), columns_((canvas.width() + tile_ - 1) / tile_),
      done_(columns_ * ((canvas.height() + tile_ - 1) / tile_)) {}

int BlockGrid::block_on_canvas(int block_size, const Layout &layout) { return std::max(2, qRound(block_size * layout.scene_to_canvas.m11())); }

QRect BlockGrid::tiles_for(const QRect &area) const {
    const QRect wanted = area.adjusted(-block_, -block_, block_, block_).intersected(QRect(QPoint(), canvas_));
    if (area.isEmpty() || wanted.isEmpty()) return {};
    return QRect(QPoint(wanted.left() / tile_, wanted.top() / tile_), QPoint(wanted.right() / tile_, wanted.bottom() / tile_));
}

QRect BlockGrid::pixels_of(const QRect &tiles) const {
    return QRect(tiles.left() * tile_, tiles.top() * tile_, tiles.width() * tile_, tiles.height() * tile_).intersected(QRect(QPoint(), canvas_));
}

bool BlockGrid::reserve(const QRect &tiles) {
    if (!blocks_.isNull() && tiles_.contains(tiles)) return true;
    const QRect grown = blocks_.isNull() ? tiles : tiles_.united(tiles);
    const QRect area = pixels_of(grown);
    // 起点落在整块上，右边和下边到画布边上时末块可以不满。
    QImage blocks((area.width() + block_ - 1) / block_ + 2, (area.height() + block_ - 1) / block_ + 2, QImage::Format_RGBA8888);
    if (blocks.isNull()) return false;
    blocks.fill(Qt::transparent);
    if (!blocks_.isNull()) {
        const QRect old = pixels_of(tiles_);
        const int dx = (old.left() - area.left()) / block_, dy = (old.top() - area.top()) / block_;
        for (int y = 0; y < blocks_.height(); ++y) std::copy_n(blocks_.constScanLine(y), blocks_.width() * 4, blocks.scanLine(y + dy) + dx * 4);
    }
    blocks_ = std::move(blocks);
    tiles_ = grown;
    return true;
}

bool BlockGrid::cover(const QRect &area, const Pixels &pixels) {
    const QRect needed = tiles_for(area);
    if (needed.isEmpty()) return true;
    if (!reserve(needed)) return false;
    const QRect stored = pixels_of(tiles_);
    const int left = stored.left() / block_, top = stored.top() / block_;
    const int last_x = (canvas_.width() + block_ - 1) / block_ - 1, last_y = (canvas_.height() + block_ - 1) / block_ - 1;
    for (int row = needed.top(); row <= needed.bottom(); ++row)
        for (int column = needed.left(); column <= needed.right(); ++column) {
            if (done_.testBit(row * columns_ + column)) continue;
            const QRect tile = QRect(column * tile_, row * tile_, tile_, tile_).intersected(QRect(QPoint(), canvas_));
            const QImage source = pixels(tile);
            if (source.isNull()) return false;
            const bool transparent = source.hasAlphaChannel();
            QImage averaged = BackgroundItem::average_blocks(source.convertToFormat(transparent ? QImage::Format_RGBA8888_Premultiplied : QImage::Format_RGBA8888), block_);
            if (averaged.isNull()) return false;
            if (transparent) {
                averaged.reinterpretAsFormat(QImage::Format_RGBA8888_Premultiplied);
                averaged = averaged.convertToFormat(QImage::Format_RGBA8888);
            }
            // 全画布的块号；画布边上那一圈照抄边上的块，模糊取到边上时不会混进别的颜色。
            const int x0 = tile.left() / block_, y0 = tile.top() / block_, x1 = x0 + averaged.width() - 1, y1 = y0 + averaged.height() - 1;
            for (int y = y0 == 0 ? -1 : y0; y <= (y1 == last_y ? y1 + 1 : y1); ++y) {
                const uchar *from = averaged.constScanLine(std::clamp(y, y0, y1) - y0);
                uchar *to = blocks_.scanLine(y - top + 1);
                for (int x = x0 == 0 ? -1 : x0; x <= (x1 == last_x ? x1 + 1 : x1); ++x) {
                    const uchar *color = from + (std::clamp(x, x0, x1) - x0) * 4;
                    uchar *out = to + (x - left + 1) * 4;
                    std::copy_n(color, 3, out);
                    // 有内容的块一律不透明，否则要遮的东西会从半透明的边缘块里透出来。
                    out[3] = color[3] ? 255 : 0;
                }
            }
            done_.setBit(row * columns_ + column);
        }
    return true;
}

void BlockGrid::forget(const QRect &area) {
    const QRect changed = area.intersected(QRect(QPoint(), canvas_));
    if (changed.isEmpty()) return;
    for (int row = changed.top() / tile_; row <= changed.bottom() / tile_; ++row)
        for (int column = changed.left() / tile_; column <= changed.right() / tile_; ++column) done_.clearBit(row * columns_ + column);
}

void BlockGrid::keep(const QRect &area) {
    if (blocks_.isNull()) return;
    const QRect kept = tiles_for(area).intersected(tiles_);
    if (kept == tiles_) return;
    for (int row = tiles_.top(); row <= tiles_.bottom(); ++row)
        for (int column = tiles_.left(); column <= tiles_.right(); ++column)
            if (!kept.contains(column, row)) done_.clearBit(row * columns_ + column);
    if (kept.isEmpty()) {
        blocks_ = QImage();
        tiles_ = QRect();
        return;
    }
    const QRect old = pixels_of(tiles_), now = pixels_of(kept);
    const QImage blocks = blocks_.copy((now.left() - old.left()) / block_, (now.top() - old.top()) / block_, (now.width() + block_ - 1) / block_ + 2,
                                       (now.height() + block_ - 1) / block_ + 2);
    // 放不下就留着原来的。
    if (blocks.isNull()) return;
    blocks_ = blocks;
    tiles_ = kept;
}

MosaicInk BlockGrid::ink(const Layout &layout, bool transparent) const {
    if (blocks_.isNull()) return {};
    return {blocks_, scene_area_of(QRectF(pixels_of(tiles_)), layout), block_ / layout.scene_to_canvas.m11(), transparent};
}

bool LayersBelow::Part::operator==(const Part &other) const {
    const auto patch_key = [](const Part &part) { return part.patch ? part.patch->image.cacheKey() : 0; };
    return image.cacheKey() == other.image.cacheKey() && area == other.area && layer == other.layer && drawing == other.drawing && patch_key(*this) == patch_key(other);
}

QRectF LayersBelow::update(const std::vector<Part> &parts, const QColor &background, const Layout &layout, const InkOf &ink_of) {
    const QRectF everything = scene_area_of(QRectF(QPointF(), QSizeF(layout.canvas)), layout);
    QRectF dirty;
    if (!scene_) {
        scene_ = std::make_unique<QGraphicsScene>(everything);
        // 只拿来画几块，不用索引：图元一换一重排，维护索引比画还慢。
        scene_->setItemIndexMethod(QGraphicsScene::NoIndex);
    }
    // 画布变大变小不动场景里的图元，只换铺满画布的幕布和水印的范围。
    if (scene_->sceneRect() != everything) {
        for (auto *item : scene_->items())
            if (auto *curtain = dynamic_cast<SpotlightCurtain *>(item)) curtain->prepare_scene_rect_change();
        scene_->setSceneRect(everything);
        for (auto *item : items_)
            if (auto *watermark = dynamic_cast<WatermarkItem *>(item)) watermark->set_scene_rect(everything);
    }
    // 头尾相同的不管，中间不同的就是变了的。
    size_t head = 0, tail = 0;
    while (head < parts.size() && head < parts_.size() && parts[head] == parts_[head]) ++head;
    while (head + tail < parts.size() && head + tail < parts_.size() && parts[parts.size() - 1 - tail] == parts_[parts_.size() - 1 - tail]) ++tail;
    for (size_t i = head; i + tail < parts.size(); ++i) dirty |= parts[i].area;
    for (size_t i = head; i + tail < parts_.size(); ++i) dirty |= parts_[i].area;
    if (background != background_ || layout.canvas != layout_.canvas || layout.scene_to_canvas != layout_.scene_to_canvas) {
        // 取样的块对不上了，全部重算。
        dirty = everything;
        grids_.clear();
    } else if (dirty.isEmpty()) {
        return {};
    } else {
        // 抗锯齿会画出外接框一点。
        const qreal edge = 2 / layout.scene_to_canvas.m11();
        dirty.adjust(-edge, -edge, edge, edge);
        for (auto &[mosaic, grid] : grids_) grid.forget(canvas_area(dirty, layout));
    }
    background_ = background;
    layout_ = layout;
    // 只换中间变了的图元，其余留在临时场景里。
    const auto removed_end = items_.begin() + qsizetype(items_.size() - tail);
    for (auto item = items_.begin() + qsizetype(head); item != removed_end; ++item) delete *item;
    std::vector<QGraphicsItem *> added;
    for (size_t i = head; i + tail < parts.size(); ++i) added.push_back(add(parts[i], everything));
    items_.erase(items_.begin() + qsizetype(head), items_.begin() + qsizetype(items_.size() - tail));
    items_.insert(items_.begin() + qsizetype(head), added.begin(), added.end());
    parts_ = parts;
    QSet<quint64> curtained;
    for (size_t i = 0; i < items_.size(); ++i) {
        auto *item = items_[i];
        if (!item) continue;
        const qreal z = qreal(i + 1);
        if (item->zValue() != z) item->setZValue(z);
        if (dynamic_cast<SpotlightItem *>(item) && !curtained.contains(parts_[i].layer)) {
            curtained.insert(parts_[i].layer);
            if (auto *curtain = SpotlightCurtain::find(scene_.get(), parts_[i].layer)) curtain->setZValue(z - 0.5);
        }
        auto *mosaic = dynamic_cast<MosaicItem *>(item);
        if (!mosaic || mosaic->kind() == MosaicKind::SmartErase) continue;
        // 下层的马赛克取的是更下面的内容：新放进来的，或者取样范围里刚变过的，才要重新取。
        const qreal reach = (2 * mosaic->block_size() + 2) / layout.scene_to_canvas.m11();
        if ((i >= head && i < head + added.size()) || parts_[i].area.adjusted(-reach, -reach, reach, reach).intersects(dirty)) mosaic->set_ink(ink_of(parts_[i]));
    }
    return dirty;
}

QGraphicsItem *LayersBelow::add(const Part &part, const QRectF &everything) {
    if (!part.drawing) {
        auto *image = new CollageImageItem;
        image->show_image(part.image, part.area);
        scene_->addItem(image);
        return image;
    }
    auto *item = create_item(*part.drawing);
    if (!item) return nullptr;
    place_item(item, *part.drawing);
    item->setData(ITEM_LAYER, part.layer);
    scene_->addItem(item);
    if (auto *watermark = dynamic_cast<WatermarkItem *>(item)) watermark->set_scene_rect(everything);
    if (auto *mosaic = dynamic_cast<MosaicItem *>(item); mosaic && mosaic->kind() == MosaicKind::SmartErase) mosaic->show_patch(part.patch);
    return item;
}

QImage LayersBelow::pixels(const QRect &area) {
    QImage image(area.size(), background_.alpha() == 255 ? QImage::Format_RGB32 : QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) return image;
    image.fill(background_);
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    scene_->render(&painter, QRectF(image.rect()), scene_area_of(area, layout_));
    return image;
}

MosaicInk LayersBelow::ink(const MosaicItem &item) {
    const int block = BlockGrid::block_on_canvas(item.block_size(), layout_);
    auto &grid = grids_[&item];
    if (grid.block() != block) grid = BlockGrid(layout_.canvas, block);
    grid.cover(canvas_area(item.sceneBoundingRect(), layout_), [this](const QRect &area) { return pixels(area); });
    return grid.ink(layout_, background_.alpha() < 255);
}

void LayersBelow::keep_for(const std::vector<MosaicItem *> &mosaics) {
    std::map<const MosaicItem *, QRect> used;
    for (const auto *mosaic : mosaics)
        if (mosaic->kind() != MosaicKind::SmartErase) used[mosaic] = canvas_area(mosaic->sceneBoundingRect(), layout_);
    std::erase_if(grids_, [&used](const auto &entry) { return !used.contains(entry.first); });
    for (auto &[mosaic, grid] : grids_) grid.keep(used[mosaic]);
}

std::optional<SmartEraseInput> LayersBelow::smart_erase_input(const MosaicItem &item) {
    const QPainterPath shape = item.sceneTransform().map(item.shape());
    const QRect hole = canvas_area(shape.boundingRect(), layout_);
    if (hole.isEmpty()) return std::nullopt;
    // 求解器不会取更远的像素，所以和给它整张画布的结果一样。
    constexpr int REACH = SMART_ERASE_REACH + 1;
    const QRect area = hole.adjusted(-REACH, -REACH, REACH, REACH).intersected(QRect(QPoint(), layout_.canvas));
    return SmartEraseInput{pixels(area), scene_area_of(area, layout_), shape};
}
}

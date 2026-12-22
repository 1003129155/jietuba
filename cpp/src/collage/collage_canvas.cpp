#include "collage/collage_canvas.h"
#include "canvas/items/background_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/selection_item.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/smart_erase.h"
#include "canvas/scene.h"
#include "canvas/selection_model.h"
#include "canvas/smart_edit_controller.h"
#include "canvas/undo.h"
#include "canvas/view.h"
#include "collage/collage_compose.h"
#include <QPainter>
#include <algorithm>

namespace jietuba {
using collage::LayerKind;

void CollageImageItem::show_image(const QImage &image, const QRectF &rect) {
    if (image_.cacheKey() == image.cacheKey() && rect_ == rect) return;
    prepareGeometryChange();
    image_ = image;
    rect_ = rect;
    update();
}

void CollageImageItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *widget) {
    // 不是画到视图上时没有控件。
    if (widget && view_painter_ && *view_painter_) {
        (*view_painter_)(painter, id_);
        return;
    }
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->drawImage(rect_, image_);
}

struct CollageCanvas::Placed {
    ItemReference item;
    QPointF from_pos, to_pos;
    QTransform from, to;
    void put(bool forward) const {
        auto *target = item.get();
        if (!target) return;
        target->setPos(forward ? to_pos : from_pos);
        target->setTransform(forward ? to : from);
    }
};

class CollageCanvas::TransformCommand final : public QUndoCommand {
public:
    explicit TransformCommand(std::vector<Placed> items) : items_(std::move(items)) {}
    void undo() override { apply(false); }
    void redo() override { apply(true); }
private:
    void apply(bool forward) {
        for (const auto &placed : items_) {
            placed.put(forward);
            if (auto *mosaic = placed.item.as<MosaicItem>()) mosaic->edit_finished();
        }
    }
    std::vector<Placed> items_;
};

CollageCanvas::CollageCanvas(collage::CollageDocument *document, QObject *parent) : QObject(parent), document_(document) {
    scene_ = std::make_unique<CanvasScene>(QImage(), QRectF(), true, document->history());
    scene_->layers = this;
    scene_->background->hide();
    scene_->selection_item->hide();
    scene_->selection_item->setEnabled(false);
    document->history()->push_filter = [this](QUndoCommand *command) { return push_with_new_layer(command); };
    connect(document, &collage::CollageDocument::changed, this, &CollageCanvas::sync);
    connect(document->history(), &QUndoStack::indexChanged, this, [this] { effects_stale_ = true; });
    sync();
}

CollageCanvas::~CollageCanvas() {
    finish_text();
    if (document_) {
        disconnect(document_, nullptr, this, nullptr);
        disconnect(document_->history(), nullptr, this, nullptr);
        document_->history()->push_filter = nullptr;
    }
    watch_effects(false);
    moving_.clear();
}

void CollageCanvas::bind_view(CanvasView *view) {
    connect(view->smart_edit_controller.get(), &SmartEditController::selection_changed, this, [this](QGraphicsItem *item) {
        // 刚画的第一笔，它的图层还没进文档。
        if (const quint64 layer = item_layer(item); document_ && document_->state().layer_index(layer) >= 0) set_active_layer(layer);
    });
}

collage::Snapshot CollageCanvas::snapshot() const {
    collage::Snapshot result(document_->state());
    for (auto *item : scene_->items(Qt::AscendingOrder)) {
        const quint64 layer = item_layer(item);
        if (!layer || result.layer_index(layer) < 0) continue;
        // 刚点下、还没打字的文字框。
        if (const auto *text = dynamic_cast<TextItem *>(item); text && text->_provisional && text->toPlainText().trimmed().isEmpty()) continue;
        if (auto record = record_item(item)) result.drawings[layer].append(*std::move(record));
    }
    return result;
}

quint64 CollageCanvas::active_layer() const { return document_ && document_->state().layer_index(active_) >= 0 ? active_ : 0; }

void CollageCanvas::set_active_layer(quint64 id) {
    if (id == active_) return;
    active_ = id;
    emit active_layer_changed(active_layer());
}

int CollageCanvas::insert_index() const { return std::max(0, document_->state().layer_index(active_)); }

void CollageCanvas::finish_text() {
    if (auto *text = dynamic_cast<TextItem *>(scene_->focusItem())) text->clearFocus();
}

quint64 CollageCanvas::add_layer() {
    finish_text();
    const quint64 id = document_->add_vector_layer(layer_name ? layer_name() : QString(), insert_index());
    if (id) set_active_layer(id);
    return id;
}

bool CollageCanvas::remove_layers(const QSet<quint64> &ids) {
    finish_text();
    bool found = false;
    for (const auto &layer : document_->state().layers) {
        if (!ids.contains(layer.id)) continue;
        if (layer.locked) return false;
        found = true;
    }
    if (!found) return false;
    // 从下到上记：撤销时照这个顺序放回，Z 相同的图元才不会颠倒。
    std::vector<ItemReference> items;
    for (auto *item : scene_->items(Qt::AscendingOrder))
        if (auto *tracked = dynamic_cast<TrackedItem *>(item); tracked && !item->parentItem() && ids.contains(item_layer(item))) items.emplace_back(tracked);
    // 剩下的图可能放不进画布：先问清楚，免得图元已经删了。
    auto rest = document_->state();
    rest.layers.removeIf([&ids](const auto &layer) { return ids.contains(layer.id); });
    rest.images.removeIf([&ids](const auto &image) { return ids.contains(image.id); });
    const auto error = layout_of(rest).error;
    if (items.empty() || (error != collage::LayoutError::None && error != collage::LayoutError::NoImages)) return document_->remove_layers(ids);
    auto *history = document_->history();
    history->beginMacro(QString());
    history->push(new BatchRemoveCommand(scene_.get(), std::move(items)));
    document_->remove_layers(ids);
    history->endMacro();
    return true;
}

QList<QGraphicsItem *> CollageCanvas::items_in(quint64 layer) const {
    QList<QGraphicsItem *> result;
    if (!layer) return result;
    for (auto *item : scene_->items())
        if (!item->parentItem() && item_layer(item) == layer && dynamic_cast<TrackedItem *>(item)) result.append(item);
    return result;
}

QRectF CollageCanvas::layer_bounds(quint64 layer) const {
    QRectF bounds;
    for (auto *item : items_in(layer)) {
        if (dynamic_cast<WatermarkItem *>(item)) continue;
        bounds |= item->mapToScene(item->boundingRect() | item->childrenBoundingRect()).boundingRect();
    }
    return bounds;
}

QImage CollageCanvas::layer_thumb(quint64 layer, const QSize &pixels) const {
    auto items = items_in(layer);
    if (items.isEmpty() || pixels.isEmpty()) return {};
    QRectF area = layer_bounds(layer);
    if (area.isEmpty()) area = scene_->scene_rect;
    QGraphicsScene copy;
    copy.setSceneRect(area);
    // 马赛克取样的内容不在这一层里，用灰色方格示意。
    QImage squares(2, 2, QImage::Format_ARGB32_Premultiplied);
    for (int i = 0; i < 4; ++i) squares.setPixelColor(i % 2, i / 2, i == 0 || i == 3 ? QColor(Qt::gray) : QColor(Qt::lightGray));
    for (auto item = items.crbegin(); item != items.crend(); ++item) {
        const auto record = record_item(*item);
        auto *drawn = record ? create_item(*record) : nullptr;
        if (!drawn) continue;
        place_item(drawn, *record);
        copy.addItem(drawn);
        if (auto *watermark = dynamic_cast<WatermarkItem *>(drawn)) watermark->set_scene_rect(area);
        if (auto *mosaic = dynamic_cast<MosaicItem *>(drawn)) {
            if (mosaic->smart_erase_fill()) mosaic->show_patch({});
            else mosaic->set_ink({.image = squares, .rect = area, .block = std::max(1.0, std::max(area.width(), area.height()) / 12)});
        }
    }
    QImage result(pixels, QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const double pad = std::min(pixels.width(), pixels.height()) * 0.1;
    const QRectF box = QRectF(QPointF(), QSizeF(pixels)).adjusted(pad, pad, -pad, -pad);
    const double scale = std::min({box.width() / area.width(), box.height() / area.height(), document_->layout().scene_to_canvas.m11()});
    QRectF target(QPointF(), area.size() * scale);
    target.moveCenter(box.center());
    copy.render(&painter, target, area);
    return result;
}

bool CollageCanvas::begin_transform(const QSet<quint64> &layers) {
    finish_text();
    moving_.clear();
    for (const auto &layer : document_->state().layers) {
        if (!layers.contains(layer.id) || layer.kind != LayerKind::Vector) continue;
        if (!drawable(layer.id)) {
            moving_.clear();
            return false;
        }
        for (auto *item : items_in(layer.id)) {
            // 水印铺满画布，不跟着图层走。
            if (dynamic_cast<WatermarkItem *>(item)) continue;
            moving_.push_back({ItemReference(dynamic_cast<TrackedItem *>(item)), item->pos(), item->pos(), item->transform(), item->transform()});
        }
    }
    return !moving_.empty();
}

void CollageCanvas::update_transform(const QTransform &transform) {
    if (!transform.isAffine() || !transform.isInvertible()) return;
    const QTransform linear(transform.m11(), transform.m12(), transform.m21(), transform.m22(), 0, 0);
    for (auto &placed : moving_) {
        placed.to_pos = transform.map(placed.from_pos);
        placed.to = placed.from * linear;
        placed.put(true);
    }
}

void CollageCanvas::end_transform(bool cancel) {
    auto items = std::exchange(moving_, {});
    const bool moved = std::any_of(items.begin(), items.end(), [](const Placed &item) { return item.from_pos != item.to_pos || item.from != item.to; });
    if (!moved) return;
    if (cancel) {
        for (const auto &item : items) item.put(false);
        return;
    }
    document_->history()->push(new TransformCommand(std::move(items)));
}

bool CollageCanvas::drawable(quint64 layer) const {
    const auto &state = document_->state();
    const int index = state.layer_index(layer);
    return index >= 0 && state.layers[index].kind == LayerKind::Vector && state.layers[index].visible && !state.layers[index].locked;
}

void CollageCanvas::place(QGraphicsItem *item) const {
    const auto &state = document_->state();
    const quint64 layer = item_layer(item);
    const int index = state.layer_index(layer);
    if (index < 0 && layer == pending_layer_) {
        item->setZValue(state.new_layer_z(insert_index(), item_local_z(item)));
        item->setVisible(true);
        return;
    }
    item->setZValue(state.layer_z(layer, item_local_z(item)));
    item->setVisible(index >= 0 && state.layers[index].visible);
}

void CollageCanvas::adopt(QGraphicsItem *item) {
    if (!item_layer(item)) {
        if (!drawable(active_) && !pending_layer_) pending_layer_ = document_->reserve_layer_id();
        item->setData(ITEM_LAYER, drawable(active_) ? active_ : pending_layer_);
        item->setData(ITEM_LOCAL_Z, item->zValue());
    }
    place(item);
    effects_stale_ = true;
    if (dynamic_cast<MosaicItem *>(item)) watch_effects(true);
}

bool CollageCanvas::begin_stroke(bool erasing) {
    const auto &state = document_->state();
    const int index = state.layer_index(active_);
    const bool vector = index >= 0 && state.layers[index].kind == LayerKind::Vector;
    // 没有图层或选中的是图片：画成后新建一层；橡皮没有东西可擦。
    const bool allowed = vector ? drawable(active_) : !erasing && document_->layout().ok();
    if (!allowed && !(erasing && !vector)) emit stroke_refused();
    if (allowed && vector) emit stroke_started(active_);
    return allowed;
}

bool CollageCanvas::can_edit(const QGraphicsItem *item) const {
    const quint64 layer = item_layer(item);
    return drawable(layer) || (layer && layer == pending_layer_);
}

bool CollageCanvas::can_erase(const QGraphicsItem *item) const { return item_layer(item) == active_ && drawable(active_); }

bool CollageCanvas::covers(const QGraphicsItem *item) const { return dynamic_cast<const CollageImageItem *>(item); }

bool CollageCanvas::push_with_new_layer(QUndoCommand *command) {
    auto *add = dynamic_cast<AddItemCommand *>(command);
    if (!add || dynamic_cast<RemoveItemCommand *>(command)) return false;
    auto *item = add->item().get();
    if (!item) return false;
    // 序号、水印不经过草稿，直接由命令放进场景。
    if (!item_layer(item)) adopt(item);
    const quint64 layer = item_layer(item);
    if (layer != pending_layer_ || document_->state().layer_index(layer) >= 0) return false;
    auto *history = document_->history();
    history->beginMacro(command->text());
    document_->add_vector_layer(layer_name ? layer_name() : QString(), insert_index(), layer);
    history->push(command);
    pending_layer_ = 0;
    set_active_layer(layer);
    history->endMacro();
    return true;
}

void CollageCanvas::sync() {
    const auto &state = document_->state();
    const auto layout = document_->layout();
    if (layout.ok()) {
        const QTransform to_scene = layout.scene_to_canvas.inverted();
        const QRectF area = to_scene.mapRect(QRectF(QPointF(), QSizeF(layout.canvas)));
        if (scene_->scene_rect != area) {
            for (auto *item : scene_->items())
                if (auto *curtain = dynamic_cast<SpotlightCurtain *>(item)) curtain->prepare_scene_rect_change();
            scene_->scene_rect = area;
            scene_->setSceneRect(area);
            scene_->selection_model->initialize_confirmed_rect(area);
        }
        for (int i = 0; i < state.images.size(); ++i) {
            const auto &image = state.images[i];
            auto *&item = images_[image.id];
            if (!item) {
                item = new CollageImageItem(image.id, &paint_image);
                item->setAcceptedMouseButtons(Qt::NoButton);
                scene_->addItem(item);
            }
            item->show_image(image.pixels, to_scene.mapRect(QRectF(layout.rects[i])));
            item->setZValue(state.layer_z(image.id, 0));
            item->setVisible(state.image_visible(i));
        }
    }
    for (auto it = images_.begin(); it != images_.end();) {
        if (state.index_of(it.key()) >= 0) {
            ++it;
            continue;
        }
        delete it.value();
        it = images_.erase(it);
    }
    for (auto *item : scene_->items()) {
        if (item->parentItem() || !item_layer(item)) continue;
        // 删掉的图层的幕布；撤销时聚光灯会带着暗度重建一张。
        if (dynamic_cast<SpotlightCurtain *>(item) && state.layer_index(item_layer(item)) < 0 && item_layer(item) != pending_layer_) {
            delete item;
            continue;
        }
        place(item);
    }
    // 选中的图元所在图层被隐藏、锁定或删掉。
    if (auto *controller = scene_->view ? scene_->view->smart_edit_controller.get() : nullptr)
        if (auto *item = controller->selected_item(); item && !can_edit(item)) controller->clear_selection(true);
    refresh_effects();
}

qreal CollageCanvas::floor_z(quint64 layer) const {
    const auto &state = document_->state();
    return state.layer_index(layer) >= 0 ? state.layer_z(layer, 0) : state.new_layer_z(insert_index(), 0);
}

void CollageCanvas::watch_effects(bool on) {
    if (on == bool(watching_)) return;
    if (on) {
        watching_ = connect(scene_.get(), &QGraphicsScene::changed, this, &CollageCanvas::refresh_effects);
    } else {
        disconnect(watching_);
        watching_ = {};
    }
}

void CollageCanvas::refresh_effects() {
    if (!document_) return;
    effects_stale_ = false;
    std::map<qreal, quint64> layers;
    std::map<quint64, std::vector<MosaicItem *>> effects;
    const auto items = scene_->items(Qt::AscendingOrder);
    for (auto *item : items) {
        auto *mosaic = dynamic_cast<MosaicItem *>(item);
        const quint64 layer = item_layer(item);
        if (!mosaic || !layer || !mosaic->isVisible()) continue;
        effects[layer].push_back(mosaic);
        layers[floor_z(layer)] = layer;
    }
    std::erase_if(below_, [&effects](const auto &entry) { return !effects.contains(entry.first); });
    watch_effects(!effects.empty());
    const auto layout = document_->layout();
    if (effects.empty() || !layout.ok()) return;

    using Part = collage::LayersBelow::Part;
    const auto background = collage::background_color(document_->state());
    const auto ink_of = [this](const Part &part) {
        const auto found = below_.find(part.layer);
        return found == below_.end() ? MosaicInk{} : found->second.ink(*part.mosaic);
    };
    std::vector<Part> parts;
    auto item = items.begin();
    // 从低到高：上面的层取样时，下面的马赛克已经是新的。
    for (const auto &[floor, layer] : layers) {
        for (; item != items.end() && (*item)->zValue() < floor; ++item) {
            if ((*item)->parentItem() || !(*item)->isVisible()) continue;
            Part part;
            part.layer = item_layer(*item);
            if (const auto *image = dynamic_cast<CollageImageItem *>(*item)) {
                part.image = image->image();
                part.area = image->boundingRect();
            } else if (part.layer) {
                part.drawing = record_item(*item);
                if (!part.drawing) continue;
                part.area = dynamic_cast<SpotlightItem *>(*item) ? scene_->scene_rect
                                                                  : (*item)->mapToScene((*item)->boundingRect() | (*item)->childrenBoundingRect()).boundingRect();
                part.mosaic = dynamic_cast<MosaicItem *>(*item);
                if (const auto *fill = part.mosaic ? part.mosaic->smart_erase_fill() : nullptr; fill && fill->ready()) part.patch = fill->patch();
            } else {
                continue;
            }
            parts.push_back(std::move(part));
        }
        auto &below = below_[layer];
        const QRectF dirty = below.update(parts, background, layout, ink_of);
        below.keep_for(effects[layer]);
        if (dirty.isEmpty()) continue;
        for (auto *mosaic : effects[layer]) {
            const qreal reach = (mosaic->smart_erase_fill() ? SMART_ERASE_REACH + 2 : 2 * mosaic->block_size() + 2) / layout.scene_to_canvas.m11();
            if (mosaic->sceneBoundingRect().adjusted(-reach, -reach, reach, reach).intersects(dirty)) mosaic->below_changed();
        }
    }
}

MosaicInk CollageCanvas::mosaic_ink(const MosaicItem &item) {
    if (effects_stale_) refresh_effects();
    const auto found = below_.find(item_layer(&item));
    return found == below_.end() ? MosaicInk{} : found->second.ink(item);
}

std::optional<SmartEraseInput> CollageCanvas::smart_erase_input(const MosaicItem &item) {
    if (effects_stale_) refresh_effects();
    const auto found = below_.find(item_layer(&item));
    return found == below_.end() ? std::nullopt : found->second.smart_erase_input(item);
}
}

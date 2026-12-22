#include "collage/collage_document.h"
#include "canvas/undo.h"
#include <QSignalBlocker>
#include <QtMath>
#include <algorithm>
#include <limits>

namespace jietuba::collage {
namespace {
constexpr int MAX_HISTORY = 200;
constexpr int MAX_GAP = 30000;
constexpr int MAX_MARGIN = 30000;

QList<QRect> raw_rects(const CollageState &state) {
    QList<QRect> rects;
    for (const auto &image : state.images) rects.append(QRect(image.pos, image.size));
    return rects;
}

QTransform scene_basis(const Layout &layout) {
    const double scale = layout.document_to_canvas.m11();
    return scale > 0 ? QTransform::fromScale(1 / scale, 1 / scale) : QTransform();
}

int clamp_edge(int value) { return value <= 0 ? 0 : std::min(value, MAX_FIXED_EDGE); }

// 把一边的固定尺寸改成 value；锁定比例且另一边也固定（或这次才固定第二边）时，另一边按比例跟着变。
void apply_fixed(CollageState &state, bool width_axis, int value, const QSize &current_canvas) {
    int &mine = width_axis ? state.layout.fixed_width : state.layout.fixed_height;
    int &other = width_axis ? state.layout.fixed_height : state.layout.fixed_width;
    if (value <= 0) {
        mine = 0;
        state.canvas_aspect = 0;
        return;
    }
    if (!state.keep_aspect || other <= 0) {
        mine = value;
        return;
    }
    double aspect = state.canvas_aspect;
    if (aspect <= 0) {
        // 两边都已固定：照现在的宽高比；这次才固定第二边：照画布现在的宽高比。
        const bool both = mine > 0;
        const double w = both ? (width_axis ? mine : other) : current_canvas.width();
        const double h = both ? (width_axis ? other : mine) : current_canvas.height();
        aspect = h > 0 ? w / h : 0;
    }
    if (aspect <= 0) {
        mine = value;
        return;
    }
    mine = value;
    other = int(qRound(width_axis ? value / aspect : value * aspect));
    if (other > MAX_FIXED_EDGE) {
        other = MAX_FIXED_EDGE;
        mine = int(qRound(width_axis ? other * aspect : other / aspect));
    }
    other = std::max(1, other);
    mine = std::clamp(mine, 1, MAX_FIXED_EDGE);
    state.canvas_aspect = aspect;
}
}

const CollageImage *CollageState::find(quint64 id) const {
    const int index = index_of(id);
    return index < 0 ? nullptr : &images[index];
}

int CollageState::index_of(quint64 id) const {
    for (int i = 0; i < images.size(); ++i)
        if (images[i].id == id) return i;
    return -1;
}

QList<ImageSlot> slots_of(const CollageState &state) {
    QList<ImageSlot> items;
    const bool free = state.layout.mode == Mode::Free;
    for (const auto &image : state.images) items.append({free ? image.size : image.pixels.size(), image.pos, image.gap});
    return items;
}

int CollageState::layer_index(quint64 id) const {
    for (int i = 0; i < layers.size(); ++i)
        if (layers[i].id == id) return i;
    return -1;
}

bool CollageState::image_visible(int image_index) const {
    if (layers.isEmpty()) return true;
    const int index = layers.size() == images.size() ? image_index : layer_index(images[image_index].id);
    return index < 0 || layers[index].visible;
}

qreal CollageState::layer_z(quint64 id, qreal local_z) const {
    const int index = layer_index(id);
    if (index < 0) return 0;
    // 场景背景为 0，选区为 101。保留各层内部的工具顺序。
    return (100.0 * (layers.size() - index - 1) + 1.0 + std::clamp(local_z, 0.0, 98.0)) / layers.size();
}

qreal CollageState::new_layer_z(int index, qreal local_z) const {
    if (layers.isEmpty()) return 0;
    // 相邻两层之间留有 2 个单位的空隙。
    const int below = int(layers.size()) - std::clamp(index, 0, int(layers.size()));
    return (100.0 * below - 0.5 + std::clamp(local_z, 0.0, 98.0) / 100.0) / layers.size();
}

bool CollageState::locked(quint64 id) const {
    const int index = layer_index(id);
    return index >= 0 && layers[index].locked;
}

Layout layout_of(const CollageState &state) {
    Layout result;
    if (state.images.isEmpty() && !state.layers.isEmpty() && !state.vector_canvas.isEmpty())
        result.canvas = state.vector_canvas;
    else
        result = compute_layout(slots_of(state), state.layout);
    result.scene_to_canvas = state.scene_to_document * result.document_to_canvas;
    return result;
}

class CollageDocument::StateCommand final : public QUndoCommand {
public:
    StateCommand(CollageDocument &doc, CollageState next, const QString &key, bool pixels)
        : doc_(doc), before_(doc.state_), after_(std::move(next)), key_(key), gesture_(doc.gesture_), pixels_(pixels) {}

    void undo() override {
        doc_.end_gesture();
        doc_.state_ = before_;
    }
    void redo() override { doc_.state_ = after_; }
    bool in_gesture(quint64 gesture) const { return !key_.isEmpty() && gesture_ == gesture; }
    bool pixels() const { return pixels_; }
    // 作废的记录不再持有图，也不能再撤销。
    bool dropped() const { return dropped_; }
    void drop() {
        dropped_ = true;
        before_ = after_ = {};
    }
    int id() const override { return key_.isEmpty() ? -1 : 0x434f4c; }
    bool mergeWith(const QUndoCommand *command) override {
        const auto *next = dynamic_cast<const StateCommand *>(command);
        if (!next || next->gesture_ != gesture_ || next->key_ != key_) return false;
        after_ = next->after_;
        return true;
    }
private:
    CollageDocument &doc_;
    CollageState before_, after_;
    QString key_;
    quint64 gesture_;
    bool pixels_;
    bool dropped_ = false;
};

CollageDocument::CollageDocument(QObject *parent) : QObject(parent), history_(new CommandUndoStack(this)) {
    history_->setUndoLimit(MAX_HISTORY);
    // 等栈完成 push / undo / redo，界面读取的可撤销状态才是新的。
    connect(history_, &QUndoStack::indexChanged, this, &CollageDocument::changed);
}

bool CollageDocument::commit(CollageState next, const QString &merge_key, bool pixels) {
    if (next.layers.size() == next.images.size()) {
        next.vector_canvas = {};
    } else if (next.images.isEmpty() && !state_.images.isEmpty()) {
        next.vector_canvas = layout().canvas;
    } else if (!next.images.isEmpty()) {
        next.vector_canvas = {};
    }
    const Layout target = layout_of(next);
    if (!target.ok() && target.error != LayoutError::NoImages) {
        emit rejected(int(target.error));
        return false;
    }
    // 还没有标注：场景的一个单位取成品的一个像素，画多粗就输出多粗。
    if (next.layers.size() == next.images.size()) next.scene_to_document = scene_basis(target);
    // 坐标系切换时只改一次基准，保留图元及撤销命令的原始坐标。
    if (next.layers.size() > next.images.size() &&
        (next.layout.mode != state_.layout.mode || next.images.isEmpty() != state_.images.isEmpty()))
        next.scene_to_document = layout().scene_to_canvas * target.document_to_canvas.inverted();
    if (next == state_) return true;
    history_->push(new StateCommand(*this, std::move(next), merge_key, pixels));
    if (pixels) drop_old_pixels();
    return true;
}

void CollageDocument::drop_old_pixels() {
    const auto drop = [](auto &self, const QUndoCommand *command) -> void {
        // 栈只给只读指针；作废不改变栈的结构。
        if (auto *state = dynamic_cast<StateCommand *>(const_cast<QUndoCommand *>(command))) state->drop();
        for (int i = 0; i < command->childCount(); ++i) self(self, command->child(i));
    };
    int kept = 0;
    bool dropping = false;
    for (int i = history_->index() - 1; i >= 0; --i) {
        const auto *command = history_->command(i);
        const auto *state = dynamic_cast<const StateCommand *>(command);
        if (state && state->dropped()) return;
        dropping = dropping || (state && state->pixels() && ++kept > MAX_PIXEL_STEPS);
        if (dropping) drop(drop, command);
    }
}

quint64 CollageDocument::reserve_layer_id() { return next_id_ == std::numeric_limits<quint64>::max() ? 0 : next_id_++; }

quint64 CollageDocument::add_vector_layer(const QString &name, int index, quint64 reserved_id) {
    if (state_.layers.isEmpty() || index < 0 || index > state_.layers.size()) return 0;
    const quint64 id = reserved_id ? reserved_id : reserve_layer_id();
    if (!id || state_.layer_index(id) >= 0) return 0;
    CollageState next = state_;
    next.layers.insert(index, LayerEntry{id, LayerKind::Vector, name});
    return commit(next) ? id : 0;
}

bool CollageDocument::set_layers_visible(const QSet<quint64> &ids, bool visible) {
    CollageState next = state_;
    bool found = false;
    for (auto &layer : next.layers) {
        if (!ids.contains(layer.id)) continue;
        layer.visible = visible;
        found = true;
    }
    return found && commit(next);
}

bool CollageDocument::set_layers_locked(const QSet<quint64> &ids, bool locked) {
    CollageState next = state_;
    bool found = false;
    for (auto &layer : next.layers) {
        if (!ids.contains(layer.id)) continue;
        layer.locked = locked;
        found = true;
    }
    return found && commit(next);
}

QList<quint64> CollageDocument::add_images(const QList<NewImage> &images) {
    QList<NewImage> usable;
    for (const auto &image : images)
        if (!image.image.isNull()) usable.append(image);
    if (usable.isEmpty()) return {};
    if (quint64(usable.size()) > std::numeric_limits<quint64>::max() - next_id_) return {};
    CollageState next = state_;
    QList<quint64> ids;
    quint64 id = next_id_;
    // 自由模式里图会互相叠：新图放在最上面的图片之上，标注之下。线性模式的图层顺序就是拼接顺序，接在末尾。
    const bool on_top = next.layout.mode == Mode::Free;
    int layer_at = int(next.layers.size()), image_at = int(next.images.size());
    if (on_top) {
        const auto top = std::find_if(next.layers.cbegin(), next.layers.cend(), [](const LayerEntry &layer) { return layer.kind == LayerKind::Image; });
        layer_at = int(top - next.layers.cbegin());
        image_at = 0;
    }
    for (const auto &image : usable) {
        CollageImage item;
        item.id = id++;
        item.name = image.name;
        item.pixels = image.image;
        // 钉图等来源的图带设备像素比，按逻辑尺寸画会缩小；拼图一律按像素算。
        if (item.pixels.devicePixelRatio() != 1.0) item.pixels.setDevicePixelRatio(1.0);
        item.original = item.pixels;
        item.size = item.pixels.size();
        item.pos = next_free_position(raw_rects(next));
        item.gap = next.layout.gap;
        ids.append(item.id);
        next.images.insert(image_at++, item);
        next.layers.insert(layer_at++, {item.id, LayerKind::Image, item.name});
    }
    next_id_ = id;
    if (!commit(next)) return {};
    return ids;
}

bool CollageDocument::remove_layers(const QSet<quint64> &ids) {
    for (const auto &layer : state_.layers)
        if (layer.locked && ids.contains(layer.id)) return false;
    CollageState next = state_;
    next.layers.removeIf([&ids](const LayerEntry &layer) { return ids.contains(layer.id); });
    if (next.layers.size() == state_.layers.size()) return false;
    next.images.removeIf([&ids](const CollageImage &image) { return ids.contains(image.id); });
    return commit(next);
}

bool CollageDocument::reorder(QList<LayerEntry> layers) {
    CollageState next = state_;
    next.layers = std::move(layers);
    next.images.clear();
    QHash<quint64, const CollageImage *> images;
    for (const auto &image : state_.images) images.insert(image.id, &image);
    for (const auto &layer : std::as_const(next.layers))
        if (layer.kind == LayerKind::Image) next.images.append(*images.value(layer.id));
    return commit(next);
}

bool CollageDocument::move_layers(const QSet<quint64> &ids, int to_index) {
    QList<LayerEntry> moving, rest;
    for (const auto &layer : state_.layers) {
        if (ids.contains(layer.id) && layer.locked) return false;
        (ids.contains(layer.id) ? moving : rest).append(layer);
    }
    if (moving.isEmpty()) return false;
    const int at = std::clamp(to_index, 0, int(rest.size()));
    for (int i = 0; i < moving.size(); ++i) rest.insert(at + i, moving[i]);
    return reorder(std::move(rest));
}

bool CollageDocument::set_order(const QList<quint64> &order) {
    if (order.size() != state_.layers.size()) return false;
    QHash<quint64, int> indexes;
    for (int i = 0; i < state_.layers.size(); ++i) indexes.insert(state_.layers[i].id, i);
    QList<LayerEntry> layers;
    for (quint64 id : order) {
        const auto it = indexes.find(id);
        if (it == indexes.end()) return false;
        const auto &layer = state_.layers[it.value()];
        if (layer.locked && it.value() != layers.size()) return false;
        layers.append(layer);
        indexes.erase(it);
    }
    return reorder(std::move(layers));
}

bool CollageDocument::send_to_back(const QSet<quint64> &ids) { return move_layers(ids, int(state_.layers.size())); }

bool CollageDocument::move_up(const QSet<quint64> &ids) {
    auto layers = state_.layers;
    for (int i = 1; i < layers.size(); ++i) {
        if (!ids.contains(layers[i].id)) continue;
        if (layers[i].locked) return false;
        if (!ids.contains(layers[i - 1].id)) layers.swapItemsAt(i - 1, i);
    }
    return reorder(std::move(layers));
}

bool CollageDocument::move_down(const QSet<quint64> &ids) {
    auto layers = state_.layers;
    for (int i = int(layers.size()) - 2; i >= 0; --i) {
        if (!ids.contains(layers[i].id)) continue;
        if (layers[i].locked) return false;
        if (!ids.contains(layers[i + 1].id)) layers.swapItemsAt(i, i + 1);
    }
    return reorder(std::move(layers));
}

void CollageDocument::freeze_layout(CollageState &state) {
    const Layout layout = layout_of(state);
    if (!layout.ok()) return;
    const QPoint origin(std::max(0, state.layout.margins.left), std::max(0, state.layout.margins.top));
    for (int i = 0; i < state.images.size(); ++i) {
        state.images[i].pos = layout.rects[i].topLeft() - origin;
        state.images[i].size = layout.rects[i].size();
    }
}

bool CollageDocument::free_layout_untouched() const {
    // id 的大小就是加入的先后。
    QList<const CollageImage *> added;
    for (const auto &image : state_.images) added << &image;
    std::sort(added.begin(), added.end(), [](const auto *a, const auto *b) { return a->id < b->id; });
    QList<QRect> placed;
    for (const auto *image : added) {
        if (image->size != image->pixels.size() || image->pos != next_free_position(placed)) return false;
        placed << QRect(image->pos, image->size);
    }
    return true;
}

bool CollageDocument::set_mode(Mode mode) {
    if (mode == state_.layout.mode) return true;
    CollageState next = state_;
    if (mode == Mode::Free) freeze_layout(next);
    next.layout.mode = mode;
    return commit(next);
}

bool CollageDocument::set_align(Align align) {
    CollageState next = state_;
    next.layout.align = align;
    return commit(next);
}

bool CollageDocument::set_gap(int gap, bool merge) {
    CollageState next = state_;
    next.layout.gap = std::clamp(gap, 0, MAX_GAP);
    return commit(next, merge_key_for("gap", merge));
}

bool CollageDocument::set_per_gap(bool per_gap) {
    CollageState next = state_;
    if (per_gap && !next.layout.per_gap)
        for (auto &image : next.images) image.gap = next.layout.gap;
    next.layout.per_gap = per_gap;
    return commit(next);
}

bool CollageDocument::set_image_gap(int index, int gap, bool merge) {
    if (index < 1 || index >= state_.images.size()) return false;
    CollageState next = state_;
    next.images[index].gap = std::clamp(gap, 0, MAX_GAP);
    return commit(next, merge ? QString("image_gap") + QString::number(index) : QString());
}

bool CollageDocument::set_margins(const Margins &margins, bool merge) {
    CollageState next = state_;
    next.layout.margins = {std::clamp(margins.top, 0, MAX_MARGIN), std::clamp(margins.bottom, 0, MAX_MARGIN),
                           std::clamp(margins.left, 0, MAX_MARGIN), std::clamp(margins.right, 0, MAX_MARGIN)};
    return commit(next, merge_key_for("margins", merge));
}

bool CollageDocument::set_fixed_width(int width, bool merge) {
    CollageState next = state_;
    apply_fixed(next, true, clamp_edge(width), layout().canvas);
    return commit(next, merge_key_for("fixed_width", merge));
}

bool CollageDocument::set_fixed_height(int height, bool merge) {
    CollageState next = state_;
    apply_fixed(next, false, clamp_edge(height), layout().canvas);
    return commit(next, merge_key_for("fixed_height", merge));
}

bool CollageDocument::set_keep_aspect(bool keep) {
    CollageState next = state_;
    next.keep_aspect = keep;
    const auto &l = next.layout;
    next.canvas_aspect = keep && l.fixed_width > 0 && l.fixed_height > 0 ? double(l.fixed_width) / l.fixed_height : 0;
    return commit(next);
}

bool CollageDocument::set_background(const Background &background) {
    CollageState next = state_;
    next.background = background;
    return commit(next);
}

bool CollageDocument::set_unify(UnifyTarget target, int custom, bool merge) {
    CollageState next = state_;
    next.layout.unify = target;
    next.layout.unify_custom = std::clamp(custom, 0, MAX_FIXED_EDGE);
    return commit(next, merge_key_for("unify", merge));
}

bool CollageDocument::set_free_rects(const QHash<quint64, QRect> &rects, bool merge) {
    if (state_.layout.mode != Mode::Free) return false;
    CollageState next = state_;
    bool changed = false;
    for (auto it = rects.begin(); it != rects.end(); ++it) {
        const int index = next.index_of(it.key());
        if (index < 0) continue;
        if (state_.locked(it.key())) return false;
        // 只查尺寸变了的：只移动、对齐、分布的图保持原大小，本来就小于最小边的也照常放行。
        if (it->size() != next.images[index].size && (it->width() < MIN_EDGE || it->height() < MIN_EDGE)) {
            emit rejected(int(LayoutError::ImageTooSmall));
            return false;
        }
        next.images[index].pos = it->topLeft();
        next.images[index].size = it->size();
        changed = true;
    }
    return changed && commit(next, merge_key_for("free_rects", merge));
}

bool CollageDocument::auto_arrange(int gap) {
    if (state_.layout.mode != Mode::Free || state_.images.isEmpty()) return false;
    CollageState next = state_;
    QList<QSize> sizes;
    for (const auto &image : next.images) sizes.append(image.size);
    const QList<QPoint> positions = collage::auto_arrange(sizes, gap);
    for (int i = 0; i < next.images.size(); ++i) next.images[i].pos = positions[i];
    return commit(next);
}

CollageDocument::RestoreResult CollageDocument::restore_original_size(const QSet<quint64> &ids, bool drop_fixed) {
    if (state_.layout.mode != Mode::Free) return RestoreResult::Done;
    CollageState next = state_;
    for (auto &image : next.images)
        if ((ids.isEmpty() || ids.contains(image.id)) && !state_.locked(image.id)) image.size = image.pixels.size();
    if (!layout_of(next).ok()) {
        if (!drop_fixed) return RestoreResult::NeedsFixedRemoval;
        next.layout.fixed_width = 0;
        next.layout.fixed_height = 0;
        next.canvas_aspect = 0;
    }
    return commit(next) ? RestoreResult::Done : RestoreResult::Rejected;
}

bool CollageDocument::replace_pixels(quint64 id, const QImage &pixels, bool reset) { return replace_pixels(QHash<quint64, QImage>{{id, pixels}}, reset); }

bool CollageDocument::replace_pixels(const QHash<quint64, QImage> &images, bool reset) {
    if (images.isEmpty()) return false;
    CollageState next = state_;
    for (auto it = images.begin(); it != images.end(); ++it) {
        const int index = next.index_of(it.key());
        if (index < 0 || state_.locked(it.key())) return false;
        auto &image = next.images[index];
        const QImage fresh = reset ? image.original : it.value();
        if (fresh.isNull()) return false;
        // 显示比例不变，中心不动。
        const double scale_x = image.pixels.width() > 0 ? double(image.size.width()) / image.pixels.width() : 1.0;
        const double scale_y = image.pixels.height() > 0 ? double(image.size.height()) / image.pixels.height() : 1.0;
        const QPointF center = QPointF(image.pos) + QPointF(image.size.width() / 2.0, image.size.height() / 2.0);
        image.pixels = fresh;
        image.size = QSize(std::max(1, int(qRound(fresh.width() * scale_x))), std::max(1, int(qRound(fresh.height() * scale_y))));
        image.pos = QPoint(int(qRound(center.x() - image.size.width() / 2.0)), int(qRound(center.y() - image.size.height() / 2.0)));
    }
    return commit(next, {}, true);
}

bool CollageDocument::can_undo() const {
    if (!history_->canUndo()) return false;
    // 作废的最后一条挡在最上面，再往下的也就撤不到了。
    const auto *last = dynamic_cast<const StateCommand *>(history_->command(history_->index() - 1));
    return !last || !last->dropped();
}
bool CollageDocument::can_redo() const { return history_->canRedo(); }
int CollageDocument::history_size() const { return history_->index(); }

void CollageDocument::end_gesture(bool cancel) {
    const quint64 ending = gesture_++;
    if (!cancel || !can_undo()) return;
    const auto *last = dynamic_cast<const StateCommand *>(history_->command(history_->index() - 1));
    if (last && last->in_gesture(ending)) undo();
}

bool CollageDocument::undo() {
    if (!can_undo()) return false;
    history_->undo();
    return true;
}

bool CollageDocument::redo() {
    if (!can_redo()) return false;
    history_->redo();
    return true;
}

void CollageDocument::clear_history() {
    const QSignalBlocker block(history_);
    history_->clear();
    end_gesture();
}
}

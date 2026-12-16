#include "tools/polyline_draft.h"
#include "canvas/items/polyline_item.h"
#include "canvas/scene.h"
#include <QLineF>
#include <utility>

namespace jietuba {
namespace {
// Nodes closer than this are one node, as the outline treats them.
constexpr double SAME_NODE = 0.5;

double length_of(const QList<QPointF> &nodes) {
    double length = 0;
    for (qsizetype i = 1; i < nodes.size(); ++i) length += QLineF(nodes[i - 1], nodes[i]).length();
    return length;
}
}

bool PolylineDraft::press(const QPointF &pos, Qt::MouseButton button, const QPen &pen, const QString &style, ToolContext &ctx) {
    // The release never came (focus stolen while the button was down): keep what was dragged.
    if (state_ == State::Held || state_ == State::Dragging) finish(ctx);
    if (state_ == State::Placing) {
        if (button != Qt::LeftButton) {
            finish(ctx);
            return false;
        }
        cursor_ = pos;
        const QPointF node = live_end();
        if (QLineF(nodes_.last(), node).length() <= SAME_SPOT) {
            finish(ctx);
            return true;
        }
        nodes_.append(node);
        cursor_ = node;
        refresh();
        return true;
    }
    if (button != Qt::LeftButton) return true;
    nodes_ = {pos};
    cursor_ = pos;
    // Shift let go between lines never reaches the tool; a new line starts from the key's state.
    snap_ = false;
    snap_step_ = shift_line_angle(ctx);
    item_ = new PolylineItem({pos, pos}, pen, style);
    ctx.scene->addItem(item_);
    state_ = State::Held;
    return true;
}

void PolylineDraft::move(const QPointF &pos) {
    if (!item_) return;
    cursor_ = pos;
    if (state_ == State::Held) {
        if (QLineF(nodes_.first(), pos).length() <= SAME_SPOT) return;
        state_ = State::Dragging;
    }
    refresh();
}

void PolylineDraft::release(const QPointF &pos, ToolContext &ctx) {
    if (state_ == State::Held) {
        cursor_ = pos;
        state_ = State::Placing;
    } else if (state_ == State::Dragging) {
        cursor_ = pos;
        finish(ctx);
    }
}

bool PolylineDraft::double_click(ToolContext &ctx) {
    if (state_ != State::Placing) return false;
    // Only the start is down: the double click never drew a line and stays the plain double click it was.
    if (nodes_.size() < 2) {
        cancel(ctx);
        return false;
    }
    finish(ctx);
    return true;
}

bool PolylineDraft::key(int key, ToolContext &ctx) {
    if (state_ != State::Placing) return false;
    switch (key) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Escape:
        finish(ctx);
        return true;
    case Qt::Key_Backspace: return undo(ctx);
    default: return false;
    }
}

bool PolylineDraft::undo(ToolContext &ctx) {
    if (state_ != State::Placing) return false;
    nodes_.removeLast();
    if (nodes_.isEmpty()) cancel(ctx);
    else refresh();
    return true;
}

void PolylineDraft::set_style(const QString &style) {
    if (item_) item_->set_arrow_style(style);
}

void PolylineDraft::set_snap(bool snap) {
    snap_ = snap;
    if (state_ == State::Dragging || state_ == State::Placing) refresh();
}

QPointF PolylineDraft::live_end() const {
    return snap_ || shift_held() ? snap_line_end(nodes_.last(), cursor_, snap_step_) : cursor_;
}

void PolylineDraft::refresh() {
    auto points = nodes_;
    points.append(live_end());
    item_->set_points(std::move(points));
}

void PolylineDraft::finish(ToolContext &ctx) {
    if (item_ && state_ == State::Dragging) nodes_.append(live_end());
    auto *item = std::exchange(item_, nullptr);
    state_ = State::Idle;
    auto nodes = std::exchange(nodes_, {});
    if (!item) return;
    QList<QPointF> kept;
    for (const auto &node : nodes)
        if (kept.isEmpty() || QLineF(kept.last(), node).length() >= SAME_NODE) kept.append(node);
    ctx.scene->removeItem(item);
    if (kept.size() < 2 || length_of(kept) < MIN_LENGTH) {
        delete item;
        return;
    }
    item->set_points(std::move(kept));
    ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(item)));
    emit ctx.scene->item_auto_select_requested(item);
}

// Nothing was placed: the line leaves no trace, undo included.
void PolylineDraft::cancel(ToolContext &ctx) {
    auto *item = std::exchange(item_, nullptr);
    state_ = State::Idle;
    nodes_.clear();
    if (!item) return;
    ctx.scene->removeItem(item);
    delete item;
}

void PolylineDraft::style_changed(ToolContext &ctx) {
    if (!item_) return;
    item_->color = color_with_opacity(ctx.color, ctx.opacity);
    item_->set_stroke_width(ctx.stroke_width);
}
}

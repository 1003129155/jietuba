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
    if (line_ && line_->state != State::Placing) finish(ctx);
    if (line_) {
        if (button != Qt::LeftButton) {
            finish(ctx);
            return false;
        }
        line_->cursor = pos;
        const QPointF node = live_end();
        if (QLineF(line_->nodes.last(), node).length() <= SAME_SPOT) {
            finish(ctx);
            return true;
        }
        line_->nodes.append(node);
        line_->cursor = node;
        refresh();
        return true;
    }
    if (button != Qt::LeftButton) return true;
    auto *item = new PolylineItem({pos, pos}, pen, style);
    ctx.scene->add_annotation(item);
    line_ = Line{.item = item, .nodes = {pos}, .cursor = pos, .snap_step = shift_line_angle(ctx)};
    return true;
}

void PolylineDraft::move(const QPointF &pos) {
    if (!line_) return;
    line_->cursor = pos;
    if (line_->state == State::Held) {
        if (QLineF(line_->nodes.first(), pos).length() <= SAME_SPOT) return;
        line_->state = State::Dragging;
    }
    refresh();
}

void PolylineDraft::release(const QPointF &pos, ToolContext &ctx) {
    if (!line_) return;
    if (line_->state == State::Held) {
        line_->cursor = pos;
        line_->state = State::Placing;
    } else if (line_->state == State::Dragging) {
        line_->cursor = pos;
        finish(ctx);
    }
}

bool PolylineDraft::double_click(ToolContext &ctx) {
    if (!placing()) return false;
    // Only the start is down: the double click never drew a line and stays the plain double click it was.
    if (line_->nodes.size() < 2) {
        cancel(ctx);
        return false;
    }
    finish(ctx);
    return true;
}

bool PolylineDraft::key(int key, ToolContext &ctx) {
    if (!placing()) return false;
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
    if (!placing()) return false;
    line_->nodes.removeLast();
    if (line_->nodes.isEmpty()) cancel(ctx);
    else refresh();
    return true;
}

void PolylineDraft::set_style(const QString &style) {
    if (line_) line_->item->set_arrow_style(style);
}

void PolylineDraft::set_snap(bool snap) {
    if (!line_) return;
    line_->snap = snap;
    if (line_->state != State::Held) refresh();
}

QPointF PolylineDraft::live_end() const {
    const auto &line = *line_;
    return line.snap || shift_held() ? snap_line_end(line.nodes.last(), line.cursor, line.snap_step) : line.cursor;
}

void PolylineDraft::refresh() {
    auto points = line_->nodes;
    points.append(live_end());
    line_->item->set_points(std::move(points));
}

void PolylineDraft::finish(ToolContext &ctx) {
    if (!line_) return;
    if (line_->state == State::Dragging) line_->nodes.append(live_end());
    const Line line = std::move(*line_);
    line_.reset();
    QList<QPointF> kept;
    for (const auto &node : line.nodes)
        if (kept.isEmpty() || QLineF(kept.last(), node).length() >= SAME_NODE) kept.append(node);
    ctx.scene->removeItem(line.item);
    if (kept.size() < 2 || length_of(kept) < MIN_LENGTH) {
        delete line.item;
        return;
    }
    line.item->set_points(std::move(kept));
    ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(line.item)));
    emit ctx.scene->item_auto_select_requested(line.item);
}

// Nothing was placed: the line leaves no trace, undo included.
void PolylineDraft::cancel(ToolContext &ctx) {
    if (!line_) return;
    auto *item = line_->item;
    line_.reset();
    ctx.scene->removeItem(item);
    delete item;
}

void PolylineDraft::style_changed(ToolContext &ctx) {
    if (!line_) return;
    line_->item->color = color_with_opacity(ctx.color, ctx.opacity);
    line_->item->set_stroke_width(ctx.stroke_width);
}
}

#include "tools/pen.h"
#include "canvas/items/line_item.h"
#include "canvas/items/stroke_item.h"
#include "canvas/scene.h"
#include "settings/tool_settings.h"
#include <utility>

namespace jietuba {
void commit_stroke(ToolContext &ctx, StrokeItem *item, FreehandStroke &stroke) {
    if (stroke.finish()) item->extend_path(stroke.path, stroke.take_dirty_from());
    item->finish_path();
    ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(item)));
}

void LineDraft::begin(const QPointF &pos, const QPen &pen, bool is_highlighter, ToolContext &ctx) {
    item_ = new LineItem(pos, pos, pen, is_highlighter);
    cursor_ = pos;
    snap_step_ = shift_line_angle(ctx);
    ctx.scene->add_annotation(item_);
}

void LineDraft::move(const QPointF &pos, bool snap) {
    if (!item_) return;
    cursor_ = pos;
    const QPointF end = snap ? snap_line_end(item_->start_pos, pos, snap_step_) : pos;
    if (end != item_->end_pos) item_->set_positions(item_->start_pos, end);
}

void LineDraft::set_snap(bool snap) { move(cursor_, snap); }

void LineDraft::finish(ToolContext &ctx) {
    auto *item = std::exchange(item_, nullptr);
    if (!item) return;
    ctx.scene->removeItem(item);
    if (QLineF(item->start_pos, item->end_pos).length() < MIN_LENGTH) {
        delete item;
        return;
    }
    ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(item)));
    emit ctx.scene->item_auto_select_requested(item);
}

bool PenTool::on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) {
    if (button != Qt::LeftButton) return true;
    // The previous stroke never got its release (focus stolen while the button was down): keep it as released.
    finish(ctx);
    drawing = true;
    draw_mode = MODE_FREEHAND;
    if (ctx.settings_manager) {
        auto *settings = ctx.settings_manager->get_tool_settings("pen");
        line_style = settings->get("line_style", "solid").toString();
        draw_mode = settings->get("draw_mode", MODE_FREEHAND).toString();
    }
    QPen pen(color_with_opacity(ctx.color, ctx.opacity), ctx.stroke_width);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    apply_line_style(pen, line_style);
    if (draw_mode == MODE_LINE) {
        line.begin(pos, pen, false, ctx);
        return true;
    }
    stroke.emplace(pos, shift_line_angle(ctx), true);
    current_item = new StrokeItem(stroke->path, pen, false);
    ctx.scene->add_annotation(current_item);
    return true;
}

void PenTool::on_move(const QPointF &pos, ToolContext &) {
    line.move(pos, shift_held());
    if (!(drawing && current_item && stroke)) return;
    if (stroke->extend(pos, shift_held())) current_item->extend_path(stroke->path, stroke->take_dirty_from());
}

void PenTool::on_shift_changed(bool held, ToolContext &) { line.set_snap(held); }

void PenTool::on_release(const QPointF &, ToolContext &ctx) { finish(ctx); }

void PenTool::on_deactivate(ToolContext &ctx) {
    finish(ctx);
    Tool::on_deactivate(ctx);
}

void PenTool::finish(ToolContext &ctx) {
    line.finish(ctx);
    auto *item = std::exchange(current_item, nullptr);
    auto finished = std::exchange(stroke, std::nullopt);
    drawing = false;
    if (item && finished) commit_stroke(ctx, item, *finished);
}
}

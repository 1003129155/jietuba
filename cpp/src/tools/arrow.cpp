#include "tools/arrow.h"
#include "canvas/items/arrow_item.h"
#include "canvas/scene.h"
#include "core/logger.h"
#include "settings/tool_settings.h"
#include <QLineF>

namespace jietuba {
bool ArrowTool::on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) {
    if (button != Qt::LeftButton) return true;
    cancel();
    dragged_ = false;
    start_pos = pos;
    QString arrow_style = ArrowItem::STYLE_SINGLE;
    if (ctx.settings_manager)
        arrow_style = ArrowItem::normalize_style(ctx.settings_manager->get_tool_settings("arrow")->get("arrow_style").toString());
    const QPen pen(color_with_opacity(ctx.color, ctx.opacity), ctx.stroke_width);
    auto *item = new ArrowItem(pos, pos, pen, arrow_style);
    current_item_.reset(item);
    ctx.scene->addItem(item);
    log_debug(T("开始绘制: {pos}, 样式: {arrow_style}", {{"pos", geometry_text(pos)}, {"arrow_style", arrow_style}}), "ArrowTool");
    return true;
}

void ArrowTool::on_move(const QPointF &pos, ToolContext &) {
    if (auto *item = current_item_.as<ArrowItem>()) {
        if (!dragged_ && should_append_point(start_pos, pos)) dragged_ = true;
        item->set_positions(start_pos, pos);
    }
}

void ArrowTool::on_release(const QPointF &pos, ToolContext &ctx) {
    auto *item = current_item_.as<ArrowItem>();
    if (!item || pending()) return;
    // 沿用画笔的抖动容差。短拖动仍按原来的最小长度取消，只有单击才起笔。
    if (!dragged_ && !should_append_point(start_pos, pos)) {
        points_.emplace();
        cursor_ = start_pos;
        snap_step_ = shift_line_angle(ctx);
        item->hide();
        return;
    }
    if (pos != item->end_pos) item->set_positions(start_pos, pos);
    finish(ctx);
}

bool ArrowTool::preview(const QPointF &pos, bool snap) {
    cursor_ = pos;
    auto *item = current_item_.as<ArrowItem>();
    const auto anchor = points_->isEmpty() ? start_pos : points_->constLast();
    const auto end = snap ? snap_line_end(anchor, pos, snap_step_) : pos;
    const bool extend = should_append_point(anchor, end);
    if (!extend && points_->isEmpty()) {
        item->hide();
        return false;
    }
    // 鼠标离开已落点后，该点才从终点变成拐点。移动时不重复拷贝整组顶点。
    const auto target = extend ? end : anchor;
    const auto count = extend ? points_->size() : points_->size() - 1;
    if (item->corners.size() != count) item->corners = points_->first(count);
    else if (item->isVisible() && item->end_pos == target) return extend;
    item->set_positions(start_pos, target);
    item->show();
    return extend;
}

void ArrowTool::add_point(const QPointF &pos, bool snap) {
    if (preview(pos, snap)) points_->append(current_item_.as<ArrowItem>()->end_pos);
}

void ArrowTool::on_shift_changed(bool held, ToolContext &) {
    if (pending()) preview(cursor_, held);
}

void ArrowTool::undo_point() {
    if (points_->isEmpty()) return cancel();
    points_->removeLast();
    preview(points_->isEmpty() ? start_pos : points_->constLast(), false);
}

void ArrowTool::cancel() {
    points_.reset();
    delete current_item_.get();
    current_item_.reset();
}

void ArrowTool::finish(ToolContext &ctx) {
    auto *item = current_item_.as<ArrowItem>();
    if (!item) return;
    if (points_) {
        if (points_->isEmpty()) return cancel();
        preview(points_->constLast(), false);
        points_.reset();
    } else if (QLineF(start_pos, item->end_pos).length() < MIN_LENGTH) return cancel();
    current_item_.reset();
    ctx.scene->removeItem(item);
    ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(item)));
    emit ctx.scene->item_auto_select_requested(item);
    log_debug(T("完成绘制"), "ArrowTool");
}

void ArrowTool::on_deactivate(ToolContext &ctx) {
    finish(ctx);
    Tool::on_deactivate(ctx);
}
}

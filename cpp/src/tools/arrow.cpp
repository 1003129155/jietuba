#include "tools/arrow.h"
#include "canvas/items/arrow_item.h"
#include "canvas/scene.h"
#include "core/logger.h"
#include "settings/tool_settings.h"
#include <cmath>

namespace jietuba {
bool ArrowTool::on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) {
    QString draw_mode = MODE_SINGLE;
    if (ctx.settings_manager) {
        auto *settings = ctx.settings_manager->get_tool_settings("arrow");
        arrow_style = ArrowItem::normalize_style(settings->get("arrow_style").toString());
        draw_mode = settings->get("draw_mode", MODE_SINGLE).toString();
    }
    const QPen pen(color_with_opacity(ctx.color, ctx.opacity), ctx.stroke_width);
    // A line being placed goes on whatever the setting says now; leaving the mode ends it first.
    if (draft.active() || draw_mode == MODE_POLYLINE) return draft.press(pos, button, pen, arrow_style, ctx);
    if (button != Qt::LeftButton) return true;
    drawing = true;
    start_pos = pos;
    current_item = new ArrowItem(pos, pos, pen, arrow_style);
    ctx.scene->add_annotation(current_item);
    log_debug(T("开始绘制: {pos}, 样式: {arrow_style}", {{"pos", geometry_text(pos)}, {"arrow_style", arrow_style}}), "ArrowTool");
    return true;
}

void ArrowTool::on_move(const QPointF &pos, ToolContext &) {
    if (draft.active()) draft.move(pos);
    else if (drawing && current_item) current_item->set_positions(start_pos, pos);
}

void ArrowTool::on_release(const QPointF &pos, ToolContext &ctx) {
    if (draft.active()) {
        draft.release(pos, ctx);
        return;
    }
    if (!drawing) return;
    drawing = false;
    if (current_item) {
        const auto delta = pos - start_pos;
        const double length = std::pow(delta.x() * delta.x() + delta.y() * delta.y(), .5);
        if (length < MIN_LENGTH) {
            ctx.scene->removeItem(current_item);
            delete current_item;
            current_item = nullptr;
            log_debug(T("绘制取消：长度过短 ({length:.1f} < {min_length})", {{"length", length}, {"min_length", static_cast<int>(MIN_LENGTH)}}), "ArrowTool");
            return;
        }
        ctx.scene->removeItem(current_item);
        ctx.undo_stack->push(new AddItemCommand(ctx.scene, ItemReference(current_item)));
        auto *item_to_select = current_item;
        current_item = nullptr;
        emit ctx.scene->item_auto_select_requested(item_to_select);
    }
    log_debug(T("完成绘制"), "ArrowTool");
}

void ArrowTool::on_shift_changed(bool held, ToolContext &) { draft.set_snap(held); }

// Leaving the polyline mode ends the line being placed; a new style applies to it, as width and colour do.
void ArrowTool::on_settings_changed(const QVariantMap &settings, ToolContext &ctx) {
    if (!draft.placing()) return;
    if (settings.value("draw_mode").toString() != MODE_POLYLINE) draft.finish(ctx);
    else draft.set_style(ArrowItem::normalize_style(settings.value("arrow_style").toString()));
}

void ArrowTool::on_hover(const QPointF &pos, ToolContext &) { draft.move(pos); }

bool ArrowTool::on_double_click(const QPointF &, ToolContext &ctx) { return draft.double_click(ctx); }

bool ArrowTool::on_key(int key, Qt::KeyboardModifiers, ToolContext &ctx) { return draft.key(key, ctx); }

bool ArrowTool::on_undo(ToolContext &ctx) { return draft.undo(ctx); }

void ArrowTool::on_deactivate(ToolContext &ctx) {
    draft.finish(ctx);
    if (drawing) on_release(current_item ? current_item->end_pos : start_pos, ctx);
    Tool::on_deactivate(ctx);
}
}

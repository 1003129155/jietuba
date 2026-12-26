#include "tools/drawing_panel_host.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/base.h"
#include "tools/number.h"
#include "tools/arrow_settings_panel.h"
#include "tools/mosaic_settings_panel.h"
#include "tools/number_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "tools/text_settings_panel.h"
#include <QToolButton>

namespace jietuba {
void DrawingPanelHost::set_temporary_edit_active(bool active) {
    temporary_edit_active = active;
    const bool enabled = !temporary_edit_active;
    if (paint_panel && paint_panel->mode_widget) paint_panel->mode_widget->setEnabled(enabled);
    if (arrow_panel && arrow_panel->mode_widget) arrow_panel->mode_widget->setEnabled(enabled);
    if (number_panel) {
        for (auto *button : {number_panel->next_up_btn, number_panel->next_down_btn})
            if (button) button->setEnabled(enabled);
    }
}

void DrawingPanelHost::set_current_color(const QColor &color) {
    if (paint_panel) paint_panel->set_color(color);
    if (shape_panel) shape_panel->set_color(color);
    if (arrow_panel) arrow_panel->set_color(color);
    if (number_panel) number_panel->set_color(color);
}

void DrawingPanelHost::set_stroke_width(int width) {
    if (paint_panel) paint_panel->set_size(width);
    if (shape_panel) shape_panel->set_size(width);
    if (arrow_panel) arrow_panel->set_size(width);
    if (number_panel) number_panel->set_size(width);
    if (mosaic_panel) mosaic_panel->set_size(width);
}

void DrawingPanelHost::set_opacity(int opacity_255) {
    if (paint_panel) paint_panel->set_opacity(opacity_255);
    if (shape_panel) shape_panel->set_opacity(opacity_255);
    if (arrow_panel) arrow_panel->set_opacity(opacity_255);
    if (number_panel) number_panel->set_opacity(opacity_255);
}

void DrawingPanelHost::set_number_next_value(int value) {
    if (number_panel) number_panel->set_next_number(value);
}

void DrawingPanelHost::show_number_extras(const std::optional<QVariantMap> &state) {
    if (!number_panel) return;
    if (state)
        number_panel->set_label_state(state->value("label_font").toString(), state->value("label_size").toInt(), state->value("label_outline").toBool(),
                                      state->value("label_guide").toBool(), state->value("arrow_style").toString());
    if (number_panel->label_section_visible() == state.has_value()) return;
    number_panel->set_label_section_visible(state.has_value());
    if (number_panel->isVisible()) reposition_panel(number_panel);
}

void DrawingPanelHost::show_style(const QString &tool_id, const ToolContext &ctx, QGraphicsScene *scene) {
    if (ctx.color.isValid()) set_current_color(ctx.color);
    set_stroke_width(static_cast<int>(python_round(ctx.stroke_width)));
    set_opacity(static_cast<int>(python_round(ctx.opacity * 255)));
    if (tool_id == "number" && scene) set_number_next_value(NumberTool::get_next_number(scene));
}

void DrawingPanelHost::refill_panel_from_settings(const QString &tool_id) {
    ensure_panel_for_tool(tool_id);
    auto *manager = get_tool_settings_manager();
    auto *settings = manager ? manager->get_tool_settings(tool_id) : nullptr;
    if (!settings) return;
    if (tool_id == "text") {
        // The text panel has its own complete loader.
        if (text_panel) text_panel->load_from_config();
    } else if (tool_id == "pen" || tool_id == "highlighter") {
        if (paint_panel) {
            paint_panel->set_line_style(settings->get("line_style").toString());
            paint_panel->set_draw_mode(settings->get("draw_mode").toString());
        }
    } else if (tool_id == "rect" || tool_id == "ellipse") {
        if (shape_panel) shape_panel->set_line_style(settings->get("line_style").toString());
    } else if (tool_id == "arrow") {
        if (arrow_panel) {
            arrow_panel->set_arrow_style(settings->get("arrow_style").toString());
            arrow_panel->set_draw_mode(settings->get("draw_mode").toString());
        }
    } else if (tool_id == "number") {
        if (number_panel) number_panel->set_style(settings->get("style").toString());
    } else if (tool_id == "mosaic" && mosaic_panel) {
        mosaic_panel->set_draw_mode(settings->get("draw_mode").toString());
        mosaic_panel->set_style(settings->get("style").toString());
        mosaic_panel->set_block_size(settings->get("block_size"));
    }
}
}

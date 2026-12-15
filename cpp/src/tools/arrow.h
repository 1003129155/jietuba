#pragma once
#include "tools/base.h"
#include "tools/polyline_draft.h"

namespace jietuba {
class ArrowItem;

// Draws one arrow dragged out, or in the polyline mode a PolylineItem placed node by node.
class ArrowTool : public Tool {
public:
    static inline const QString MODE_SINGLE = "single";
    static inline const QString MODE_POLYLINE = "polyline";
    // Shorter drags are discarded.
    static constexpr double MIN_LENGTH = 10;
    QString id() const override { return "arrow"; }
    bool on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) override;
    void on_move(const QPointF &pos, ToolContext &ctx) override;
    void on_release(const QPointF &pos, ToolContext &ctx) override;
    void on_shift_changed(bool held, ToolContext &ctx) override;
    bool is_placing() const override { return draft.placing(); }
    void on_hover(const QPointF &pos, ToolContext &ctx) override;
    bool on_double_click(const QPointF &pos, ToolContext &ctx) override;
    bool on_key(int key, Qt::KeyboardModifiers modifiers, ToolContext &ctx) override;
    bool on_undo(ToolContext &ctx) override;
    void finish_placing(ToolContext &ctx) override { draft.finish(ctx); }
    void on_style_changed(ToolContext &ctx) override { draft.style_changed(ctx); }
    void on_settings_changed(const QVariantMap &settings, ToolContext &ctx) override;
    // Switching tools mid-drag keeps the shape, as releasing would.
    void on_deactivate(ToolContext &ctx) override;
    bool drawing = false;
    QPointF start_pos;
    ArrowItem *current_item = nullptr;
    QString arrow_style = "single";
    PolylineDraft draft;
};
}

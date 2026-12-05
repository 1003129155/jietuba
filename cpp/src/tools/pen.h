#pragma once
#include "tools/base.h"

namespace jietuba {
class LineItem;
class StrokeItem;

// Hands a finished stroke to the undo stack. It is already in the scene, so pushing the
// AddItemCommand does not add it again.
void commit_stroke(ToolContext &ctx, StrokeItem *item, FreehandStroke &stroke);

// A LineItem dragged out from the press point, for the line mode of the pen and the highlighter.
// While snap is on, the end keeps to steps of shift_line_angle around the press point; at
// "any angle" snapping changes nothing.
class LineDraft {
public:
    static constexpr double MIN_LENGTH = 10;
    void begin(const QPointF &pos, const QPen &pen, bool is_highlighter, ToolContext &ctx);
    void move(const QPointF &pos, bool snap);
    // Applies snap to where the cursor already is.
    void set_snap(bool snap);
    // Keeps the line and selects it, or drops one shorter than MIN_LENGTH.
    void finish(ToolContext &ctx);
    bool active() const { return item_ != nullptr; }
    LineItem *item() const { return item_; }
private:
    LineItem *item_ = nullptr;
    QPointF cursor_;
    int snap_step_ = 0;
};

// Freehand pen; holding Shift at any point draws a straight line from there (see shift_line_angle).
// Line mode draws a LineItem instead.
class PenTool : public Tool {
public:
    static inline const QString MODE_FREEHAND = "freehand";
    static inline const QString MODE_LINE = "line";
    QString id() const override { return "pen"; }
    bool on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) override;
    void on_move(const QPointF &pos, ToolContext &ctx) override;
    void on_release(const QPointF &pos, ToolContext &ctx) override;
    void on_shift_changed(bool held, ToolContext &ctx) override;
    // Switching tools mid-stroke keeps the stroke.
    void on_deactivate(ToolContext &ctx) override;
    bool drawing = false;
    StrokeItem *current_item = nullptr;
    std::optional<FreehandStroke> stroke;
    LineDraft line;
    QString line_style = "solid";
    QString draw_mode = MODE_FREEHAND;
private:
    void finish(ToolContext &ctx);
};
}

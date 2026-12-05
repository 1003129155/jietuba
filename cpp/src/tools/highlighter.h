#pragma once
#include "tools/base.h"
#include "tools/pen.h"

namespace jietuba {
class RectItem;
class StrokeItem;

// Translucent pen three times wider, a LineItem in line mode, or a filled rectangle in rect mode.
// Holding Shift in a freehand stroke draws a straight line like the pen.
class HighlighterTool : public Tool {
public:
    static inline const QString MODE_FREEHAND = "freehand";
    static inline const QString MODE_LINE = "line";
    static inline const QString MODE_RECT = "rect";
    static constexpr double MIN_SIZE = 10;
    QString id() const override { return "highlighter"; }
    bool on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) override;
    void on_move(const QPointF &pos, ToolContext &ctx) override;
    void on_release(const QPointF &pos, ToolContext &ctx) override;
    void on_shift_changed(bool held, ToolContext &ctx) override;
    // Switching tools mid-drag keeps the stroke or box, as releasing would.
    void on_deactivate(ToolContext &ctx) override;
    bool drawing = false;
    StrokeItem *current_item = nullptr;
    RectItem *rect_item = nullptr;
    std::optional<QPointF> start_pos;  // rect mode
    QPointF rect_end;  // rect mode: where the drag is now
    std::optional<FreehandStroke> stroke;  // freehand mode
    LineDraft line;  // line mode
    QString draw_mode = MODE_FREEHAND;
private:
    QString load_draw_mode(ToolContext &ctx) const;
    void start_rect_draw(const QPointF &pos, ToolContext &ctx);
    void finish_freehand(ToolContext &ctx);
};
}

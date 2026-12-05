#pragma once
#include "canvas/items/stroke_item.h"

namespace jietuba {
// A straight pen or highlighter line between two points. It draws as a stroke and is edited
// by dragging its end points.
class LineItem : public StrokeItem {
public:
    LineItem(const QPointF &start, const QPointF &end, const QPen &pen, bool is_highlighter = false);
    QPointF start_pos, end_pos;
    void set_positions(const QPointF &start, const QPointF &end);
    bool shows_selection_frame() const override { return true; }
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget = nullptr) override;
};
}

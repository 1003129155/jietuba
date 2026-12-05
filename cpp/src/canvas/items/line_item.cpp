#include "canvas/items/line_item.h"
#include <QPainter>

namespace jietuba {
namespace {
QPainterPath line_path(const QPointF &start, const QPointF &end) {
    QPainterPath path(start);
    path.lineTo(end);
    return path;
}
}

LineItem::LineItem(const QPointF &start, const QPointF &end, const QPen &pen, bool highlighter)
    : StrokeItem(line_path(start, end), pen, highlighter), start_pos(start), end_pos(end) {}

void LineItem::set_positions(const QPointF &start, const QPointF &end) {
    start_pos = start;
    end_pos = end;
    setPath(line_path(start, end));
}

void LineItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) {
    // The hover mark is drawn plainly, not blended like a highlighter line.
    painter->save();
    StrokeItem::paint(painter, option, widget);
    painter->restore();
    // Under the mouse: one dashed line along the axis. Selected, the two handles mark it; a solid
    // line there would hide a thin line and the colour being edited.
    if (selection_frame_style() != Qt::DashLine) return;
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(*selection_frame_pen());
    painter->drawPath(path());
}
}

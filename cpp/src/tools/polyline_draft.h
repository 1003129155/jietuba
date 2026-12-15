#pragma once
#include "tools/base.h"

namespace jietuba {
class PolylineItem;

// A PolylineItem placed node by node, for the polyline mode of the arrow tool.
//
// A press starts it. Releasing near the press point keeps that point as the first node and goes on
// placing: each click adds a node, a double click, a click on the last node, a right click, Enter
// or Esc ends it. Dragging away from the press and releasing makes one segment instead. The last
// point of the item is the live end that follows the cursor; it is dropped when the line is kept.
class PolylineDraft {
public:
    static constexpr double MIN_LENGTH = 10;
    // A drag starts this far from the press; a click this close to the last node ends the line.
    static constexpr double SAME_SPOT = 4;
    bool active() const { return item_ != nullptr; }
    // Nodes are being placed click by click: the gesture stays open between presses.
    bool placing() const { return state_ == State::Placing; }
    // False refuses the press.
    bool press(const QPointF &pos, Qt::MouseButton button, const QPen &pen, const QString &style, ToolContext &ctx);
    void move(const QPointF &pos);
    void release(const QPointF &pos, ToolContext &ctx);
    // Whether the double click ended a line being placed. One on a line that is only its start
    // drops it and is not used.
    bool double_click(ToolContext &ctx);
    // Whether the key was used.
    bool key(int key, ToolContext &ctx);
    // Takes back the last node; taking back the start drops the line. Whether there was a line.
    bool undo(ToolContext &ctx);
    void set_style(const QString &style);
    // Applies the Shift state to where the cursor already is.
    void set_snap(bool snap);
    // Keeps the line and selects it, or drops one that is too short.
    void finish(ToolContext &ctx);
    void style_changed(ToolContext &ctx);
    PolylineItem *item() const { return item_; }
private:
    enum class State { Idle, Held, Dragging, Placing };
    QPointF live_end() const;
    void refresh();
    void cancel(ToolContext &ctx);
    PolylineItem *item_ = nullptr;
    State state_ = State::Idle;
    // The placed nodes; the item shows them plus the live end.
    QList<QPointF> nodes_;
    QPointF cursor_;
    bool snap_ = false;
    int snap_step_ = 0;
};
}

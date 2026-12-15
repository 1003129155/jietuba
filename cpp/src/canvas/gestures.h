#pragma once
// Mouse gestures the view owns end to end, each with its phases in one class.
// Plain ItemIsMovable drags stay with Qt; these are the ones it cannot handle.
// Both item drags take over undo: one snapshot on entry, and on release
// SmartEditController.finalize_move_edit pushes a single EditItemCommand
// (none if nothing moved).
#include "canvas/items/item_reference.h"
#include <QPoint>
#include <QPointF>
#include <optional>

class QGraphicsTextItem;
class QMouseEvent;

namespace jietuba {
class CanvasView;

// Dragging out the capture selection before it is confirmed. A press only
// counts as a drag past DRAG_THRESHOLD, so a click does not collapse the selection.
class SelectionDrag {
public:
    static constexpr double DRAG_THRESHOLD = 10;
    explicit SelectionDrag(CanvasView *view) : view_(view) {}
    void begin(const QPointF &scene_pos);
    void perform(const QPointF &scene_pos);
    void end();
    bool active = false;
    bool dragging = false;
    QPointF start_pos;
private:
    CanvasView *view_;
};

// One stroke of the current tool; what it produces is entirely up to the tool.
class DrawingStroke {
public:
    explicit DrawingStroke(CanvasView *view) : view_(view) {}
    void begin(const QPointF &scene_pos, Qt::MouseButton button);
    void perform(const QPointF &scene_pos);
    void end(const QPointF &scene_pos);
    bool active = false;
private:
    CanvasView *view_;
};

// Text being edited moves only by its border; the inside belongs to the caret.
class TextEdgeDrag {
public:
    explicit TextEdgeDrag(CanvasView *view) : view_(view) {}
    // The edge test is the item's own (TextItem::is_on_edge), in local coordinates.
    static bool is_point_on_edge(QGraphicsTextItem *item, const QPointF &scene_pos);
    void set_cursor(bool active);
    void update_hover(const QPointF &scene_pos);
    void begin(QGraphicsTextItem *item, const QPointF &scene_pos);
    void perform(const QPointF &scene_pos);
    // Settles undo first; finalize_move_edit skips a press without movement.
    void end();
    // Cancels without settling undo (edit ended, scene cleared).
    void reset();
    bool active = false;
    QGraphicsTextItem *item = nullptr;
    QGraphicsTextItem *hover_item = nullptr;
private:
    void clear();
    CanvasView *view_;
    std::optional<QPointF> last_scene_pos_;
    bool cursor_active_ = false;
};

// Clicking selected text enters editing on release, not press, because the
// press may start a drag; moving past the tolerance cancels it.
class PendingTextEdit {
public:
    static constexpr int MOVE_TOLERANCE = 5;
    explicit PendingTextEdit(CanvasView *view) : view_(view) {}
    void arm(QMouseEvent *event, const QPointF &scene_pos);
    void track(QMouseEvent *event);
    void settle(QMouseEvent *event, const QPointF &scene_pos);
    void clear();
    QGraphicsTextItem *item = nullptr;
private:
    CanvasView *view_;
    std::optional<QPoint> press_pos_;
    bool moved_ = false;
};

// An item drag the view owns when the controller deliberately selected an item
// below the topmost one (Qt would send the moves to the top item).
class ManualItemDrag {
public:
    explicit ManualItemDrag(CanvasView *view) : view_(view) {}
    void begin(const QPointF &scene_pos);
    // Moves by the step since the last position, not since the gesture start,
    // so crossing the drag threshold does not make the item jump.
    void perform(QMouseEvent *event, const QPointF &scene_pos);
    void finish(bool commit);
    bool active = false;
private:
    CanvasView *view_;
    std::optional<QPointF> last_scene_pos_;
};

// Alt + drag on an annotation drags out a copy and leaves the annotation in place. The copy is made
// once the press moves past the drag threshold and becomes one undo step on release. A selected
// annotation hands its selection to the copy; otherwise the selection stays as it was.
class ItemCopyDrag {
public:
    explicit ItemCopyDrag(CanvasView *view) : view_(view) {}
    // Takes an Alt + left press over an annotation; false leaves the press to the other gestures.
    bool begin(QMouseEvent *event, const QPointF &scene_pos);
    void perform(const QPointF &scene_pos);
    // Records the copy, if one was made, as one undo step.
    void finish();
    // Esc: the copy goes and the rest of the press does nothing.
    void cancel();
    QGraphicsItem *copy() const { return copy_.get(); }
    bool active = false;
private:
    QGraphicsItem *make_copy(QGraphicsItem *source);
    void remove_copy();
    CanvasView *view_;
    TrackedPointer source_, copy_;
    QPointF press_pos_, last_pos_;
    bool source_selected_ = false, cancelled_ = false;
    // The next number before the copy, which a copied number leaves as it was.
    int next_number_ = 1;
};
}

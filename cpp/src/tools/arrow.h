#pragma once
#include "canvas/items/item_reference.h"
#include "tools/base.h"
#include <QPolygonF>

namespace jietuba {
class ArrowItem;

class ArrowTool : public Tool {
public:
    static constexpr double MIN_LENGTH = 10;
    QString id() const override { return "arrow"; }
    bool on_press(const QPointF &pos, Qt::MouseButton button, ToolContext &ctx) override;
    void on_move(const QPointF &pos, ToolContext &ctx) override;
    void on_release(const QPointF &pos, ToolContext &ctx) override;
    void on_shift_changed(bool held, ToolContext &ctx) override;
    void on_deactivate(ToolContext &ctx) override;
    bool pending() const { return points_.has_value() && current_item_; }
    bool preview(const QPointF &pos, bool snap);
    void add_point(const QPointF &pos, bool snap);
    void undo_point();
    void cancel();
    void finish(ToolContext &ctx);
private:
    QPointF start_pos;
    TrackedPointer current_item_;
    // 首次单击后才进入折线模式。只记录起点之后已点下的点，不含鼠标预览。
    std::optional<QPolygonF> points_;
    QPointF cursor_;
    int snap_step_ = 0;
    bool dragged_ = false;
};
}

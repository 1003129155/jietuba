#pragma once
#include "canvas/items/arrow_styled_item.h"
#include <array>
#include <optional>

namespace jietuba {
class ArrowItem : public ArrowStyledItem {
public:
    AnnotationKind annotation_kind() const override { return AnnotationKind::Arrow; }
    ArrowItem(const QPointF &start, const QPointF &end, const QPen &, const QString &style = "single");
    QPointF start_pos, end_pos, _control_pos;
    bool _control_modified = false;
    // Points a quarter and three quarters along the curve; stored once either is dragged,
    // after which the curve runs through all five points and can bend both ways.
    std::optional<std::array<QPointF, 2>> _bend_points;
    QPointF control_pos() const;
    void set_control_pos(std::optional<QPointF>);
    void set_positions(const QPointF &, const QPointF &);
    void set_control_point(const QPointF &);
    void reset_control_point();
    QPointF get_control_point() const { return control_pos(); }
    bool is_curved() const { return _control_modified; }
    // The stored bend points, or where they lie on the current single bend.
    std::array<QPointF, 2> bend_points() const;
    bool has_bend_points() const { return _bend_points.has_value(); }
    void set_bend_point(int index, const QPointF &);
    void set_bend_points(const std::optional<std::array<QPointF, 2>> &);
    void update_geometry() override;
private:
    struct Frame { QPointF start, end, mid, u_start, u_end; qreal length; };
    std::optional<Frame> frame() const;
};
}

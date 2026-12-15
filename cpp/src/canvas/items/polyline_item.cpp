#include "canvas/items/polyline_item.h"
#include "canvas/items/arrow_shape.h"
#include <QPainter>
#include <algorithm>

namespace jietuba {
PolylineItem::PolylineItem(QList<QPointF> points, const QPen &pen, const QString &style)
    : ArrowStyledItem(pen, style), points_(std::move(points)) {
    update_geometry();
}

void PolylineItem::set_points(QList<QPointF> points) { points_ = std::move(points); update_geometry(); }

void PolylineItem::set_point(qsizetype index, const QPointF &point) {
    if (index < 0 || index >= points_.size()) return;
    points_[index] = point;
    update_geometry();
}

void PolylineItem::insert_point(qsizetype index, const QPointF &point) {
    points_.insert(std::clamp<qsizetype>(index, 0, points_.size()), point);
    update_geometry();
}

void PolylineItem::remove_point(qsizetype index) {
    if (points_.size() < 3 || index < 0 || index >= points_.size()) return;
    points_.removeAt(index);
    update_geometry();
}

void PolylineItem::update_geometry() {
    QPainterPath filled;
    const auto outline = arrow_shape::polyline_path(points_, _arrow_style, base_width, &filled);
    if (filled.isEmpty()) hit_path_.reset();
    else hit_path_ = filled;
    setPath(outline);
}

void PolylineItem::write_geometry(QVariantMap &state) const {
    QVariantList list;
    for (const auto &point : points_) list.append(point);
    state.insert("points", list);
}

bool PolylineItem::read_geometry(const QVariantMap &state) {
    const auto list = state.value("points").toList();
    if (list.size() < 2) return false;
    QList<QPointF> points;
    for (const auto &value : list) {
        if (value.metaType().id() != QMetaType::QPointF) return false;
        points.append(value.toPointF());
    }
    set_points(std::move(points));
    return true;
}

void PolylineItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) {
    paint_fill(painter);
    // Under the mouse: one dashed line through the points. Selected, the handles mark it; a solid
    // frame there would hide the colour being edited.
    if (selection_frame_style() != Qt::DashLine || points_.size() < 2) return;
    QPainterPath axis(points_.front());
    for (qsizetype i = 1; i < points_.size(); ++i) axis.lineTo(points_[i]);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(*selection_frame_pen());
    painter->drawPath(axis);
}
}

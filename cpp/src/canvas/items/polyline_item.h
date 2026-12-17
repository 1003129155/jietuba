#pragma once
#include "canvas/items/arrow_styled_item.h"
#include <QList>

namespace jietuba {
// An arrow-styled line through any number of points, with heads at its two ends. It draws as one
// filled outline and is edited by dragging its points.
class PolylineItem : public ArrowStyledItem {
public:
    PolylineItem(QList<QPointF> points, const QPen &pen, const QString &style = "single");
    AnnotationKind annotation_kind() const override { return AnnotationKind::Polyline; }
    const QList<QPointF> &points() const { return points_; }
    void set_points(QList<QPointF>);
    void set_point(qsizetype index, const QPointF &);
    void insert_point(qsizetype index, const QPointF &);
    // Keeps at least two points: with fewer than three left, nothing is removed.
    void remove_point(qsizetype index);
    void update_geometry() override;
    void write_geometry(QVariantMap &) const override;
    bool read_geometry(const QVariantMap &) override;
    bool shows_selection_frame() const override { return true; }
    void paint(QPainter *, const QStyleOptionGraphicsItem *, QWidget * = nullptr) override;
private:
    QList<QPointF> points_;
};
}

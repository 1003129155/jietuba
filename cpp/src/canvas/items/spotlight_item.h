#pragma once
#include "canvas/items/drawing_items.h"

namespace jietuba {
// One translucent black curtain for the whole scene, or for each layer of a layered
// canvas, with every spotlight of its own cut out of it, so overlapping spotlights do not darken each other. Holes are
// looked up at paint time; Qt repaints the curtain wherever a hole repaints.
// Vector paths rather than a full-screen bitmap keep 4K scenes cheap.
class SpotlightCurtain : public QGraphicsItem {
public:
    // Above mosaic (5) so it is darkened too; below highlighter (10) and annotations (20).
    static constexpr qreal Z_VALUE = 6;
    static constexpr qreal DEFAULT_DARKNESS = .7;
    SpotlightCurtain();
    static SpotlightCurtain *find(QGraphicsScene *scene, quint64 layer = 0);
    // Created on first use, so capture and pin scenes need no wiring.
    static SpotlightCurtain *of(QGraphicsScene *scene, quint64 layer = 0);
    // Call before the scene rect, which the curtain fills, changes.
    void prepare_scene_rect_change() { prepareGeometryChange(); }
    QRectF boundingRect() const override;
    void paint(QPainter *, const QStyleOptionGraphicsItem *, QWidget * = nullptr) override;
};

// One hole. Moving, resizing, undo, erasing and pin cloning all behave like a
// rectangle, so it is a RectItem with no pen and no brush; the whole hole is
// the hit area, like highlighter rectangles and mosaic boxes.
class SpotlightItem : public RectItem {
public:
    explicit SpotlightItem(const QRectF &rect, qreal corner_radius = 0);
    AnnotationKind annotation_kind() const override { return AnnotationKind::Spotlight; }
    QPainterPath shape() const override;
    // The hole in scene coordinates, following rotation or scaling.
    QPainterPath hole_path() const;
    // Opacity is the darkness of the shared curtain; holes have no stroke width.
    bool set_visual_opacity(qreal opacity) override;
    std::optional<qreal> get_visual_opacity() const override;
    // Sets the curtain's darkness once, when the hole first enters a scene.
    void set_darkness_on_entry(qreal darkness) { darkness_on_entry_ = darkness; }
    std::optional<qreal> get_stroke_width() const override { return std::nullopt; }
    void set_stroke_width(qreal) override {}
    bool scale_stroke_width(qreal) override { return false; }
    bool set_color(const QColor &) override { return false; }
    bool set_line_style(const QString &) override { return false; }
    std::optional<QColor> get_color() const override { return std::nullopt; }
    std::optional<QString> get_line_style() const override { return std::nullopt; }
protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
private:
    std::optional<qreal> darkness_on_entry_;
    // The curtain's darkness when the hole last left a scene. A layered canvas drops the curtain of a
    // removed layer; undo brings the hole back to a new one.
    std::optional<qreal> darkness_left_;
};
}

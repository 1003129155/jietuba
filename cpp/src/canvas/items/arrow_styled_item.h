#pragma once
#include "canvas/items/arrow_shape.h"
#include "canvas/items/drawing_items.h"
#include <QStringList>

namespace jietuba {
// What the arrow tool's items share: colour, width, one of the arrow styles, the body they paint and
// click on. A subclass supplies the body from its own geometry; path() is the whole body.
class ArrowStyledItem : public QGraphicsPathItem, public DrawingItemMixin {
public:
    static constexpr qreal CLICK_MARGIN = 4;
    static inline const QString STYLE_SINGLE = "single";
    static inline const QString STYLE_DOUBLE = "double";
    static inline const QString STYLE_HOLLOW = "hollow";
    static inline const QString STYLE_PLAIN = "plain";
    static inline const QString STYLE_LINE = "line";
    static inline const QString STYLE_LINE_DOUBLE = "line_double";
    static inline const QString STYLE_TRIANGLE = "triangle";
    static inline const QString STYLE_TRIANGLE_DOUBLE = "triangle_double";
    static inline const QString STYLE_BAR = "bar";
    static inline const QString STYLE_BAR_ARROW = "bar_arrow";
    static const QStringList STYLES;
    static QString normalize_style(const QString &);
    qreal base_width;
    QColor color;
    QString _arrow_style;
    const arrow_shape::Body &body() const { return body_; }
    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    QString arrow_style() const { return _arrow_style; }
    void set_arrow_style(const QString &);
    // Rebuilds the body from the item's geometry, style and width.
    virtual void update_geometry() = 0;
    void paint(QPainter *, const QStyleOptionGraphicsItem *, QWidget * = nullptr) override;
    void set_stroke_width(qreal) override;
    bool scale_stroke_width(qreal) override;
    bool set_visual_opacity(qreal) override;
    std::optional<qreal> get_stroke_width() const override { return base_width; }
    std::optional<qreal> get_visual_opacity() const override;
    bool set_color(const QColor &) override;
    std::optional<QColor> get_color() const override { return color; }
protected:
    ArrowStyledItem(const QPen &, const QString &style);
    void set_body(arrow_shape::Body);
    // The body in the item's colour, without a selection frame.
    void paint_fill(QPainter *);
    void hoverEnterEvent(QGraphicsSceneHoverEvent *e) override { hover_enter(e); }
    void hoverMoveEvent(QGraphicsSceneHoverEvent *e) override { hover_move(e); }
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *e) override { hover_leave(e); }
private:
    arrow_shape::Body body_;
    mutable std::optional<QPainterPath> shape_cache_;
};
}

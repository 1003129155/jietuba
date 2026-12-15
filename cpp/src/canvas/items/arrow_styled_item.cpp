#include "canvas/items/arrow_styled_item.h"
#include "canvas/items/arrow_shape.h"
#include <QPainter>
#include <QPainterPathStroker>
#include <algorithm>

namespace jietuba {
const QStringList ArrowStyledItem::STYLES = [] {
    QStringList names;
    for (const auto &style : arrow_shape::STYLE_TABLE) names.append(QLatin1String(style.name));
    return names;
}();
QString ArrowStyledItem::normalize_style(const QString &value) { return STYLES.contains(value) ? value : QString("single"); }
ArrowStyledItem::ArrowStyledItem(const QPen &pen, const QString &style)
    : DrawingItemMixin(this), base_width(pen.width()), color(pen.color()), _arrow_style(normalize_style(style)) {
    setPen(QPen(Qt::NoPen)); setBrush(pen.color()); setZValue(20);
}
void ArrowStyledItem::setPath(const QPainterPath &path) { QGraphicsPathItem::setPath(path); shape_cache_.reset(); }
QRectF ArrowStyledItem::boundingRect() const { return path().boundingRect().adjusted(-CLICK_MARGIN, -CLICK_MARGIN, CLICK_MARGIN, CLICK_MARGIN); }
QPainterPath ArrowStyledItem::shape() const {
    if (shape_cache_) return *shape_cache_;
    const auto path = hit_path_.value_or(this->path()); if (path.isEmpty()) return path;
    QPainterPathStroker stroker; stroker.setWidth(CLICK_MARGIN * 2); stroker.setCapStyle(Qt::RoundCap); stroker.setJoinStyle(Qt::RoundJoin);
    shape_cache_ = path.united(stroker.createStroke(path)); return *shape_cache_;
}
void ArrowStyledItem::set_arrow_style(const QString &value) { if (STYLES.contains(value)) { _arrow_style = value; update_geometry(); } }
void ArrowStyledItem::paint_fill(QPainter *p) {
    p->setRenderHint(QPainter::Antialiasing); p->setPen(Qt::NoPen); p->setBrush(color); p->drawPath(path());
}
void ArrowStyledItem::paint(QPainter *p, const QStyleOptionGraphicsItem *, QWidget *) {
    paint_fill(p);
    if (auto selection = selection_frame_pen()) {
        selection->setCapStyle(Qt::RoundCap); selection->setJoinStyle(Qt::RoundJoin);
        p->setBrush(Qt::NoBrush); p->setPen(*selection); p->drawPath(path());
    }
}
void ArrowStyledItem::set_stroke_width(qreal width) { base_width = std::max(1., width); update_geometry(); update(); }
bool ArrowStyledItem::scale_stroke_width(qreal scale) { base_width = std::max(1., base_width * scale); update_geometry(); update(); return true; }
bool ArrowStyledItem::set_visual_opacity(qreal opacity) { color.setAlphaF(std::max(0., std::min(1., opacity))); setOpacity(1.); update(); return true; }
std::optional<qreal> ArrowStyledItem::get_visual_opacity() const { const auto direct = std::max(0., std::min(1., opacity())); return direct < .999 ? direct : color.alphaF(); }
}

#include "pin/pin_border_overlay.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
constexpr int CHECKED_CORNER = 22;
}

void paint_checked_corner(QPainter *painter, const QRectF &frame, double radius, double size, const QColor &color) {
    QPainterPath outline, corner;
    outline.addRoundedRect(frame, radius, radius);
    corner.moveTo(frame.right(), frame.bottom() - size);
    corner.lineTo(frame.right(), frame.bottom());
    corner.lineTo(frame.right() - size, frame.bottom());
    corner.closeSubpath();
    painter->fillPath(corner.intersected(outline), color);
    // The check sits on the triangle's centroid.
    const QPointF c(frame.right() - size / 3, frame.bottom() - size / 3);
    const double s = size / 7;
    const QPointF check[] = {c + QPointF(-s, 0), c + QPointF(-s / 3, s * 0.7), c + QPointF(s, -s * 0.7)};
    painter->setPen(QPen(Qt::white, size * 0.075, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPolyline(check, 3);
}

PinBorderOverlay::PinBorderOverlay(QWidget *parent, double corner_radius, const QColor &border_color)
    : QWidget(parent), corner_radius(corner_radius), border_color(border_color) {
    // Transparent, mouse events pass through, never focused.
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_TranslucentBackground);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::NoFocus);
}

void PinBorderOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen(border_color, 3);
    pen.setCosmetic(true);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const auto r = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    painter.drawRoundedRect(r, corner_radius, corner_radius);
    // At most half of a small pin.
    if (checked) paint_checked_corner(&painter, rect(), corner_radius, std::min(double(scaled(CHECKED_CORNER)), std::min(width(), height()) / 2.0), get_theme().theme_color());
    painter.end();
}

void PinBorderOverlay::set_corner_radius(double radius) {
    corner_radius = radius;
    update();
}

void PinBorderOverlay::set_checked(bool value) {
    if (value == checked) return;
    checked = value;
    update();
}

void PinBorderOverlay::set_border_color(const QColor &color) {
    if (color == border_color) return;
    border_color = color;
    // The 3px stroke plus antialiasing; at a corner the arc bends in by up to 0.3 of the radius.
    const int inset = 4 + static_cast<int>(std::ceil(corner_radius * 0.3));
    update(QRegion(rect()).subtracted(QRegion(rect().adjusted(inset, inset, -inset, -inset))));
}
}

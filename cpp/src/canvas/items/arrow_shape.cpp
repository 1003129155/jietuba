#include "canvas/items/arrow_shape.h"
#include <QColor>
#include <QPainter>
#include <QPen>
#include <QTransform>
#include <algorithm>
#include <numeric>
#include <cmath>

namespace jietuba::arrow_shape {
namespace {
constexpr qreal PI = 3.14159265358979323846;
// An open head's arms spread this far from the shaft; head corners are rounded by CORNER_RATIO of the line width.
constexpr qreal OPEN_HEAD_ANGLE = 30. * (PI / 180.), CORNER_RATIO = .25;
// How far into a triangle and a swept head the shaft runs, as a share of the head's length; a bar's triangle is
// BAR_SOLID_SCALE of a plain one.
constexpr qreal SOLID_TRIM = .75, SWEPT_TRIM = .92, BAR_SOLID_SCALE = .8;
// Arcs become chords no further than this from the true curve.
constexpr qreal ARC_TOLERANCE = .05;
// The most outline_of grows a piece by before uniting them, in pixels. A piece thinner than SLIVER on average adds
// nothing visible, and the boolean union drops whole pieces around such slivers.
constexpr qreal OUTLINE_GROWTH = 2e-3, SLIVER = .01;

qreal dot(const QPointF &a, const QPointF &b) { return a.x() * b.x() + a.y() * b.y(); }
qreal cross(const QPointF &a, const QPointF &b) { return a.x() * b.y() - a.y() * b.x(); }
qreal norm(const QPointF &a) { return std::hypot(a.x(), a.y()); }
qreal angle_of(const QPointF &v) { return std::atan2(v.y(), v.x()); }
// The signed turn from direction a to direction b, in (-pi, pi].
qreal turn(const QPointF &a, const QPointF &b) { return std::atan2(cross(a, b), dot(a, b)); }

int arc_steps(qreal radius, qreal sweep) {
    if (radius <= ARC_TOLERANCE) return 1;
    return std::max(2, static_cast<int>(std::ceil(std::abs(sweep) / (2 * std::acos(1 - ARC_TOLERANCE / radius)))));
}
// Points on a circle from angle from through sweep, both ends included.
void add_arc(QPolygonF &out, const QPointF &center, qreal radius, qreal from, qreal sweep) {
    const auto steps = arc_steps(radius, sweep);
    for (int k = 0; k <= steps; ++k) {
        const auto a = from + sweep * k / steps;
        out << center + QPointF(std::cos(a), std::sin(a)) * radius;
    }
}
// An arc from direction from to direction to that passes direction via.
void add_arc_via(QPolygonF &out, const QPointF &center, qreal radius, const QPointF &from, const QPointF &via, const QPointF &to) {
    add_arc(out, center, radius, angle_of(from), turn(from, via) + turn(via, to));
}

qreal signed_area(const QPolygonF &poly) {
    qreal sum = 0;
    for (qsizetype i = 0; i < poly.size(); ++i) sum += cross(poly[i], poly[(i + 1) % poly.size()]);
    return sum / 2;
}
qreal path_sign(const QPainterPath &path) {
    qreal sum = 0;
    for (const auto &poly : path.toSubpathPolygons()) sum += signed_area(poly);
    return sum;
}
QPainterPath oriented(const QPainterPath &piece, qreal sign) { return path_sign(piece) * sign >= 0 ? piece : piece.toReversed(); }
QPainterPath loop_path(const QPolygonF &poly) {
    QPainterPath path;
    path.addPolygon(poly);
    path.closeSubpath();
    return path;
}

// Corners rounded by tangent arcs of the given radii; an edge gives at most half its length to each corner. A rounded
// corner is first pushed out along its bisector by what its arc cuts off, so tips and barbs keep their reach.
QPolygonF rounded(const std::vector<QPointF> &corners, const std::vector<qreal> &radius) {
    const auto n = corners.size();
    const auto opening = [](const QPointF &p, const QPointF &a, const QPointF &b, QPointF &d1, QPointF &d2, qreal &la, qreal &lb) {
        la = norm(a - p); lb = norm(b - p);
        if (la < 1e-9 || lb < 1e-9) return -1.;
        d1 = (a - p) / la; d2 = (b - p) / lb;
        return std::acos(std::clamp(dot(d1, d2), -1., 1.));
    };
    auto pushed = corners;
    for (size_t i = 0; i < n; ++i) {
        if (radius[i] <= 0) continue;
        QPointF d1, d2; qreal la, lb;
        const auto theta = opening(corners[i], corners[(i + n - 1) % n], corners[(i + 1) % n], d1, d2, la, lb);
        if (theta < 0 || theta > PI - 1e-3 || norm(d1 + d2) < 1e-9) continue;
        pushed[i] = corners[i] - (d1 + d2) / norm(d1 + d2) * (radius[i] / std::sin(theta / 2) - radius[i]);
    }
    QPolygonF out;
    for (size_t i = 0; i < n; ++i) {
        const auto p = pushed[i];
        QPointF d1, d2; qreal la, lb;
        const auto theta = radius[i] > 0 ? opening(p, pushed[(i + n - 1) % n], pushed[(i + 1) % n], d1, d2, la, lb) : -1.;
        if (theta < 0 || theta > PI - 1e-3) { out << p; continue; }
        const auto cut = std::min(radius[i] / std::tan(theta / 2), .5 * std::min(la, lb));
        const auto r = cut * std::tan(theta / 2);
        const auto center = p + (d1 + d2) / norm(d1 + d2) * (r / std::sin(theta / 2));
        add_arc_via(out, center, r, p + d1 * cut - center, p - center, p + d2 * cut - center);
    }
    return out;
}

QPolygonF solid_outline(const QPointF &tip, const QPointF &out, qreal length, qreal half, qreal corner) {
    const auto p = perp(out), base = tip - out * length;
    return rounded({base, base + p * half, tip, base - p * half}, {0, corner, corner, corner});
}
QPolygonF swept_outline(const QPointF &tip, const QPointF &out, const Metrics &m) {
    const auto p = perp(out), neck = tip - out * m.sweep_len, barb = tip - out * m.sweep_depth;
    return rounded({neck, neck + p * m.sweep_neck_half, barb + p * m.swept_half, tip, barb - p * m.swept_half, neck - p * m.sweep_neck_half},
        {0, 0, m.corner, m.corner, m.corner, 0});
}
// A bar across the tip with round ends, from the middle of its back face.
QPolygonF bar_outline(const QPointF &tip, const QPointF &out, qreal half, qreal thickness) {
    const auto p = perp(out);
    const auto t = thickness / 2;
    const auto reach = std::max(half - t, 0.);
    QPolygonF poly{tip - out * t};
    add_arc_via(poly, tip + p * reach, t, -out, p, out);
    add_arc_via(poly, tip - p * reach, t, out, -p, -out);
    return poly;
}
QPolygonF capsule(const QPointF &a, const QPointF &b, qreal radius) {
    const auto along = unit(b - a, QPointF(1, 0)).value_or(QPointF(1, 0)), side = perp(along);
    QPolygonF poly;
    add_arc_via(poly, b, radius, side, along, -side);
    add_arc_via(poly, a, radius, -side, -along, side);
    return poly;
}
// Two arms as wide as the shaft with round ends, meeting round the tip. Joined into one outline from the notch
// where their inner edges meet; arms too short to reach it stay two outlines.
HeadShape open_head(const QPointF &tip, const QPointF &out, qreal arm_len, qreal shaft_w) {
    const auto p = perp(out), back = -out;
    const auto radius = shaft_w / 2, sn = std::sin(OPEN_HEAD_ANGLE), cs = std::cos(OPEN_HEAD_ANGLE);
    const auto center = tip - out * radius;
    const auto arm_plus = back * cs + p * sn, arm_minus = back * cs - p * sn;
    const auto out_plus = out * sn + p * cs, out_minus = out * sn - p * cs;
    const auto end_plus = center + arm_plus * arm_len, end_minus = center + arm_minus * arm_len;
    HeadShape shape;
    if (arm_len * sn <= radius * cs) {
        shape.parts = {capsule(center, end_plus, radius), capsule(center, end_minus, radius)};
        return shape;
    }
    QPolygonF poly{center + back * (radius / sn)};
    add_arc_via(poly, end_plus, radius, -out_plus, arm_plus, out_plus);
    add_arc_via(poly, center, radius, out_plus, out, out_minus);
    add_arc_via(poly, end_minus, radius, out_minus, arm_minus, -out_minus);
    shape.parts = {poly};
    shape.takes_shaft = true;
    return shape;
}

// ---- Joining a shaft to its heads
// Where the segment p0-p1 crosses the edge a-b, as a share of the way from p0 to p1.
std::optional<qreal> edge_crossing(const QPointF &p0, const QPointF &p1, const QPointF &a, const QPointF &b) {
    const auto d = b - a, r = p1 - p0;
    const auto denom = cross(r, d);
    if (std::abs(denom) < 1e-12) return std::nullopt;
    const auto t = cross(a - p0, d) / denom, along = cross(a - p0, r) / denom;
    if (t < -1e-9 || t > 1 + 1e-9 || along < -1e-9 || along > 1 + 1e-9) return std::nullopt;
    return std::clamp(t, 0., 1.);
}
struct Hit { size_t segment; qreal t; qsizetype edge; };
// Where a side crosses a closed outline: the crossing nearest its end (last) or nearest its start.
std::optional<Hit> crossing(const QPolygonF &side, const QPolygonF &outline, bool last) {
    const auto count = static_cast<size_t>(side.size() - 1);
    for (size_t step = 0; step < count; ++step) {
        const auto i = last ? count - 1 - step : step;
        std::optional<Hit> best;
        for (qsizetype k = 0; k < outline.size(); ++k)
            if (const auto t = edge_crossing(side[i], side[i + 1], outline[k], outline[(k + 1) % outline.size()]))
                if (!best || (last ? *t > best->t : *t < best->t)) best = Hit{i, *t, k};
        if (best) return best;
    }
    return std::nullopt;
}
bool segments_cross(const QPointF &a0, const QPointF &a1, const QPointF &b0, const QPointF &b1) {
    const auto r = a1 - a0, q = b1 - b0;
    const auto den = cross(r, q);
    if (std::abs(den) < 1e-12) return false;
    const auto t = cross(b0 - a0, q) / den, s = cross(b0 - a0, r) / den;
    return t > 1e-9 && t < 1 - 1e-9 && s > 1e-9 && s < 1 - 1e-9;
}
QPolygonF open_ring(QPolygonF poly) {
    if (poly.size() > 1 && poly.front() == poly.back()) poly.removeLast();
    return poly;
}
// Whether two edges of a closed ring cross, other than neighbours at their shared vertex. The edges are swept
// from left to right, so only those overlapping in x are compared.
bool crosses_itself(const QPolygonF &ring) {
    const auto n = ring.size();
    if (n < 4) return false;
    const auto left = [&](qsizetype i) { return std::min(ring[i].x(), ring[(i + 1) % n].x()); };
    std::vector<qsizetype> order(static_cast<size_t>(n));
    std::iota(order.begin(), order.end(), qsizetype{0});
    std::sort(order.begin(), order.end(), [&](qsizetype a, qsizetype b) { return left(a) < left(b); });
    for (size_t k = 0; k < order.size(); ++k) {
        const auto i = order[k];
        const auto &a0 = ring[i], &a1 = ring[(i + 1) % n];
        const auto right = std::max(a0.x(), a1.x()), top = std::min(a0.y(), a1.y()), bottom = std::max(a0.y(), a1.y());
        for (auto m = k + 1; m < order.size() && left(order[m]) <= right; ++m) {
            const auto j = order[m];
            if (std::abs(i - j) == 1 || std::abs(i - j) == n - 1) continue;
            const auto &b0 = ring[j], &b1 = ring[(j + 1) % n];
            if (std::max(b0.y(), b1.y()) < top || std::min(b0.y(), b1.y()) > bottom) continue;
            if (segments_cross(a0, a1, b0, b1)) return true;
        }
    }
    return false;
}
// The smallest convex loop round points.
QPolygonF hull(QPolygonF points) {
    std::sort(points.begin(), points.end(), [](const QPointF &a, const QPointF &b) { return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
    QPolygonF out;
    for (int pass = 0; pass < 2; ++pass) {
        const auto first = out.size();
        for (const auto &q : points) {
            while (out.size() >= first + 2 && cross(out.back() - out[out.size() - 2], q - out.back()) <= 0) out.removeLast();
            out << q;
        }
        out.removeLast();
        std::reverse(points.begin(), points.end());
    }
    return out;
}
bool rings_cross(const QPolygonF &a, const QPolygonF &b) {
    for (qsizetype i = 0; i < a.size(); ++i)
        for (qsizetype j = 0; j < b.size(); ++j)
            if (segments_cross(a[i], a[(i + 1) % a.size()], b[j], b[(j + 1) % b.size()])) return true;
    return false;
}
// Which side of the line a-b q lies on. A point on the line counts as the left, so a path through a vertex
// is counted as crossing once, and one that only touches it an even number of times.
int side_of(const QPointF &a, const QPointF &b, const QPointF &q) { return cross(b - a, q - a) >= 0 ? 1 : -1; }
// How often an open polyline crosses a closed one.
int crossings(const QPolygonF &line, const QPolygonF &ring) {
    const auto box = ring.boundingRect();
    int count = 0;
    for (qsizetype i = 0; i + 1 < line.size(); ++i) {
        const auto &p0 = line[i], &p1 = line[i + 1];
        if (std::max(p0.x(), p1.x()) < box.left() || std::min(p0.x(), p1.x()) > box.right()
            || std::max(p0.y(), p1.y()) < box.top() || std::min(p0.y(), p1.y()) > box.bottom()) continue;
        for (qsizetype k = 0; k < ring.size(); ++k) {
            const auto &q0 = ring[k], &q1 = ring[(k + 1) % ring.size()];
            count += side_of(p0, p1, q0) != side_of(p0, p1, q1) && side_of(q0, q1, p0) != side_of(q0, q1, p1);
        }
    }
    return count;
}
QPolygonF closed(QPolygonF ring) {
    if (!ring.isEmpty()) ring << ring.front();
    return ring;
}
// The vertices of a closed outline from just after edge from to edge to, going round whichever way passes vertex via.
QPolygonF walk(const QPolygonF &ring, qsizetype from, qsizetype to, qsizetype via) {
    const auto n = ring.size();
    QPolygonF out;
    if ((via - from - 1 + n) % n < (to - from + n) % n) {
        for (auto k = from + 1; (k - from - 1 + n) % n < (to - from + n) % n; ++k) out << ring[k % n];
    } else {
        for (auto k = from; (from - k + n) % n < (from - to + n) % n; --k) out << ring[(k + n) % n];
    }
    return out;
}
}

std::optional<QPointF> unit(const QPointF &vec, std::optional<QPointF> fallback) {
    const auto length = std::hypot(vec.x(), vec.y());
    if (length > 1e-6) return QPointF(vec.x() / length, vec.y() / length);
    return fallback ? unit(*fallback) : std::nullopt;
}
QPointF perp(const QPointF &unit) { return {-unit.y(), unit.x()}; }

Metrics metrics(qreal base_width, qreal length, Head head_start, Head head_end) {
    const auto base = std::max(1., base_width);
    Metrics m{};
    m.line_w = std::max(base * .9, 2.);
    m.corner = m.line_w * CORNER_RATIO;
    m.solid_half = std::max(m.line_w * 1.75, 5.);
    m.solid_len = m.solid_half * 2;
    m.arm_len = std::max(m.line_w * 3, 9.);
    m.bar_half = std::max(m.line_w * 1.75, 5.);
    m.swept_half = std::max(base * 2.2, 8.);
    const auto count = [&](auto matches) { return static_cast<int>(matches(head_start)) + static_cast<int>(matches(head_end)); };
    // On a short arrow one head takes at most 45 % of its length, two heads 34 % each (35 % for open heads).
    const auto share = [](int heads, qreal two) { return heads == 1 ? .45 : two; };
    if (const auto solid = count([](Head h) { return h == Head::Solid || h == Head::BarSolid; })) {
        const auto budget = length * share(solid, .34);
        if (m.solid_len > budget) { m.solid_len = budget; m.solid_half = budget / 2; }
    }
    if (const auto swept = count([](Head h) { return h == Head::Swept; })) {
        const auto budget = length * share(swept, .34), reach = m.swept_half * SWEPT_BARB_DEPTH_RATIO;
        if (reach > budget) m.swept_half *= budget / reach;
    }
    if (const auto open = count([](Head h) { return h == Head::Open; })) m.arm_len = std::min(m.arm_len, length * share(open, .35));
    m.sweep_len = m.swept_half * SWEPT_NECK_LEN_RATIO;
    m.sweep_depth = m.swept_half * SWEPT_BARB_DEPTH_RATIO;
    m.sweep_neck_half = m.swept_half * SWEPT_NECK_HALF_RATIO;
    m.neck_w = m.sweep_neck_half * 2;
    m.tail_w = 0;
    m.outline_w = std::max(base * .34, 1.6);
    return m;
}
qreal head_trim(Head kind, const Metrics &m, qreal shaft_w) {
    switch (kind) {
    case Head::Solid: return m.solid_len * SOLID_TRIM;
    case Head::Swept: return m.sweep_len * SWEPT_TRIM;
    case Head::Open: return shaft_w / 2;
    case Head::BarSolid: return m.line_w / 2 + m.solid_len * BAR_SOLID_SCALE * SOLID_TRIM;
    case Head::Bar:
    case Head::None: break;
    }
    return 0;
}
HeadShape head_shape(Head kind, const QPointF &tip, const QPointF &out, const Metrics &m, qreal shaft_w) {
    HeadShape shape;
    switch (kind) {
    case Head::None: return shape;
    case Head::Solid: shape.parts = {solid_outline(tip, out, m.solid_len, m.solid_half, m.corner)}; break;
    case Head::Swept: shape.parts = {swept_outline(tip, out, m)}; break;
    case Head::Open: shape = open_head(tip, out, m.arm_len, shaft_w); break;
    case Head::Bar: shape.parts = {bar_outline(tip, out, m.bar_half, m.line_w)}; break;
    case Head::BarSolid:
        // The triangle's tip touches the back of the bar.
        shape.parts = {solid_outline(tip - out * (m.line_w / 2), out, m.solid_len * BAR_SOLID_SCALE, m.solid_half * BAR_SOLID_SCALE, m.corner),
            bar_outline(tip, out, m.bar_half, m.line_w)};
        break;
    }
    if (kind != Head::Open) shape.takes_shaft = true;
    shape.trim = head_trim(kind, m, shaft_w);
    const auto &first = shape.parts.front();
    for (qsizetype k = 1; k < first.size(); ++k)
        if (dot(first[k], out) > dot(first[shape.tip], out)) shape.tip = k;
    return shape;
}

void paint_body(QPainter *painter, const Body &body, const QColor &color) {
    if (body.fill.isEmpty()) return;
    if (!body.hollow) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(color);
        painter->drawPath(body.fill);
        return;
    }
    // The band is the outline's stroke clipped to the body: no boolean operation, which drops pieces of the band
    // when edges of the body line up.
    painter->save();
    painter->setClipPath(body.fill, Qt::IntersectClip);
    QPen pen(color, body.outline_w * 2);
    pen.setJoinStyle(Qt::MiterJoin);
    pen.setMiterLimit(8);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(body.outline);
    painter->restore();
}

std::optional<QPainterPath> joined_outline(const QPolygonF &up, const QPolygonF &down, const HeadShape &start, const HeadShape &end) {
    if (up.size() < 2 || down.size() < 2) return std::nullopt;
    const auto has = [](const HeadShape &head) { return !head.parts.empty(); };
    if ((has(start) && !start.takes_shaft) || (has(end) && !end.takes_shaft)) return std::nullopt;
    // The uncut shaft: its sides, and at each end the line across it inside the head or the round cap.
    const auto across = [&](const QPointF &from, const QPointF &to, bool headed) {
        QPolygonF line{from};
        if (headed) line << to;
        else if (const auto radius = norm(to - from) / 2; radius > 1e-9) add_arc(line, (from + to) / 2, radius, angle_of(from - (from + to) / 2), -PI);
        else line << to;
        return line;
    };
    const auto end_line = across(up.back(), down.back(), has(end));
    const auto start_line = across(down.front(), up.front(), has(start));
    QPolygonF shaft = up;
    shaft << end_line.mid(1);
    for (auto i = down.size() - 1; i-- > 0;) shaft << down[i];
    shaft << start_line.mid(1);
    // A head joins when the shaft's sides each cross into it once and nothing else of the shaft meets it: then the
    // outline between the two crossings that holds its back point lies inside the shaft, the other part outside.
    const auto joins = [&](const HeadShape &head) {
        const auto &outline = head.parts.front();
        return crossings(up, outline) == 1 && crossings(down, outline) == 1 && crossings(end_line, outline) == 0
            && crossings(start_line, outline) == 0 && shaft.containsPoint(outline.front(), Qt::OddEvenFill)
            && !shaft.containsPoint(outline[head.tip], Qt::OddEvenFill);
    };
    if ((has(start) && !joins(start)) || (has(end) && !joins(end))) return std::nullopt;
    // A round cap stands for a disc round the shaft's end, so the half of it facing the shaft has to lie inside the
    // shaft; on a bend tighter than that it does not. The cap turns away from the shaft going from one side to the other.
    const auto covered = [&](const QPointF &from, const QPointF &to) {
        const auto center = (from + to) / 2;
        const auto radius = norm(from - center) * .999;
        if (radius < 1e-9) return true;
        const auto first = angle_of(from - center);
        for (int k = 1; k < 12; ++k)
            if (!shaft.containsPoint(center + QPointF(std::cos(first + PI * k / 12), std::sin(first + PI * k / 12)) * radius, Qt::OddEvenFill)) return false;
        return true;
    };
    if ((!has(end) && !covered(up.back(), down.back())) || (!has(start) && !covered(down.front(), up.front()))) return std::nullopt;
    if (has(start) && has(end)) {
        const auto &a = start.parts.front(), &b = end.parts.front();
        if (crossings(closed(a), b) || a.containsPoint(b[end.tip], Qt::OddEvenFill) || b.containsPoint(a[start.tip], Qt::OddEvenFill)) return std::nullopt;
    }

    struct Cut { qsizetype segment; qreal t; };
    Cut up0{0, 0}, up1{up.size() - 2, 1}, down0{0, 0}, down1{down.size() - 2, 1};
    QPolygonF end_walk, start_walk;
    if (has(end)) {
        const auto &outline = end.parts.front();
        const auto hit_up = crossing(up, outline, true), hit_down = crossing(down, outline, true);
        if (!hit_up || !hit_down || hit_up->edge == hit_down->edge) return std::nullopt;
        up1 = {static_cast<qsizetype>(hit_up->segment), hit_up->t};
        down1 = {static_cast<qsizetype>(hit_down->segment), hit_down->t};
        end_walk = walk(outline, hit_up->edge, hit_down->edge, end.tip);
    }
    if (has(start)) {
        const auto &outline = start.parts.front();
        const auto hit_down = crossing(down, outline, false), hit_up = crossing(up, outline, false);
        if (!hit_up || !hit_down || hit_up->edge == hit_down->edge) return std::nullopt;
        up0 = {static_cast<qsizetype>(hit_up->segment), hit_up->t};
        down0 = {static_cast<qsizetype>(hit_down->segment), hit_down->t};
        start_walk = walk(outline, hit_down->edge, hit_up->edge, start.tip);
    }
    const auto before = [](const Cut &a, const Cut &b) { return a.segment < b.segment || (a.segment == b.segment && a.t < b.t); };
    if (!before(up0, up1) || !before(down0, down1)) return std::nullopt;
    const auto at = [](const QPolygonF &side, const Cut &c) { return side[c.segment] + (side[c.segment + 1] - side[c.segment]) * c.t; };

    QPainterPath path;
    path.setFillRule(Qt::WindingFill);
    const auto line_to = [&](const QPointF &q) { if (q != path.currentPosition()) path.lineTo(q); };
    // An end without a head: a half circle across the shaft, turning away from it.
    const auto cap = [&](const QPointF &to) {
        const auto from = path.currentPosition(), center = (from + to) / 2;
        const auto radius = norm(from - center);
        if (radius < 1e-9) return;
        QPolygonF arc;
        add_arc(arc, center, radius, angle_of(from - center), -PI);
        for (qsizetype i = 1; i < arc.size(); ++i) line_to(arc[i]);
    };
    path.moveTo(at(up, up0));
    for (auto i = up0.segment + 1; i <= up1.segment; ++i) line_to(up[i]);
    line_to(at(up, up1));
    const auto down_end = at(down, down1);
    if (!has(end)) cap(down_end);
    for (const auto &q : end_walk) line_to(q);
    line_to(down_end);
    for (auto i = down1.segment; i > down0.segment; --i) line_to(down[i]);
    line_to(at(down, down0));
    if (!has(start)) cap(path.elementAt(0));
    for (const auto &q : start_walk) line_to(q);
    path.closeSubpath();

    const auto rings = path.toSubpathPolygons();
    if (rings.size() != 1) return std::nullopt;
    const auto ring = open_ring(rings.front());
    if (crosses_itself(ring)) return std::nullopt;
    const auto sign = signed_area(ring) >= 0 ? 1. : -1.;
    for (const auto *head : {&start, &end})
        for (size_t i = 1; i < head->parts.size(); ++i) {
            if (rings_cross(ring, head->parts[i])) return std::nullopt;
            path.addPath(oriented(loop_path(head->parts[i]), sign));
        }
    return path;
}

QPainterPath composed(const std::vector<QPainterPath> &pieces) {
    QPainterPath out;
    out.setFillRule(Qt::WindingFill);
    for (const auto &piece : pieces)
        if (!piece.isEmpty()) out.addPath(oriented(piece, 1));
    return out;
}
QPainterPath outline_of(const std::vector<QPainterPath> &pieces) {
    // The pieces share edges and corners by construction, which the boolean union mishandles: it drops edges. Each
    // piece is first grown about its middle by its own few thousandths of a pixel, so no two of them line up.
    QPainterPath grown;
    grown.setFillRule(Qt::WindingFill);
    int k = 0;
    for (const auto &piece : pieces) {
        const auto box = piece.boundingRect();
        if (std::abs(path_sign(piece)) <= SLIVER * std::max(box.width(), box.height())) continue;
        const auto reach = std::max(std::max(box.width(), box.height()) / 2, 1.);
        const auto factor = 1 + OUTLINE_GROWTH * (1 + k++ % 5) / reach;
        const auto c = box.center();
        const auto grow = QTransform::fromTranslate(-c.x(), -c.y()) * QTransform::fromScale(factor, factor) * QTransform::fromTranslate(c.x(), c.y());
        grown.addPath(oriented(grow.map(piece), 1));
    }
    return grown.simplified();
}
QPolygonF unfolded(const QPolygonF &side, const std::vector<qreal> &reach) {
    const auto n = side.size();
    if (n < 4) return side;
    QPolygonF out{side.front()};
    auto from = side.front();
    for (qsizetype i = 0; i + 1 < n;) {
        // The furthest crossing within reach: the segment from from to side[i + 1] against those after it.
        std::optional<std::pair<qsizetype, QPointF>> cut;
        auto length = norm(side[i + 1] - from);
        for (qsizetype j = i + 2; j + 1 < n && length <= reach[static_cast<size_t>(i)]; ++j) {
            if (const auto t = edge_crossing(from, side[i + 1], side[j], side[j + 1]); t && *t > 1e-9 && *t < 1 - 1e-9)
                cut = std::pair{j, from + (side[i + 1] - from) * *t};
            length += norm(side[j + 1] - side[j]);
        }
        if (cut) { from = cut->second; i = cut->first; }
        else { from = side[i + 1]; ++i; }
        out << from;
    }
    return out;
}
std::pair<QPolygonF, QPolygonF> shaft_sides(const std::vector<QPointF> &line, const std::vector<qreal> &width, const QPointF &u_a, const QPointF &u_b) {
    QPolygonF up, down;
    auto tangent = u_a;
    for (size_t i = 0; i < line.size(); ++i) {
        if (i + 1 == line.size()) tangent = u_b;
        else if (i > 0) tangent = unit(line[i + 1] - line[i - 1]).value_or(tangent);
        const auto offset = perp(tangent) * (width[i] / 2);
        up << line[i] + offset;
        down << line[i] - offset;
    }
    std::vector<qreal> reach;
    for (const auto w : width) reach.push_back(2 * w);
    return {unfolded(up, reach), unfolded(down, reach)};
}
namespace {
// The loop round line[from..to], or if it folds those round its halves, which meet square to the line's chord there
// as the whole would. A single step that still folds turns about a point between its sides: its hull covers it.
void add_runs(std::vector<QPainterPath> &pieces, const std::vector<QPointF> &line, const std::vector<qreal> &width,
    const QPointF &u_a, const QPointF &u_b, size_t from, size_t to) {
    const auto tangent = [&](size_t i) { return i == 0 ? u_a : i + 1 == line.size() ? u_b : unit(line[i + 1] - line[i - 1]).value_or(u_a); };
    const auto [up, down] = shaft_sides({line.begin() + from, line.begin() + to + 1}, {width.begin() + from, width.begin() + to + 1}, tangent(from), tangent(to));
    auto ring = up;
    for (auto i = down.size(); i-- > 0;) ring << down[i];
    if (!crosses_itself(ring)) pieces.push_back(loop_path(ring));
    else if (to - from == 1) pieces.push_back(loop_path(hull(ring)));
    else {
        const auto middle = (from + to) / 2;
        add_runs(pieces, line, width, u_a, u_b, from, middle);
        add_runs(pieces, line, width, u_a, u_b, middle, to);
    }
}
}
std::vector<QPainterPath> shaft_pieces(const std::vector<QPointF> &line, const std::vector<qreal> &width, const QPointF &u_a, const QPointF &u_b) {
    std::vector<QPainterPath> pieces;
    if (line.size() >= 2) add_runs(pieces, line, width, u_a, u_b, 0, line.size() - 1);
    return pieces;
}
QPainterPath round_end(const QPointF &center, qreal radius) {
    QPainterPath path;
    if (radius > 0) path.addEllipse(center, radius, radius);
    return path;
}

std::optional<Spec> spec_for(const QString &style) {
    for (const auto &entry : STYLE_TABLE)
        if (style == QLatin1String(entry.name)) return entry.spec;
    return std::nullopt;
}

namespace {
// Repeats closer than this are one point. A head reaches back at most HEAD_SHARE of its segment,
// but stays at least HEAD_OVER_SHAFT times as wide as the shaft.
constexpr qreal MIN_STEP = .5, HEAD_SHARE = .9, HEAD_OVER_SHAFT = 2.;

QList<QPointF> distinct(const QList<QPointF> &points) {
    QList<QPointF> kept;
    for (const auto &point : points)
        if (kept.isEmpty() || std::hypot(point.x() - kept.back().x(), point.y() - kept.back().y()) >= MIN_STEP) kept.append(point);
    return kept;
}

// How far back from its tip a head reaches, split into the part that scales with the head and the part that does not.
struct Reach { qreal scalable, fixed; };
Reach head_reach(Head kind, const Metrics &m, qreal shaft_w) {
    switch (kind) {
    case Head::Solid: return {m.solid_len, 0};
    case Head::Swept: return {m.sweep_depth, 0};
    case Head::Open: return {m.arm_len * std::cos(OPEN_HEAD_ANGLE), shaft_w};
    case Head::Bar: return {0, m.line_w / 2};
    case Head::BarSolid: return {m.solid_len * BAR_SOLID_SCALE, m.line_w / 2};
    case Head::None: break;
    }
    return {0, 0};
}

// Half of how far the scalable part of a head spreads across the line.
qreal head_span(Head kind, const Metrics &m) {
    switch (kind) {
    case Head::Solid: return m.solid_half;
    case Head::Swept: return m.swept_half;
    case Head::BarSolid: return m.solid_half * BAR_SOLID_SCALE;
    case Head::Open: return m.arm_len * std::sin(OPEN_HEAD_ANGLE);
    case Head::Bar:
    case Head::None: break;
    }
    return 0;
}

// The metrics with the head sizes scaled. The line, the bar, the corners and a swept head's neck keep their size.
Metrics scaled_heads(Metrics m, qreal factor) {
    m.solid_half *= factor; m.solid_len *= factor; m.arm_len *= factor;
    m.swept_half *= factor; m.sweep_len *= factor; m.sweep_depth *= factor;
    return m;
}

// The head scaled down to reach no further back than limit. On a very short segment it stops at
// HEAD_OVER_SHAFT times the shaft's width and reaches past the corner instead of vanishing.
Metrics fitted(Head kind, const Metrics &m, qreal limit, qreal shaft_w) {
    const auto reach = head_reach(kind, m, shaft_w);
    if (reach.scalable <= 0 || reach.scalable + reach.fixed <= limit) return m;
    const auto span = head_span(kind, m);
    const auto floor = span > 0 ? std::min(1., HEAD_OVER_SHAFT * shaft_w / 2 / span) : 0.;
    return scaled_heads(m, std::max(floor, (limit - reach.fixed) / reach.scalable));
}

// One side of a constant-width centerline, start to end: round joins on the outside of a bend, the offset lines'
// crossing on the inside, or a pivot through the corner when the segments are too short for it.
QPolygonF side_points(const QList<QPointF> &line, const std::vector<QPointF> &dir, const std::vector<qreal> &length, qreal half, qreal sign) {
    QPolygonF out{line.front() + perp(dir.front()) * (sign * half)};
    for (qsizetype i = 1; i + 1 < line.size(); ++i) {
        const auto &corner = line[i];
        const auto in = dir[static_cast<size_t>(i) - 1], next = dir[static_cast<size_t>(i)];
        const auto n_in = perp(in) * sign, n_next = perp(next) * sign;
        const auto bend = dot(next, n_in);
        if (std::abs(bend) < 1e-12 && dot(in, next) > 0) { out << corner + n_in * half; continue; }
        if (bend > 1e-12 || (std::abs(bend) <= 1e-12 && sign < 0)) {
            if (const auto c = 1 + dot(n_in, n_next); c > 1e-6) {
                const auto meet = corner + (n_in + n_next) * (half / c);
                const auto back = std::abs(dot(meet - corner, in));
                if (back <= length[static_cast<size_t>(i) - 1] && back <= length[static_cast<size_t>(i)]) { out << meet; continue; }
            }
            out << corner + n_in * half << corner << corner + n_next * half;
            continue;
        }
        auto sweep = turn(n_in, n_next);
        // A full reversal: turn the way that goes round the outside of the corner.
        if (std::abs(std::abs(sweep) - PI) < 1e-9) {
            const auto mid = angle_of(n_in) + sweep / 2;
            if (std::cos(mid) * in.x() + std::sin(mid) * in.y() < 0) sweep = -sweep;
        }
        add_arc(out, corner, half, angle_of(n_in), sweep);
    }
    out << line.back() + perp(dir.back()) * (sign * half);
    return out;
}
}

Body polyline_body(const QList<QPointF> &points, const QString &style, qreal base_width) {
    Body body;
    const auto spec = spec_for(style);
    const auto pts = distinct(points);
    if (!spec || pts.size() < 2) return body;
    const auto count = pts.size();
    std::vector<QPointF> dir;
    std::vector<qreal> length;
    qreal total = 0;
    for (qsizetype i = 0; i + 1 < count; ++i) {
        const auto step = pts[i + 1] - pts[i];
        length.push_back(norm(step));
        dir.push_back(step / length.back());
        total += length.back();
    }
    // Sized as the single arrow of the same length, then each head fitted to the segment it sits on.
    // The shaft is the pen line, or a swept head's neck for the styles that have one.
    const auto base = metrics(base_width, total, spec->start, spec->end);
    body.hollow = spec->hollow;
    body.outline_w = base.outline_w;
    const auto shaft_w = spec->shaft == Shaft::Line ? base.line_w : base.neck_w, half = shaft_w / 2;
    const auto start = head_shape(spec->start, pts.front(), -dir.front(), fitted(spec->start, base, length.front() * HEAD_SHARE, shaft_w), shaft_w);
    const auto end = head_shape(spec->end, pts.back(), dir.back(), fitted(spec->end, base, length.back() * HEAD_SHARE, shaft_w), shaft_w);
    const auto trim_start = std::min(start.trim, length.front() * HEAD_SHARE);
    const auto trim_end = std::min(end.trim, length.back() * HEAD_SHARE);

    // The shaft runs from where the start head ends to where the end head begins, through the inner corners.
    QList<QPointF> line{pts.front() + dir.front() * trim_start};
    for (qsizetype i = 1; i + 1 < count; ++i) line.append(pts[i]);
    line.append(pts.back() - dir.back() * trim_end);
    // With one segment the two trims can overlap; the shaft is then gone.
    const auto has_shaft = count > 2 || total - trim_start - trim_end > MIN_STEP;
    if (has_shaft) {
        auto along = length;
        along.front() -= trim_start;
        along.back() -= trim_end;
        if (count == 2) along.front() = total - trim_start - trim_end;
        if (const auto loop = joined_outline(side_points(line, dir, along, half, 1), side_points(line, dir, along, half, -1), start, end)) {
            body.fill = body.outline = *loop;
            return body;
        }
    }
    std::vector<QPainterPath> pieces;
    if (has_shaft) {
        for (qsizetype i = 0; i + 1 < line.size(); ++i) {
            const auto d = unit(line[i + 1] - line[i]);
            if (!d) continue;
            const auto n = perp(*d) * half;
            pieces.push_back(loop_path(QPolygonF{line[i] + n, line[i + 1] + n, line[i + 1] - n, line[i] - n}));
        }
        for (qsizetype i = 1; i + 1 < line.size(); ++i) pieces.push_back(round_end(line[i], half));
    }
    if (spec->start == Head::None) pieces.push_back(round_end(pts.front(), half));
    if (spec->end == Head::None) pieces.push_back(round_end(pts.back(), half));
    for (const auto *head : {&start, &end})
        for (const auto &part : head->parts) pieces.push_back(loop_path(part));
    body.fill = composed(pieces);
    body.outline = outline_of(pieces);
    return body;
}
}

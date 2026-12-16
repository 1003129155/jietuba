#include "canvas/items/arrow_item.h"
#include "canvas/items/arrow_shape.h"
#include <QPolygonF>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace jietuba {
namespace {
using namespace arrow_shape;
// Caps each Bézier handle at a share of its segment so points dragged close together do not
// loop; a typical single bend stays under it, so storing its bend points keeps the shape.
constexpr qreal BEND_HANDLE_LIMIT = .75;
// How far a sampled curve's chords may fall short of it, in pixels.
constexpr qreal SAMPLE_TOLERANCE = .05;
using Cubic = std::array<QPointF, 4>;
QPointF midpoint(const QPointF &a, const QPointF &b) { return {(a.x() + b.x()) / 2., (a.y() + b.y()) / 2.}; }
qreal distance(const QPointF &a, const QPointF &b) { return std::hypot(b.x() - a.x(), b.y() - a.y()); }
std::optional<QPointF> normalized(const QPointF &vec) {
    const auto length = std::hypot(vec.x(), vec.y());
    if (length > 1e-6) return vec / length;
    return std::nullopt;
}
QPointF capped(const QPointF &handle, qreal limit) {
    const auto length = std::hypot(handle.x(), handle.y());
    return length > limit && length > 0 ? handle * (limit / length) : handle;
}
// Cubic pieces through five points at equal parameter steps. The tangents are finite
// differences, exact for points on a quadratic, so a single bend converts without moving.
std::array<Cubic, 4> spline_segments(const std::array<QPointF, 5> &p) {
    std::array<QPointF, 5> d;
    d[0] = (-3 * p[0] + 4 * p[1] - p[2]) / 2;
    for (size_t i = 1; i < 4; ++i) d[i] = (p[i + 1] - p[i - 1]) / 2;
    d[4] = (3 * p[4] - 4 * p[3] + p[2]) / 2;
    std::array<Cubic, 4> segments;
    for (size_t i = 0; i < 4; ++i) {
        const auto limit = distance(p[i], p[i + 1]) * BEND_HANDLE_LIMIT;
        segments[i] = {p[i], p[i] + capped(d[i] / 3, limit), p[i + 1] - capped(d[i + 1] / 3, limit), p[i + 1]};
    }
    return segments;
}
QPointF cubic_at(const Cubic &c, qreal t) {
    const auto s = 1 - t;
    return s * s * s * c[0] + 3 * s * s * t * c[1] + 3 * s * t * t * c[2] + t * t * t * c[3];
}
// mid_index receives the sample at the third point, where the second piece ends.
// Samples of c after its start, at least fewest of them.
void append_samples(std::vector<QPointF> &points, const Cubic &c, int fewest) {
    const auto hull = distance(c[0], c[1]) + distance(c[1], c[2]) + distance(c[2], c[3]);
    const auto bend = [](const QPointF &u, const QPointF &v) { return std::abs(std::atan2(u.x() * v.y() - u.y() * v.x(), QPointF::dotProduct(u, v))); };
    const auto turn = bend(c[1] - c[0], c[2] - c[1]) + bend(c[2] - c[1], c[3] - c[2]);
    // A piece turning by turn over hull bends with radius about hull / turn; a chord turning by d on radius r
    // falls r d^2 / 8 short of it.
    const int steps = std::clamp(static_cast<int>(std::ceil(std::sqrt(turn * hull / (8 * SAMPLE_TOLERANCE)))), fewest, 64);
    for (int i = 1; i <= steps; ++i) points.push_back(cubic_at(c, static_cast<qreal>(i) / steps));
}
std::vector<QPointF> sample_segments(const std::array<Cubic, 4> &segments, size_t *mid_index = nullptr) {
    std::vector<QPointF> points{segments[0][0]};
    for (size_t k = 0; k < segments.size(); ++k) {
        append_samples(points, segments[k], 4);
        if (k == 1 && mid_index) *mid_index = points.size() - 1;
    }
    return points;
}
// The quadratic from a through mid to b, mid at its middle, as cubic pieces from one quarter to the next.
std::array<Cubic, 4> quadratic_segments(const QPointF &a, const QPointF &mid, const QPointF &b) {
    const auto c = 2 * mid - (a + b) / 2;
    const auto at = [&](qreal t) { return (1 - t) * (1 - t) * a + 2 * (1 - t) * t * c + t * t * b; };
    const auto slope = [&](qreal t) { return 2 * (1 - t) * (c - a) + 2 * t * (b - c); };
    std::array<Cubic, 4> segments;
    for (size_t k = 0; k < 4; ++k) {
        const auto t0 = k / 4., t1 = (k + 1) / 4.;
        const auto p0 = at(t0), p2 = at(t1), p1 = p0 + slope(t0) * ((t1 - t0) / 2);
        segments[k] = {p0, p0 + (p1 - p0) * (2. / 3), p2 + (p1 - p2) * (2. / 3), p2};
    }
    return segments;
}
// The direction from the point reach along the sampled curve from its first point, or from its last when backwards,
// to that end; fallback when the curve is shorter or reach is zero.
QPointF chord_in(const std::vector<QPointF> &curve, qreal reach, bool backwards, const QPointF &fallback) {
    if (reach <= 0 || curve.size() < 2) return fallback;
    const auto at = [&](size_t i) { return backwards ? curve[curve.size() - 1 - i] : curve[i]; };
    qreal along = 0;
    for (size_t i = 1; i < curve.size(); ++i) {
        const auto step = distance(at(i - 1), at(i));
        if (along + step >= reach) {
            const auto inside = at(i - 1) + (at(i) - at(i - 1)) * ((reach - along) / step);
            return unit(backwards ? at(0) - inside : inside - at(0)).value_or(fallback);
        }
        along += step;
    }
    return fallback;
}
// The sampled curve between the heads, from a to b on the heads' axes. A head takes the curve's first trim from its
// end. Over the next trim's length, a third of what is left at most, a cubic takes the curve's place, leaving it along
// the curve and entering the head along the axis, so the shaft enters its head along the axis however the curve
// turns there. mid_index follows its sample, or the nearest one kept.
std::vector<QPointF> between_heads(const std::vector<QPointF> &curve, size_t &mid_index, const QPointF &start, const QPointF &u_start,
    qreal trim_start, const QPointF &end, const QPointF &u_end, qreal trim_end) {
    const auto a = start + u_start * trim_start, b = end - u_end * trim_end;
    std::vector<qreal> along(curve.size(), 0.);
    for (size_t i = 1; i < curve.size(); ++i) along[i] = along[i - 1] + distance(curve[i - 1], curve[i]);
    const auto left = along.back() - trim_start - trim_end;
    const auto ease_start = std::min(trim_start, left / 3), ease_end = std::min(trim_end, left / 3);
    std::vector<size_t> kept;
    for (size_t i = 0; i < curve.size(); ++i)
        if (along[i] > trim_start + ease_start && along.back() - along[i] > trim_end + ease_end) kept.push_back(i);
    if (kept.empty()) { mid_index = 1; return {a, (a + b) / 2, b}; }
    const auto heading = [&](size_t i) { return unit(curve[std::min(i + 1, curve.size() - 1)] - curve[i > 0 ? i - 1 : 0]); };
    std::vector<QPointF> line{a};
    const auto join = [&line](const QPointF &from, const QPointF &u_from, const QPointF &to, const QPointF &u_to) {
        const auto h = distance(from, to) / 3;
        append_samples(line, {from, from + u_from * h, to - u_to * h, to}, 2);
    };
    if (const auto u = heading(kept.front()); ease_start > 1e-6 && u) join(a, u_start, curve[kept.front()], *u);
    else line.push_back(curve[kept.front()]);
    const auto mid = std::clamp(mid_index, kept.front(), kept.back());
    mid_index = line.size() - 1;
    for (size_t k = 1; k < kept.size(); ++k) {
        line.push_back(curve[kept[k]]);
        if (kept[k] <= mid) mid_index = line.size() - 1;
    }
    if (const auto u = heading(kept.back()); ease_end > 1e-6 && u) join(curve[kept.back()], *u, b, u_end);
    else line.push_back(b);
    return line;
}
// The shaft's width at each point of line: by length from w_a to w_b, through the width at mid_index's point that
// its place along the chord gives.
std::vector<qreal> widths_along(const std::vector<QPointF> &line, size_t mid_index, qreal w_a, qreal w_b) {
    std::vector<qreal> along(line.size(), 0.);
    for (size_t i = 1; i < line.size(); ++i) along[i] = along[i - 1] + distance(line[i - 1], line[i]);
    const auto total = along.back(), at_mid = along[mid_index];
    const auto ab = line.back() - line.front();
    const auto len2 = QPointF::dotProduct(ab, ab);
    const auto t = len2 < 1e-6 ? .5 : std::clamp(QPointF::dotProduct(line[mid_index] - line.front(), ab) / len2, 0., 1.);
    const auto w_mid = w_a + (w_b - w_a) * t;
    std::vector<qreal> width;
    for (const auto s : along) {
        if (s <= at_mid) width.push_back(at_mid > 1e-6 ? w_a + (w_mid - w_a) * s / at_mid : w_mid);
        else width.push_back(total - at_mid > 1e-6 ? w_mid + (w_b - w_mid) * (s - at_mid) / (total - at_mid) : w_mid);
    }
    return width;
}
qreal polyline_length(const std::vector<QPointF> &points) {
    qreal length = 0;
    for (size_t i = 1; i < points.size(); ++i) length += distance(points[i - 1], points[i]);
    return length;
}
// The shaft's width at its start and end.
std::pair<qreal, qreal> shaft_widths(const Spec &spec, const Metrics &m) {
    if (spec.shaft == Shaft::Line) return {m.line_w, m.line_w};
    if (spec.shaft == Shaft::Even) return {m.neck_w, m.neck_w};
    return {spec.start != Head::None ? m.neck_w : m.tail_w, spec.end != Head::None ? m.neck_w : m.tail_w};
}
// A handle shrinks to nothing when a point sits on its neighbour; the next point along, then the chord, gives the direction.
std::optional<std::pair<QPointF, QPointF>> curve_tangents(const std::array<Cubic, 4> &segments, const QPointF &chord) {
    const auto first = [](std::initializer_list<QPointF> candidates) -> std::optional<QPointF> {
        for (const auto &vec : candidates)
            if (const auto u = normalized(vec)) return u;
        return std::nullopt;
    };
    const auto &head = segments.front(), &tail = segments.back();
    const auto u_start = first({head[1] - head[0], head[2] - head[0], head[3] - head[0], chord});
    const auto u_end = first({tail[3] - tail[2], tail[3] - tail[1], tail[3] - tail[0], chord});
    if (!u_start || !u_end) return std::nullopt;
    return std::make_pair(*u_start, *u_end);
}
}
ArrowItem::ArrowItem(const QPointF &start, const QPointF &end, const QPen &pen, const QString &style)
    : ArrowStyledItem(pen, style), start_pos(start), end_pos(end), _control_pos(midpoint(start, end)) {
    update_geometry();
}
QPointF ArrowItem::control_pos() const { return _control_modified ? _control_pos : midpoint(start_pos, end_pos); }
void ArrowItem::set_control_pos(std::optional<QPointF> value) {
    if (value) _control_pos = *value;
    else { _control_modified = false; _control_pos = midpoint(start_pos, end_pos); _bend_points.reset(); }
}
void ArrowItem::set_positions(const QPointF &start, const QPointF &end) {
    start_pos = start; end_pos = end;
    if (!_control_modified) _control_pos = midpoint(start, end);
    update_geometry();
}
void ArrowItem::set_control_point(const QPointF &point) { _control_pos = point; _control_modified = true; update_geometry(); }
void ArrowItem::reset_control_point() { _control_modified = false; _control_pos = midpoint(start_pos, end_pos); _bend_points.reset(); update_geometry(); }
std::array<QPointF, 2> ArrowItem::bend_points() const {
    if (_bend_points) return *_bend_points;
    // A quarter of the way along the single bend's quadratic from either end: the curve through them and the
    // control point is that quadratic.
    const auto a = start_pos, b = end_pos;
    const QPointF bezier = 2 * control_pos() - (a + b) / 2;
    const auto at = [&](qreal t) { const auto s = 1 - t; return s * s * a + 2 * s * t * bezier + t * t * b; };
    return {{at(.25), at(.75)}};
}
void ArrowItem::set_bend_point(int index, const QPointF &point) {
    if (index < 0 || index > 1) return;
    if (!_bend_points) { _bend_points = bend_points(); _control_pos = control_pos(); _control_modified = true; }
    (*_bend_points)[static_cast<size_t>(index)] = point;
    update_geometry();
}
void ArrowItem::set_bend_points(const std::optional<std::array<QPointF, 2>> &points) {
    if (points && !_control_modified) { _control_pos = control_pos(); _control_modified = true; }
    _bend_points = points;
    update_geometry();
}
std::optional<ArrowItem::Frame> ArrowItem::frame() const {
    const auto start = start_pos, end = end_pos, mid = control_pos();
    const QPointF bezier(2 * mid.x() - .5 * start.x() - .5 * end.x(), 2 * mid.y() - .5 * start.y() - .5 * end.y());
    const QPointF chord(end.x() - start.x(), end.y() - start.y());
    const QPointF v_start(bezier.x() - start.x(), bezier.y() - start.y()), v_end(end.x() - bezier.x(), end.y() - bezier.y());
    auto length = std::max(std::hypot(v_start.x(), v_start.y()) + std::hypot(v_end.x(), v_end.y()), std::hypot(chord.x(), chord.y()));
    if (_bend_points) {
        // The curve through the bend points as stored, with its end tangents. The length is
        // never below the single bend's measure, so storing a single bend's points keeps its head size.
        const auto segments = spline_segments({{start, (*_bend_points)[0], mid, (*_bend_points)[1], end}});
        length = std::max(length, polyline_length(sample_segments(segments)));
        if (length < .1) return {};
        const auto tangents = curve_tangents(segments, chord);
        if (!tangents) return {};
        return Frame{start, end, mid, tangents->first, tangents->second, length};
    }
    if (length < .1) return {};
    const auto u_start = unit(v_start, chord), u_end = unit(v_end, chord);
    if (!u_start || !u_end) return {};
    return Frame{start, end, mid, *u_start, *u_end, length};
}
void ArrowItem::update_geometry() {
    const auto value = frame(); if (!value) return;
    const auto &f = *value; const auto found = spec_for(_arrow_style);
    if (!found) throw std::invalid_argument("Unknown arrow style");
    const auto spec = *found; const auto m = metrics(base_width, f.length, spec.start, spec.end);
    const auto [w_a, w_b] = shaft_widths(spec, m);
    const auto trim_start = head_trim(spec.start, m, w_a), trim_end = head_trim(spec.end, m, w_b);
    // The shaft follows the curve through the bend points, the single bend's quadratic or the straight line. On a
    // curve a head points from where the shaft enters it to its tip, so it sits on the curve rather than off the
    // tangent at its tip.
    std::vector<QPointF> curve;
    size_t mid_index = 1;
    if (_bend_points || _control_modified)
        curve = sample_segments(_bend_points ? spline_segments({{f.start, (*_bend_points)[0], f.mid, (*_bend_points)[1], f.end}})
                                             : quadratic_segments(f.start, f.mid, f.end), &mid_index);
    const auto u_start = chord_in(curve, trim_start, false, f.u_start), u_end = chord_in(curve, trim_end, true, f.u_end);
    const auto start_head = head_shape(spec.start, f.start, -u_start, m, w_a), end_head = head_shape(spec.end, f.end, u_end, m, w_b);
    const auto a = f.start + u_start * trim_start, b = f.end - u_end * trim_end;
    Body body;
    body.hollow = spec.hollow;
    body.outline_w = m.outline_w;
    std::vector<QPointF> line;
    std::vector<qreal> width;
    QPolygonF up, down;
    if (f.length - trim_start - trim_end > .5) {
        line = {a, (a + b) / 2, b};
        if (!curve.empty()) line = between_heads(curve, mid_index, f.start, u_start, trim_start, f.end, u_end, trim_end);
        width = widths_along(line, mid_index, w_a, w_b);
        std::tie(up, down) = shaft_sides(line, width, u_start, u_end);
        if (const auto loop = joined_outline(up, down, start_head, end_head)) {
            body.fill = body.outline = *loop;
            set_body(body);
            return;
        }
    }
    // The pieces overlap instead of being united.
    std::vector<QPainterPath> pieces;
    if (!line.empty()) pieces = shaft_pieces(line, width, u_start, u_end);
    if (spec.start == Head::None) pieces.push_back(round_end(f.start, w_a / 2));
    if (spec.end == Head::None) pieces.push_back(round_end(f.end, w_b / 2));
    for (const auto *head : {&start_head, &end_head})
        for (const auto &part : head->parts) { QPainterPath loop; loop.addPolygon(part); loop.closeSubpath(); pieces.push_back(loop); }
    body.fill = composed(pieces);
    if (body.fill.isEmpty()) return;
    body.outline = outline_of(pieces);
    set_body(body);
}
}

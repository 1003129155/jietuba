#include "canvas/items/arrow_shape.h"
#include <QPainterPathStroker>
#include <algorithm>
#include <cmath>
#include <vector>

namespace jietuba::arrow_shape {
namespace {
constexpr qreal OPEN_HEAD_ANGLE = 27. * (3.14159265358979323846 / 180.);
}
std::optional<QPointF> unit(const QPointF &vec, std::optional<QPointF> fallback) {
    const auto length = std::hypot(vec.x(), vec.y());
    if (length > 1e-6) return QPointF(vec.x() / length, vec.y() / length);
    return fallback ? unit(*fallback) : std::nullopt;
}
QPointF perp(const QPointF &unit) { return {-unit.y(), unit.x()}; }
Metrics metrics(qreal base_width, qreal length, Head head_start, Head head_end) {
    const auto base = std::max(1., base_width);
    auto head_half = std::max(base * 2.2, 8.), head_len = head_half * 1.75;
    auto solid = [](Head h) { return h == Head::Solid || h == Head::BarSolid; };
    const auto solid_heads = static_cast<int>(solid(head_start)) + static_cast<int>(solid(head_end));
    const auto swept_heads = static_cast<int>(head_start == Head::Swept) + static_cast<int>(head_end == Head::Swept);
    if (solid_heads || swept_heads) {
        const auto budget = length * (solid_heads + swept_heads == 1 ? .45 : .34);
        auto reach = head_len; if (swept_heads) reach = std::max(reach, head_half * SWEPT_BARB_DEPTH_RATIO);
        if (reach > budget) { const auto shrink = budget / reach; head_half *= shrink; head_len *= shrink; }
    }
    const auto line_w = std::max(base * .9, 2.);
    auto wing_len = std::max(base * 4.2, 15.);
    const auto open_heads = static_cast<int>(head_start == Head::Open) + static_cast<int>(head_end == Head::Open);
    if (open_heads) wing_len = std::min(wing_len, length * (open_heads == 1 ? .45 : .35));
    const auto wing_w = std::min(line_w, wing_len * std::tan(OPEN_HEAD_ANGLE) * .9);
    const auto neck_half = head_half * SWEPT_NECK_HALF_RATIO;
    return {line_w, head_half, head_len, wing_len, wing_w, wing_w / std::sin(OPEN_HEAD_ANGLE), std::max(base * 2., 8.),
        head_half * SWEPT_NECK_LEN_RATIO, head_half * SWEPT_BARB_DEPTH_RATIO, neck_half, neck_half * 2, 0., std::max(base * .34, 1.6)};
}
qreal head_trim(Head kind, const Metrics &m) {
    if (kind == Head::Solid) return m.head_len * .92;
    if (kind == Head::Swept) return m.sweep_len * .92;
    if (kind == Head::BarSolid) return m.line_w * .5 + m.head_len * .8 * .92;
    if (kind == Head::Open) return std::min(m.line_w * 1.4, m.open_notch);
    return 0.;
}
QPainterPath head_path(Head kind, const QPointF &tip, const QPointF &out, const Metrics &m) {
    if (kind == Head::Solid) return solid_head_path(tip, out, m.head_len, m.head_half);
    if (kind == Head::Swept) return swept_head_path(tip, out, m);
    if (kind == Head::Open) return open_head_path(tip, out, m.wing_len, m.wing_w, m.open_notch);
    if (kind == Head::Bar) return bar_path(tip, out, m.bar_half, m.line_w);
    if (kind == Head::BarSolid) {
        const auto path = bar_path(tip, out, m.bar_half, m.line_w);
        const QPointF inner_tip(tip.x() - out.x() * m.line_w * .5, tip.y() - out.y() * m.line_w * .5);
        return path.united(solid_head_path(inner_tip, out, m.head_len * .8, m.head_half * .8));
    }
    return {};
}
QPainterPath solid_head_path(const QPointF &tip, const QPointF &out, qreal length, qreal half) {
    const auto p = perp(out); const auto x = tip.x() - out.x() * length, y = tip.y() - out.y() * length;
    QPainterPath path; path.moveTo(tip); path.lineTo(x + p.x() * half, y + p.y() * half);
    path.lineTo(x - p.x() * half, y - p.y() * half); path.closeSubpath(); return path;
}
QPainterPath swept_head_path(const QPointF &tip, const QPointF &out, const Metrics &m) {
    const auto p = perp(out);
    const QPointF neck(tip.x() - out.x() * m.sweep_len, tip.y() - out.y() * m.sweep_len);
    const QPointF barb(tip.x() - out.x() * m.sweep_depth, tip.y() - out.y() * m.sweep_depth);
    QPainterPath path; path.moveTo(neck.x() + p.x() * m.sweep_neck_half, neck.y() + p.y() * m.sweep_neck_half);
    path.lineTo(barb.x() + p.x() * m.head_half, barb.y() + p.y() * m.head_half); path.lineTo(tip);
    path.lineTo(barb.x() - p.x() * m.head_half, barb.y() - p.y() * m.head_half);
    path.lineTo(neck.x() - p.x() * m.sweep_neck_half, neck.y() - p.y() * m.sweep_neck_half); path.closeSubpath(); return path;
}
QPainterPath open_head_path(const QPointF &tip, const QPointF &out, qreal length, qreal width, qreal notch) {
    const auto cos = std::cos(OPEN_HEAD_ANGLE), sin = std::sin(OPEN_HEAD_ANGLE);
    const auto back_x = -out.x(), back_y = -out.y();
    const QPointF left(back_x * cos - back_y * sin, back_x * sin + back_y * cos);
    const QPointF right(back_x * cos + back_y * sin, -back_x * sin + back_y * cos);
    const auto p_left = perp(left); const QPointF in_left(-p_left.x(), -p_left.y()); const auto in_right = perp(right);
    auto wing_end = [&](const QPointF &direction, const QPointF &inward) {
        const QPointF outer(tip.x() + direction.x() * length, tip.y() + direction.y() * length);
        return std::make_pair(outer, QPointF(outer.x() + inward.x() * width, outer.y() + inward.y() * width));
    };
    const auto l = wing_end(left, in_left), r = wing_end(right, in_right);
    QPainterPath path; path.moveTo(tip); path.lineTo(l.first); path.lineTo(l.second);
    path.lineTo(tip.x() + back_x * notch, tip.y() + back_y * notch); path.lineTo(r.second); path.lineTo(r.first); path.closeSubpath(); return path;
}
QPainterPath bar_path(const QPointF &at, const QPointF &out, qreal half, qreal thickness) {
    const auto p = perp(out); const auto t = thickness / 2.;
    QPainterPath path; path.moveTo(at.x() + p.x() * half + out.x() * t, at.y() + p.y() * half + out.y() * t);
    path.lineTo(at.x() - p.x() * half + out.x() * t, at.y() - p.y() * half + out.y() * t);
    path.lineTo(at.x() - p.x() * half - out.x() * t, at.y() - p.y() * half - out.y() * t);
    path.lineTo(at.x() + p.x() * half - out.x() * t, at.y() + p.y() * half - out.y() * t); path.closeSubpath(); return path;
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
Reach head_reach(Head kind, const Metrics &m) {
    switch (kind) {
    case Head::Solid: return {m.head_len, 0};
    case Head::Swept: return {m.sweep_depth, 0};
    case Head::Open: return {m.wing_len, 0};
    case Head::Bar: return {0, m.line_w * .5};
    case Head::BarSolid: return {m.head_len * .8, m.line_w * .5};
    case Head::None: break;
    }
    return {0, 0};
}

// Half of how far a head spreads across the line.
qreal head_span(Head kind, const Metrics &m) {
    switch (kind) {
    case Head::Solid:
    case Head::Swept: return m.head_half;
    case Head::BarSolid: return m.head_half * .8;
    case Head::Open: return m.wing_len * std::sin(OPEN_HEAD_ANGLE);
    case Head::Bar:
    case Head::None: break;
    }
    return 0;
}

// The metrics with the head sizes scaled. The line, the bar and a swept head's neck keep the shaft's width.
Metrics scaled_heads(Metrics m, qreal factor) {
    m.head_half *= factor; m.head_len *= factor; m.wing_len *= factor;
    m.sweep_len *= factor; m.sweep_depth *= factor;
    m.wing_w = std::min(m.line_w, m.wing_len * std::tan(OPEN_HEAD_ANGLE) * .9);
    m.open_notch = m.wing_w / std::sin(OPEN_HEAD_ANGLE);
    return m;
}

// The head scaled down to reach no further back than limit. On a very short segment it stops at
// HEAD_OVER_SHAFT times the shaft's width and reaches past the corner instead of vanishing.
Metrics fitted(Head kind, const Metrics &m, qreal limit, qreal shaft_half) {
    const auto reach = head_reach(kind, m);
    if (reach.scalable <= 0 || reach.scalable + reach.fixed <= limit) return m;
    const auto span = head_span(kind, m);
    const auto floor = span > 0 ? std::min(1., HEAD_OVER_SHAFT * shaft_half / span) : 0.;
    return scaled_heads(m, std::max(floor, (limit - reach.fixed) / reach.scalable));
}
}

std::optional<Spec> spec_for(const QString &style) {
    for (const auto &entry : STYLE_TABLE)
        if (style == QLatin1String(entry.name)) return entry.spec;
    return std::nullopt;
}

QPainterPath polyline_path(const QList<QPointF> &points, const QString &style, qreal base_width, QPainterPath *filled) {
    if (filled) *filled = {};
    const auto spec = spec_for(style);
    const auto pts = distinct(points);
    if (!spec || pts.size() < 2) return {};
    const auto count = pts.size();
    std::vector<QPointF> dir;
    std::vector<qreal> length;
    qreal total = 0;
    for (qsizetype i = 0; i + 1 < count; ++i) {
        const auto step = pts[i + 1] - pts[i];
        length.push_back(std::hypot(step.x(), step.y()));
        dir.push_back(step / length.back());
        total += length.back();
    }
    // Sized as the single arrow of the same length, then each head fitted to the segment it sits on.
    // The shaft is the pen line, or a swept head's neck for the styles that have one.
    const auto base = metrics(base_width, total, spec->start, spec->end);
    const auto shaft_half = (spec->shaft == Shaft::Line ? base.line_w : base.neck_w) / 2;
    const auto m_start = fitted(spec->start, base, length.front() * HEAD_SHARE, shaft_half);
    const auto m_end = fitted(spec->end, base, length.back() * HEAD_SHARE, shaft_half);
    const auto trim_start = std::min(head_trim(spec->start, m_start), length.front() * HEAD_SHARE);
    const auto trim_end = std::min(head_trim(spec->end, m_end), length.back() * HEAD_SHARE);

    // The shaft runs from where the start head ends to where the end head begins, through the inner corners.
    QList<QPointF> line{pts.front() + dir.front() * trim_start};
    for (qsizetype i = 1; i + 1 < count; ++i) line.append(pts[i]);
    line.append(pts.back() - dir.back() * trim_end);
    std::vector<QPainterPath> pieces;
    // With one segment the two trims can overlap; the shaft is then gone.
    if (count > 2 || total - trim_start - trim_end > MIN_STEP) {
        for (qsizetype i = 0; i + 1 < line.size(); ++i) {
            const auto d = unit(line[i + 1] - line[i]);
            if (!d) continue;
            const auto n = perp(*d) * shaft_half;
            QPainterPath quad;
            quad.moveTo(line[i] + n); quad.lineTo(line[i + 1] + n);
            quad.lineTo(line[i + 1] - n); quad.lineTo(line[i] - n); quad.closeSubpath();
            pieces.push_back(quad);
        }
        for (qsizetype i = 1; i + 1 < line.size(); ++i) {
            QPainterPath joint;
            joint.addEllipse(line[i], shaft_half, shaft_half);
            pieces.push_back(joint);
        }
    }
    pieces.push_back(head_path(spec->start, pts.front(), -dir.front(), m_start));
    pieces.push_back(head_path(spec->end, pts.back(), dir.back(), m_end));
    // united, not simplified() over all the pieces at once: that drops part of a sharply bent double arrow.
    QPainterPath solid;
    for (const auto &piece : pieces) if (!piece.isEmpty()) solid = solid.isEmpty() ? piece : solid.united(piece);
    if (solid.isEmpty()) return {};
    if (filled) *filled = solid;
    if (!spec->hollow) return solid;
    QPainterPathStroker stroker; stroker.setWidth(base.outline_w * 2); stroker.setJoinStyle(Qt::MiterJoin); stroker.setMiterLimit(8);
    return stroker.createStroke(solid).intersected(solid).simplified();
}
}

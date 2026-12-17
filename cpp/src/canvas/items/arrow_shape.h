#pragma once
#include <QList>
#include <QPainterPath>
#include <QPointF>
#include <QPolygonF>
#include <QString>
#include <array>
#include <optional>
#include <utility>
#include <vector>

class QColor;
class QPainter;

namespace jietuba::arrow_shape {
constexpr qreal SWEPT_NECK_LEN_RATIO = 1.62, SWEPT_BARB_DEPTH_RATIO = 1.96, SWEPT_NECK_HALF_RATIO = .4;

enum class Head { None, Solid, Swept, Open, Bar, BarSolid };
enum class Shaft { Taper, Even, Line };
struct Spec { Shaft shaft; Head start, end; bool hollow; };
// Sizes of the line and of each kind of head: solid triangle, swept head with its neck, open head's arms, bar.
struct Metrics {
    qreal line_w, corner;
    qreal solid_half, solid_len, arm_len, bar_half;
    qreal swept_half, sweep_len, sweep_depth, sweep_neck_half, neck_w, tail_w, outline_w;
};

struct Style { const char *name; Spec spec; };
// The arrow styles in the order the arrow panel lists them; items store the name.
inline constexpr std::array<Style, 10> STYLE_TABLE = {{
    {"single", {Shaft::Taper, Head::None, Head::Swept, false}},
    {"double", {Shaft::Even, Head::Swept, Head::Swept, false}},
    {"hollow", {Shaft::Taper, Head::None, Head::Swept, true}},
    {"plain", {Shaft::Line, Head::None, Head::None, false}},
    {"line", {Shaft::Line, Head::None, Head::Open, false}},
    {"line_double", {Shaft::Line, Head::Open, Head::Open, false}},
    {"triangle", {Shaft::Line, Head::None, Head::Solid, false}},
    {"triangle_double", {Shaft::Line, Head::Solid, Head::Solid, false}},
    {"bar", {Shaft::Line, Head::Bar, Head::Bar, false}},
    {"bar_arrow", {Shaft::Line, Head::BarSolid, Head::BarSolid, false}},
}};
// The spec of a style by name; none for an unknown one.
std::optional<Spec> spec_for(const QString &style);
std::optional<QPointF> unit(const QPointF &, std::optional<QPointF> fallback = {});
QPointF perp(const QPointF &);

// Head and line sizes of an arrow of the given length and pen width.
Metrics metrics(qreal base_width, qreal length, Head start, Head end);
// How far back from its tip the shaft ends inside a head.
qreal head_trim(Head, const Metrics &, qreal shaft_w);

// A head at tip pointing along out, for a shaft shaft_w wide: closed outlines wound the same way. When takes_shaft,
// the first starts from a point on the axis behind the shaft's end, which a shaft entering from behind covers, and
// its vertex tip reaches furthest forward.
struct HeadShape { std::vector<QPolygonF> parts; qreal trim = 0; bool takes_shaft = false; qsizetype tip = 0; };
HeadShape head_shape(Head, const QPointF &tip, const QPointF &out, const Metrics &, qreal shaft_w);

// What an arrow-styled item paints. fill is the whole body under the winding rule, its pieces free to overlap;
// outline is the same region as loops that do not cross, for strokes and hit tests. A hollow body paints only
// a band outline_w deep inside its outline.
struct Body { QPainterPath fill, outline; bool hollow = false; qreal outline_w = 0; };
void paint_body(QPainter *, const Body &, const QColor &);

// One loop round a shaft, given as its two sides from start to end, and the heads at its ends: each side is cut
// where it crosses into a head and the head's outline outside the shaft is spliced in. An end without a head gets a
// round cap as wide as the shaft there. None unless each side crosses each head once and nothing else meets.
std::optional<QPainterPath> joined_outline(const QPolygonF &up, const QPolygonF &down, const HeadShape &start, const HeadShape &end);
// Pieces wound the same way in one path under the winding rule: where they overlap it fills once, with no
// boolean operation between them.
QPainterPath composed(const std::vector<QPainterPath> &pieces);
// The outline of the same pieces: loops that do not cross, within a hundredth of a pixel of their union.
QPainterPath outline_of(const std::vector<QPainterPath> &pieces);
// A side of a shaft with the small loops a bend tighter than the shaft folds into it cut out: wherever it crosses
// itself within reach[i] along its length from vertex i, the part between the crossings goes.
QPolygonF unfolded(const QPolygonF &side, const std::vector<qreal> &reach);
// The sides of a shaft along line, width[i] wide at line[i], the +perp one first, both from its start: half the
// width out either way, square to the tangents u_a and u_b at the ends and to the neighbours' chord in between, and
// unfolded within twice the width.
std::pair<QPolygonF, QPolygonF> shaft_sides(const std::vector<QPointF> &line, const std::vector<qreal> &width, const QPointF &u_a, const QPointF &u_b);
// The same shaft as pieces: the loop round it, or where a bend folds that loop over itself, the loops round runs of
// it that do not fold, each run sharing its end with the next.
std::vector<QPainterPath> shaft_pieces(const std::vector<QPointF> &line, const std::vector<qreal> &width, const QPointF &u_a, const QPointF &u_b);
QPainterPath round_end(const QPointF &center, qreal radius);

// The body of an arrow-styled polyline through points: shaft, joins and heads filled once, so a translucent colour
// does not darken where pieces overlap. The shaft keeps one width throughout, tapering styles included, so the start
// of a long path stays visible. Empty when fewer than two points are left after dropping repeats.
Body polyline_body(const QList<QPointF> &points, const QString &style, qreal base_width);
}

#pragma once
#include <QList>
#include <QPainterPath>
#include <QPointF>
#include <QString>
#include <array>
#include <optional>

namespace jietuba::arrow_shape {
constexpr qreal SWEPT_NECK_LEN_RATIO = 1.62, SWEPT_BARB_DEPTH_RATIO = 1.96, SWEPT_NECK_HALF_RATIO = .4;

enum class Head { None, Solid, Swept, Open, Bar, BarSolid };
enum class Shaft { Taper, Even, Line };
struct Spec { Shaft shaft; Head start, end; bool hollow; };
struct Metrics {
    qreal line_w, head_half, head_len, wing_len, wing_w, open_notch, bar_half;
    qreal sweep_len, sweep_depth, sweep_neck_half, neck_w, tail_w, outline_w;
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
qreal head_trim(Head, const Metrics &);
QPainterPath head_path(Head, const QPointF &tip, const QPointF &out_dir, const Metrics &);
QPainterPath solid_head_path(const QPointF &, const QPointF &, qreal head_len, qreal head_half);
QPainterPath swept_head_path(const QPointF &, const QPointF &, const Metrics &);
QPainterPath open_head_path(const QPointF &, const QPointF &, qreal wing_len, qreal wing_w, qreal notch);
QPainterPath bar_path(const QPointF &, const QPointF &, qreal bar_half, qreal thickness);

// The filled outline of an arrow-styled polyline through points: shaft, joins and heads as one
// path filled once, so a translucent colour does not darken where pieces overlap. The shaft keeps
// one width throughout, tapering styles included, so the start of a long path stays visible. Empty
// when fewer than two points are left after dropping repeats. A hollow style returns only its outline;
// filled, if given, receives the whole shape for hit testing.
QPainterPath polyline_path(const QList<QPointF> &points, const QString &style, qreal base_width, QPainterPath *filled = nullptr);
}

#include "text_recognition/ruled_table.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <numeric>
#include <set>

namespace jietuba::text_table {
namespace {
// Steps of one channel between neighbouring pixels: light borders and shaded rows differ by little.
constexpr int EDGE = 4;
// In a picture that went through lossy compression, where flat areas are not flat.
constexpr int NOISY_EDGE = 6;
constexpr int SMOOTH = 4;
constexpr int GRADIENT = 2;

int step(QRgb a, QRgb b) {
    if (a == b) return 0;
    return std::max({std::abs(qRed(a) - qRed(b)), std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
}

// Pixels by lines: the picture itself, and turned so that its columns are lines.
struct Plane {
    int length = 0, lines = 0;
    std::vector<QRgb> pixels;
    const QRgb *line(int k) const { return pixels.data() + static_cast<size_t>(k) * length; }
};

Plane plane_of(const QImage &image) {
    Plane p{image.width(), image.height(), {}};
    p.pixels.resize(static_cast<size_t>(p.length) * p.lines);
    for (int y = 0; y < p.lines; ++y) std::memcpy(p.pixels.data() + static_cast<size_t>(y) * p.length, image.constScanLine(y), sizeof(QRgb) * p.length);
    return p;
}

template <class T>
std::vector<T> turned(const std::vector<T> &from, int width, int height) {
    std::vector<T> to(from.size());
    constexpr int BLOCK = 32;
    for (int by = 0; by < height; by += BLOCK)
        for (int bx = 0; bx < width; bx += BLOCK)
            for (int y = by; y < std::min(height, by + BLOCK); ++y)
                for (int x = bx; x < std::min(width, bx + BLOCK); ++x) to[static_cast<size_t>(x) * height + y] = from[static_cast<size_t>(y) * width + x];
    return to;
}

// Averages each pixel with those beside it on its line, leaving out text: ripples even out, a line does not.
void smooth(Plane &plane, const std::vector<uint8_t> &text) {
    const int n = plane.length;
    std::vector<std::array<int, 4>> sum(n + 1);
    for (int y = 0; y < plane.lines; ++y) {
        QRgb *line = plane.pixels.data() + static_cast<size_t>(y) * n;
        const uint8_t *t = text.data() + static_cast<size_t>(y) * n;
        for (int x = 0; x < n; ++x) {
            sum[x + 1] = sum[x];
            if (t[x]) continue;
            sum[x + 1][0] += qRed(line[x]);
            sum[x + 1][1] += qGreen(line[x]);
            sum[x + 1][2] += qBlue(line[x]);
            ++sum[x + 1][3];
        }
        for (int x = 0; x < n; ++x) {
            const auto &a = sum[std::max(0, x - SMOOTH)], &b = sum[std::min(n, x + SMOOTH + 1)];
            if (const int k = b[3] - a[3]) line[x] = qRgb((b[0] - a[0] + k / 2) / k, (b[1] - a[1] + k / 2) / k, (b[2] - a[2] + k / 2) / k);
        }
    }
}

// An edge between lines at - 1 and at, from a to b along them.
struct Edge {
    int at, a, b, id;
    double strength = 0;  // its mean step
    bool operator<(const Edge &o) const { return std::tie(at, a, b, id) < std::tie(o.at, o.a, o.b, o.id); }
};
using Edges = std::vector<Edge>;

// Where words stand. They bridge an edge that shows on both sides of them and are none themselves.
struct Field {
    Plane plane;
    std::vector<uint8_t> text;
    int least_step = EDGE;
    Edges edges;
    std::vector<std::vector<std::pair<int, int>>> pieces;  // by id: the parts of an edge that show
    bool hidden(int at, int x) const {
        const int k = std::clamp(at - 1, 0, plane.lines - 2);
        return text[static_cast<size_t>(k) * plane.length + x] || text[static_cast<size_t>(k + 1) * plane.length + x];
    }
};

void fill(std::vector<uint8_t> &mask, int width, int height, int x0, int x1, int y0, int y1) {
    x0 = std::clamp(x0, 0, width);
    x1 = std::clamp(x1, 0, width);
    for (int y = std::clamp(y0, 0, height); y < std::clamp(y1, 0, height); ++y)
        if (x0 < x1) std::fill(mask.begin() + static_cast<ptrdiff_t>(y) * width + x0, mask.begin() + static_cast<ptrdiff_t>(y) * width + x1, uint8_t{1});
}

void find_edges(Field &field, bool level, double least, int gap, double close, const std::vector<RuledWord> &words) {
    const auto &plane = field.plane;
    const int n = plane.length;
    auto consider = [&](int y, int x0, int x1, int count) {
        std::vector<std::pair<int, int>> shown;
        const QRgb *p = plane.line(y), *q = plane.line(y + 1);
        double strength = 0;
        for (int x = x0; x < x1; ++x) {
            if (field.hidden(y + 1, x)) continue;
            const int s = step(p[x], q[x]);
            if (s < field.least_step) continue;
            strength += s;
            if (!shown.empty() && x - shown.back().second <= gap) shown.back().second = x + 1;
            else shown.push_back({x, x + 1});
        }
        strength /= std::max(1, count);
        // In a gradient, and in a photograph, every line steps; ripples grow with the edge they lie beside.
        const double slope = field.least_step == EDGE ? GRADIENT : std::max(5.0, 0.15 * strength);
        std::array<int, 5> steps{};
        for (int k = 1; k <= 5; ++k) {
            const int x = x0 + static_cast<int>((x1 - 1 - x0) * k / 6.0);
            for (int v = std::max(0, y - 4); v < std::min(plane.lines - 1, y + 5); ++v) steps[k - 1] += step(plane.line(v)[x], plane.line(v + 1)[x]) >= slope;
        }
        std::sort(steps.begin(), steps.end());
        if (steps[2] > 5) return;
        // The feet and heads of letters: along words, and broken. Compression blurs them into whole ones.
        const bool rippled = field.least_step != EDGE;
        if (rippled || (level && count < 0.9 * (x1 - x0))) {
            const double beside = rippled ? 0.4 * close : 0;
            double along = 0;
            for (const auto &w : words) {
                const auto [from, to, a, b] = level ? std::array{w.y0, w.y1 + 2, w.x0, w.x1} : std::array{w.x0, w.x1, w.y0, w.y1};
                if (from - beside <= y + 1 && y + 1 <= to + beside) along += std::max(0.0, std::min<double>(b, x1) - std::max<double>(a, x0));
            }
            if (along >= 0.6 * (x1 - x0) && (level || x1 - x0 < 4 * close)) return;
        }
        field.edges.push_back({y + 1, x0, x1, static_cast<int>(field.pieces.size()), strength});
        field.pieces.push_back(std::move(shown));
    };
    for (int y = 0; y + 1 < plane.lines; ++y) {
        const QRgb *p = plane.line(y), *q = plane.line(y + 1);
        if (!std::memcmp(p, q, sizeof(QRgb) * n)) continue;
        const uint8_t *t0 = field.text.data() + static_cast<size_t>(y) * n, *t1 = t0 + n;
        int start = -1, last = 0, first = -1, end = 0, count = 0;
        auto flush = [&] {
            if (start >= 0 && last - start >= least && first >= 0 && end - first >= least && count >= 0.5 * (end - first)) consider(y, first, end, count);
            start = first = -1;
            count = 0;
        };
        for (int x = 0; x < n; ++x) {
            const bool hidden = t0[x] | t1[x];
            const bool real = !hidden && p[x] != q[x] && step(p[x], q[x]) >= field.least_step;
            if (!hidden && !real) continue;
            if (start >= 0 && x - last > gap) flush();
            if (start < 0) start = x;
            last = x + 1;
            if (!real) continue;
            if (first < 0) first = x;
            end = x + 1;
            ++count;
        }
        flush();
    }
    // The ripples compression leaves beside a line are far weaker than it.
    if (field.least_step == EDGE) return;
    const auto all = field.edges;  // in the order of their places
    std::erase_if(field.edges, [&](const Edge &e) {
        auto near = std::lower_bound(all.begin(), all.end(), e.at - close, [](const Edge &o, double at) { return o.at < at; });
        for (; near != all.end() && near->at <= e.at + close; ++near)
            if (near->id != e.id && near->strength >= 2.5 * e.strength && std::min(near->b, e.b) - std::max(near->a, e.a) >= 0.7 * (e.b - e.a)) return true;
        return false;
    });
}

class Sets {
public:
    explicit Sets(int n) : up_(n) { std::iota(up_.begin(), up_.end(), 0); }
    int find(int i) {
        while (up_[i] != i) i = up_[i] = up_[up_[i]];
        return i;
    }
    void join(int a, int b) { up_[find(a)] = find(b); }

private:
    std::vector<int> up_;
};

struct Hull {
    double x0, x1, y0, y1;
};
Hull hull_of(const Edges &h, const Edges &v) {
    Hull r{1e18, -1e18, 1e18, -1e18};
    for (const auto &e : h) r = {std::min<double>(r.x0, e.a), std::max<double>(r.x1, e.b), std::min<double>(r.y0, e.at), std::max<double>(r.y1, e.at)};
    for (const auto &e : v) r = {std::min<double>(r.x0, e.at), std::max<double>(r.x1, e.at), std::min<double>(r.y0, e.a), std::max<double>(r.y1, e.b)};
    return r;
}

// The positions of a grid's lines: edges close to each other are the two sides of one line.
struct Lines {
    std::vector<double> at;
    std::map<int, int> of;
    Lines(const Edges &edges, double from, double to, double near) {
        std::set<int> values{static_cast<int>(from), static_cast<int>(to)};
        for (const auto &e : edges) values.insert(e.at);
        std::vector<std::pair<int, int>> spans;
        for (int v : values) {
            if (spans.empty() || v - spans.back().second > near || v - spans.back().first > 2.2 * near) spans.push_back({v, v});
            else spans.back().second = v;
            of[v] = static_cast<int>(spans.size()) - 1;
        }
        for (const auto &s : spans) at.push_back((s.first + s.second) / 2.0);
    }
    int count() const { return static_cast<int>(at.size()) - 1; }
};

struct Grid {
    std::vector<double> xs, ys;
    std::vector<uint8_t> above, left;  // whether the line above, and left of, box (i, j) is drawn
    int rows() const { return static_cast<int>(ys.size()) - 1; }
    int columns() const { return static_cast<int>(xs.size()) - 1; }
    uint8_t &hs(int i, int j) { return above[static_cast<size_t>(i) * columns() + j]; }
    uint8_t &vs(int i, int j) { return left[static_cast<size_t>(i) * (columns() + 1) + j]; }
    int row_at(double y) const { return static_cast<int>(std::lower_bound(ys.begin(), ys.end(), y) - ys.begin()) - 1; }
    int column_at(double x) const { return static_cast<int>(std::lower_bound(xs.begin(), xs.end(), x) - xs.begin()) - 1; }
};

double mid_x(const RuledWord &w) { return (w.x0 + w.x1) / 2; }
double mid_y(const RuledWord &w) { return (w.y0 + w.y1) / 2; }

struct Region;

class Reader {
public:
    Reader(const QImage &image, const std::vector<RuledWord> &words) : image_(image.convertToFormat(QImage::Format_RGB32)), words_(words) {
        for (int k = 0; k < static_cast<int>(words.size()); ++k)
            if (!words[k].mark) texts_.push_back(k);
    }
    std::optional<RuledTable> read();

private:
    void look();
    bool noisy() const;
    std::optional<Grid> grid_of(Edges h, Edges v);
    void mark_sides(Grid &g, const Lines &ys, const Lines &xs, const Edges &h, const Edges &v) const;
    bool inked(double x0, double y0, double x1, double y1) const;
    std::pair<double, double> around(const Grid &g, int i, int j) const;
    bool cut_through(const Grid &g, int i) const;
    std::vector<std::vector<int>> lines_in(std::vector<int> words) const;
    bool open_column(const std::vector<int> &words) const;
    void mend(Grid &g) const;
    std::optional<RuledTable> cells_of(Grid g, int inside);
    bool apart(const std::vector<Region> &regions, const std::vector<int> &use) const;
    bool stacked(const Grid &g, const std::vector<Region> &regions, const std::vector<int> &use, int columns) const;
    void crown(RuledTable &table) const;
    bool partial(const RuledTable &table) const;

    QImage image_;
    const std::vector<RuledWord> &words_;
    std::vector<int> texts_;  // the words that are no marks
    double th_ = 0;
    bool rippled_ = false;
    Field level_, upright_;
};

// Lossy compression leaves faint ripples around text; a screenshot is flat there.
bool Reader::noisy() const {
    int seen = 0, rippled = 0;
    for (int k : texts_) {
        const auto &w = words_[k];
        const int x0 = std::max(0, static_cast<int>(w.x0)), x1 = std::min(image_.width(), static_cast<int>(w.x1));
        if (x1 - x0 < 6) continue;
        int small = 0, count = 0;
        for (const int y : {static_cast<int>(w.y0) - 4, static_cast<int>(w.y0) - 3, static_cast<int>(w.y0) - 2, static_cast<int>(std::ceil(w.y1)) + 1, static_cast<int>(std::ceil(w.y1)) + 2, static_cast<int>(std::ceil(w.y1)) + 3}) {
            if (y < 0 || y >= image_.height()) continue;
            const auto *line = reinterpret_cast<const QRgb *>(image_.constScanLine(y));
            for (int x = x0 + 1; x < x1; ++x) {
                const int s = step(line[x - 1], line[x]);
                small += s > 0 && s < 8;
                ++count;
            }
        }
        if (!count) continue;
        ++seen;
        rippled += small > 0.15 * count;
    }
    return rippled > 0.2 * seen;
}

void Reader::look() {
    const int width = image_.width(), height = image_.height();
    level_.plane = plane_of(image_);
    level_.text.assign(static_cast<size_t>(width) * height, 0);
    std::vector<uint8_t> upright(level_.text.size(), 0);
    std::map<int, std::vector<int>> lines;
    for (int k = 0; k < static_cast<int>(words_.size()); ++k) lines[words_[k].line].push_back(k);
    for (auto &[line, members] : lines) {
        std::stable_sort(members.begin(), members.end(), [&](int a, int b) { return words_[a].x0 < words_[b].x0; });
        for (size_t k = 0; k < members.size(); ++k) {
            const auto &w = words_[members[k]];
            const double h = w.y1 - w.y0;
            fill(level_.text, width, height, static_cast<int>(w.x0) - 1, static_cast<int>(w.x1) + 2, static_cast<int>(w.y0 + 0.2 * h), static_cast<int>(std::ceil(w.y1 - 0.2 * h)));
            // A line may touch the side of a word, but not run between the characters of one line.
            const RuledWord *before = k > 0 ? &words_[members[k - 1]] : nullptr, *after = k + 1 < members.size() ? &words_[members[k + 1]] : nullptr;
            const double x0 = before && w.x0 - before->x1 < 0.3 * h ? before->x1 - 1 : w.x0 + 0.1 * h;
            const double x1 = after && after->x0 - w.x1 < 0.3 * h ? w.x1 + 1 : std::ceil(w.x1 - 0.1 * h);
            fill(upright, width, height, static_cast<int>(x0), static_cast<int>(x1), static_cast<int>(w.y0) - 1, static_cast<int>(w.y1) + 2);
        }
    }
    upright_.plane = {height, width, turned(level_.plane.pixels, width, height)};
    upright_.text = turned(upright, width, height);
    rippled_ = noisy();
    if (rippled_) {
        level_.least_step = upright_.least_step = NOISY_EDGE;
        smooth(level_.plane, level_.text);
        smooth(upright_.plane, upright_.text);
    }
    const int gap = std::max(2, static_cast<int>(std::nearbyint(0.2 * th_)));
    find_edges(level_, true, 1.2 * th_, gap, 0.6 * th_, words_);
    find_edges(upright_, false, 0.9 * th_, gap, 0.6 * th_, words_);
}

void Reader::mark_sides(Grid &g, const Lines &ys, const Lines &xs, const Edges &h, const Edges &v) const {
    g.xs = xs.at;
    g.ys = ys.at;
    const int R = g.rows(), C = g.columns();
    g.above.assign(static_cast<size_t>(R + 1) * C, 0);
    g.left.assign(static_cast<size_t>(R) * (C + 1), 0);
    // Along one line of the grid: a side is drawn when most of what can be seen of it is.
    auto along = [&](const Field &field, const Edges &edges, const Lines &own, const std::vector<double> &cross, const std::function<void(int, int)> &drawn) {
        std::vector<std::vector<const Edge *>> by(own.at.size());
        for (const auto &e : edges) by[own.of.at(e.at)].push_back(&e);
        const int n = field.plane.length;
        std::vector<int> on(n + 2), seen(n + 2);
        std::vector<uint8_t> mark(n + 1);
        for (int k = 0; k < static_cast<int>(by.size()); ++k) {
            if (by[k].empty()) continue;
            std::fill(mark.begin(), mark.end(), uint8_t{0});
            for (const Edge *e : by[k])
                for (const auto &[a, b] : field.pieces[e->id]) std::fill(mark.begin() + a, mark.begin() + b, uint8_t{1});
            const int at = static_cast<int>(std::nearbyint(own.at[k]));
            for (int x = 0; x <= n; ++x) {
                on[x + 1] = on[x] + mark[x];
                seen[x + 1] = seen[x] + (mark[x] || x == n || !field.hidden(at, x));
            }
            for (int j = 0; j + 1 < static_cast<int>(cross.size()); ++j) {
                const int a = std::max(0, static_cast<int>(std::nearbyint(cross[j] + 0.1 * th_)));
                const int b = std::min(std::max(static_cast<int>(std::nearbyint(cross[j + 1] - 0.1 * th_)), a + 1), n + 1);
                if (a < b && seen[b] - seen[a] >= 2 && on[b] - on[a] >= 0.6 * (seen[b] - seen[a])) drawn(k, j);
            }
        }
    };
    along(level_, h, ys, g.xs, [&](int i, int j) { g.hs(i, j) = 1; });
    along(upright_, v, xs, g.ys, [&](int j, int i) { g.vs(i, j) = 1; });
}

std::optional<Grid> Reader::grid_of(Edges h, Edges v) {
    const double near = (rippled_ ? 0.6 : 0.4) * th_;
    auto box = hull_of(h, v);
    // Cut inside the frame, a row across the whole table has no line but the one towards the others.
    const bool cut_off = !rippled_ && std::any_of(h.begin(), h.end(), [](const Edge &e) { return e.a == 0; }) && std::any_of(h.begin(), h.end(), [&](const Edge &e) { return e.b >= image_.width(); }) &&
                         std::none_of(v.begin(), v.end(), [&](const Edge &e) { return (e.at <= 3 || e.at >= image_.width() - 3) && e.b - e.a >= 0.5 * (box.y1 - box.y0); });
    if (cut_off) {
        auto row_in = [&](double y0, double y1) {
            return y1 - y0 >= 0.8 * th_ && y1 - y0 <= 3.5 * th_ && std::any_of(texts_.begin(), texts_.end(), [&](int k) { return y0 < mid_y(words_[k]) && mid_y(words_[k]) < y1; });
        };
        if (row_in(0, box.y0)) box.y0 = 0;
        if (row_in(box.y1, image_.height())) box.y1 = image_.height();
    }
    Grid g;
    for (int round = 0; round < 6; ++round) {
        const Lines ys(h, box.y0, box.y1, near), xs(v, box.x0, box.x1, near);
        const int R = ys.count(), C = xs.count();
        if (R < 2 || C < 2) return std::nullopt;
        if (R * C > 6000) return std::nullopt;
        mark_sides(g, ys, xs, h, v);
        auto within = [&](const RuledWord &w, int i, int j0, int j1) { return g.ys[i] < mid_y(w) && mid_y(w) < g.ys[i + 1] && g.xs[j0] < mid_x(w) && mid_x(w) < g.xs[j1]; };
        auto level = [&](int i, int j0, int j1) {
            for (int j = j0; j < j1; ++j)
                if (g.hs(i, j)) return true;
            return false;
        };
        auto upright = [&](int j, int i0, int i1) {
            for (int i = i0; i < i1; ++i)
                if (g.vs(i, j)) return true;
            return false;
        };
        auto divided = [&](int i) {
            for (int j = 1; j < C; ++j)
                if (g.vs(i, j)) return true;
            return false;
        };
        // An outer band closed by no drawn line, and divided by none or with a word across that side,
        // is not part of the table; a row cut by the edge of the picture shows its two sides, unless
        // these are cut off too.
        auto sided = [&](int i) {
            return (cut_off || (g.vs(i, 0) && g.vs(i, C))) && std::any_of(texts_.begin(), texts_.end(), [&](int k) { return within(words_[k], i, 0, C); });
        };
        // The frame of the other rows stops short of this one.
        auto outside = [&](int i, int next) { return !g.vs(i, 0) && !g.vs(i, C) && g.vs(next, 0) && g.vs(next, C); };
        auto loose = [&](int i, double y, bool up) {
            return std::any_of(texts_.begin(), texts_.end(), [&](int k) { return within(words_[k], i, 0, C) && (up ? words_[k].y0 < y - 0.2 * th_ : words_[k].y1 > y + 0.2 * th_); });
        };
        bool cut = false;
        if (R > 2 && !level(0, 0, C) && !(g.ys[0] <= 3 && sided(0)) && (!divided(0) || loose(0, g.ys[0], true) || outside(0, 1))) {
            box.y0 = g.ys[1];
            cut = true;
        }
        if (R > 2 && !level(R, 0, C) && !(g.ys[R] >= image_.height() - 3 && sided(R - 1)) && (!divided(R - 1) || loose(R - 1, g.ys[R], false) || outside(R - 1, R - 2))) {
            box.y1 = g.ys[R - 1];
            cut = true;
        }
        auto stubs = [&](int j) {
            for (int i = 1; i < R; ++i)
                if (g.hs(i, j)) return true;
            return false;
        };
        if (C > 2 && !upright(0, 0, R) && !stubs(0)) {
            box.x0 = g.xs[1];
            cut = true;
        }
        if (C > 2 && !upright(C, 0, R) && !stubs(C - 1)) {
            box.x1 = g.xs[C - 1];
            cut = true;
        }
        if (cut) {
            std::erase_if(h, [&](const Edge &e) { return e.at < box.y0 - near || e.at > box.y1 + near || e.b <= box.x0 || e.a >= box.x1; });
            std::erase_if(v, [&](const Edge &e) { return e.at < box.x0 - near || e.at > box.x1 + near || e.b <= box.y0 || e.a >= box.y1; });
            if (h.size() < 2 || v.size() < 2) return std::nullopt;
            continue;
        }
        // A line that divides hardly anything is the edge of a picture or a bar, unless it parts two
        // words of the head.
        auto parts_head = [&](int j) {
            for (int i = 0; i < std::min(3, R); ++i) {
                if (!g.vs(i, j)) continue;
                auto holds = [&](int k) { return std::any_of(texts_.begin(), texts_.end(), [&](int w) { return within(words_[w], i, k, k + 1); }); };
                if (holds(j - 1) && holds(j)) return true;
            }
            return false;
        };
        // Strokes of characters one above the other: they touch the text on every row, and the next
        // character stands right behind.
        auto strokes = [&](int j) {
            for (int i = 0; i < R; ++i) {
                if (!g.vs(i, j)) continue;
                const auto [left, right] = around(g, i, j);
                if (right - left >= 0.8 * th_ || std::min(g.xs[j] - left, right - g.xs[j]) >= 0.15 * th_) return false;
            }
            return true;
        };
        std::set<int> drop_x, drop_y;
        for (int j = 1; j < C; ++j) {
            double length = 0;
            for (int i = 0; i < R; ++i) length += g.vs(i, j) ? g.ys[i + 1] - g.ys[i] : 0;
            if (length < 0.5 * (g.ys[R] - g.ys[0]) && strokes(j)) drop_x.insert(j);
            if (rippled_ ? length < 0.3 * (g.ys[R] - g.ys[0]) : length < 0.12 * (g.ys[R] - g.ys[0]) && !parts_head(j)) drop_x.insert(j);
        }
        for (int i = 1; i < R; ++i) {
            double length = 0;
            for (int j = 0; j < C; ++j) length += g.hs(i, j) ? g.xs[j + 1] - g.xs[j] : 0;
            if (length < std::max((rippled_ ? 0.2 : 0.03) * (g.xs[C] - g.xs[0]), 1.5 * th_)) drop_y.insert(i);
        }
        if (drop_x.empty() && drop_y.empty()) break;
        std::erase_if(v, [&](const Edge &e) { return drop_x.count(xs.of.at(e.at)) > 0; });
        std::erase_if(h, [&](const Edge &e) { return drop_y.count(ys.of.at(e.at)) > 0; });
        if (h.size() < 2 || v.size() < 2) return std::nullopt;
    }
    for (int j = 0; j < g.columns(); ++j) g.hs(0, j) = g.hs(g.rows(), j) = 1;
    for (int i = 0; i < g.rows(); ++i) g.vs(i, 0) = g.vs(i, g.columns()) = 1;
    return g;
}

// Whether the edge of the picture runs through what a row at it holds.
bool Reader::cut_through(const Grid &g, int i) const {
    const QRgb *line = reinterpret_cast<const QRgb *>(image_.constScanLine(i == 0 ? 0 : image_.height() - 1));
    auto luma = [&](int x) { return (qRed(line[x]) * 19595 + qGreen(line[x]) * 38470 + qBlue(line[x]) * 7471 + 0x8000) >> 16; };
    int strokes = 0;
    for (int j = 0; j < g.columns(); ++j) {
        const int a = std::clamp(static_cast<int>(g.xs[j] + 0.2 * th_), 0, image_.width() - 1), b = std::clamp(static_cast<int>(g.xs[j + 1] - 0.2 * th_), 0, image_.width() - 1);
        std::array<int, 256> hist{};
        for (int x = a; x < b; ++x) ++hist[luma(x)];
        const int back = static_cast<int>(std::max_element(hist.begin(), hist.end()) - hist.begin());
        for (int x = a + 1; x < b; ++x) strokes += std::abs(luma(x) - back) > 60 && std::abs(luma(x - 1) - back) <= 60;
    }
    return strokes >= 2;
}

// Where the text of a row ends before a line and goes on behind it.
std::pair<double, double> Reader::around(const Grid &g, int i, int j) const {
    double left = -1e18, right = 1e18;
    for (int k : texts_)
        if (const auto &w = words_[k]; g.ys[i] < mid_y(w) && mid_y(w) < g.ys[i + 1]) {
            if (mid_x(w) < g.xs[j]) left = std::max(left, w.x1);
            else right = std::min(right, w.x0);
        }
    return {left, right};
}

// Whether an area holds something the size of a character that is no picture.
bool Reader::inked(double x0, double y0, double x1, double y1) const {
    const double m = 0.15 * th_;
    const int xa = std::clamp(static_cast<int>(x0 + m), 0, image_.width()), xb = std::clamp(static_cast<int>(x1 - m), 0, image_.width());
    const int ya = std::clamp(static_cast<int>(y0 + m), 0, image_.height()), yb = std::clamp(static_cast<int>(y1 - m), 0, image_.height());
    if (xb <= xa || yb <= ya || (xb - xa) * (yb - ya) < 20) return false;
    std::array<int, 256> hist{};
    auto luma = [&](int x, int y) {
        const QRgb p = reinterpret_cast<const QRgb *>(image_.constScanLine(y))[x];
        return (qRed(p) * 19595 + qGreen(p) * 38470 + qBlue(p) * 7471 + 0x8000) >> 16;
    };
    for (int y = ya; y < yb; ++y)
        for (int x = xa; x < xb; ++x) ++hist[luma(x, y)];
    const int back = static_cast<int>(std::max_element(hist.begin(), hist.end()) - hist.begin());
    int left = xb, right = -1, up = yb, down = -1, count = 0;
    for (int y = ya; y < yb; ++y)
        for (int x = xa; x < xb; ++x) {
            if (std::abs(luma(x, y) - back) <= 60) continue;
            left = std::min(left, x);
            right = std::max(right, x);
            up = std::min(up, y);
            down = std::max(down, y);
            ++count;
        }
    if (count < 4) return false;
    const double h = down - up + 1, w = right - left + 1;
    return (h <= 1.5 * th_ && count < 0.75 * h * w) || (h <= 0.35 * th_ && w <= 1.5 * th_);
}

std::vector<std::vector<int>> Reader::lines_in(std::vector<int> words) const {
    std::stable_sort(words.begin(), words.end(), [&](int a, int b) { return mid_y(words_[a]) < mid_y(words_[b]); });
    std::vector<std::vector<int>> lines;
    for (int w : words) {
        if (lines.empty() || mid_y(words_[w]) - mid_y(words_[lines.back().front()]) >= 0.5 * th_) lines.emplace_back();
        lines.back().push_back(w);
    }
    return lines;
}

// Whether the words of many rows leave the same upright gap free: columns with no line between them.
bool Reader::open_column(const std::vector<int> &words) const {
    if (words.size() < 6) return false;
    auto rows = lines_in(words);
    if (rows.size() < 3) return false;
    std::vector<std::vector<std::pair<double, double>>> gaps;
    for (auto &r : rows) {
        std::stable_sort(r.begin(), r.end(), [&](int a, int b) { return words_[a].x0 < words_[b].x0; });
        gaps.emplace_back();
        for (size_t k = 0; k + 1 < r.size(); ++k)
            if (words_[r[k + 1]].x0 - words_[r[k]].x1 > 0.9 * th_) gaps.back().push_back({words_[r[k]].x1, words_[r[k + 1]].x0});
    }
    const double n = static_cast<double>(rows.size());
    for (const auto &row : gaps)
        for (const auto &[lo, hi] : row) {
            const double m = (lo + hi) / 2;
            const auto open = std::count_if(gaps.begin(), gaps.end(), [&](const auto &g) { return std::any_of(g.begin(), g.end(), [&](const auto &s) { return s.first < m && m < s.second; }); });
            const auto closed = std::count_if(rows.begin(), rows.end(), [&](const auto &r) { return std::any_of(r.begin(), r.end(), [&](int w) { return words_[w].x0 < m && m < words_[w].x1; }); });
            if (open >= std::max(3.0, 0.5 * n) && closed <= 0.15 * n) return true;
            if (open >= std::max(3.0, 0.25 * n) && hi - lo > 2 * th_ && closed == 0) return true;
        }
    return false;
}

struct Region {
    int r0, r1, c0, c1;
    bool square;
    std::vector<int> words, marks;
    std::vector<std::pair<int, int>> boxes;
};

std::vector<Region> regions_of(Grid &g) {
    const int R = g.rows(), C = g.columns();
    Sets sets(R * C);
    for (int i = 0; i < R; ++i)
        for (int j = 0; j < C; ++j) {
            if (j + 1 < C && !g.vs(i, j + 1)) sets.join(i * C + j, i * C + j + 1);
            if (i + 1 < R && !g.hs(i + 1, j)) sets.join(i * C + j, (i + 1) * C + j);
        }
    std::vector<Region> out;
    std::map<int, int> index;
    for (int i = 0; i < R; ++i)
        for (int j = 0; j < C; ++j) {
            const auto [it, added] = index.insert({sets.find(i * C + j), static_cast<int>(out.size())});
            if (added) out.push_back({i, i + 1, j, j + 1, true, {}, {}, {}});
            auto &r = out[it->second];
            r.r0 = std::min(r.r0, i);
            r.r1 = std::max(r.r1, i + 1);
            r.c0 = std::min(r.c0, j);
            r.c1 = std::max(r.c1, j + 1);
            r.boxes.push_back({i, j});
        }
    for (auto &r : out) r.square = static_cast<int>(r.boxes.size()) == (r.r1 - r.r0) * (r.c1 - r.c0);
    return out;
}

// Compression wipes out faint lines in places: they are drawn on where words stand on both sides.
void Reader::mend(Grid &g) const {
    const int R = g.rows(), C = g.columns();
    std::vector<std::vector<int>> in(static_cast<size_t>(R) * C);
    for (int k : texts_)
        if (const int i = g.row_at(mid_y(words_[k])), j = g.column_at(mid_x(words_[k])); 0 <= i && i < R && 0 <= j && j < C) in[static_cast<size_t>(i) * C + j].push_back(k);
    auto parted = [&](const std::vector<int> &a, const std::vector<int> &b, double RuledWord::*lo, double RuledWord::*hi, double least) {
        if (a.empty() || b.empty()) return false;
        double end = -1e18, start = 1e18;
        for (int k : a) end = std::max(end, words_[k].*hi);
        for (int k : b) start = std::min(start, words_[k].*lo);
        return start - end >= least * th_;
    };
    const Grid seen = g;
    auto shown = [&](int count, int of) { return count >= 0.5 * of; };
    for (int j = 1; j < C; ++j) {
        int drawn = 0;
        for (int i = 0; i < R; ++i) drawn += seen.left[static_cast<size_t>(i) * (C + 1) + j];
        if (!shown(drawn, R)) continue;
        for (int i = 0; i < R; ++i)
            if (!g.vs(i, j) && parted(in[static_cast<size_t>(i) * C + j - 1], in[static_cast<size_t>(i) * C + j], &RuledWord::x0, &RuledWord::x1, 0.6)) g.vs(i, j) = 1;
    }
    for (int i = 1; i < R; ++i) {
        int drawn = 0;
        for (int j = 0; j < C; ++j) drawn += seen.above[static_cast<size_t>(i) * C + j];
        if (!shown(drawn, C)) continue;
        for (int j = 0; j < C; ++j)
            if (!g.hs(i, j) && parted(in[static_cast<size_t>(i - 1) * C + j], in[static_cast<size_t>(i) * C + j], &RuledWord::y0, &RuledWord::y1, 0.9)) g.hs(i, j) = 1;
    }
}

// Rows whose words stand apart like columns with no line between them.
bool Reader::apart(const std::vector<Region> &regions, const std::vector<int> &use) const {
    std::set<int> parted, filled;
    for (int k : use) {
        const auto &r = regions[k];
        if (r.words.empty() || r.r1 != r.r0 + 1) continue;
        filled.insert(r.r0);
        if (r.c1 < r.c0 + 2) continue;
        for (auto &line : lines_in(r.words)) {
            std::stable_sort(line.begin(), line.end(), [&](int a, int b) { return words_[a].x0 < words_[b].x0; });
            for (size_t l = 0; l + 1 < line.size(); ++l)
                if (words_[line[l + 1]].x0 - words_[line[l]].x1 > 1.5 * th_) parted.insert(r.r0);
        }
    }
    return parted.size() >= 3 && parted.size() >= 0.4 * static_cast<double>(filled.size());
}

// Rows stacked in one box: every cell holds as many lines, level with those beside them.
bool Reader::stacked(const Grid &g, const std::vector<Region> &regions, const std::vector<int> &use, int columns) const {
    int two = 0, more = 0, filled = 0;
    double end = -1e18;  // where the row before ends
    for (int i = 0; i < g.rows(); ++i) {
        std::vector<std::vector<double>> at;
        for (int k : use) {
            const auto &r = regions[k];
            if (r.words.empty() || r.r0 != i || r.r1 != i + 1) continue;
            at.emplace_back();
            for (const auto &line : lines_in(r.words)) at.back().push_back(mid_y(words_[line.front()]));
        }
        if (at.empty()) continue;
        double first = 1e18, last = -1e18;
        for (const auto &cell : at) {
            first = std::min(first, cell.front());
            last = std::max(last, cell.back());
        }
        const double to_before = first - end;
        end = last;
        if (filled++ == 0) continue;  // the head
        if (at.size() < 2 || at.size() < 0.6 * columns) continue;
        bool same = at[0].size() >= 2;
        for (const auto &cell : at) {
            same &= cell.size() == at[0].size();
            for (size_t l = 0; same && l < cell.size(); ++l) same &= std::abs(cell[l] - at[0][l]) < 0.35 * th_;
        }
        if (!same) continue;
        // A line broken because the next word had no room is no row of its own.
        int free = 0;
        for (int k : use) {
            const auto &r = regions[k];
            if (r.words.empty() || r.r0 != i || r.r1 != i + 1) continue;
            const auto lines = lines_in(r.words);
            double margin = 1e18;
            for (int o : use)
                if (regions[o].c0 == r.c0 && regions[o].c1 == r.c1)
                    for (int w : regions[o].words) margin = std::min({margin, words_[w].x0 - g.xs[r.c0], g.xs[r.c1] - words_[w].x1});
            const double space = g.xs[r.c1] - g.xs[r.c0] - 2 * std::max(0.0, margin) - 0.25 * th_;
            bool room = false;
            for (size_t l = 0; l + 1 < lines.size(); ++l) {
                double a = 1e18, b = -1e18, start = 1e18, width = 0;
                for (int w : lines[l]) {
                    a = std::min(a, words_[w].x0);
                    b = std::max(b, words_[w].x1);
                }
                for (int w : lines[l + 1])
                    if (words_[w].x0 < start) {
                        start = words_[w].x0;
                        width = words_[w].x1 - words_[w].x0;
                    }
                room |= (b - a) + width < space;
            }
            free += room;
        }
        if (free < 0.5 * static_cast<double>(at.size())) continue;
        const double pitch = (at[0].back() - at[0].front()) / static_cast<double>(at[0].size() - 1);
        if (pitch >= 0.85 * to_before && pitch >= 1.15 * th_) ++(at[0].size() == 2 ? two : more);
    }
    return (more && columns >= 3) || (two + more && two + more >= 0.5 * (filled - 1));
}

std::optional<RuledTable> Reader::cells_of(Grid g, int inside) {
    const int R = g.rows(), C = g.columns();
    if (rippled_) mend(g);
    std::vector<Region> regions;
    auto place = [&] {
        regions = regions_of(g);
        std::map<std::pair<int, int>, int> at;
        for (int k = 0; k < static_cast<int>(regions.size()); ++k)
            for (const auto &b : regions[k].boxes) at[b] = k;
        for (int w = 0; w < static_cast<int>(words_.size()); ++w)
            if (const auto it = at.find({g.row_at(mid_y(words_[w])), g.column_at(mid_x(words_[w]))}); it != at.end()) (words_[w].mark ? regions[it->second].marks : regions[it->second].words).push_back(w);
    };
    place();
    // Rows on which the upright lines do not show (white on white): divided where other rows are,
    // unless a word stands there.
    std::vector<uint8_t> lined(R, 0);
    for (int i = 0; i < R; ++i)
        for (int j = 1; j < C; ++j) lined[i] |= g.vs(i, j);
    const auto shown = std::count(lined.begin(), lined.end(), 1);
    if (0.25 * R <= shown && shown < R) {
        bool split = false;
        for (int i = 0; i < R; ++i) {
            if (lined[i]) continue;
            std::vector<int> free;
            std::set<int> filled;
            for (int k : texts_)
                if (const auto &w = words_[k]; g.ys[i] < mid_y(w) && mid_y(w) < g.ys[i + 1])
                    for (int j = 0; j < C; ++j)
                        if (g.xs[j] <= mid_x(w) && mid_x(w) < g.xs[j + 1]) filled.insert(j);
            for (int j = 1; j < C; ++j)
                if (std::none_of(words_.begin(), words_.end(), [&](const RuledWord &w) {
                        return g.ys[i] < mid_y(w) && mid_y(w) < g.ys[i + 1] && w.x0 < g.xs[j] - 0.1 * th_ && w.x1 > g.xs[j] + 0.1 * th_;
                    }))
                    free.push_back(j);
            // The words of a sentence stand a space apart: a line between two of them is chance.
            std::erase_if(free, [&](int j) {
                const auto [left, right] = around(g, i, j);
                return right - left < 0.8 * th_;
            });
            if (free.size() < 0.6 * (C - 1) || filled.size() < 2) continue;
            for (int j : free) g.vs(i, j) = 1;
            split = true;
        }
        if (split) place();
    }
    std::vector<int> use, blank;
    for (int k = 0; k < static_cast<int>(regions.size()); ++k)
        if (regions[k].square) (regions[k].words.empty() ? blank : use).push_back(k);
    if (use.size() < 4) return std::nullopt;

    // Bands with no words of their own go, unless a character no engine read stands there: bars and
    // pictures in cells draw them. A picture's column between lines of its own stays.
    std::set<int> extra;
    auto bands = [&](int n, int Region::*lo, int Region::*hi, const std::vector<double> &drawn, const std::set<int> *rows) {
        std::set<int> own, keep;
        for (int k : use)
            if (regions[k].*hi == regions[k].*lo + 1) own.insert(regions[k].*lo);
        for (int i = 0; i < n; ++i) keep.insert(i);
        for (int i = 0; i < n; ++i) {
            if (own.count(i)) continue;
            // A sliver of what stands beside the table holds no character.
            const bool outer = i == 0 || i == n - 1;
            const bool sliver = rows && outer && g.xs[i + 1] - g.xs[i] < 1.2 * th_;
            // What is left of a line of text beyond the table.
            const bool rest = !rows && outer && (g.ys[i + 1] - g.ys[i] < 1.2 * th_ || ((i == 0 ? g.ys[0] <= 3 : g.ys[n] >= image_.height() - 3) && cut_through(g, i)));
            bool ink = false, alone = false;
            for (int k : blank) {
                const auto &r = regions[k];
                if (r.*lo > i || i >= r.*hi) continue;
                alone |= r.*lo == i && r.*hi == i + 1;
                if (rows && std::none_of(rows->begin(), rows->end(), [&](int row) { return r.r0 <= row && row < r.r1; })) continue;
                if (!inked(g.xs[r.c0], g.ys[r.r0], g.xs[r.c1], g.ys[r.r1])) continue;
                extra.insert(k);
                // The character counts for the band it stands in.
                ink |= !sliver && (r.*hi == r.*lo + 1 || (rows ? inked(g.xs[i], g.ys[r.r0], g.xs[i + 1], g.ys[r.r1]) : inked(g.xs[r.c0], g.ys[i], g.xs[r.c1], g.ys[i + 1])));
            }
            if (rest) {
                keep.erase(i);
                continue;
            }
            if (ink) continue;
            bool any = false, on = true, back = true;
            for (int k : use) {
                const auto &r = regions[k];
                if (r.*lo > i || i >= r.*hi) continue;
                any = true;
                on &= r.*hi > i + 1;
                back &= r.*lo < i;
            }
            // Text over the band always goes on into the same neighbour, and the line between them is
            // drawn on few rows.
            if (!any || (alone && ((on && drawn[i + 1] < 0.5) || (back && keep.count(i - 1) && drawn[i] < 0.5)))) keep.erase(i);
        }
        return keep;
    };
    std::vector<double> level(R + 1, 0), upright(C + 1, 0);
    for (int i = 0; i <= R; ++i)
        for (int j = 0; j < C; ++j) level[i] += g.hs(i, j) ? (g.xs[j + 1] - g.xs[j]) / (g.xs[C] - g.xs[0]) : 0;
    for (int j = 0; j <= C; ++j)
        for (int i = 0; i < R; ++i) upright[j] += g.vs(i, j) ? (g.ys[i + 1] - g.ys[i]) / (g.ys[R] - g.ys[0]) : 0;
    const auto rows = bands(R, &Region::r0, &Region::r1, level, nullptr);
    const auto columns = bands(C, &Region::c0, &Region::c1, upright, &rows);
    auto meets = [](const std::set<int> &kept, int lo, int hi) {
        const auto it = kept.lower_bound(lo);
        return it != kept.end() && *it < hi;
    };
    for (int k : extra)
        if (meets(rows, regions[k].r0, regions[k].r1) && meets(columns, regions[k].c0, regions[k].c1)) use.push_back(k);

    // Regions that are no box: the space between a frame and the table in it, or a cell with a side
    // that does not show. A word of the latter keeps to the box it stands in.
    size_t lost = 0;
    std::vector<int> holes;
    for (int k = 0; k < static_cast<int>(regions.size()); ++k) {
        const auto &r = regions[k];
        if (r.square || r.words.empty() || std::none_of(r.boxes.begin(), r.boxes.end(), [&](const auto &b) { return rows.count(b.first) && columns.count(b.second); })) continue;
        holes.push_back(k);
        lost += r.words.size();
    }
    if (lost > 1 && lost > 0.03 * inside) return std::nullopt;
    for (int k : holes) {
        std::map<std::pair<int, int>, std::vector<int>> single;
        for (int w : regions[k].words) single[{g.row_at(mid_y(words_[w])), g.column_at(mid_x(words_[w]))}].push_back(w);
        for (const auto &[b, words] : single) {
            if (!rows.count(b.first) || !columns.count(b.second)) continue;
            use.push_back(static_cast<int>(regions.size()));
            regions.push_back({b.first, b.first + 1, b.second, b.second + 1, true, words, {}, {b}});
        }
    }

    // Bands no cell begins or ends between are one.
    auto numbered = [&](const std::set<int> &keep, int Region::*lo, int Region::*hi) {
        std::set<int> ends;
        for (int k : use) ends.insert({regions[k].*lo, regions[k].*hi});
        std::map<int, int> number;
        int n = -1, previous = -2;
        for (int i : keep) {
            if (previous < 0 || i != previous + 1 || ends.count(i)) ++n;
            number[i] = n;
            previous = i;
        }
        return number;
    };
    const auto row_no = numbered(rows, &Region::r0, &Region::r1), column_no = numbered(columns, &Region::c0, &Region::c1);
    if (row_no.empty() || column_no.empty()) return std::nullopt;
    RuledTable table;
    table.rows = row_no.rbegin()->second + 1;
    table.columns = column_no.rbegin()->second + 1;
    if (table.rows < 2 || table.columns < 2) return std::nullopt;
    table.box = QRectF(QPointF(g.xs.front(), g.ys.front()), QPointF(g.xs.back(), g.ys.back()));
    std::vector<uint8_t> taken(static_cast<size_t>(table.rows) * table.columns, 0);
    auto range = [](const std::map<int, int> &number, int lo, int hi) -> std::pair<int, int> {
        const auto first = number.lower_bound(lo), end = number.lower_bound(hi);
        return first == end ? std::make_pair(0, -1) : std::make_pair(first->second, std::prev(end)->second);
    };
    auto add = [&](const Region &r) {
        const auto [r0, r1] = range(row_no, r.r0, r.r1);
        const auto [c0, c1] = range(column_no, r.c0, r.c1);
        for (int i = r0; i <= r1; ++i)
            for (int j = c0; j <= c1; ++j)
                if (taken[static_cast<size_t>(i) * table.columns + j]) return;
        if (r1 < r0 || c1 < c0) return;
        for (int i = r0; i <= r1; ++i)
            for (int j = c0; j <= c1; ++j) taken[static_cast<size_t>(i) * table.columns + j] = 1;
        table.cells.push_back({r0, c0, r1 - r0 + 1, c1 - c0 + 1, QRectF(QPointF(g.xs[r.c0], g.ys[r.r0]), QPointF(g.xs[r.c1], g.ys[r.r1])), r.words});
    };
    std::map<std::pair<int, int>, std::vector<int>> by_columns;
    for (int k : use) {
        const auto before = table.cells.size();
        add(regions[k]);
        if (table.cells.size() == before) continue;
        auto &words = by_columns[{table.cells.back().column, table.cells.back().column + table.cells.back().column_span}];
        words.insert(words.end(), regions[k].words.begin(), regions[k].words.end());
        words.insert(words.end(), regions[k].marks.begin(), regions[k].marks.end());
    }

    // Columns or rows with no line between them are left to the measurements of the text.
    for (const auto &[span, words] : by_columns)
        if (open_column(words)) return std::nullopt;
    if (apart(regions, use)) return std::nullopt;
    if (stacked(g, regions, use, table.columns)) return std::nullopt;
    for (int i = 0; i < R; ++i) {
        // Where cells break their text although the next word had room; two that do so at the same
        // heights hold several rows.
        std::vector<std::vector<double>> breaks;
        for (int k : use) {
            const auto &r = regions[k];
            if (r.r0 != i || r.words.empty()) continue;
            const auto lines = lines_in(r.words);
            if (lines.size() < (rippled_ ? 2 : 3)) continue;
            double left = 1e18;
            for (int w : r.words) left = std::min(left, words_[w].x0);
            const double right = g.xs[r.c1] - std::max(2.0, std::min(left - g.xs[r.c0], 0.8 * th_));
            breaks.emplace_back();
            for (size_t l = 0; l + 1 < lines.size(); ++l) {
                double end = -1e18;
                for (int w : lines[l]) end = std::max(end, words_[w].x1);
                const auto &next = words_[*std::min_element(lines[l + 1].begin(), lines[l + 1].end(), [&](int a, int b) { return words_[a].x0 < words_[b].x0; })];
                if (right - end > (next.cjk ? th_ : next.x1 - next.x0) + 0.5 * th_) breaks.back().push_back((mid_y(words_[lines[l].front()]) + mid_y(words_[lines[l + 1].front()])) / 2);
            }
        }
        for (size_t a = 0; a < breaks.size(); ++a)
            for (size_t b = a + 1; b < breaks.size(); ++b)
                if (std::count_if(breaks[a].begin(), breaks[a].end(), [&](double p) { return std::any_of(breaks[b].begin(), breaks[b].end(), [&](double q) { return std::abs(p - q) < 0.3 * th_; }); }) >= (rippled_ ? 1 : 2))
                    return std::nullopt;
    }

    for (int k : blank) add(regions[k]);
    for (const auto &[i, r] : row_no)
        for (const auto &[j, c] : column_no) add({i, i + 1, j, j + 1, true, {}, {}, {}});
    for (int c = 1; c < table.columns; ++c)
        for (const auto &[j, number] : column_no)
            if (number == c) {
                table.bounds.push_back(g.xs[j]);
                break;
            }
    crown(table);
    if (partial(table)) return std::nullopt;
    std::sort(table.cells.begin(), table.cells.end(), [](const RuledCell &a, const RuledCell &b) { return std::tie(a.row, a.column) < std::tie(b.row, b.column); });
    return table;
}

// Some draw the lines of the body only: words over its columns, each within one, are the head.
void Reader::crown(RuledTable &table) const {
    const int C = table.columns;
    const double top = table.box.top();
    std::vector<double> xs{table.box.left()};
    xs.insert(xs.end(), table.bounds.begin(), table.bounds.end());
    xs.push_back(table.box.right());
    std::vector<int> above;
    for (int k : texts_)
        if (words_[k].y1 <= top + 0.3 * th_ && words_[k].y1 >= top - 6 * th_) above.push_back(k);
    const auto lines = lines_in(above);
    std::vector<std::vector<int>> head(C);
    double y0 = top;
    int taken = 0;
    for (auto line = lines.rbegin(); line != lines.rend() && taken < 4; ++line) {
        double first = 1e18, last = -1e18;
        for (int k : *line) {
            first = std::min(first, words_[k].y0);
            last = std::max(last, words_[k].y1);
        }
        if (y0 - last > (taken ? 0.6 : 1.3) * th_) break;
        std::vector<std::pair<int, int>> at;
        for (int k : *line) {
            const auto &w = words_[k];
            const int j = static_cast<int>(std::upper_bound(xs.begin(), xs.end(), mid_x(w)) - xs.begin()) - 1;
            if (j >= 0 && j < C && w.x0 >= xs[j] - 0.2 * th_ && w.x1 <= xs[j + 1] + 0.2 * th_) at.push_back({j, k});
        }
        if (at.size() < line->size()) {  // text that runs on over the columns
            if (!taken || y0 - last < 0.4 * th_) return;
            break;
        }
        for (const auto &[j, k] : at) head[j].push_back(k);
        y0 = std::min(y0, first);
        ++taken;
    }
    // The words of a title may part at a line by chance; those of a head stand apart, over their columns.
    int filled = 0, over = 0;
    double end = -1e18, gap = 1e18;
    for (int j = 0; j < C; ++j) {
        if (head[j].empty()) continue;
        double a = 1e18, b = -1e18, left = 1e18, right = -1e18;
        for (int k : head[j]) {
            a = std::min(a, words_[k].x0);
            b = std::max(b, words_[k].x1);
        }
        for (const auto &c : table.cells)
            if (c.column == j && c.column_span == 1)
                for (int k : c.words) {
                    left = std::min(left, words_[k].x0);
                    right = std::max(right, words_[k].x1);
                }
        ++filled;
        over += std::abs((a + b) - (xs[j] + xs[j + 1])) < 1.2 * th_ || std::abs(a - left) < 0.4 * th_ || std::abs(b - right) < 0.4 * th_;
        gap = std::min(gap, a - end);
        end = b;
    }
    const bool corner = C >= 3 && filled == C - 1 && head[0].empty();
    if (filled < (C <= 3 ? C : std::ceil(0.6 * C)) && !corner) return;
    if (over < filled - (filled >= 4 ? 1 : 0)) return;
    if (gap < th_ && !(C >= 3 && filled == C && over == C && gap > 0.4 * th_)) return;
    y0 -= 0.2 * th_;
    for (auto &c : table.cells) ++c.row;
    for (int j = 0; j < C; ++j) table.cells.push_back({0, j, 1, 1, QRectF(QPointF(xs[j], y0), QPointF(xs[j + 1], top)), head[j]});
    ++table.rows;
    table.box.setTop(y0);
}

// Whether the text around goes on like the rows or columns of the table: the lines then close only
// a part of it.
bool Reader::partial(const RuledTable &table) const {
    const int C = table.columns;
    std::vector<double> xs{table.box.left()};
    xs.insert(xs.end(), table.bounds.begin(), table.bounds.end());
    xs.push_back(table.box.right());
    const double top = table.box.top(), bottom = table.box.bottom();
    std::vector<int> in, beside;
    for (int k : texts_) {
        const auto &w = words_[k];
        if (mid_y(w) <= top || mid_y(w) >= bottom) continue;
        if (xs.front() < mid_x(w) && mid_x(w) < xs.back()) in.push_back(k);
        else if (w.x1 > xs.front() - 2.5 * th_ && w.x0 < xs.back() + 2.5 * th_) beside.push_back(k);
    }
    const auto own = lines_in(in);
    const auto longer = std::count_if(own.begin(), own.end(), [&](const auto &l) { return std::any_of(beside.begin(), beside.end(), [&](int k) { return std::abs(mid_y(words_[k]) - mid_y(words_[l.front()])) < 0.4 * th_; }); });
    if (longer >= 3 && longer >= 0.5 * static_cast<double>(own.size())) return true;
    if (C < 4) return false;
    // Lines of words next to it that fill most columns, level with them, and leave the bounds free.
    for (const bool up : {true, false}) {
        std::vector<int> near;
        for (int k : texts_) {
            const auto &w = words_[k];
            if (w.x1 < xs.front() || w.x0 > xs.back() || w.y0 <= 1 || w.y1 >= image_.height() - 2) continue;
            if (up ? w.y1 <= top + 0.3 * th_ : w.y0 >= bottom - 0.3 * th_) near.push_back(k);
        }
        auto lines = lines_in(near);
        if (up) std::reverse(lines.begin(), lines.end());
        std::vector<int> block;
        double end = up ? top : bottom;
        for (const auto &l : lines) {
            double a = 1e18, b = -1e18;
            for (int k : l) {
                a = std::min(a, words_[k].y0);
                b = std::max(b, words_[k].y1);
            }
            if ((up ? end - b : a - end) > (block.empty() ? 1.3 : 0.7) * th_ || (up ? top - a : b - bottom) > 6 * th_) break;
            block.insert(block.end(), l.begin(), l.end());
            end = up ? std::min(end, a) : std::max(end, b);
        }
        int filled = 0, level = 0, free = 0;
        for (int j = 0; j < C; ++j) {
            double a = 1e18, b = -1e18, left = 1e18, right = -1e18;
            for (int k : block)
                if (xs[j] < mid_x(words_[k]) && mid_x(words_[k]) < xs[j + 1]) {
                    a = std::min(a, words_[k].x0);
                    b = std::max(b, words_[k].x1);
                }
            if (b < a) continue;
            for (const auto &c : table.cells)
                if (c.column == j && c.column_span == 1)
                    for (int k : c.words) {
                        left = std::min(left, words_[k].x0);
                        right = std::max(right, words_[k].x1);
                    }
            ++filled;
            level += std::abs((a + b) - (xs[j] + xs[j + 1])) < 0.8 * th_ || std::abs(a - left) < 0.4 * th_ || std::abs(b - right) < 0.4 * th_;
        }
        for (int j = 1; j < C; ++j) {
            double left = -1e18, right = 1e18;
            for (int k : block)
                if (mid_x(words_[k]) < xs[j]) left = std::max(left, words_[k].x1);
                else right = std::min(right, words_[k].x0);
            free += left > -1e17 && right < 1e17 && right - left >= 0.5 * th_;
        }
        if (filled >= 0.6 * C && level >= 0.7 * filled && free >= 0.6 * (C - 1)) return true;
    }
    return false;
}

std::optional<RuledTable> Reader::read() {
    if (texts_.size() < 4 || image_.width() < 8 || image_.height() < 8) return std::nullopt;
    std::vector<double> heights;
    for (int k : texts_) heights.push_back(words_[k].y1 - words_[k].y0);
    std::sort(heights.begin(), heights.end());
    th_ = (heights[(heights.size() - 1) / 2] + heights[heights.size() / 2]) / 2;
    look();
    const auto &H = level_.edges, &V = upright_.edges;
    if (H.size() < 2 || V.size() < 2) return std::nullopt;
    if (H.size() + V.size() > 6000) return std::nullopt;
    const int nh = static_cast<int>(H.size()), nv = static_cast<int>(V.size());
    for (const double near : {std::max(1.5, 0.08 * th_), 0.3 * th_}) {  // lines that meet; then cells drawn apart
        Sets sets(nh + nv);
        auto beside = [&](const Edge &a, const Edge &b) { return std::abs(a.at - b.at) <= near && b.a <= a.b + near && b.b >= a.a - near; };
        for (int i = 0; i < nh; ++i) {
            for (int j = 0; j < nv; ++j)
                if (V[j].at >= H[i].a - near && V[j].at <= H[i].b + near && V[j].a <= H[i].at + near && V[j].b >= H[i].at - near) sets.join(i, nh + j);
            for (int j = i + 1; j < nh; ++j)
                if (beside(H[i], H[j])) sets.join(i, j);
        }
        for (int i = 0; i < nv; ++i)
            for (int j = i + 1; j < nv; ++j)
                if (beside(V[i], V[j])) sets.join(nh + i, nh + j);
        // A picture cut inside the table's frame: lines from one side of it to the other belong together.
        auto across = [&](const Edges &edges, int first, int length) {
            int one = -1;
            for (int i = 0; i < static_cast<int>(edges.size()); ++i) {
                if (edges[i].a > 3 || edges[i].b < length - 3) continue;
                if (one >= 0) sets.join(first + one, first + i);
                one = i;
            }
        };
        across(H, 0, image_.width());
        across(V, nh, image_.height());
        struct Candidate {
            int inside;
            double area;
            Edges h, v;
        };
        std::map<int, Candidate> groups;
        for (int i = 0; i < nh; ++i) groups[sets.find(i)].h.push_back(H[i]);
        for (int i = 0; i < nv; ++i) groups[sets.find(nh + i)].v.push_back(V[i]);
        std::vector<Candidate> candidates;
        for (auto &[root, c] : groups) {
            if (c.h.size() < 2 || c.v.size() < 2) continue;
            const auto box = hull_of(c.h, c.v);
            c.inside = static_cast<int>(std::count_if(texts_.begin(), texts_.end(), [&](int k) { return box.x0 <= mid_x(words_[k]) && mid_x(words_[k]) <= box.x1 && box.y0 <= mid_y(words_[k]) && mid_y(words_[k]) <= box.y1; }));
            c.area = (box.x1 - box.x0) * (box.y1 - box.y0);
            if (c.inside >= std::max(4.0, 0.4 * static_cast<double>(texts_.size()))) candidates.push_back(std::move(c));
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.inside != b.inside ? a.inside > b.inside : a.area < b.area; });
        for (auto &c : candidates) {
            // Rounded corners part a border from the lines beside it.
            const auto box = hull_of(c.h, c.v);
            auto adopt = [&](Edges &own, const Edges &all, double a, double b, double lo, double hi) {
                for (const auto &e : all)
                    if (std::abs(e.a - a) <= th_ && std::abs(e.b - b) <= th_ && e.at >= lo - th_ && e.at <= hi + th_) own.push_back(e);
                std::sort(own.begin(), own.end());
                own.erase(std::unique(own.begin(), own.end(), [](const Edge &p, const Edge &q) { return p.id == q.id; }), own.end());
            };
            adopt(c.h, H, box.x0, box.x1, box.y0, box.y1);
            adopt(c.v, V, box.y0, box.y1, box.x0, box.x1);
            const auto grid = grid_of(c.h, c.v);
            if (!grid) continue;
            if (auto table = cells_of(*grid, c.inside)) return table;
        }
    }
    return std::nullopt;
}
}

std::optional<RuledTable> read_ruled_table(const QImage &image, const std::vector<RuledWord> &words) { return Reader(image, words).read(); }
}

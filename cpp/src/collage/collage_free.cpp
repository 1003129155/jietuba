#include "collage/collage_free.h"
#include <QtMath>
#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <numeric>

namespace jietuba::collage {
namespace {
QRect united(const QList<QRect> &rects) {
    QRect box;
    for (const QRect &rect : rects) box = box.isNull() ? rect : box.united(rect);
    return box;
}

// 向下取整的整数除法，除数为正。
qint64 floor_div(qint64 value, qint64 divisor) {
    qint64 quotient = value / divisor;
    if (value % divisor != 0 && value < 0) --quotient;
    return quotient;
}
}

Handle hit_handle(const QRectF &frame, const QPointF &pos, double radius) {
    if (!frame.adjusted(-radius, -radius, radius, radius).contains(pos)) return Handle::None;
    // 框内的手柄区最多占该方向边长的三分之一，细线和缩得很小的图中间留得出可以拖动的地方。
    const double inner_x = std::min(radius, frame.width() / 3.0), inner_y = std::min(radius, frame.height() / 3.0);
    const bool left = pos.x() >= frame.left() - radius && pos.x() <= frame.left() + inner_x;
    const bool right = pos.x() <= frame.right() + radius && pos.x() >= frame.right() - inner_x;
    const bool top = pos.y() >= frame.top() - radius && pos.y() <= frame.top() + inner_y;
    const bool bottom = pos.y() <= frame.bottom() + radius && pos.y() >= frame.bottom() - inner_y;
    if (left && top) return Handle::TopLeft;
    if (right && top) return Handle::TopRight;
    if (left && bottom) return Handle::BottomLeft;
    if (right && bottom) return Handle::BottomRight;
    if (top) return Handle::Top;
    if (bottom) return Handle::Bottom;
    if (left) return Handle::Left;
    if (right) return Handle::Right;
    return Handle::None;
}

GroupScale group_scale(const QRectF &box, Handle handle, const QPointF &delta) {
    const double width = std::max(1e-6, box.width()), height = std::max(1e-6, box.height());
    // 手柄所在的方向：-1 左 / 上，+1 右 / 下，0 不动。
    int sign_x = 0, sign_y = 0;
    switch (handle) {
    case Handle::TopLeft: sign_x = -1; sign_y = -1; break;
    case Handle::Top: sign_y = -1; break;
    case Handle::TopRight: sign_x = 1; sign_y = -1; break;
    case Handle::Right: sign_x = 1; break;
    case Handle::BottomRight: sign_x = 1; sign_y = 1; break;
    case Handle::Bottom: sign_y = 1; break;
    case Handle::BottomLeft: sign_x = -1; sign_y = 1; break;
    case Handle::Left: sign_x = -1; break;
    case Handle::None: return {};
    }
    double scale;
    if (sign_x != 0 && sign_y != 0) scale = 1 + (sign_x * delta.x() * width + sign_y * delta.y() * height) / (width * width + height * height);
    else if (sign_x != 0) scale = 1 + sign_x * delta.x() / width;
    else scale = 1 + sign_y * delta.y() / height;
    // 锚点：缩放时不动的那一点。
    const double anchor_x = sign_x < 0 ? box.x() + width : sign_x > 0 ? box.x() : box.x() + width / 2.0;
    const double anchor_y = sign_y < 0 ? box.y() + height : sign_y > 0 ? box.y() : box.y() + height / 2.0;
    return {scale, {anchor_x, anchor_y}};
}

double limit_scale(double factor, const QList<QRect> &rects, int min_edge) {
    // 缩不到比 min_edge 更小；本来就比它小的图至多保持原样，不会因为一次向内的拖动被放大。
    for (const QRect &rect : rects) {
        const int shortest = std::max(1, std::min(rect.width(), rect.height()));
        factor = std::max(factor, double(std::min(min_edge, shortest)) / shortest);
    }
    return factor;
}

QList<QRect> scale_rects(const QList<QRect> &rects, const GroupScale &scale, int min_edge) {
    QList<QRect> result;
    for (const QRect &rect : rects) {
        const int x0 = qRound(scale.anchor.x() + (rect.x() - scale.anchor.x()) * scale.factor);
        const int y0 = qRound(scale.anchor.y() + (rect.y() - scale.anchor.y()) * scale.factor);
        const int x1 = qRound(scale.anchor.x() + (rect.x() + rect.width() - scale.anchor.x()) * scale.factor);
        const int y1 = qRound(scale.anchor.y() + (rect.y() + rect.height() - scale.anchor.y()) * scale.factor);
        result.append(QRect(x0, y0, std::max(std::min(min_edge, rect.width()), x1 - x0), std::max(std::min(min_edge, rect.height()), y1 - y0)));
    }
    return result;
}

SnapResult snap_move(const QRect &moving, const QList<QRect> &others, int threshold) {
    SnapResult result;
    if (others.isEmpty() || moving.isEmpty()) return result;
    // 一条轴上的三个位置：起点、中线、终点（终点是不含的那一边）。
    const auto edges = [](int start, int size) { return std::array<int, 3>{start, start + size / 2, start + size}; };
    const auto snap_axis = [&](bool horizontal, int &offset, QList<int> &guides) {
        const auto mine = horizontal ? edges(moving.x(), moving.width()) : edges(moving.y(), moving.height());
        int best = threshold + 1;
        offset = 0;
        for (const QRect &other : others) {
            const auto theirs = horizontal ? edges(other.x(), other.width()) : edges(other.y(), other.height());
            for (const int m : mine)
                for (const int t : theirs)
                    if (std::abs(t - m) < best) {
                        best = std::abs(t - m);
                        offset = t - m;
                    }
        }
        if (best > threshold) {
            offset = 0;
            return;
        }
        for (const QRect &other : others) {
            const auto theirs = horizontal ? edges(other.x(), other.width()) : edges(other.y(), other.height());
            for (const int m : mine)
                for (const int t : theirs)
                    if (t == m + offset && !guides.contains(t)) guides.append(t);
        }
    };
    int dx = 0, dy = 0;
    snap_axis(true, dx, result.x_guides);
    snap_axis(false, dy, result.y_guides);
    result.offset = QPoint(dx, dy);
    return result;
}

QList<QRect> align_rects(const QList<QRect> &rects, AlignKind kind) {
    if (rects.isEmpty()) return rects;
    const QRect box = united(rects);
    QList<QRect> result;
    for (QRect rect : rects) {
        switch (kind) {
        case AlignKind::Left: rect.moveLeft(box.x()); break;
        case AlignKind::HCenter: rect.moveLeft(box.x() + int(floor_div(box.width() - rect.width(), 2))); break;
        case AlignKind::Right: rect.moveLeft(box.x() + box.width() - rect.width()); break;
        case AlignKind::Top: rect.moveTop(box.y()); break;
        case AlignKind::VCenter: rect.moveTop(box.y() + int(floor_div(box.height() - rect.height(), 2))); break;
        case AlignKind::Bottom: rect.moveTop(box.y() + box.height() - rect.height()); break;
        }
        result.append(rect);
    }
    return result;
}

QList<QRect> distribute_rects(const QList<QRect> &rects, bool horizontal) {
    const int count = int(rects.size());
    if (count < 3) return rects;
    const auto start_of = [horizontal](const QRect &rect) { return horizontal ? rect.x() : rect.y(); };
    const auto size_of = [horizontal](const QRect &rect) { return horizontal ? rect.width() : rect.height(); };
    QList<int> order(count);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return start_of(rects[a]) < start_of(rects[b]); });
    const QRect box = united(rects);
    const int first = start_of(box);
    const int span = horizontal ? box.width() : box.height();
    qint64 total_size = 0;
    for (const QRect &rect : rects) total_size += size_of(rect);
    const qint64 free_space = span - total_size;
    QList<QRect> result = rects;
    int cursor = first;
    for (int k = 0; k < count; ++k) {
        QRect &rect = result[order[k]];
        if (horizontal) rect.moveLeft(cursor);
        else rect.moveTop(cursor);
        if (k < count - 1) cursor += size_of(rect) + int(floor_div((k + 1) * free_space, count - 1) - floor_div(k * free_space, count - 1));
    }
    return result;
}
}

#include "collage/collage_layout.h"
#include <algorithm>

namespace jietuba::collage {
namespace {
using i64 = qint64;

i64 floor_div(i64 a, i64 b) {
    i64 q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0))) --q;
    return q;
}

// 整体缩放比例 num / den，用整数算，免得 0.2619 这类小数在取整处差一。
struct Ratio {
    i64 num = 1;
    i64 den = 1;
    bool scaled() const { return num != den; }
    i64 apply(i64 value) const { return value * num / den; }
    double value() const { return double(num) / double(den); }
};

// a 的比例小于 b 就取 a。
bool smaller(const Ratio &a, const Ratio &b) { return a.num * b.den < b.num * a.den; }

i64 non_negative(int value) { return std::max(0, value); }

QSize at_least_one(const QSize &size) { return QSize(std::max(1, size.width()), std::max(1, size.height())); }

Layout fail(LayoutError error) {
    Layout layout;
    layout.error = error;
    return layout;
}

// 缩放后某张图的最小边不到 MIN_EDGE（原图更小则以原图为准）。
bool too_small(const QSize &original, const QSize &scaled) {
    const int allowed = std::min(MIN_EDGE, std::min(original.width(), original.height()));
    return scaled.width() < allowed || scaled.height() < allowed;
}

i64 align_offset(Align align, i64 spare) {
    switch (align) {
    case Align::Start: return 0;
    case Align::Center: return spare / 2;
    case Align::End: return spare;
    }
    return 0;
}

Layout linear_layout(const QList<ImageSlot> &items, const LayoutSettings &s) {
    const bool vertical = s.mode == Mode::Vertical;
    QList<QSize> originals;
    for (const auto &item : items) originals.append(at_least_one(item.size));
    const bool unified = s.unify != UnifyTarget::Off;
    const QList<QSize> sizes = unified ? unify_sizes(originals, vertical, s.unify, s.unify_custom) : originals;
    const int n = int(sizes.size());

    const i64 margin_left = non_negative(s.margins.left), margin_right = non_negative(s.margins.right);
    const i64 margin_top = non_negative(s.margins.top), margin_bottom = non_negative(s.margins.bottom);
    QList<i64> gaps(n, 0);
    i64 gap_sum = 0;
    for (int i = 1; i < n; ++i) {
        gaps[i] = s.per_gap ? non_negative(items[i].gap) : non_negative(s.gap);
        gap_sum += gaps[i];
    }

    i64 scalable_w = 0, scalable_h = 0;
    for (const auto &size : sizes) {
        if (vertical) {
            scalable_w = std::max<i64>(scalable_w, size.width());
            scalable_h += size.height();
        } else {
            scalable_w += size.width();
            scalable_h = std::max<i64>(scalable_h, size.height());
        }
    }
    // 间距和外边距按像素算，不跟着整体缩放。
    const i64 pixels_w = margin_left + margin_right + (vertical ? 0 : gap_sum);
    const i64 pixels_h = margin_top + margin_bottom + (vertical ? gap_sum : 0);

    const i64 fixed_w = s.fixed_width > 0 ? std::min(s.fixed_width, MAX_FIXED_EDGE) : 0;
    const i64 fixed_h = s.fixed_height > 0 ? std::min(s.fixed_height, MAX_FIXED_EDGE) : 0;
    const i64 avail_w = fixed_w - pixels_w;
    const i64 avail_h = fixed_h - pixels_h;
    if ((fixed_w > 0 && avail_w <= 0) || (fixed_h > 0 && avail_h <= 0)) return fail(LayoutError::CanvasTooSmall);

    // 只固定一边：整个拼图按比例缩放到那一边（放大缩小都行）；两边都固定：等比放进画布。
    Ratio ratio;
    if (fixed_w > 0 && fixed_h > 0) {
        const Ratio by_width{avail_w, scalable_w}, by_height{avail_h, scalable_h};
        ratio = smaller(by_width, by_height) ? by_width : by_height;
    } else if (fixed_w > 0) {
        ratio = {avail_w, scalable_w};
    } else if (fixed_h > 0) {
        ratio = {avail_h, scalable_h};
    }

    QList<QSize> shown;
    i64 block_w = 0, block_h = 0;
    for (int i = 0; i < n; ++i) {
        const QSize &size = sizes[i];
        const i64 scaled_w = ratio.apply(size.width()), scaled_h = ratio.apply(size.height());
        if (scaled_w > MAX_CANVAS_EDGE || scaled_h > MAX_CANVAS_EDGE) return fail(LayoutError::TooLarge);
        const QSize scaled{int(scaled_w), int(scaled_h)};
        // 图片对齐和整体缩放都可能把图缩小，按最终尺寸对原图判最小边。
        if ((ratio.scaled() || unified) && too_small(originals[i], scaled)) return fail(LayoutError::ImageTooSmall);
        shown.append(scaled);
        if (vertical) {
            block_w = std::max<i64>(block_w, scaled.width());
            block_h += scaled.height();
        } else {
            block_w += scaled.width();
            block_h = std::max<i64>(block_h, scaled.height());
        }
    }
    block_w += vertical ? 0 : gap_sum;
    block_h += vertical ? gap_sum : 0;

    const i64 canvas_w = fixed_w > 0 ? fixed_w : block_w + margin_left + margin_right;
    const i64 canvas_h = fixed_h > 0 ? fixed_h : block_h + margin_top + margin_bottom;
    if (canvas_w > MAX_CANVAS_EDGE || canvas_h > MAX_CANVAS_EDGE) return fail(LayoutError::TooLarge);
    const i64 area_w = canvas_w - margin_left - margin_right;
    const i64 area_h = canvas_h - margin_top - margin_bottom;
    // 两边都固定时，整块拼图在画布里居中；否则贴着内容区的起点。
    const bool contain = fixed_w > 0 && fixed_h > 0;
    const i64 origin_x = margin_left + (contain ? (area_w - block_w) / 2 : 0);
    const i64 origin_y = margin_top + (contain ? (area_h - block_h) / 2 : 0);
    // 对齐在整块拼图的宽（高）里做；只固定一边时用内容区，右（底）对齐才贴着画布边。
    const i64 cross_size = vertical ? (contain ? block_w : area_w) : (contain ? block_h : area_h);

    Layout layout;
    layout.canvas = QSize(int(canvas_w), int(canvas_h));
    layout.scale = ratio.value();
    layout.document_to_canvas.translate(double(origin_x), double(origin_y));
    layout.document_to_canvas.scale(layout.scale, layout.scale);
    layout.scene_to_canvas = layout.document_to_canvas;
    i64 cursor = vertical ? origin_y : origin_x;
    for (int i = 0; i < n; ++i) {
        if (i > 0) {
            if (vertical) layout.gap_strips.append(QRect(int(origin_x), int(cursor), int(cross_size), int(gaps[i])));
            else layout.gap_strips.append(QRect(int(cursor), int(origin_y), int(gaps[i]), int(cross_size)));
            cursor += gaps[i];
        }
        const QSize size = shown[i];
        if (vertical) {
            const i64 x = origin_x + align_offset(s.align, cross_size - size.width());
            layout.rects.append(QRect(int(x), int(cursor), size.width(), size.height()));
            cursor += size.height();
        } else {
            const i64 y = origin_y + align_offset(s.align, cross_size - size.height());
            layout.rects.append(QRect(int(cursor), int(y), size.width(), size.height()));
            cursor += size.width();
        }
    }
    return layout;
}

Layout free_layout(const QList<ImageSlot> &items, const LayoutSettings &s) {
    QRect bounds;
    QList<QRect> placed;
    for (const auto &item : items) {
        const QRect rect(item.pos, at_least_one(item.size));
        placed.append(rect);
        bounds = bounds.isNull() ? rect : bounds.united(rect);
    }
    const i64 margin_left = non_negative(s.margins.left), margin_right = non_negative(s.margins.right);
    const i64 margin_top = non_negative(s.margins.top), margin_bottom = non_negative(s.margins.bottom);
    const i64 fixed_w = s.fixed_width > 0 ? std::min(s.fixed_width, MAX_FIXED_EDGE) : 0;
    const i64 fixed_h = s.fixed_height > 0 ? std::min(s.fixed_height, MAX_FIXED_EDGE) : 0;
    const i64 avail_w = fixed_w - margin_left - margin_right;
    const i64 avail_h = fixed_h - margin_top - margin_bottom;
    if ((fixed_w > 0 && avail_w <= 0) || (fixed_h > 0 && avail_h <= 0)) return fail(LayoutError::CanvasTooSmall);

    // 自由模式的固定尺寸只限制内容：超出才整体等比缩小，放不满不放大。
    Ratio ratio;
    if (fixed_w > 0 && avail_w < bounds.width()) ratio = {avail_w, bounds.width()};
    if (fixed_h > 0 && avail_h < bounds.height()) {
        const Ratio by_height{avail_h, bounds.height()};
        if (smaller(by_height, ratio)) ratio = by_height;
    }

    Layout layout;
    layout.scale = ratio.value();
    layout.document_to_canvas.translate(margin_left, margin_top);
    layout.document_to_canvas.scale(layout.scale, layout.scale);
    layout.document_to_canvas.translate(-qreal(bounds.left()), -qreal(bounds.top()));
    layout.scene_to_canvas = layout.document_to_canvas;
    i64 content_w = 0, content_h = 0;
    for (const auto &rect : placed) {
        // 按边缘取整，原来挨着的图缩放后仍然挨着。
        const i64 x1 = floor_div((i64(rect.left()) - bounds.left()) * ratio.num, ratio.den);
        const i64 y1 = floor_div((i64(rect.top()) - bounds.top()) * ratio.num, ratio.den);
        const i64 x2 = floor_div((i64(rect.left()) + rect.width() - bounds.left()) * ratio.num, ratio.den);
        const i64 y2 = floor_div((i64(rect.top()) + rect.height() - bounds.top()) * ratio.num, ratio.den);
        if (x2 > MAX_CANVAS_EDGE || y2 > MAX_CANVAS_EDGE) return fail(LayoutError::TooLarge);
        const QSize scaled(int(x2 - x1), int(y2 - y1));
        if (ratio.scaled() && too_small(rect.size(), scaled)) return fail(LayoutError::ImageTooSmall);
        layout.rects.append(QRect(int(margin_left + x1), int(margin_top + y1), scaled.width(), scaled.height()));
        content_w = std::max(content_w, x2);
        content_h = std::max(content_h, y2);
    }
    const i64 canvas_w = fixed_w > 0 ? fixed_w : content_w + margin_left + margin_right;
    const i64 canvas_h = fixed_h > 0 ? fixed_h : content_h + margin_top + margin_bottom;
    if (canvas_w > MAX_CANVAS_EDGE || canvas_h > MAX_CANVAS_EDGE) return fail(LayoutError::TooLarge);
    layout.canvas = QSize(int(canvas_w), int(canvas_h));
    return layout;
}
}

Layout compute_layout(const QList<ImageSlot> &items, const LayoutSettings &settings) {
    if (items.isEmpty()) return fail(LayoutError::NoImages);
    return settings.mode == Mode::Free ? free_layout(items, settings) : linear_layout(items, settings);
}

QList<QSize> unify_sizes(const QList<QSize> &sizes, bool vertical, UnifyTarget target, int custom) {
    if (target == UnifyTarget::Off || sizes.isEmpty()) return sizes;
    auto along = [vertical](const QSize &size) { return vertical ? size.width() : size.height(); };
    i64 goal = along(sizes.first());
    switch (target) {
    case UnifyTarget::Largest:
        for (const auto &size : sizes) goal = std::max<i64>(goal, along(size));
        break;
    case UnifyTarget::Smallest:
        for (const auto &size : sizes) goal = std::min<i64>(goal, along(size));
        break;
    case UnifyTarget::Custom: goal = std::clamp(custom, 1, MAX_FIXED_EDGE); break;
    case UnifyTarget::First:
    case UnifyTarget::Off: break;
    }
    QList<QSize> result;
    for (const auto &size : sizes) {
        const i64 own = std::max(1, along(size));
        const i64 other = std::max(1, vertical ? size.height() : size.width());
        // 超过硬上限的统一记成上限加一，布局那边再判 TooLarge，不在这里回绕。
        const int scaled_other = int(std::clamp<i64>((other * goal * 2 + own) / (2 * own), 1, MAX_CANVAS_EDGE + 1));
        result.append(vertical ? QSize(int(goal), scaled_other) : QSize(scaled_other, int(goal)));
    }
    return result;
}

QList<QPoint> auto_arrange(const QList<QSize> &sizes, int gap) {
    const i64 step = non_negative(gap);
    i64 limit = AUTO_ARRANGE_ROW_LIMIT;
    for (const auto &size : sizes) limit = std::max<i64>(limit, size.width());
    QList<QPoint> positions;
    i64 x = 0, y = 0, row_height = 0;
    for (const auto &size : sizes) {
        if (x > 0 && x + size.width() > limit) {
            x = 0;
            y += row_height + step;
            row_height = 0;
        }
        positions.append(QPoint(int(x), int(y)));
        x += size.width() + step;
        row_height = std::max<i64>(row_height, size.height());
    }
    return positions;
}

QPoint next_free_position(const QList<QRect> &existing) {
    if (existing.isEmpty()) return QPoint(0, 0);
    QRect bounds = existing.first();
    for (const auto &rect : existing) bounds = bounds.united(rect);
    return QPoint(bounds.left(), bounds.top() + bounds.height());
}
}

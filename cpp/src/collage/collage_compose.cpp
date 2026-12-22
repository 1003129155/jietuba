#include "collage/collage_compose.h"
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <algorithm>

namespace jietuba::collage {
namespace {
struct Bucket {
    qint64 count = 0;
    qint64 red = 0, green = 0, blue = 0;
};
using Buckets = QHash<int, Bucket>;

std::atomic<int> g_edge_scans{0};

void count_pixel(Buckets &buckets, const QColor &color) {
    if (color.alpha() < 128) return;
    const int key = ((color.red() >> 3) << 10) | ((color.green() >> 3) << 5) | (color.blue() >> 3);
    auto &bucket = buckets[key];
    ++bucket.count;
    bucket.red += color.red();
    bucket.green += color.green();
    bucket.blue += color.blue();
}

Buckets scan_edge(const QImage &image) {
    ++g_edge_scans;
    Buckets buckets;
    const int width = image.width(), height = image.height();
    for (int x = 0; x < width; ++x) {
        count_pixel(buckets, image.pixelColor(x, 0));
        if (height > 1) count_pixel(buckets, image.pixelColor(x, height - 1));
    }
    for (int y = 1; y < height - 1; ++y) {
        count_pixel(buckets, image.pixelColor(0, y));
        if (width > 1) count_pixel(buckets, image.pixelColor(width - 1, y));
    }
    return buckets;
}

// 每张图的边缘统计，按像素缓存键（对每份像素数据唯一）留着：预览每次重绘都要背景色，不能每次重读所有图的边。
// 只留最近一次用到的那些图，换过像素、删掉的图随即放掉。
QMutex g_edges_lock;
QHash<qint64, Buckets> g_edges;

QHash<qint64, Buckets> edge_buckets(const QList<QImage> &images) {
    QHash<qint64, Buckets> known, used;
    {
        QMutexLocker lock(&g_edges_lock);
        known = g_edges;
    }
    for (const auto &image : images) {
        if (image.isNull() || used.contains(image.cacheKey())) continue;
        const auto found = known.constFind(image.cacheKey());
        used.insert(image.cacheKey(), found != known.cend() ? *found : scan_edge(image));
    }
    QMutexLocker lock(&g_edges_lock);
    g_edges = used;
    return used;
}
}

void forget_edge_colors() {
    QMutexLocker lock(&g_edges_lock);
    g_edges = {};
}

int edge_scan_count() { return g_edge_scans.load(); }

QColor dominant_edge_color(const QList<QImage> &images) {
    const auto edges = edge_buckets(images);
    Buckets buckets;
    for (const auto &image : images) {
        if (image.isNull()) continue;
        const Buckets own = edges.value(image.cacheKey());
        for (auto it = own.cbegin(); it != own.cend(); ++it) {
            Bucket &merged = buckets[it.key()];
            merged.count += it->count;
            merged.red += it->red;
            merged.green += it->green;
            merged.blue += it->blue;
        }
    }
    int best_key = -1;
    qint64 best_count = 0;
    for (auto it = buckets.cbegin(); it != buckets.cend(); ++it) {
        // 数量相同取编号小的，结果不依赖哈希表的遍历顺序。
        if (it->count > best_count || (it->count == best_count && it.key() < best_key)) {
            best_count = it->count;
            best_key = it.key();
        }
    }
    if (best_key < 0) return Qt::white;
    const Bucket &bucket = buckets[best_key];
    return QColor(int((bucket.red + bucket.count / 2) / bucket.count), int((bucket.green + bucket.count / 2) / bucket.count),
                  int((bucket.blue + bucket.count / 2) / bucket.count));
}

QColor background_color(const CollageState &state) {
    switch (state.background.kind) {
    case BackgroundKind::Transparent: return QColor(Qt::transparent);
    case BackgroundKind::White: return Qt::white;
    case BackgroundKind::Black: return Qt::black;
    case BackgroundKind::Custom: return state.background.color;
    case BackgroundKind::Auto: {
        QList<QImage> images;
        for (int i = 0; i < state.images.size(); ++i)
            if (state.image_visible(i)) images.append(state.images[i].pixels);
        return dominant_edge_color(images);
    }
    }
    return Qt::white;
}

bool draw_scaled(QPainter &painter, const QImage &image, const QRect &rect) {
    // 目标矩形写明大小：带设备像素比的图按逻辑尺寸画会缩小。
    if (image.size() == rect.size()) {
        painter.drawImage(rect, image);
        return true;
    }
    // QImage::scaled 缩小时比 QPainter 的双线性更平滑。
    const QImage scaled = image.scaled(rect.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    if (scaled.isNull()) return false;
    painter.drawImage(rect, scaled);
    return true;
}

QImage blank_canvas(const CollageState &state, const Layout &layout, ComposeError *error) {
    *error = ComposeError::None;
    const auto fail = [error](ComposeError reason) {
        *error = reason;
        return QImage();
    };
    if (!layout.ok() || layout.canvas.isEmpty() || layout.rects.size() != state.images.size()) return fail(ComposeError::Invalid);
    if (qint64(layout.canvas.width()) * layout.canvas.height() * 4 > MAX_COMPOSE_BYTES) return fail(ComposeError::TooLarge);
    const QColor background = background_color(state);
    QImage canvas(layout.canvas, background.alpha() == 255 ? QImage::Format_RGB32 : QImage::Format_ARGB32_Premultiplied);
    if (canvas.isNull()) return fail(ComposeError::OutOfMemory);
    canvas.fill(background);
    return canvas;
}

ComposeError draw_images(QImage &canvas, const CollageState &state, const Layout &layout, const QList<int> &order, const std::atomic<bool> *cancel) {
    QPainter painter(&canvas);
    for (const int index : order) {
        if (cancel && cancel->load()) return ComposeError::Canceled;
        if (state.image_visible(index) && !draw_scaled(painter, state.images[index].pixels, layout.rects[index])) return ComposeError::OutOfMemory;
    }
    return cancel && cancel->load() ? ComposeError::Canceled : ComposeError::None;
}

}

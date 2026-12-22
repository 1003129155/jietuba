#include "collage/collage_export.h"
#include "canvas/items/watermark_item.h"
#include "collage/collage_async.h"
#include "collage/collage_effects.h"
#include <QElapsedTimer>
#include <QGraphicsScene>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <optional>
#include <vector>

namespace jietuba::collage {
namespace {
// 标注一次画的块；一轮画到这么久就让出界面线程。
constexpr int TILE = 1024;
constexpr int SLICE_MS = 8;

struct Job {
    QPointer<QObject> guard;
    Snapshot snapshot;
    Layout layout;
    std::shared_ptr<const std::atomic<bool>> cancel;
    std::function<void(const QImage &, ComposeError)> done;

    // 从底到顶的一步：一层标注，或者连着的几张图。
    struct Step {
        quint64 drawings = 0;
        QList<int> images;
    };
    QList<Step> steps;
    // 后台和界面线程轮流持有，同一时刻只有一边在画。
    QImage image;

    bool canceled() const { return cancel && cancel->load(); }
    void finish(ComposeError error) {
        if (guard) done(error == ComposeError::None ? image : QImage(), error);
    }
};
using JobPtr = std::shared_ptr<Job>;

void next_step(const JobPtr &job);

QList<Job::Step> steps_of(const Snapshot &snapshot) {
    QList<Job::Step> steps;
    const auto add_image = [&steps](int index) {
        if (steps.isEmpty() || steps.last().drawings) steps.append(Job::Step{});
        steps.last().images.append(index);
    };
    if (snapshot.layers.isEmpty()) {
        for (int i = int(snapshot.images.size()) - 1; i >= 0; --i) add_image(i);
        return steps;
    }
    int image = int(snapshot.images.size());
    for (auto layer = snapshot.layers.crbegin(); layer != snapshot.layers.crend(); ++layer) {
        if (layer->kind == LayerKind::Image) {
            --image;
            if (layer->visible) add_image(image);
        } else if (layer->visible && !snapshot.drawings.value(layer->id).isEmpty()) {
            steps.append(Job::Step{.drawings = layer->id});
        }
    }
    return steps;
}

// 默认值是失败：后台抛异常（多半是内存不够）时拿到的就是它。
struct Outcome {
    ComposeError error = ComposeError::OutOfMemory;
};

// 只装一层标注的临时场景，没有视图，也就没有选中框和控制点。
struct Drawings {
    QGraphicsScene scene;
    QTransform to_scene;
    QList<QRect> tiles;
};

// 画完了返回 true；没画完就排好接着画，画完再走下一步。
bool draw_tiles(const JobPtr &job, const std::shared_ptr<Drawings> &drawings) {
    if (!job->guard) return false;
    if (job->canceled()) {
        job->finish(ComposeError::Canceled);
        return false;
    }
    QElapsedTimer slice;
    slice.start();
    while (!drawings->tiles.isEmpty() && slice.elapsed() < SLICE_MS) {
        const QRect tile = drawings->tiles.takeFirst();
        const QRectF area = drawings->to_scene.mapRect(QRectF(tile));
        if (drawings->scene.items(area, Qt::IntersectsItemBoundingRect).isEmpty()) continue;
        // 画布只有这一块大：对着整张图画，每块都要按整张算一遍裁剪。
        QImage part(job->image.scanLine(tile.y()) + qsizetype(tile.x()) * 4, tile.width(), tile.height(), job->image.bytesPerLine(), job->image.format());
        QPainter painter(&part);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        drawings->scene.render(&painter, QRectF(part.rect()), area);
    }
    if (drawings->tiles.isEmpty()) return true;
    QTimer::singleShot(0, job->guard, [job, drawings] {
        if (draw_tiles(job, drawings)) next_step(job);
    });
    return false;
}

// 一个马赛克类图元要盖上去的像素。
struct Cover {
    MosaicItem *item = nullptr;
    QPainterPath shape;
    QRect bounds;
    // 0 表示智能消除。
    int block = 0;
    MosaicInk ink;
    std::optional<SmartErasePatch> patch;
};
struct Covered : Outcome {
    std::vector<Cover> covers;
};

// 在后台跑，不碰图元。
Covered cover_all(const Job &job, std::vector<Cover> covers, const QRectF &canvas) {
    const QImage &image = job.image;
    for (auto &cover : covers) {
        if (job.canceled()) return {{ComposeError::Canceled}, {}};
        if (!cover.block) {
            cover.patch = compute_smart_erase({image, canvas, cover.shape}, job.cancel.get());
            continue;
        }
        // 每个只算自己盖住的那片。
        BlockGrid grid(image.size(), cover.block);
        const bool covered = grid.cover(cover.bounds, [&image](const QRect &area) {
            return QImage(image.constScanLine(area.y()) + qsizetype(area.x()) * 4, area.width(), area.height(), image.bytesPerLine(), image.format());
        });
        if (!covered) return {};
        cover.ink = grid.ink(job.layout, image.hasAlphaChannel());
    }
    if (job.canceled()) return {{ComposeError::Canceled}, {}};
    return {{ComposeError::None}, std::move(covers)};
}

// 当场画完了返回 true。
bool draw_layer(const JobPtr &job, quint64 layer) {
    const auto records = job->snapshot.drawings.take(layer);
    std::vector<Cover> covers;
    const auto drawings = std::make_shared<Drawings>();
    drawings->to_scene = job->layout.scene_to_canvas.inverted();
    const QRectF canvas = drawings->to_scene.mapRect(QRectF(job->image.rect()));
    // 聚光灯的幕布铺满场景的范围。
    drawings->scene.setSceneRect(canvas);
    for (const auto &record : records) {
        auto *item = create_item(record);
        if (!item) {
            job->finish(ComposeError::Invalid);
            return false;
        }
        place_item(item, record);
        drawings->scene.addItem(item);
        if (auto *watermark = dynamic_cast<WatermarkItem *>(item)) watermark->set_scene_rect(canvas);
        if (auto *mosaic = dynamic_cast<MosaicItem *>(item))
            covers.push_back({.item = mosaic, .shape = mosaic->sceneTransform().map(mosaic->shape()), .bounds = canvas_area(mosaic->sceneBoundingRect(), job->layout),
                              .block = mosaic->kind() == MosaicKind::SmartErase ? 0 : BlockGrid::block_on_canvas(mosaic->block_size(), job->layout)});
    }
    for (int y = 0; y < job->image.height(); y += TILE)
        for (int x = 0; x < job->image.width(); x += TILE) drawings->tiles.append(QRect(x, y, TILE, TILE).intersected(job->image.rect()));
    if (covers.empty()) return draw_tiles(job, drawings);
    // 这一层还没开始画，画布上正好是它下面的内容。
    run_async<Covered>(
        job->guard, "collage_export", [job, covers, canvas] { return cover_all(*job, covers, canvas); },
        [job, drawings](const Covered &result) {
            if (result.error != ComposeError::None) return job->finish(result.error);
            for (const auto &cover : result.covers) {
                if (cover.block) cover.item->set_ink(cover.ink);
                else cover.item->show_patch(cover.patch);
            }
            if (draw_tiles(job, drawings)) next_step(job);
        });
    return false;
}

void next_step(const JobPtr &job) {
    QElapsedTimer turn;
    turn.start();
    // 当场画得完的层接着画，不递归：图层多了递归会把栈用完。
    for (;;) {
        if (!job->guard) return;
        if (job->canceled()) return job->finish(ComposeError::Canceled);
        if (!job->image.isNull() && job->steps.isEmpty()) return job->finish(ComposeError::None);
        if (job->image.isNull() || !job->steps.first().drawings) break;
        if (!draw_layer(job, job->steps.takeFirst().drawings)) return;
        if (turn.elapsed() >= SLICE_MS) return QTimer::singleShot(0, job->guard, [job] { next_step(job); });
    }
    run_async<Outcome>(
        job->guard, "collage_export",
        [job] {
            if (job->image.isNull()) {
                ComposeError error = ComposeError::None;
                job->image = blank_canvas(job->snapshot, job->layout, &error);
                if (error != ComposeError::None) return Outcome{error};
            }
            if (job->steps.isEmpty() || job->steps.first().drawings) return Outcome{ComposeError::None};
            return Outcome{draw_images(job->image, job->snapshot, job->layout, job->steps.takeFirst().images, job->cancel.get())};
        },
        [job](const Outcome &outcome) {
            if (outcome.error != ComposeError::None) job->finish(outcome.error);
            else next_step(job);
        });
}
}

void render_collage(QObject *guard, Snapshot snapshot, std::shared_ptr<const std::atomic<bool>> cancel, std::function<void(const QImage &, ComposeError)> done) {
    const auto job = std::make_shared<Job>();
    job->guard = guard;
    job->layout = layout_of(snapshot);
    job->steps = steps_of(snapshot);
    job->snapshot = std::move(snapshot);
    job->cancel = std::move(cancel);
    job->done = std::move(done);
    next_step(job);
}
}

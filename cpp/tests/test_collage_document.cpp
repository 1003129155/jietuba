#include "collage/collage_document.h"
#include "logic_tests.h"
#include <memory>
#include <vector>
#include <QSignalSpy>
#include <QtTest>

using namespace jietuba::collage;

namespace {
QImage solid(int width, int height, const QColor &color = Qt::red) {
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

QList<NewImage> four() {
    return {{"a", solid(400, 300)}, {"b", solid(600, 200)}, {"c", solid(300, 500)}, {"d", solid(800, 400)}};
}

QStringList names(const CollageDocument &doc) {
    QStringList result;
    for (const auto &image : doc.state().images) result.append(image.name);
    return result;
}

QSet<quint64> ids_of(const CollageDocument &doc, std::initializer_list<int> indexes) {
    QSet<quint64> ids;
    for (int index : indexes) ids.insert(doc.state().images[index].id);
    return ids;
}
}

class CollageDocumentTests : public QObject {
    Q_OBJECT
private slots:
    void onlyImageOrderAffectsLinearLayout() {
        CollageDocument doc;
        QVERIFY(!doc.add_vector_layer("empty"));
        const auto ids = doc.add_images(four());
        doc.set_gap(17);
        const Layout original = doc.layout();
        const auto a = doc.add_vector_layer("ink", 1);
        const auto b = doc.add_vector_layer("labels");
        QVERIFY(a && b && a != b);
        QVERIFY(!doc.add_vector_layer("bad", 7));
        QVERIFY(doc.set_order({ids[0], b, ids[1], ids[2], a, ids[3]}));
        QCOMPARE(doc.layout().rects, original.rects);
        QCOMPARE(doc.layout().gap_strips, original.gap_strips);
        QCOMPARE(doc.layout().canvas, original.canvas);
        QVERIFY(doc.state().layer_z(b, 5) > doc.state().layer_z(a, 50));
        QVERIFY(doc.state().layer_z(a, 5) < doc.state().layer_z(a, 50));
        QCOMPARE(doc.state().layer_z(999, 0), 0.0);
        QVERIFY(doc.bring_to_front({a}));
        QCOMPARE(doc.state().layer_index(a), 0);
        QVERIFY(doc.move_down({a}));
        QCOMPARE(doc.state().layer_index(a), 1);
        QVERIFY(doc.send_to_back({b}));
        QCOMPARE(doc.state().layer_index(b), 5);
        QVERIFY(!doc.set_order(ids));
        QVERIFY(doc.set_order({a, ids[3], ids[0], ids[1], ids[2], b}));
        QCOMPARE(names(doc), (QStringList{"d", "a", "b", "c"}));
        QVERIFY(doc.undo());
        QCOMPARE(doc.layout().rects, original.rects);
    }

    void lockedLayersRejectDirectChangesAndVisibilityKeepsTheSlot() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        const auto ids = doc.add_images(four());
        const auto ink = doc.add_vector_layer("ink");
        const auto layout = doc.layout();
        QVERIFY(doc.set_layers_visible({ids[0]}, false));
        QVERIFY(!doc.state().image_visible(0));
        QVERIFY(doc.set_layers_visible({ink}, false));
        QCOMPARE(doc.layout().rects, layout.rects);
        QVERIFY(!doc.set_layers_visible({999}, true));
        QVERIFY(!doc.set_layers_locked({999}, true));
        QVERIFY(doc.set_layers_locked({ids[0]}, true));
        const auto count = doc.history_size();
        QVERIFY(!doc.remove_layers({ink, ids[0]}));
        QVERIFY(!doc.move_up({ids[0]}));
        QVERIFY(!doc.move_down({ids[0]}));
        QVERIFY(!doc.send_to_back({ids[0]}));
        QVERIFY(!doc.set_order({ids[0], ink, ids[1], ids[2], ids[3]}));
        QVERIFY(!doc.set_free_rects({{ids[0], QRect(0, 0, 10, 10)}}));
        QVERIFY(!doc.replace_pixels(ids[0], solid(20, 10)));
        QCOMPARE(doc.history_size(), count);
        QVERIFY(doc.undo());
        QVERIFY(!doc.state().locked(ids[0]));
        QVERIFY(doc.remove_layers({ink, ids[0]}));
        QVERIFY(doc.state().image_visible(0));
    }

    void sceneCoordinatesSurviveOriginScaleModeAndLastImageChanges() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        const auto ids = doc.add_images({{"a", solid(100, 100)}, {"b", solid(100, 100)}});
        doc.set_free_rects({{ids[1], QRect(300, 0, 100, 100)}});
        const auto ink = doc.add_vector_layer("ink");
        const QPointF tip(320, 20);
        const auto mapped = [&] { return doc.layout().scene_to_canvas.map(tip); };
        QCOMPARE(mapped(), tip);
        doc.set_free_rects({{ids[0], QRect(-100, 0, 100, 100)}});
        QCOMPARE(mapped(), QPointF(420, 20));
        doc.set_margins({.top = 5, .left = 10});
        doc.set_fixed_width(260);
        QCOMPARE(mapped(), QPointF(220, 15));
        QCOMPARE(doc.layout().scene_to_canvas.inverted().map(mapped()), tip);
        const auto size = doc.layout().canvas;
        QVERIFY(doc.remove_layers({ids[0], ids[1]}));
        QVERIFY(doc.layout().ok());
        QCOMPARE(doc.layout().canvas, size);
        QCOMPARE(mapped(), QPointF(220, 15));
        QVERIFY(doc.remove_layers({ink}));
        QCOMPARE(doc.layout().error, LayoutError::NoImages);
        QVERIFY(doc.undo());
        QVERIFY(doc.undo());
        for (int pass = 0; pass < 10; ++pass) {
            QVERIFY(doc.set_mode(Mode::Vertical));
            QCOMPARE(mapped(), QPointF(220, 15));
            QVERIFY(doc.set_mode(Mode::Free));
            QCOMPARE(mapped(), QPointF(220, 15));
        }
    }

    void undoneLayersNeverGiveTheirIdAway() {
        CollageDocument doc;
        doc.add_images(four());
        const auto first = doc.add_vector_layer("one");
        QVERIFY(doc.undo());
        QVERIFY(doc.add_vector_layer("two") > first);
    }

    void cancellingAnUnchangedGestureDoesNotUndoANeighbouringChange() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_gap(18, true);
        doc.end_gesture();
        doc.set_gap(18, true);
        doc.end_gesture(true);
        QCOMPARE(doc.state().layout.gap, 18);
        doc.set_gap(25, true);
        doc.add_vector_layer("drawing");
        doc.end_gesture(true);
        QCOMPARE(doc.state().layers.size(), 5);
        QCOMPARE(doc.state().layout.gap, 25);
    }

    void removingDropsTheChosenImages() {
        CollageDocument doc;
        doc.add_images(four());
        const CollageState before = doc.state();
        QVERIFY(doc.remove_layers(ids_of(doc, {1, 2})));
        QCOMPARE(names(doc), (QStringList{"a", "d"}));
        QVERIFY(!doc.remove_layers({9999}));
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == before);
    }

    void aDraggedOrderMustNameEveryImageOnce() {
        CollageDocument doc;
        doc.add_images(four());
        const auto ids = doc.state().images;
        QVERIFY(doc.set_order({ids[3].id, ids[0].id, ids[1].id, ids[2].id}));
        QCOMPARE(names(doc), (QStringList{"d", "a", "b", "c"}));
        QVERIFY(!doc.set_order({ids[0].id, ids[1].id}));
        QVERIFY(!doc.set_order({ids[0].id, ids[0].id, ids[1].id, ids[2].id}));
        QVERIFY(!doc.set_order({ids[0].id, ids[1].id, ids[2].id, 9999}));
        QCOMPARE(names(doc), (QStringList{"d", "a", "b", "c"}));
        QVERIFY(doc.undo());
        QCOMPARE(names(doc), (QStringList{"a", "b", "c", "d"}));
    }

    void everyLayoutSettingIsOneUndoableStep() {
        CollageDocument doc;
        doc.add_images(four());
        QCOMPARE(doc.history_size(), 1);
        const auto step = [&doc](const std::function<bool()> &change) {
            const CollageState before = doc.state();
            const int history = doc.history_size();
            QVERIFY(change());
            QVERIFY(!(doc.state() == before));
            QCOMPARE(doc.history_size(), history + 1);
            const CollageState after = doc.state();
            QVERIFY(doc.undo());
            QVERIFY(doc.state() == before);
            QVERIFY(doc.redo());
            QVERIFY(doc.state() == after);
        };
        step([&] { return doc.set_mode(Mode::Horizontal); });
        step([&] { return doc.set_align(Align::End); });
        step([&] { return doc.set_gap(30); });
        step([&] { return doc.set_margins({1, 2, 3, 4}); });
        step([&] { return doc.set_fixed_width(500); });
        step([&] { return doc.set_fixed_height(200); });
        step([&] { return doc.set_background({BackgroundKind::Custom, QColor(10, 20, 30)}); });
        step([&] { return doc.set_unify(UnifyTarget::Largest); });
        step([&] { return doc.set_keep_aspect(false); });
        step([&] { return doc.set_per_gap(true); });
        step([&] { return doc.set_image_gap(2, 77); });
    }

    void aSliderDragIsOneUndoStep() {
        CollageDocument doc;
        doc.add_images(four());
        const CollageState before = doc.state();
        const int history = doc.history_size();
        for (int gap = 1; gap <= 20; ++gap) QVERIFY(doc.set_gap(gap, true));
        QCOMPARE(doc.history_size(), history + 1);
        QCOMPARE(doc.state().layout.gap, 20);
        doc.end_gesture();
        QVERIFY(doc.set_gap(40, true));
        QCOMPARE(doc.history_size(), history + 2);
        QVERIFY(doc.undo());
        QCOMPARE(doc.state().layout.gap, 20);
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == before);
    }

    void aNewChangeAfterUndoDropsTheRedoSteps() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_gap(10);
        QVERIFY(doc.undo());
        QVERIFY(doc.can_redo());
        doc.set_gap(20);
        QVERIFY(!doc.can_redo());
    }

    // 实测：横向固定宽 1000（画布 1000×130 时各缝隙共 450），再固定高 300 并锁定比例，宽变成 2308。
    void lockingTheAspectKeepsTheCanvasRatioWhenTheSecondSideIsFixed() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_mode(Mode::Horizontal);
        doc.set_gap(150);
        doc.set_fixed_width(1000);
        QCOMPARE(doc.layout().canvas, QSize(1000, 130));
        QVERIFY(doc.set_fixed_height(300));
        QCOMPARE(doc.state().layout.fixed_width, 2308);
        QCOMPARE(doc.state().layout.fixed_height, 300);
        QCOMPARE(doc.layout().canvas, QSize(2308, 300));
        // 之后改宽，高按同一个比例变；比例不因取整漂移。
        QVERIFY(doc.set_fixed_width(1154));
        QCOMPARE(doc.state().layout.fixed_height, 150);
        QVERIFY(doc.set_fixed_height(300));
        QCOMPARE(doc.state().layout.fixed_width, 2308);
    }

    // 画布放不下：拒绝这次改动，文档和历史都不变。
    void aChangeThatLeavesNoRoomIsRejected() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_fixed_width(100);
        const CollageState before = doc.state();
        const int history = doc.history_size();
        QSignalSpy spy(&doc, &CollageDocument::rejected);
        QVERIFY(!doc.set_margins({0, 0, 60, 60}));
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.first().first().toInt(), int(LayoutError::CanvasTooSmall));
        QVERIFY(doc.state() == before);
        QCOMPARE(doc.history_size(), history);
    }

    // 高分屏下复制来的图带着 devicePixelRatio：拼图按真实像素算，不是逻辑尺寸。
    void aHighDpiImageIsKeptAtItsPixelSize() {
        CollageDocument doc;
        QImage image = solid(300, 200, Qt::blue);
        image.setDevicePixelRatio(1.5);
        QCOMPARE(image.deviceIndependentSize().toSize(), QSize(200, 133));
        doc.add_images({{"hidpi", image}});
        const auto &stored = doc.state().images[0];
        QCOMPARE(stored.size, QSize(300, 200));
        QCOMPARE(stored.pixels.size(), QSize(300, 200));
        QCOMPARE(stored.pixels.devicePixelRatio(), 1.0);
        QCOMPARE(stored.original.devicePixelRatio(), 1.0);
        QCOMPARE(doc.layout().canvas, QSize(300, 200));
        QCOMPARE(doc.layout().rects[0], QRect(0, 0, 300, 200));
    }

    void restoringTheOriginalSizeNeedsAConfirmationWhenTheFixedCanvasIsTooSmall() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"a", solid(2000, 50)}, {"b", solid(2000, 50)}});
        const quint64 a = doc.state().images[0].id, b = doc.state().images[1].id;
        doc.set_free_rects({{a, QRect(0, 0, 400, 40)}, {b, QRect(400, 0, 400, 40)}});
        QVERIFY(doc.set_fixed_width(100));
        const CollageState before = doc.state();
        QCOMPARE(doc.restore_original_size({a, b}), CollageDocument::RestoreResult::NeedsFixedRemoval);
        QVERIFY(doc.state() == before);
        QCOMPARE(doc.restore_original_size({a, b}, true), CollageDocument::RestoreResult::Done);
        QCOMPARE(doc.state().layout.fixed_width, 0);
        QCOMPARE(doc.state().images[0].size, QSize(2000, 50));
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == before);
    }

    void replacingPixelsKeepsTheDisplayScaleAndTheCenter() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"a", solid(100, 80)}});
        const quint64 a = doc.state().images[0].id;
        // 显示成一半大小，中心在 (60, 50)：位置 (35, 30)，尺寸 50×40。
        doc.set_free_rects({{a, QRect(35, 30, 50, 40)}});
        QVERIFY(doc.replace_pixels(a, solid(40, 80, Qt::blue)));
        const auto &image = doc.state().images[0];
        QCOMPARE(image.size, QSize(20, 40));
        QCOMPARE(image.pos, QPoint(50, 30));
        QCOMPARE(image.pixels.size(), QSize(40, 80));
        QCOMPARE(image.original.size(), QSize(100, 80));
        // 还原成导入时的原图。
        QVERIFY(doc.replace_pixels(a, QImage(), true));
        QCOMPARE(doc.state().images[0].pixels.size(), QSize(100, 80));
        QVERIFY(!doc.replace_pixels(9999, solid(1, 1)));
    }

    void replacingSeveralImagesIsOneUndoStepAndAllOrNothing() {
        CollageDocument doc;
        doc.add_images({{"a", solid(100, 80)}, {"b", solid(60, 40)}});
        const quint64 a = doc.state().images[0].id;
        const quint64 b = doc.state().images[1].id;
        doc.clear_history();
        QVERIFY(doc.replace_pixels({{a, solid(80, 100, Qt::blue)}, {b, solid(40, 60, Qt::green)}}));
        QCOMPARE(doc.state().images[0].pixels.size(), QSize(80, 100));
        QCOMPARE(doc.state().images[1].pixels.size(), QSize(40, 60));
        QCOMPARE(doc.history_size(), 1);
        // 其中一个 id 不存在或像素为空：整体不改。
        QVERIFY(!doc.replace_pixels({{a, solid(10, 10)}, {9999, solid(10, 10)}}));
        QVERIFY(!doc.replace_pixels({{a, solid(10, 10)}, {b, QImage()}}));
        QVERIFY(!doc.replace_pixels(QHash<quint64, QImage>{}));
        QCOMPARE(doc.state().images[0].pixels.size(), QSize(80, 100));
        QCOMPARE(doc.history_size(), 1);
        // 一起还原成导入时的原图，仍是一条记录。
        QVERIFY(doc.replace_pixels({{a, QImage()}, {b, QImage()}}, true));
        QCOMPARE(doc.state().images[0].pixels.size(), QSize(100, 80));
        QCOMPARE(doc.state().images[1].pixels.size(), QSize(60, 40));
        QCOMPARE(doc.history_size(), 2);
        doc.undo();
        QCOMPARE(doc.state().images[1].pixels.size(), QSize(40, 60));
    }

    // 换像素的记录只留最近 5 步，更早的放掉旧图；中间夹着的别的改动照样能撤。
    void onlyTheLastPixelEditsCanBeUndone() {
        CollageDocument doc;
        doc.add_images({{"a", solid(100, 80)}});
        const quint64 a = doc.state().images[0].id;
        doc.clear_history();
        auto buffer = std::make_shared<std::vector<uchar>>(size_t(30) * 30 * 4, 255);
        const std::weak_ptr<std::vector<uchar>> first = buffer;
        {
            const QImage picture(buffer->data(), 30, 30, QImage::Format_ARGB32_Premultiplied,
                                 [](void *data) { delete static_cast<std::shared_ptr<std::vector<uchar>> *>(data); }, new std::shared_ptr<std::vector<uchar>>(buffer));
            buffer.reset();
            QVERIFY(doc.replace_pixels(a, picture));
        }
        QVERIFY(doc.set_gap(7));
        // 加上第一次一共 6 步：最早那步已经撤不掉，但它的结果还是第 2 步的起点。
        for (int width = 31; width <= 35; ++width) QVERIFY(doc.replace_pixels(a, solid(width, 30)));
        QVERIFY(doc.set_gap(9));
        QVERIFY(!first.expired());
        // 第 7 步：最早两步作废，第一张图不再有人持有。
        QVERIFY(doc.replace_pixels(a, solid(36, 30)));
        QVERIFY(first.expired());
        int steps = 0;
        while (doc.undo()) ++steps;
        // 5 步换像素加上夹在中间的一次间距。
        QCOMPARE(steps, 6);
        QCOMPARE(doc.state().images[0].pixels.width(), 31);
        QCOMPARE(doc.state().layout.gap, 7);
        QVERIFY(!doc.can_undo());
        while (doc.redo()) --steps;
        QCOMPARE(steps, 0);
        QCOMPARE(doc.state().images[0].pixels.width(), 36);
        QCOMPARE(doc.state().layout.gap, 9);
        // 别的改动不受这个限制。
        for (int gap = 20; gap < 40; ++gap) QVERIFY(doc.set_gap(gap));
        for (int gap = 20; gap < 40; ++gap) QVERIFY(doc.undo());
        QCOMPARE(doc.state().layout.gap, 9);
    }
};

LOGIC_SUITE(CollageDocumentTests)
#include "test_collage_document.moc"

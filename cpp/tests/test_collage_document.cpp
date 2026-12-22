#include "collage/collage_document.h"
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

    void historyKeepsTheLastTwoHundredSteps() {
        CollageDocument doc;
        doc.add_images(four());
        doc.clear_history();
        for (int i = 1; i <= 205; ++i) QVERIFY(doc.set_gap(i));
        QCOMPARE(doc.history_size(), 200);
        for (int i = 0; i < 200; ++i) QVERIFY(doc.undo());
        QCOMPARE(doc.state().layout.gap, 5);
        QVERIFY(!doc.undo());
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

    void anEmptyDocumentHasNoImagesAndNothingToUndo() {
        CollageDocument doc;
        QCOMPARE(doc.image_count(), 0);
        QVERIFY(!doc.can_undo());
        QVERIFY(!doc.can_redo());
        QVERIFY(!doc.undo());
        QVERIFY(!doc.redo());
    }

    void addedImagesGetDistinctIdsAndKeepTheirOrder() {
        CollageDocument doc;
        const auto ids = doc.add_images(four());
        QCOMPARE(ids.size(), 4);
        QCOMPARE(QSet<quint64>(ids.begin(), ids.end()).size(), 4);
        QCOMPARE(names(doc), (QStringList{"a", "b", "c", "d"}));
        QCOMPARE(doc.layout().canvas, QSize(800, 1400));
        // 之后再加的也不重复。
        const auto more = doc.add_images({{"e", solid(10, 10)}});
        QVERIFY(!ids.contains(more.first()));
    }

    void nullImagesAreSkipped() {
        CollageDocument doc;
        QVERIFY(doc.add_images({{"x", QImage()}}).isEmpty());
        QCOMPARE(doc.image_count(), 0);
        QCOMPARE(doc.add_images({{"x", QImage()}, {"y", solid(5, 5)}}).size(), 1);
        QCOMPARE(names(doc), (QStringList{"y"}));
    }

    void addingIsOneUndoStepAndEveryStepRoundTrips() {
        CollageDocument doc;
        const CollageState empty = doc.state();
        doc.add_images(four());
        QCOMPARE(doc.history_size(), 1);
        const CollageState added = doc.state();
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == empty);
        QVERIFY(doc.redo());
        QVERIFY(doc.state() == added);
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

    void movingAGroupKeepsItsInnerOrder() {
        CollageDocument doc;
        doc.add_images(four());
        const CollageState before = doc.state();
        // 把 a、c 作为一组移到剩下的 b、d 之间。
        QVERIFY(doc.move_layers(ids_of(doc, {0, 2}), 1));
        QCOMPARE(names(doc), (QStringList{"b", "a", "c", "d"}));
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == before);
        QVERIFY(doc.bring_to_front(ids_of(doc, {3})));
        QCOMPARE(names(doc), (QStringList{"d", "a", "b", "c"}));
        QVERIFY(doc.send_to_back(ids_of(doc, {0, 1})));
        QCOMPARE(names(doc), (QStringList{"b", "c", "d", "a"}));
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

    void movingUpAndDownStepsOnePlaceAndStopsAtTheEnds() {
        CollageDocument doc;
        doc.add_images(four());
        doc.move_up(ids_of(doc, {2}));
        QCOMPARE(names(doc), (QStringList{"a", "c", "b", "d"}));
        doc.move_up(ids_of(doc, {0}));
        QCOMPARE(names(doc), (QStringList{"a", "c", "b", "d"}));
        doc.move_down(ids_of(doc, {0, 1}));
        QCOMPARE(names(doc), (QStringList{"b", "a", "c", "d"}));
        doc.move_down(ids_of(doc, {3}));
        QCOMPARE(names(doc), (QStringList{"b", "a", "c", "d"}));
        // 相邻的两张整体下移一格，不互相越过。
        doc.move_down(ids_of(doc, {1, 2}));
        QCOMPARE(names(doc), (QStringList{"b", "d", "a", "c"}));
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

    // 切换模式也可以撤销，切回来之前的状态原样回来。
    void switchingModeCanBeUndone() {
        CollageDocument doc;
        doc.add_images(four());
        const CollageState before = doc.state();
        QVERIFY(doc.set_mode(Mode::Free));
        QVERIFY(doc.undo());
        QVERIFY(doc.state() == before);
        QCOMPARE(doc.state().layout.mode, Mode::Vertical);
    }

    // 线性切到自由：图片保持线性布局里的位置和大小。
    void switchingToFreeKeepsTheCurrentArrangement() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_margins({10, 10, 20, 20});
        const Layout linear = doc.layout();
        QVERIFY(doc.set_mode(Mode::Free));
        const Layout free = doc.layout();
        QCOMPARE(free.canvas, linear.canvas);
        QCOMPARE(free.rects, linear.rects);
    }

    void switchingBackToLinearUsesTheListOrder() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_mode(Mode::Free);
        doc.set_free_rects({{doc.state().images[0].id, QRect(500, 500, 400, 300)}});
        doc.set_mode(Mode::Vertical);
        QCOMPARE(doc.layout().canvas, QSize(800, 1400));
        QCOMPARE(doc.layout().rects[0], QRect(200, 0, 400, 300));
    }

    void settingTheSameModeChangesNothing() {
        CollageDocument doc;
        doc.add_images(four());
        const int history = doc.history_size();
        QVERIFY(doc.set_mode(Mode::Vertical));
        QVERIFY(doc.set_gap(0));
        QCOMPARE(doc.history_size(), history);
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

    void aDifferentKindOfChangeStartsANewStep() {
        CollageDocument doc;
        doc.add_images(four());
        const int history = doc.history_size();
        doc.set_gap(5, true);
        doc.set_margins({1, 1, 1, 1}, true);
        doc.set_gap(6, true);
        QCOMPARE(doc.history_size(), history + 3);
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

    void valuesAreClamped() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_gap(-5);
        QCOMPARE(doc.state().layout.gap, 0);
        doc.set_margins({-1, -2, -3, -4});
        QCOMPARE(doc.state().layout.margins, (Margins{0, 0, 0, 0}));
        doc.set_fixed_width(99999);
        QCOMPARE(doc.state().layout.fixed_width, MAX_FIXED_EDGE);
        doc.set_fixed_width(-3);
        QCOMPARE(doc.state().layout.fixed_width, 0);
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

    void withoutTheLockTheSidesAreIndependent() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_keep_aspect(false);
        doc.set_fixed_width(1000);
        doc.set_fixed_height(300);
        QCOMPARE(doc.state().layout.fixed_width, 1000);
        QCOMPARE(doc.state().layout.fixed_height, 300);
    }

    void unfixingASideForgetsTheRatio() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_fixed_width(800);
        doc.set_fixed_height(700);
        // 第二边是键入的 700：宽按画布当时的比例（800:1400）跟着变成 400。
        QCOMPARE(doc.state().layout.fixed_width, 400);
        doc.set_fixed_height(0);
        QCOMPARE(doc.state().canvas_aspect, 0.0);
        QCOMPARE(doc.state().layout.fixed_width, 400);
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

    void aChangeThatMakesAnImageTooSmallIsRejected() {
        CollageDocument doc;
        doc.add_images({{"wide", solid(2000, 50)}});
        QVERIFY(!doc.set_fixed_width(20));
    }

    // 图片对齐把图缩到最小边以下：和固定尺寸一样被拒绝，文档不变。
    void unifyingBelowTheMinimumEdgeIsRejected() {
        CollageDocument doc;
        doc.add_images({{"a", solid(600, 100)}, {"b", solid(600, 100)}});
        const CollageState before = doc.state();
        QSignalSpy spy(&doc, &CollageDocument::rejected);
        QVERIFY(!doc.set_unify(UnifyTarget::Custom, 2));
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.first().first().toInt(), int(LayoutError::ImageTooSmall));
        QVERIFY(doc.state() == before);
        QVERIFY(doc.set_unify(UnifyTarget::Custom, 300));
        QCOMPARE(doc.layout().canvas, QSize(300, 100));
    }

    // 三张 1×30000 统一成宽 30000，高度远超硬上限：被拒绝，不回绕成小画布。
    void anAbsurdUnifyIsRejectedAsTooLarge() {
        CollageDocument doc;
        doc.add_images({{"a", solid(1, 30000)}, {"b", solid(1, 30000)}, {"c", solid(1, 30000)}});
        QSignalSpy spy(&doc, &CollageDocument::rejected);
        QVERIFY(!doc.set_unify(UnifyTarget::Custom, 30000));
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.first().first().toInt(), int(LayoutError::TooLarge));
        QCOMPARE(doc.layout().canvas, QSize(1, 90000));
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

    void perGapStartsFromTheUniformGap() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_gap(25);
        doc.set_per_gap(true);
        for (const auto &image : doc.state().images) QCOMPARE(image.gap, 25);
        QCOMPARE(doc.layout().canvas.height(), 1400 + 75);
        QVERIFY(doc.set_image_gap(2, 100));
        QCOMPARE(doc.layout().canvas.height(), 1400 + 25 + 100 + 25);
        QVERIFY(!doc.set_image_gap(0, 5));
        QVERIFY(!doc.set_image_gap(9, 5));
    }

    void aGapStaysWithItsImageWhenImagesMove() {
        CollageDocument doc;
        doc.add_images(four());
        doc.set_per_gap(true);
        doc.set_image_gap(2, 40);
        doc.move_layers(ids_of(doc, {2}), 0);
        QCOMPARE(names(doc), (QStringList{"c", "a", "b", "d"}));
        QCOMPARE(doc.state().images[0].gap, 40);
    }

    void freeImagesAreAddedBelowTheContentLeftAligned() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"a", solid(100, 80)}});
        QCOMPARE(doc.state().images[0].pos, QPoint(0, 0));
        const auto ids = doc.add_images({{"b", solid(50, 60)}, {"c", solid(10, 10)}});
        QCOMPARE(doc.state().find(ids[0])->pos, QPoint(0, 80));
        QCOMPARE(doc.state().find(ids[1])->pos, QPoint(0, 140));
        QCOMPARE(doc.layout().canvas, QSize(100, 150));
    }

    void freeRectsMoveAndResizeAndMergeWhileDragging() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"a", solid(100, 80)}, {"b", solid(50, 60)}});
        const quint64 a = doc.state().images[0].id;
        const int history = doc.history_size();
        for (int step = 1; step <= 5; ++step) QVERIFY(doc.set_free_rects({{a, QRect(step * 10, 0, 100, 80)}}, true));
        QCOMPARE(doc.history_size(), history + 1);
        QCOMPARE(doc.state().images[0].pos, QPoint(50, 0));
        QVERIFY(doc.set_free_rects({{a, QRect(50, 0, 200, 160)}}));
        QCOMPARE(doc.state().images[0].size, QSize(200, 160));
        QVERIFY(doc.undo());
        QCOMPARE(doc.state().images[0].size, QSize(100, 80));
    }

    void freeRectsOnlyWorkInFreeModeAndRefuseTinyImages() {
        CollageDocument doc;
        doc.add_images({{"a", solid(100, 80)}});
        const quint64 a = doc.state().images[0].id;
        QVERIFY(!doc.set_free_rects({{a, QRect(0, 0, 50, 50)}}));
        doc.set_mode(Mode::Free);
        QSignalSpy spy(&doc, &CollageDocument::rejected);
        QVERIFY(!doc.set_free_rects({{a, QRect(0, 0, 3, 50)}}));
        QCOMPARE(spy.size(), 1);
        QVERIFY(!doc.set_free_rects({{9999, QRect(0, 0, 50, 50)}}));
    }

    // 小于最小边的图只移动、不改大小时照常放行；改大小才按最小边查。
    void aTinyFreeImageCanStillBeMovedButNotResizedBelowTheMinimum() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"tiny", solid(2, 2)}, {"big", solid(100, 80)}});
        const quint64 tiny = doc.state().images[0].id;
        const quint64 big = doc.state().images[1].id;
        QSignalSpy spy(&doc, &CollageDocument::rejected);
        QVERIFY(doc.set_free_rects({{tiny, QRect(30, 40, 2, 2)}}));
        QCOMPARE(doc.state().images[0].pos, QPoint(30, 40));
        QCOMPARE(doc.state().images[0].size, QSize(2, 2));
        // 同时拖动一个大的：也放行。
        QVERIFY(doc.set_free_rects({{tiny, QRect(31, 40, 2, 2)}, {big, QRect(5, 5, 100, 80)}}));
        QCOMPARE(spy.size(), 0);
        // 改成 3×3 还是不到 4：拒绝；改成 4×4 可以。
        QVERIFY(!doc.set_free_rects({{tiny, QRect(31, 40, 3, 3)}}));
        QCOMPARE(spy.size(), 1);
        QCOMPARE(doc.state().images[0].size, QSize(2, 2));
        QVERIFY(doc.set_free_rects({{tiny, QRect(31, 40, 4, 4)}}));
    }

    void autoArrangeRowsUpInListOrder() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images(four());
        QVERIFY(doc.auto_arrange(200));
        QCOMPARE(doc.layout().canvas, QSize(2700, 500));
        QCOMPARE(doc.state().images[1].pos, QPoint(600, 0));
        QVERIFY(doc.undo());
        QCOMPARE(doc.state().images[1].pos, QPoint(0, 300));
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

    void restoringTheOriginalSizeJustResizesWhenItFits() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        doc.add_images({{"a", solid(100, 80)}});
        const quint64 a = doc.state().images[0].id;
        doc.set_free_rects({{a, QRect(5, 6, 30, 24)}});
        QCOMPARE(doc.restore_original_size({}), CollageDocument::RestoreResult::Done);
        QCOMPARE(doc.state().images[0].size, QSize(100, 80));
        QCOMPARE(doc.state().images[0].pos, QPoint(5, 6));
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

    // 自由模式里新图在其他图片之上、标注之下，一次加几张保持给的先后；线性模式照旧接在末尾。
    void newImagesGoOnTopInFreeModeOnly() {
        CollageDocument doc;
        doc.add_images({{"a", solid(40, 30)}, {"b", solid(40, 30)}});
        doc.add_images({{"c", solid(40, 30)}});
        QCOMPARE(names(doc), QStringList({"a", "b", "c"}));
        QVERIFY(doc.set_mode(Mode::Free));
        const auto drawing = doc.add_vector_layer("ink");
        const auto low = doc.add_vector_layer("low ink", int(doc.state().layers.size()));
        const auto ids = doc.add_images({{"d", solid(20, 10)}, {"e", solid(20, 10)}});
        QStringList layers;
        for (const auto &layer : doc.state().layers) layers << layer.name;
        QCOMPARE(layers, QStringList({"ink", "d", "e", "a", "b", "c", "low ink"}));
        QCOMPARE(names(doc), QStringList({"d", "e", "a", "b", "c"}));
        QCOMPARE(doc.state().layers.first().id, drawing);
        QCOMPARE(doc.state().layers.last().id, low);
        // 位置仍在已有内容下方，不盖住谁。
        QCOMPARE(doc.state().find(ids[0])->pos.y(), 90);
        QVERIFY(doc.undo());
        QCOMPARE(names(doc), QStringList({"a", "b", "c"}));
        QVERIFY(doc.redo());
        QCOMPARE(names(doc).first(), QString("d"));
    }

    // 图都删了、只剩标注：新图在所有标注之下。
    void theFirstImageUnderDrawingsAloneGoesToTheBottom() {
        CollageDocument doc;
        const auto ids = doc.add_images({{"a", solid(40, 30)}});
        QVERIFY(doc.set_mode(Mode::Free));
        doc.add_vector_layer("ink");
        QVERIFY(doc.remove_layers({ids[0]}));
        doc.add_images({{"b", solid(40, 30)}});
        QCOMPARE(doc.state().layers.last().name, QString("b"));
        QCOMPARE(doc.state().layers.size(), 2);
    }

    void changesAreAnnounced() {
        CollageDocument doc;
        QSignalSpy spy(&doc, &CollageDocument::changed);
        doc.add_images(four());
        doc.set_gap(5);
        doc.undo();
        doc.redo();
        QCOMPARE(spy.size(), 4);
    }

    void aRemovedImageIsNotKeptByTheLiveDocumentButUndoBringsItBack() {
        CollageDocument doc;
        doc.add_images(four());
        const QImage first = doc.state().images[0].pixels;
        doc.remove_layers(ids_of(doc, {0}));
        doc.undo();
        QCOMPARE(doc.state().images[0].pixels.cacheKey(), first.cacheKey());
    }
};

QTEST_GUILESS_MAIN(CollageDocumentTests)
#include "test_collage_document.moc"

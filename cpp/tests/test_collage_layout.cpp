#include "collage/collage_layout.h"
#include <QtTest>

using namespace jietuba::collage;

namespace {
// 实测用图：400×300、600×200、300×500、800×400。
QList<ImageSlot> four() { return {{QSize(400, 300), {}, 0}, {QSize(600, 200), {}, 0}, {QSize(300, 500), {}, 0}, {QSize(800, 400), {}, 0}}; }

QList<ImageSlot> items_of(std::initializer_list<QSize> sizes) {
    QList<ImageSlot> items;
    for (const auto &size : sizes) items.append({size, {}, 0});
    return items;
}

LayoutSettings linear(Mode mode) {
    LayoutSettings settings;
    settings.mode = mode;
    return settings;
}
}

class CollageLayoutTests : public QObject {
    Q_OBJECT
private slots:
    void noImagesIsRefused() {
        const auto layout = compute_layout({}, linear(Mode::Vertical));
        QCOMPARE(layout.error, LayoutError::NoImages);
        QVERIFY(!layout.ok());
    }

    // 画布宽取最宽的图、高取各图之和，窄图居中，图本身不缩放。
    void verticalCanvasIsWidestByTotalHeight() {
        const auto layout = compute_layout(four(), linear(Mode::Vertical));
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(800, 1400));
        QCOMPARE(layout.rects[0], QRect(200, 0, 400, 300));
        QCOMPARE(layout.rects[1], QRect(100, 300, 600, 200));
        QCOMPARE(layout.rects[2], QRect(250, 500, 300, 500));
        QCOMPARE(layout.rects[3], QRect(0, 1000, 800, 400));
        QCOMPARE(layout.scale, 1.0);
    }

    void horizontalCanvasIsTotalWidthByTallest() {
        const auto layout = compute_layout(four(), linear(Mode::Horizontal));
        QCOMPARE(layout.canvas, QSize(2100, 500));
        QCOMPARE(layout.rects[0], QRect(0, 100, 400, 300));
        QCOMPARE(layout.rects[1], QRect(400, 150, 600, 200));
        QCOMPARE(layout.rects[2], QRect(1000, 0, 300, 500));
        QCOMPARE(layout.rects[3], QRect(1300, 50, 800, 400));
    }

    void verticalAlignmentStartAndEnd() {
        auto settings = linear(Mode::Vertical);
        settings.align = Align::Start;
        auto layout = compute_layout(four(), settings);
        QCOMPARE(layout.rects[0].x(), 0);
        QCOMPARE(layout.rects[2].x(), 0);
        settings.align = Align::End;
        layout = compute_layout(four(), settings);
        QCOMPARE(layout.rects[0].x(), 400);
        QCOMPARE(layout.rects[1].x(), 200);
        QCOMPARE(layout.rects[3].x(), 0);
    }

    void horizontalAlignmentStartAndEnd() {
        auto settings = linear(Mode::Horizontal);
        settings.align = Align::Start;
        auto layout = compute_layout(four(), settings);
        QCOMPARE(layout.rects[0].y(), 0);
        QCOMPARE(layout.rects[3].y(), 0);
        settings.align = Align::End;
        layout = compute_layout(four(), settings);
        QCOMPARE(layout.rects[0].y(), 200);
        QCOMPARE(layout.rects[2].y(), 0);
        QCOMPARE(layout.rects[3].y(), 100);
    }

    // 统一间距 20：横向 2100 + 3×20。
    void uniformGapAddsBetweenImagesOnly() {
        auto settings = linear(Mode::Horizontal);
        settings.gap = 20;
        const auto layout = compute_layout(four(), settings);
        QCOMPARE(layout.canvas, QSize(2160, 500));
        QCOMPARE(layout.rects[1].x(), 420);
        QCOMPARE(layout.rects[3].x(), 1360);
        QCOMPARE(layout.gap_strips.size(), 3);
        QCOMPARE(layout.gap_strips[0], QRect(400, 0, 20, 500));
    }

    // 逐个调整：只改一条缝隙，别的缝隙为 0。
    void perGapUsesEachImagesOwnGap() {
        auto items = four();
        items[2].gap = 50;
        auto settings = linear(Mode::Horizontal);
        settings.per_gap = true;
        settings.gap = 999;
        const auto layout = compute_layout(items, settings);
        QCOMPARE(layout.canvas, QSize(2150, 500));
        QCOMPARE(layout.rects[1].x(), 400);
        QCOMPARE(layout.rects[2].x(), 1050);
        QCOMPARE(layout.rects[3].x(), 1350);
        QCOMPARE(layout.gap_strips[1], QRect(1000, 0, 50, 500));
    }

    void marginsSurroundTheContent() {
        auto settings = linear(Mode::Vertical);
        settings.margins = {10, 20, 30, 40};
        settings.align = Align::Start;
        const auto layout = compute_layout(items_of({QSize(100, 50), QSize(80, 60)}), settings);
        QCOMPARE(layout.canvas, QSize(100 + 30 + 40, 50 + 60 + 10 + 20));
        QCOMPARE(layout.rects[0], QRect(30, 10, 100, 50));
        QCOMPARE(layout.rects[1], QRect(30, 60, 80, 60));
    }

    // 竖向 600×1000（三张图）固定宽 300：整个拼图缩一半，高 500。
    void fixedWidthScalesTheWholeCollage() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 300;
        const auto layout = compute_layout(items_of({QSize(600, 200), QSize(600, 300), QSize(400, 500)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(300, 500));
        QCOMPARE(layout.rects[0], QRect(0, 0, 300, 100));
        QCOMPARE(layout.rects[1], QRect(0, 100, 300, 150));
        QCOMPARE(layout.rects[2], QRect(50, 250, 200, 250));
        QCOMPARE(layout.scale, 0.5);
    }

    // 实测：横向、各缝隙加起来 450，固定宽 1000：比例 550/2100，各边向下取整，画布 1000×130。
    void fixedWidthKeepsGapsInPixelsAndRoundsDown() {
        auto settings = linear(Mode::Horizontal);
        settings.gap = 150;
        settings.fixed_width = 1000;
        const auto layout = compute_layout(four(), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(1000, 130));
        QCOMPARE(layout.rects[0].size(), QSize(104, 78));
        QCOMPARE(layout.rects[1].size(), QSize(157, 52));
        QCOMPARE(layout.rects[2].size(), QSize(78, 130));
        QCOMPARE(layout.rects[3].size(), QSize(209, 104));
        QCOMPARE(layout.rects[1].x(), 104 + 150);
        QCOMPARE(layout.rects[2].x(), 104 + 150 + 157 + 150);
    }

    void fixedHeightScalesToThatHeight() {
        auto settings = linear(Mode::Horizontal);
        settings.fixed_height = 250;
        const auto layout = compute_layout(four(), settings);
        QCOMPARE(layout.canvas, QSize(1050, 250));
        QCOMPARE(layout.rects[0].size(), QSize(200, 150));
        QCOMPARE(layout.rects[3].size(), QSize(400, 200));
    }

    // 实测：宽高都固定，等比放进画布，整块居中，空白由背景填。
    void bothFixedFitsInsideTheCanvas() {
        auto settings = linear(Mode::Horizontal);
        settings.gap = 150;
        settings.fixed_width = 2308;
        settings.fixed_height = 300;
        const auto layout = compute_layout(four(), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(2308, 300));
        // 高度限制：比例 0.6，宽 240 + 360 + 180 + 480 = 1260，加缝隙 450。
        QCOMPARE(layout.rects[0].size(), QSize(240, 180));
        QCOMPARE(layout.rects[3].size(), QSize(480, 240));
        QCOMPARE(layout.rects[0].x(), (2308 - 1710) / 2);
        QCOMPARE(layout.rects[0].y(), 60);
    }

    void bothFixedCanEnlarge() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 400;
        settings.fixed_height = 600;
        const auto layout = compute_layout(items_of({QSize(100, 50), QSize(100, 50)}), settings);
        // 宽度限制：放大 4 倍，每张 400×200，整块 400×400 在高 600 的画布里上下居中。
        QCOMPARE(layout.canvas, QSize(400, 600));
        QCOMPARE(layout.rects[0], QRect(0, 100, 400, 200));
        QCOMPARE(layout.rects[1], QRect(0, 300, 400, 200));
    }

    void marginsAndGapsLeaveNoRoomIsRefused() {
        auto settings = linear(Mode::Horizontal);
        settings.gap = 400;
        settings.fixed_width = 1000;
        QCOMPARE(compute_layout(four(), settings).error, LayoutError::CanvasTooSmall);
        settings.gap = 0;
        settings.margins = {0, 0, 600, 400};
        QCOMPARE(compute_layout(four(), settings).error, LayoutError::CanvasTooSmall);
    }

    void scalingBelowTheMinimumEdgeIsRefused() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 6;
        // 宽 600 的图缩到 6 px 宽，高 100 的图变成 1 px，低于最小边 4。
        QCOMPARE(compute_layout(items_of({QSize(600, 100), QSize(600, 100)}), settings).error, LayoutError::ImageTooSmall);
    }

    void aTinyImageIsKeptWhenNothingScalesIt() {
        const auto layout = compute_layout(items_of({QSize(2, 2), QSize(3, 3)}), linear(Mode::Vertical));
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(3, 5));
    }

    void fixedSizeIsCappedAtTheLimit() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 99999;
        const auto layout = compute_layout(items_of({QSize(100, 100)}), settings);
        // 固定宽封顶 30000，图放大 300 倍。
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(MAX_FIXED_EDGE, MAX_FIXED_EDGE));
        QCOMPARE(layout.rects[0], QRect(0, 0, 30000, 30000));
    }

    // ---- 只固定一边、两边都固定的各个分支 ----

    // 竖向只固定高度：整体按 100 / 200 = 0.5 缩，宽度随内容。
    void verticalFixedHeightOnlyScalesToThatHeight() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_height = 100;
        const auto layout = compute_layout(items_of({QSize(200, 100), QSize(100, 100)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(100, 100));
        QCOMPARE(layout.rects[0], QRect(0, 0, 100, 50));
        QCOMPARE(layout.rects[1], QRect(25, 50, 50, 50));
        QCOMPARE(layout.scale, 0.5);
    }

    // 竖向两边都固定 1000×300：宽限制 1000/100 = 10，高限制 300/100 = 3，取 3；整块 300×300 居中。
    void verticalBothFixedLimitedByHeight() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 1000;
        settings.fixed_height = 300;
        const auto layout = compute_layout(items_of({QSize(100, 50), QSize(100, 50)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(1000, 300));
        QCOMPARE(layout.rects[0], QRect(350, 0, 300, 150));
        QCOMPARE(layout.rects[1], QRect(350, 150, 300, 150));
        QCOMPARE(layout.scale, 3.0);
    }

    // 横向两边都固定 1000×400：宽限制 5，高限制 4，取 4：400×200、400×400，整块 800×400 在 x 方向居中（100）。
    void horizontalBothFixedAlignsInsideTheBlock() {
        auto settings = linear(Mode::Horizontal);
        settings.fixed_width = 1000;
        settings.fixed_height = 400;
        const auto items = items_of({QSize(100, 50), QSize(100, 100)});
        settings.align = Align::Start;
        auto layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[0], QRect(100, 0, 400, 200));
        QCOMPARE(layout.rects[1], QRect(500, 0, 400, 400));
        settings.align = Align::Center;
        layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[0], QRect(100, 100, 400, 200));
        settings.align = Align::End;
        layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[0], QRect(100, 200, 400, 200));
        QCOMPARE(layout.rects[1], QRect(500, 0, 400, 400));
    }

    // 竖向两边都固定 400×1000：宽限制 4，高限制 10，取 4：400×200、200×200，整块 400×400 在 y 方向居中（300）。
    void verticalBothFixedAlignsInsideTheBlock() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 400;
        settings.fixed_height = 1000;
        const auto items = items_of({QSize(100, 50), QSize(50, 50)});
        settings.align = Align::Start;
        auto layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[0], QRect(0, 300, 400, 200));
        QCOMPARE(layout.rects[1], QRect(0, 500, 200, 200));
        settings.align = Align::End;
        layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[1], QRect(200, 500, 200, 200));
    }

    // 固定宽 300，左右外边距 10 和 20，上下 4 和 6：内容区宽 270，540×200 缩一半成 270×100，画布 300×110。
    void fixedWidthWithMarginsLeavesRoomForThem() {
        auto settings = linear(Mode::Vertical);
        settings.fixed_width = 300;
        settings.margins = {4, 6, 10, 20};
        const auto layout = compute_layout(items_of({QSize(540, 200)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(300, 110));
        QCOMPARE(layout.rects[0], QRect(10, 4, 270, 100));
    }

    // 横向固定高 100，上下外边距各 10：内容区高 80，160×40 放大两倍成 320×80，画布 320×100。
    void fixedHeightWithMarginsLeavesRoomForThem() {
        auto settings = linear(Mode::Horizontal);
        settings.fixed_height = 100;
        settings.margins = {10, 10, 0, 0};
        const auto layout = compute_layout(items_of({QSize(160, 40)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(320, 100));
        QCOMPARE(layout.rects[0], QRect(0, 10, 320, 80));
    }

    // ---- 边界值 ----

    // 0 和负的尺寸按 1 算，负的间距和外边距按 0 算。
    void nonPositiveInputsAreClamped() {
        auto settings = linear(Mode::Vertical);
        settings.gap = -5;
        settings.margins = {-1, -2, -3, -4};
        const auto layout = compute_layout(items_of({QSize(0, 0), QSize(-3, 10)}), settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(1, 11));
        QCOMPARE(layout.rects[0], QRect(0, 0, 1, 1));
        QCOMPARE(layout.rects[1], QRect(0, 1, 1, 10));
        // 逐个调整时负的缝隙同样按 0。
        auto items = items_of({QSize(10, 10), QSize(10, 10)});
        items[1].gap = -20;
        settings.per_gap = true;
        QCOMPARE(compute_layout(items, settings).canvas, QSize(10, 20));
    }

    void aSingleImageHasMarginsButNoGap() {
        auto settings = linear(Mode::Vertical);
        settings.gap = 20;
        settings.margins = {1, 2, 3, 4};
        const auto layout = compute_layout(items_of({QSize(100, 50)}), settings);
        QCOMPARE(layout.canvas, QSize(107, 53));
        QCOMPARE(layout.rects[0], QRect(3, 1, 100, 50));
        QVERIFY(layout.gap_strips.isEmpty());
    }

    // 竖向的缝隙条：整个内容区宽（含外边距的偏移），在上一张的下方。
    void verticalGapStripsSpanTheContentWidth() {
        auto settings = linear(Mode::Vertical);
        settings.gap = 10;
        settings.margins = {5, 0, 7, 0};
        const auto layout = compute_layout(items_of({QSize(100, 50), QSize(60, 50)}), settings);
        QCOMPARE(layout.gap_strips.size(), 1);
        QCOMPARE(layout.gap_strips[0], QRect(7, 55, 100, 10));
        QCOMPARE(layout.rects[1], QRect(27, 65, 60, 50));
    }

    // 29000 不算超，29001 才算；宽高都一样。
    void oversizeStartsJustAboveTheWarningEdge() {
        const auto vertical = linear(Mode::Vertical);
        QVERIFY(!compute_layout(items_of({QSize(29000, 10)}), vertical).oversize());
        QVERIFY(compute_layout(items_of({QSize(29001, 10)}), vertical).oversize());
        QVERIFY(!compute_layout(items_of({QSize(10, 29000)}), vertical).oversize());
        QVERIFY(compute_layout(items_of({QSize(10, 29001)}), vertical).oversize());
    }

    // 图片对齐会把图缩小：按缩小后的尺寸判最小边。600×100 统一成宽 2：高 100×2/600 = 0.33 → 1，低于 4。
    void unifyingBelowTheMinimumEdgeIsRefused() {
        auto settings = linear(Mode::Vertical);
        settings.unify = UnifyTarget::Custom;
        settings.unify_custom = 2;
        QCOMPARE(compute_layout(items_of({QSize(600, 100), QSize(600, 100)}), settings).error, LayoutError::ImageTooSmall);
        // 统一成原来的宽度，没有缩小，不受影响。
        settings.unify = UnifyTarget::Largest;
        const auto same = compute_layout(items_of({QSize(600, 100), QSize(600, 100)}), settings);
        QVERIFY(same.ok());
        QCOMPARE(same.canvas, QSize(600, 200));
        // 统一成宽 1200：放大不会被拒。
        settings.unify = UnifyTarget::Custom;
        settings.unify_custom = 1200;
        QCOMPARE(compute_layout(items_of({QSize(600, 100)}), settings).rects[0], QRect(0, 0, 1200, 200));
    }

    // 3 张 1×30000 统一成宽 30000：每张高 9 亿，远超硬上限，要报太大，不能回绕成小数。
    void anAbsurdCollageIsTooLargeNotWrapped() {
        auto settings = linear(Mode::Vertical);
        settings.unify = UnifyTarget::Custom;
        settings.unify_custom = 30000;
        QCOMPARE(compute_layout(items_of({QSize(1, 30000), QSize(1, 30000), QSize(1, 30000)}), settings).error, LayoutError::TooLarge);
        // 没有缩放的三张 1×400000 加起来 120 万，也超过 100 万。
        QCOMPARE(compute_layout(items_of({QSize(1, 400000), QSize(1, 400000), QSize(1, 400000)}), linear(Mode::Vertical)).error, LayoutError::TooLarge);
        // 恰好 100 万还行，多一像素就不行。
        QVERIFY(compute_layout(items_of({QSize(1, MAX_CANVAS_EDGE)}), linear(Mode::Vertical)).ok());
        QCOMPARE(compute_layout(items_of({QSize(1, MAX_CANVAS_EDGE + 1)}), linear(Mode::Vertical)).error, LayoutError::TooLarge);
        // 自由模式同样。
        QList<ImageSlot> free_items{{QSize(100, 100), QPoint(0, 0), 0}, {QSize(100, 100), QPoint(2000000, 0), 0}};
        QCOMPARE(compute_layout(free_items, linear(Mode::Free)).error, LayoutError::TooLarge);
    }

    // 自由模式固定宽 3：100×100 缩到 3×3，低于 4。
    void freeScalingBelowTheMinimumEdgeIsRefused() {
        QList<ImageSlot> items{{QSize(100, 100), QPoint(0, 0), 0}};
        auto settings = linear(Mode::Free);
        settings.fixed_width = 3;
        QCOMPARE(compute_layout(items, settings).error, LayoutError::ImageTooSmall);
        // 缩到恰好 4 可以：4×4。
        settings.fixed_width = 4;
        const auto layout = compute_layout(items, settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.rects[0], QRect(0, 0, 4, 4));
    }

    // 恰好 .5 向上取整：4×1 统一到宽 6，高 1.5 → 2；4×3 统一到宽 6，高 4.5 → 5。
    void unifyRoundsHalfUp() {
        QCOMPARE(unify_sizes({QSize(4, 1), QSize(6, 1)}, true, UnifyTarget::Largest, 0), (QList<QSize>{QSize(6, 2), QSize(6, 1)}));
        QCOMPARE(unify_sizes({QSize(4, 3), QSize(6, 1)}, true, UnifyTarget::Largest, 0), (QList<QSize>{QSize(6, 5), QSize(6, 1)}));
    }

    // 自定义目标限在 1 到 30000：0 当 1（10×20 → 1×2），40000 当 30000（→ 30000×60000）。
    void unifyCustomIsClamped() {
        QCOMPARE(unify_sizes({QSize(10, 20)}, true, UnifyTarget::Custom, 0), (QList<QSize>{QSize(1, 2)}));
        QCOMPARE(unify_sizes({QSize(10, 20)}, true, UnifyTarget::Custom, -7), (QList<QSize>{QSize(1, 2)}));
        QCOMPARE(unify_sizes({QSize(10, 20)}, true, UnifyTarget::Custom, 40000), (QList<QSize>{QSize(30000, 60000)}));
        // 横向统一高度：20×10 → 高 1，宽 2。
        QCOMPARE(unify_sizes({QSize(20, 10)}, false, UnifyTarget::Custom, 0), (QList<QSize>{QSize(2, 1)}));
    }

    void oversizeCanvasIsFlagged() {
        const auto big = compute_layout(items_of({QSize(100, 20000), QSize(100, 20000)}), linear(Mode::Vertical));
        QVERIFY(big.ok());
        QVERIFY(big.oversize());
        QVERIFY(!compute_layout(four(), linear(Mode::Vertical)).oversize());
    }

    // 图片对齐：竖向统一宽度，目标取最宽的，逐张等比。
    void unifyWidthToTheWidestScalesEachImageProportionally() {
        auto settings = linear(Mode::Vertical);
        settings.unify = UnifyTarget::Largest;
        const auto layout = compute_layout(four(), settings);
        // 都变成宽 800：400×300→800×600，600×200→800×267（266.67），300×500→800×1333（1333.33），800×400 不变。
        QCOMPARE(layout.rects[0].size(), QSize(800, 600));
        QCOMPARE(layout.rects[1].size(), QSize(800, 267));
        QCOMPARE(layout.rects[2].size(), QSize(800, 1333));
        QCOMPARE(layout.rects[3].size(), QSize(800, 400));
        QCOMPARE(layout.canvas, QSize(800, 600 + 267 + 1333 + 400));
    }

    void unifyWidthToTheSmallestFirstAndCustom() {
        QCOMPARE(unify_sizes({QSize(400, 300), QSize(600, 200), QSize(300, 500)}, true, UnifyTarget::Smallest, 0),
                 (QList<QSize>{QSize(300, 225), QSize(300, 100), QSize(300, 500)}));
        QCOMPARE(unify_sizes({QSize(400, 300), QSize(600, 200), QSize(300, 500)}, true, UnifyTarget::First, 0),
                 (QList<QSize>{QSize(400, 300), QSize(400, 133), QSize(400, 667)}));
        QCOMPARE(unify_sizes({QSize(400, 300), QSize(600, 200)}, true, UnifyTarget::Custom, 200),
                 (QList<QSize>{QSize(200, 150), QSize(200, 67)}));
    }

    void unifyHeightForHorizontal() {
        QCOMPARE(unify_sizes({QSize(400, 300), QSize(600, 200), QSize(300, 500)}, false, UnifyTarget::Largest, 0),
                 (QList<QSize>{QSize(667, 500), QSize(1500, 500), QSize(300, 500)}));
    }

    void unifyOffAndEmptyChangeNothing() {
        const QList<QSize> sizes{QSize(400, 300), QSize(600, 200)};
        QCOMPARE(unify_sizes(sizes, true, UnifyTarget::Off, 0), sizes);
        QVERIFY(unify_sizes({}, true, UnifyTarget::Largest, 0).isEmpty());
    }

    // 先对齐、再按画布整体缩放：先统一成 800 宽，再固定宽 400 缩一半。
    void unifyHappensBeforeTheFixedCanvasScaling() {
        auto settings = linear(Mode::Vertical);
        settings.unify = UnifyTarget::Largest;
        settings.fixed_width = 400;
        const auto layout = compute_layout(items_of({QSize(400, 300), QSize(800, 400)}), settings);
        QCOMPARE(layout.canvas, QSize(400, 300 + 200));
        QCOMPARE(layout.rects[0], QRect(0, 0, 400, 300));
        QCOMPARE(layout.rects[1], QRect(0, 300, 400, 200));
    }

    void unifyIsIgnoredInFreeMode() {
        auto settings = linear(Mode::Free);
        settings.unify = UnifyTarget::Largest;
        auto items = items_of({QSize(100, 100), QSize(200, 50)});
        items[1].pos = QPoint(0, 100);
        const auto layout = compute_layout(items, settings);
        QCOMPARE(layout.rects[0].size(), QSize(100, 100));
        QCOMPARE(layout.rects[1].size(), QSize(200, 50));
    }

    // 自由模式：画布是所有图的外框，原点贴左上角（位置可以是负的）。
    void freeCanvasIsTheBoundingBox() {
        QList<ImageSlot> items{{QSize(100, 100), QPoint(-50, 20), 0}, {QSize(60, 40), QPoint(80, 200), 0}};
        const auto layout = compute_layout(items, linear(Mode::Free));
        QVERIFY(layout.ok());
        QCOMPARE(layout.canvas, QSize(190, 220));
        QCOMPARE(layout.rects[0], QRect(0, 0, 100, 100));
        QCOMPARE(layout.rects[1], QRect(130, 180, 60, 40));
        QVERIFY(layout.gap_strips.isEmpty());
    }

    void freeMarginsOffsetEverything() {
        QList<ImageSlot> items{{QSize(100, 100), QPoint(0, 0), 0}, {QSize(50, 50), QPoint(100, 100), 0}};
        auto settings = linear(Mode::Free);
        settings.margins = {10, 20, 30, 40};
        const auto layout = compute_layout(items, settings);
        QCOMPARE(layout.canvas, QSize(150 + 30 + 40, 150 + 10 + 20));
        QCOMPARE(layout.rects[0], QRect(30, 10, 100, 100));
        QCOMPARE(layout.rects[1], QRect(130, 110, 50, 50));
    }

    // 自由模式的固定尺寸：超出才等比缩小，放得下就保持原样。
    void freeFixedCanvasOnlyShrinksOverflowingContent() {
        QList<ImageSlot> items{{QSize(200, 100), QPoint(0, 0), 0}, {QSize(200, 100), QPoint(200, 100), 0}};
        auto settings = linear(Mode::Free);
        settings.fixed_width = 200;
        auto layout = compute_layout(items, settings);
        QVERIFY(layout.ok());
        // 外框 400×200 缩到宽 200：一半。
        QCOMPARE(layout.canvas, QSize(200, 100));
        QCOMPARE(layout.rects[0], QRect(0, 0, 100, 50));
        QCOMPARE(layout.rects[1], QRect(100, 50, 100, 50));
        QCOMPARE(layout.scale, 0.5);

        settings.fixed_width = 1000;
        settings.fixed_height = 800;
        layout = compute_layout(items, settings);
        QCOMPARE(layout.canvas, QSize(1000, 800));
        QCOMPARE(layout.rects[0], QRect(0, 0, 200, 100));
        QCOMPARE(layout.scale, 1.0);
    }

    void freeScalingKeepsTouchingImagesTouching() {
        QList<ImageSlot> items{{QSize(33, 33), QPoint(0, 0), 0}, {QSize(33, 33), QPoint(33, 0), 0}, {QSize(34, 33), QPoint(66, 0), 0}};
        auto settings = linear(Mode::Free);
        settings.fixed_width = 50;
        const auto layout = compute_layout(items, settings);
        QVERIFY(layout.ok());
        QCOMPARE(layout.rects[0].right() + 1, layout.rects[1].left());
        QCOMPARE(layout.rects[1].right() + 1, layout.rects[2].left());
        QCOMPARE(layout.rects[2].left() + layout.rects[2].width(), 50);
    }

    void freeFixedCanvasTooSmallForMarginsIsRefused() {
        QList<ImageSlot> items{{QSize(100, 100), QPoint(0, 0), 0}};
        auto settings = linear(Mode::Free);
        settings.margins = {0, 0, 60, 60};
        settings.fixed_width = 100;
        QCOMPARE(compute_layout(items, settings).error, LayoutError::CanvasTooSmall);
    }

    void autoArrangeLaysImagesInARowTopAligned() {
        const auto positions = auto_arrange({QSize(400, 300), QSize(600, 200), QSize(300, 500), QSize(800, 400)}, 200);
        QCOMPARE(positions, (QList<QPoint>{QPoint(0, 0), QPoint(600, 0), QPoint(1400, 0), QPoint(1900, 0)}));
        // 画布宽 = Σ宽 + 3×间距 = 2100 + 600。
        QList<ImageSlot> items = four();
        for (int i = 0; i < items.size(); ++i) items[i].pos = positions[i];
        QCOMPARE(compute_layout(items, linear(Mode::Free)).canvas, QSize(2700, 500));
    }

    void autoArrangeWrapsAtTheRowLimit() {
        // 每张 2000 宽：两张加间距 4100 超过 4096，换行。
        const auto positions = auto_arrange({QSize(2000, 100), QSize(2000, 150), QSize(2000, 50)}, 100);
        QCOMPARE(positions, (QList<QPoint>{QPoint(0, 0), QPoint(0, 200), QPoint(0, 450)}));
        // 小图能并排：1000 宽四张。
        const auto small = auto_arrange({QSize(1000, 100), QSize(1000, 80), QSize(1000, 60), QSize(1000, 40), QSize(1000, 20)}, 10);
        QCOMPARE(small, (QList<QPoint>{QPoint(0, 0), QPoint(1010, 0), QPoint(2020, 0), QPoint(3030, 0), QPoint(0, 110)}));
    }

    void autoArrangeGivesAnOverWideImageItsOwnRow() {
        const auto positions = auto_arrange({QSize(100, 10), QSize(5000, 20), QSize(100, 10)}, 0);
        QCOMPARE(positions, (QList<QPoint>{QPoint(0, 0), QPoint(0, 10), QPoint(0, 30)}));
    }

    void nextFreePositionGoesBelowTheContent() {
        QCOMPARE(next_free_position({}), QPoint(0, 0));
        QCOMPARE(next_free_position({QRect(10, 20, 100, 50), QRect(0, 30, 40, 90)}), QPoint(0, 120));
    }
};

QTEST_GUILESS_MAIN(CollageLayoutTests)
#include "test_collage_layout.moc"

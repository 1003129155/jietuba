#include "collage/collage_layout.h"
#include "logic_tests.h"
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

    // ---- 只固定一边、两边都固定的各个分支 ----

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

    // ---- 边界值 ----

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

    void autoArrangeWrapsAtTheRowLimit() {
        // 每张 2000 宽：两张加间距 4100 超过 4096，换行。
        const auto positions = auto_arrange({QSize(2000, 100), QSize(2000, 150), QSize(2000, 50)}, 100);
        QCOMPARE(positions, (QList<QPoint>{QPoint(0, 0), QPoint(0, 200), QPoint(0, 450)}));
        // 小图能并排：1000 宽四张。
        const auto small = auto_arrange({QSize(1000, 100), QSize(1000, 80), QSize(1000, 60), QSize(1000, 40), QSize(1000, 20)}, 10);
        QCOMPARE(small, (QList<QPoint>{QPoint(0, 0), QPoint(1010, 0), QPoint(2020, 0), QPoint(3030, 0), QPoint(0, 110)}));
    }
};

LOGIC_SUITE(CollageLayoutTests)
#include "test_collage_layout.moc"

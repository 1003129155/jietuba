#include "collage/collage_free.h"
#include <QtTest>

using namespace jietuba::collage;

namespace {
// 只选中图片时拖一次手柄的结果，和画布上的步骤相同。
QList<QRect> resize_group(const QList<QRect> &start, Handle handle, const QPointF &delta, int min_edge) {
    if (start.isEmpty() || handle == Handle::None) return start;
    QRect box;
    for (const QRect &rect : start) box = box.isNull() ? rect : box.united(rect);
    auto scale = group_scale(QRectF(box), handle, delta);
    scale.factor = limit_scale(scale.factor, start, min_edge);
    return scale_rects(start, scale, min_edge);
}
}

// 预期值都是手算的：缩放按「比例 = 1 + 位移在手柄方向上的投影 / 选框尺寸」，坐标四舍五入（qRound 半数远离零）。
class CollageFreeTests : public QObject {
    Q_OBJECT
private slots:
    // ---- 手柄命中 ----

    void cornersEdgesAndTheInsideAreTold() {
        const QRectF frame(100, 100, 200, 100);
        QCOMPARE(hit_handle(frame, QPointF(100, 100), 6), Handle::TopLeft);
        QCOMPARE(hit_handle(frame, QPointF(300, 100), 6), Handle::TopRight);
        QCOMPARE(hit_handle(frame, QPointF(100, 200), 6), Handle::BottomLeft);
        QCOMPARE(hit_handle(frame, QPointF(300, 200), 6), Handle::BottomRight);
        QCOMPARE(hit_handle(frame, QPointF(200, 100), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(200, 200), 6), Handle::Bottom);
        QCOMPARE(hit_handle(frame, QPointF(100, 150), 6), Handle::Left);
        QCOMPARE(hit_handle(frame, QPointF(300, 150), 6), Handle::Right);
        // 边上任何一点都算，不只是中点。
        QCOMPARE(hit_handle(frame, QPointF(250, 103), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(97, 103), 6), Handle::TopLeft);
    }

    void handlesReachSixOutsideAndSixInside() {
        const QRectF frame(100, 100, 200, 100);
        QCOMPARE(hit_handle(frame, QPointF(200, 95), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(200, 106), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(200, 107), 6), Handle::None);
        QCOMPARE(hit_handle(frame, QPointF(200, 94), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(200, 93), 6), Handle::None);
        QCOMPARE(hit_handle(frame, QPointF(200, 150), 6), Handle::None);
        QCOMPARE(hit_handle(frame, QPointF(0, 0), 6), Handle::None);
    }

    // 框内的手柄区最多占边长的三分之一：10×10 的框里手柄各 3.33 宽，中间 3.33 是拖动区。
    void aSmallFrameLeavesItsMiddleForMoving() {
        const QRectF frame(0, 0, 10, 10);
        QCOMPARE(hit_handle(frame, QPointF(5, 5), 6), Handle::None);
        QCOMPARE(hit_handle(frame, QPointF(3, 3), 6), Handle::TopLeft);
        QCOMPARE(hit_handle(frame, QPointF(7, 7), 6), Handle::BottomRight);
        QCOMPARE(hit_handle(frame, QPointF(5, 3), 6), Handle::Top);
        // 框外的 6 照旧。
        QCOMPARE(hit_handle(frame, QPointF(-6, 5), 6), Handle::Left);
        QCOMPARE(hit_handle(frame, QPointF(-7, 5), 6), Handle::None);
    }

    // 800×2 的分隔线：高度的三分之一是 0.667，第二次按在线中间是拖动，不是缩放。
    void aThinLineCanStillBeGrabbedInTheMiddle() {
        const QRectF frame(100, 100, 800, 2);
        QCOMPARE(hit_handle(frame, QPointF(500, 101), 6), Handle::None);
        QCOMPARE(hit_handle(frame, QPointF(500, 100.5), 6), Handle::Top);
        QCOMPARE(hit_handle(frame, QPointF(500, 101.5), 6), Handle::Bottom);
        QCOMPARE(hit_handle(frame, QPointF(100, 101), 6), Handle::Left);
    }

    // ---- 等比缩放 ----

    void aCornerScalesByTheProjectionOnTheDiagonal() {
        // 200×100，向右拖 100：1 + 100·200 / (200² + 100²) = 1.4，左上角不动。
        const auto result = resize_group({QRect(100, 100, 200, 100)}, Handle::BottomRight, QPointF(100, 0), 4);
        QCOMPARE(result, QList<QRect>{QRect(100, 100, 280, 140)});
    }

    void theOppositeCornerStaysPut() {
        // 左上角向左拖 100，右下角 (300, 200) 不动：比例 1.4。
        const auto result = resize_group({QRect(100, 100, 200, 100)}, Handle::TopLeft, QPointF(-100, 0), 4);
        QCOMPARE(result, QList<QRect>{QRect(20, 60, 280, 140)});
    }

    void anEdgeScalesAboutTheMiddleOfTheOtherAxis() {
        // 右边向右拖 100：比例 1.5，左边不动，上下围着中线 y=150 展开；纵向的位移不起作用。
        const auto result = resize_group({QRect(100, 100, 200, 100)}, Handle::Right, QPointF(100, 50), 4);
        QCOMPARE(result, QList<QRect>{QRect(100, 75, 300, 150)});
    }

    // 200×100 的框 (100,100)–(300,200)：每个手柄各拖一次，锚点和比例手算。
    void everyHandleScalesAboutItsOwnAnchor() {
        const QList<QRect> frame{QRect(100, 100, 200, 100)};
        // 上边：向上拖 50，比例 1 + 50/100 = 1.5，下边 y=200 不动，左右围着中线 x=200 展开。
        QCOMPARE(resize_group(frame, Handle::Top, QPointF(0, -50), 4), QList<QRect>{QRect(50, 50, 300, 150)});
        // 下边：向下拖 50，比例 1.5，上边 y=100 不动。
        QCOMPARE(resize_group(frame, Handle::Bottom, QPointF(0, 50), 4), QList<QRect>{QRect(50, 100, 300, 150)});
        // 左边：向左拖 100，比例 1 + 100/200 = 1.5，右边 x=300 不动，上下围着中线 y=150 展开。
        QCOMPARE(resize_group(frame, Handle::Left, QPointF(-100, 0), 4), QList<QRect>{QRect(0, 75, 300, 150)});
        // 右上角：向右拖 100，比例 1 + 100·200 / (200² + 100²) = 1.4，锚点是左下角 (100, 200)。
        QCOMPARE(resize_group(frame, Handle::TopRight, QPointF(100, 0), 4), QList<QRect>{QRect(100, 60, 280, 140)});
        // 左下角：向左拖 100，比例 1.4，锚点是右上角 (300, 100)。
        QCOMPARE(resize_group(frame, Handle::BottomLeft, QPointF(-100, 0), 4), QList<QRect>{QRect(20, 100, 280, 140)});
        // 右下角只向下拖 100：1 + 100·100 / 50000 = 1.2。
        QCOMPARE(resize_group(frame, Handle::BottomRight, QPointF(0, 100), 4), QList<QRect>{QRect(100, 100, 240, 120)});
    }

    // 小于最小边的图不会被向内的拖动放大：2×2 比例 0.5 也保持 2×2；往外拖照常放大到 4×4。
    void aRectBelowTheMinimumIsNeverGrownByShrinking() {
        QCOMPARE(resize_group({QRect(0, 0, 2, 2)}, Handle::BottomRight, QPointF(-1, -1), 4), QList<QRect>{QRect(0, 0, 2, 2)});
        // 往外拖 2：1 + (2·2 + 2·2) / (2² + 2²) = 2。
        QCOMPARE(resize_group({QRect(0, 0, 2, 2)}, Handle::BottomRight, QPointF(2, 2), 4), QList<QRect>{QRect(0, 0, 4, 4)});
        // 组里有一张这样的小图时，整组也缩不下去。
        const QList<QRect> group{QRect(0, 0, 2, 2), QRect(10, 0, 100, 100)};
        QCOMPARE(resize_group(group, Handle::BottomRight, QPointF(-50, -50), 4), group);
    }

    void shrinkingStopsWhenTheShortestEdgeReachesTheMinimum() {
        // 40×20 往里拖过头：比例落到 4/20 = 0.2。
        const auto result = resize_group({QRect(0, 0, 40, 20)}, Handle::BottomRight, QPointF(-1000, -1000), 4);
        QCOMPARE(result, QList<QRect>{QRect(0, 0, 8, 4)});
    }

    void aGroupScalesTogetherAndNeighboursStayFlush() {
        // A(0,0,100,100) 和 B(100,0,100,50) 相贴，选框 200×100；右边向右拖 50：比例 1.25，锚点 (0, 50)。
        const auto result = resize_group({QRect(0, 0, 100, 100), QRect(100, 0, 100, 50)}, Handle::Right, QPointF(50, 0), 4);
        QCOMPARE(result[0], QRect(0, -13, 125, 126));
        QCOMPARE(result[1], QRect(125, -13, 125, 63));
        QCOMPARE(result[0].x() + result[0].width(), result[1].x());
    }

    void noHandleLeavesTheRectsAlone() {
        const QList<QRect> rects{QRect(1, 2, 30, 40)};
        QCOMPARE(resize_group(rects, Handle::None, QPointF(10, 10), 4), rects);
        QVERIFY(resize_group({}, Handle::Right, QPointF(10, 10), 4).isEmpty());
    }

    // ---- 吸附 ----

    void nothingNearMeansNoSnap() {
        const auto result = snap_move(QRect(100, 300, 50, 50), {QRect(200, 0, 100, 100)}, 8);
        QCOMPARE(result.offset, QPoint(0, 0));
        QVERIFY(result.x_guides.isEmpty() && result.y_guides.isEmpty());
    }

    void edgesSnapAndEveryAlignedLineIsReported() {
        // moving 的左 / 中 / 右是 193 / 218 / 243，别人是 200 / 250 / 300：左边差 7、右边差 7，都吸上。
        const auto result = snap_move(QRect(193, 500, 50, 50), {QRect(200, 0, 100, 100)}, 8);
        QCOMPARE(result.offset, QPoint(7, 0));
        QCOMPARE(result.x_guides, (QList<int>{200, 250}));
        QVERIFY(result.y_guides.isEmpty());
    }

    void theThresholdIsInclusive() {
        // 左边 192 离 200 正好 8，吸；191 离 9，不吸。
        QCOMPARE(snap_move(QRect(192, 500, 50, 50), {QRect(200, 0, 100, 100)}, 8).offset.x(), 8);
        QCOMPARE(snap_move(QRect(191, 500, 50, 50), {QRect(200, 0, 100, 100)}, 8).offset.x(), 0);
    }

    void centresSnapToCentres() {
        // 100 宽的中线在 50，对着 40 宽的图（30..70）的中线 50：已经对齐，位移 0，只报这一条线。
        const auto result = snap_move(QRect(0, 0, 100, 40), {QRect(30, 200, 40, 40)}, 8);
        QCOMPARE(result.offset.x(), 0);
        QCOMPARE(result.x_guides, QList<int>{50});
    }

    void bothAxesSnapIndependently() {
        // x：左边 105 离 100、右边 155 离 150 都差 -5；y：上边 208 离 200、中线 233 离 225、下边 258 离 250 都差 -8。
        const auto result = snap_move(QRect(105, 208, 50, 50), {QRect(100, 200, 100, 50)}, 8);
        QCOMPARE(result.offset, QPoint(-5, -8));
        QVERIFY(result.x_guides.contains(100));
        QVERIFY(result.y_guides.contains(200));
    }

    void withNoOtherImagesNothingSnaps() {
        const auto result = snap_move(QRect(0, 0, 10, 10), {}, 8);
        QCOMPARE(result.offset, QPoint(0, 0));
    }

    // ---- 对齐 ----

    void alignsToTheOuterFrameOfTheSelection() {
        // 外框 x 0..230、y 0..140。
        const QList<QRect> rects{QRect(0, 0, 100, 50), QRect(40, 60, 20, 80), QRect(200, 10, 30, 30)};
        QCOMPARE(align_rects(rects, AlignKind::Left), (QList<QRect>{QRect(0, 0, 100, 50), QRect(0, 60, 20, 80), QRect(0, 10, 30, 30)}));
        QCOMPARE(align_rects(rects, AlignKind::Right), (QList<QRect>{QRect(130, 0, 100, 50), QRect(210, 60, 20, 80), QRect(200, 10, 30, 30)}));
        QCOMPARE(align_rects(rects, AlignKind::HCenter), (QList<QRect>{QRect(65, 0, 100, 50), QRect(105, 60, 20, 80), QRect(100, 10, 30, 30)}));
        QCOMPARE(align_rects(rects, AlignKind::Top), (QList<QRect>{QRect(0, 0, 100, 50), QRect(40, 0, 20, 80), QRect(200, 0, 30, 30)}));
        QCOMPARE(align_rects(rects, AlignKind::Bottom), (QList<QRect>{QRect(0, 90, 100, 50), QRect(40, 60, 20, 80), QRect(200, 110, 30, 30)}));
        QCOMPARE(align_rects(rects, AlignKind::VCenter), (QList<QRect>{QRect(0, 45, 100, 50), QRect(40, 30, 20, 80), QRect(200, 55, 30, 30)}));
    }

    void anOddDifferenceCentresRoundingDown() {
        // 外框宽 101，20 宽的图：(101 - 20) / 2 = 40.5 → 40。
        const auto result = align_rects({QRect(0, 0, 101, 10), QRect(50, 20, 20, 10)}, AlignKind::HCenter);
        QCOMPARE(result[1].x(), 40);
        QCOMPARE(result[0].x(), 0);
    }

    void aNegativeOriginIsKept() {
        const auto result = align_rects({QRect(-100, 0, 50, 10), QRect(20, 0, 30, 10)}, AlignKind::Left);
        QCOMPARE(result[1].x(), -100);
    }

    // ---- 等距分布 ----

    void distributesHorizontallyWithEqualGaps() {
        // 宽 10 / 20 / 30，外框 0..130，空隙共 70，各 35：左边依次 0、45、100。
        const auto result = distribute_rects({QRect(0, 0, 10, 5), QRect(50, 0, 20, 5), QRect(100, 0, 30, 5)}, true);
        QCOMPARE(result, (QList<QRect>{QRect(0, 0, 10, 5), QRect(45, 0, 20, 5), QRect(100, 0, 30, 5)}));
    }

    void theRemainderGoesToTheLaterGaps() {
        // 三张 10 宽，外框 0..45，空隙共 15：7 和 8，左边 0、17、35。
        const auto result = distribute_rects({QRect(0, 0, 10, 5), QRect(3, 0, 10, 5), QRect(35, 0, 10, 5)}, true);
        QCOMPARE(result[0].x(), 0);
        QCOMPARE(result[1].x(), 17);
        QCOMPARE(result[2].x(), 35);
    }

    void theOrderOfTheInputDoesNotMatter() {
        // 输入顺序 C、A、B，结果按同样的顺序给出。
        const auto result = distribute_rects({QRect(100, 0, 30, 5), QRect(0, 0, 10, 5), QRect(50, 0, 20, 5)}, true);
        QCOMPARE(result, (QList<QRect>{QRect(100, 0, 30, 5), QRect(0, 0, 10, 5), QRect(45, 0, 20, 5)}));
    }

    // 图互相叠着（总宽超过外框）时缝隙是负的：三张宽 30 的 x = 0、5、40，外框宽 70，缝隙共 -20，各 -10。
    void overlappingImagesGetNegativeGapsSpreadEvenly() {
        const auto result = distribute_rects({QRect(0, 0, 30, 5), QRect(5, 0, 30, 5), QRect(40, 0, 30, 5)}, true);
        QCOMPARE(result[0].x(), 0);
        QCOMPARE(result[1].x(), 20);
        QCOMPARE(result[2].x(), 40);
        // 缝隙共 -21（宽 30、30、31，外框 70）：-21 向下取整分成 -11 和 -10，余数落在前面的缝隙。
        const auto odd = distribute_rects({QRect(0, 0, 30, 5), QRect(5, 0, 30, 5), QRect(39, 0, 31, 5)}, true);
        QCOMPARE(odd[0].x(), 0);
        QCOMPARE(odd[1].x(), 19);
        QCOMPARE(odd[2].x(), 39);
    }

    void distributesVertically() {
        // 高 10 的三张在 y=0、5、40，外框 0..50，空隙共 20：各 10。
        const auto result = distribute_rects({QRect(0, 0, 5, 10), QRect(0, 5, 5, 10), QRect(0, 40, 5, 10)}, false);
        QCOMPARE(result[0].y(), 0);
        QCOMPARE(result[1].y(), 20);
        QCOMPARE(result[2].y(), 40);
    }

    void fewerThanThreeAreLeftAlone() {
        const QList<QRect> two{QRect(0, 0, 10, 10), QRect(50, 0, 10, 10)};
        QCOMPARE(distribute_rects(two, true), two);
        QVERIFY(distribute_rects({}, true).isEmpty());
    }
};

QTEST_GUILESS_MAIN(CollageFreeTests)
#include "test_collage_free.moc"

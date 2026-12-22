#include "collage/collage_edit.h"
#include "collage/collage_layout.h"
#include <QtTest>

using namespace jietuba::collage;

namespace {
// 每个像素的颜色由位置决定，旋转、翻转后能逐点对上。
QColor color_at(int x, int y) { return QColor(10 + x * 20, 10 + y * 25, 200); }

QImage grid(int width, int height) {
    QImage image(width, height, QImage::Format_ARGB32);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) image.setPixelColor(x, y, color_at(x, y));
    return image;
}
}

class CollageEditTests : public QObject {
    Q_OBJECT
private slots:
    void rotatingRightPutsTheBottomLeftCornerOnTop() {
        const QImage out = transformed(grid(3, 2), Transform::RotateRight);
        QCOMPARE(out.size(), QSize(2, 3));
        QCOMPARE(out.pixelColor(0, 0), color_at(0, 1));
        QCOMPARE(out.pixelColor(1, 0), color_at(0, 0));
        QCOMPARE(out.pixelColor(0, 2), color_at(2, 1));
        QCOMPARE(out.pixelColor(1, 2), color_at(2, 0));
    }

    void rotatingLeftPutsTheTopRightCornerOnTheLeft() {
        const QImage out = transformed(grid(3, 2), Transform::RotateLeft);
        QCOMPARE(out.size(), QSize(2, 3));
        QCOMPARE(out.pixelColor(0, 0), color_at(2, 0));
        QCOMPARE(out.pixelColor(1, 0), color_at(2, 1));
        QCOMPARE(out.pixelColor(0, 2), color_at(0, 0));
        QCOMPARE(out.pixelColor(1, 2), color_at(0, 1));
    }

    void flippingMirrorsOneAxis() {
        const QImage horizontal = transformed(grid(3, 2), Transform::FlipHorizontal);
        QCOMPARE(horizontal.size(), QSize(3, 2));
        QCOMPARE(horizontal.pixelColor(0, 0), color_at(2, 0));
        QCOMPARE(horizontal.pixelColor(2, 1), color_at(0, 1));
        QCOMPARE(horizontal.pixelColor(1, 1), color_at(1, 1));
        const QImage vertical = transformed(grid(3, 2), Transform::FlipVertical);
        QCOMPARE(vertical.size(), QSize(3, 2));
        QCOMPARE(vertical.pixelColor(0, 0), color_at(0, 1));
        QCOMPARE(vertical.pixelColor(2, 1), color_at(2, 0));
    }

    void fourTurnsAndTwoFlipsComeBackToTheStart() {
        const QImage start = grid(3, 2);
        QImage turned = start;
        for (int i = 0; i < 4; ++i) turned = transformed(turned, Transform::RotateRight);
        QCOMPARE(turned, start);
        QCOMPARE(transformed(transformed(start, Transform::FlipHorizontal), Transform::FlipHorizontal), start);
        QCOMPARE(transformed(transformed(start, Transform::FlipVertical), Transform::FlipVertical), start);
        QCOMPARE(transformed(transformed(start, Transform::RotateLeft), Transform::RotateRight), start);
    }

    void theFormatIsKept() {
        QImage rgb(4, 4, QImage::Format_RGB32);
        rgb.fill(Qt::red);
        for (const auto transform : {Transform::RotateLeft, Transform::RotateRight, Transform::FlipHorizontal, Transform::FlipVertical})
            QCOMPARE(transformed(rgb, transform).format(), QImage::Format_RGB32);
        QVERIFY(transformed(QImage(), Transform::RotateLeft).isNull());
    }

    void croppingKeepsTheRegionInsideTheTrimmedEdges() {
        const QImage out = cropped(grid(10, 8), QMargins(1, 2, 3, 1));
        QCOMPARE(out.size(), QSize(6, 5));
        QCOMPARE(out.pixelColor(0, 0), color_at(1, 2));
        QCOMPARE(out.pixelColor(5, 4), color_at(6, 6));
        QCOMPARE(out.format(), QImage::Format_ARGB32);
    }

    void croppingNothingGivesTheSameSize() { QCOMPARE(cropped(grid(10, 8), QMargins()).size(), QSize(10, 8)); }

    // 本来就小于 4 的图：什么都不裁时原样返回，裁任何一边都不行。
    void aTinyImageIsLeftAloneOrRefused() {
        QCOMPARE(cropped(grid(3, 3), QMargins()).size(), QSize(3, 3));
        QCOMPARE(cropped(grid(3, 3), QMargins()).pixel(2, 2), grid(3, 3).pixel(2, 2));
        QVERIFY(cropped(grid(3, 3), QMargins(1, 0, 0, 0)).isNull());
        QVERIFY(cropped(grid(10, 3), QMargins(0, 0, 2, 0)).isNull());
        // 4 × 4 恰好够，什么都不裁没问题，裁 1 就不行。
        QCOMPARE(cropped(grid(4, 4), QMargins()).size(), QSize(4, 4));
        QVERIFY(cropped(grid(4, 4), QMargins(0, 0, 1, 0)).isNull());
    }

    void croppingRefusesWhatLeavesTooLittleOrIsInvalid() {
        // 10 宽裁 6 剩 4，正好够；再多 1 就不够。
        QCOMPARE(cropped(grid(10, 8), QMargins(3, 0, 3, 0)).size(), QSize(4, 8));
        QVERIFY(cropped(grid(10, 8), QMargins(3, 0, 4, 0)).isNull());
        QVERIFY(cropped(grid(10, 8), QMargins(0, 4, 0, 1)).isNull());
        QVERIFY(cropped(grid(10, 8), QMargins(-1, 0, 0, 0)).isNull());
        QVERIFY(cropped(QImage(), QMargins()).isNull());
        QCOMPARE(MIN_EDGE, 4);
    }

    void eachEdgeCanTrimUntilFourPixelsAreLeft() {
        const QSize size(10, 8);
        const QMargins trim(1, 2, 3, 1);
        QCOMPARE(max_trim(size, trim, Qt::LeftEdge), 3);
        QCOMPARE(max_trim(size, trim, Qt::RightEdge), 5);
        QCOMPARE(max_trim(size, trim, Qt::TopEdge), 3);
        QCOMPARE(max_trim(size, trim, Qt::BottomEdge), 2);
        QCOMPARE(max_trim(QSize(3, 3), QMargins(), Qt::LeftEdge), 0);
        QCOMPARE(max_trim(size, QMargins(), Qt::LeftEdge), 6);
    }
};

QTEST_GUILESS_MAIN(CollageEditTests)
#include "test_collage_edit.moc"

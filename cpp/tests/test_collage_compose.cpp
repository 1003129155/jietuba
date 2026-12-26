#include "collage_compose_helper.h"
#include "core/save.h"
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest>

using namespace jietuba;
using namespace jietuba::collage;

namespace {
QImage solid(int width, int height, const QColor &color) {
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}

// 最外一圈是 border，里面是 fill。
QImage bordered(int width, int height, const QColor &border, const QColor &fill) {
    QImage image = solid(width, height, fill);
    for (int x = 0; x < width; ++x) {
        image.setPixelColor(x, 0, border);
        image.setPixelColor(x, height - 1, border);
    }
    for (int y = 0; y < height; ++y) {
        image.setPixelColor(0, y, border);
        image.setPixelColor(width - 1, y, border);
    }
    return image;
}

CollageDocument &filled(CollageDocument &doc, const QList<NewImage> &images) {
    doc.add_images(images);
    return doc;
}

QRgb at(const QImage &image, int x, int y) { return image.pixel(x, y); }
const QRgb WHITE = qRgb(255, 255, 255);
const QRgb RED = qRgb(255, 0, 0);
const QRgb BLUE = qRgb(0, 0, 255);
}

class CollageComposeTests : public QObject {
    Q_OBJECT
private slots:
    void hiddenImagesKeepTheirSlotButContributeNoPixelsOrBackgroundSamples() {
        CollageDocument doc;
        const auto ids = doc.add_images({{"red", solid(40, 40, Qt::red)}, {"blue", solid(10, 10, Qt::blue)}});
        QVERIFY(doc.add_vector_layer("ink", 1));
        QVERIFY(doc.set_layers_visible({ids[0]}, false));
        QCOMPARE(background_color(doc.state()), QColor(Qt::blue));
        QVERIFY(doc.set_layers_visible({ids[1]}, false));
        QCOMPARE(background_color(doc.state()), QColor(Qt::white));
        doc.set_background({BackgroundKind::Transparent});
        const auto blank = compose(doc.state(), doc.layout());
        QCOMPARE(blank.size(), QSize(40, 50));
        QCOMPARE(at(blank, 5, 5), 0u);
        QCOMPARE(at(blank, 20, 45), 0u);
        QVERIFY(doc.set_layers_visible({ids[1]}, true));
        const auto result = compose(doc.state(), doc.layout());
        QCOMPARE(at(result, 5, 5), 0u);
        QCOMPARE(at(result, 20, 45), BLUE);
    }

    // 纵向、左对齐、间距 1、四边外边距 1：红 4×2、蓝 2×3。
    void drawsImagesGapsAndMarginsWhereTheLayoutPutsThem() {
        CollageDocument doc;
        filled(doc, {{"r", solid(4, 2, Qt::red)}, {"b", solid(2, 3, Qt::blue)}});
        doc.set_align(Align::Start);
        doc.set_gap(1);
        doc.set_margins({1, 1, 1, 1});
        doc.set_background({BackgroundKind::White});
        const QImage image = compose(doc.state(), doc.layout());
        QCOMPARE(image.size(), QSize(6, 8));
        QCOMPARE(at(image, 0, 0), WHITE);
        QCOMPARE(at(image, 1, 1), RED);
        QCOMPARE(at(image, 4, 2), RED);
        QCOMPARE(at(image, 5, 1), WHITE);
        QCOMPARE(at(image, 1, 3), WHITE);
        QCOMPARE(at(image, 1, 4), BLUE);
        QCOMPARE(at(image, 2, 6), BLUE);
        QCOMPARE(at(image, 3, 4), WHITE);
        QCOMPARE(at(image, 1, 7), WHITE);
    }

    void blackAndCustomBackgrounds() {
        CollageDocument doc;
        filled(doc, {{"r", solid(2, 2, Qt::red)}, {"b", solid(4, 2, Qt::blue)}});
        doc.set_align(Align::Start);
        doc.set_background({BackgroundKind::Black});
        QCOMPARE(at(compose(doc.state(), doc.layout()), 3, 0), qRgb(0, 0, 0));
        doc.set_background({BackgroundKind::Custom, QColor(10, 200, 30)});
        QCOMPARE(at(compose(doc.state(), doc.layout()), 3, 0), qRgb(10, 200, 30));
    }

    // 透明背景：结果带 alpha，空白处全透明；纯色背景：结果不带 alpha。
    void aTransparentBackgroundKeepsAlphaAndASolidOneDoesNot() {
        CollageDocument doc;
        filled(doc, {{"r", solid(2, 2, Qt::red)}, {"b", solid(4, 2, Qt::blue)}});
        doc.set_align(Align::Start);
        doc.set_background({BackgroundKind::Transparent});
        QImage image = compose(doc.state(), doc.layout());
        QVERIFY(image.hasAlphaChannel());
        QCOMPARE(qAlpha(at(image, 3, 0)), 0);
        QCOMPARE(at(image, 0, 0), RED);
        doc.set_background({BackgroundKind::White});
        image = compose(doc.state(), doc.layout());
        QVERIFY(!image.hasAlphaChannel());
        // 带透明度的自定义色也留着 alpha。
        doc.set_background({BackgroundKind::Custom, QColor(255, 0, 0, 100)});
        QVERIFY(compose(doc.state(), doc.layout()).hasAlphaChannel());
    }

    // 半透明的图叠在背景上，不是叠在黑上。
    void aTranslucentImageBlendsWithTheBackground() {
        CollageDocument doc;
        filled(doc, {{"t", solid(2, 2, QColor(0, 0, 0, 128))}});
        doc.set_background({BackgroundKind::White});
        // 白 × (127/255) + 黑 × (128/255)：约 127。
        QVERIFY(qAbs(qRed(at(compose(doc.state(), doc.layout()), 0, 0)) - 127) <= 1);
    }

    void fixedWidthScalesTheImages() {
        CollageDocument doc;
        filled(doc, {{"r", solid(40, 40, Qt::red)}});
        QVERIFY(doc.set_fixed_width(20));
        const QImage image = compose(doc.state(), doc.layout());
        QCOMPARE(image.size(), QSize(20, 20));
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x) QCOMPARE(at(image, x, y), RED);
    }

    // 自由模式列表越靠前图层越靠上。
    void inFreeModeTheFirstImageIsOnTop() {
        CollageDocument doc;
        doc.set_mode(Mode::Free);
        filled(doc, {{"top", solid(4, 4, Qt::red)}, {"under", solid(4, 4, Qt::blue)}});
        doc.set_free_rects({{doc.state().images[0].id, QRect(0, 0, 4, 4)}, {doc.state().images[1].id, QRect(2, 2, 4, 4)}});
        doc.set_background({BackgroundKind::White});
        const QImage image = compose(doc.state(), doc.layout());
        QCOMPARE(image.size(), QSize(6, 6));
        QCOMPARE(at(image, 2, 2), RED);
        QCOMPARE(at(image, 3, 3), RED);
        QCOMPARE(at(image, 4, 4), BLUE);
        QCOMPARE(at(image, 5, 0), WHITE);
        // 提到最底层后反过来。
        doc.send_to_back({doc.state().images[0].id});
        const QImage swapped = compose(doc.state(), doc.layout());
        QCOMPARE(at(swapped, 2, 2), BLUE);
        QCOMPARE(at(swapped, 0, 0), RED);
    }

    // 实测：四张图里三张蓝边一张橙边，自动背景取蓝。
    void autoBackgroundIsTheMostCommonEdgeColor() {
        const QColor blue(40, 80, 200), orange(240, 140, 30);
        const QList<QImage> images{bordered(40, 30, orange, Qt::white), bordered(60, 20, blue, Qt::white), bordered(30, 50, blue, Qt::white),
                                   bordered(80, 40, blue, Qt::white)};
        QCOMPARE(dominant_edge_color(images), blue);
        CollageDocument doc;
        doc.add_images({{"a", images[0]}, {"b", images[1]}, {"c", images[2]}, {"d", images[3]}});
        QCOMPARE(background_color(doc.state()), blue);
        // 最宽的是第四张（80），第一张居中，左上角是背景。
        const QImage image = compose(doc.state(), doc.layout());
        QCOMPARE(at(image, 0, 0), blue.rgb());
        QCOMPARE(at(image, 20, 0), orange.rgb());
    }

    void autoBackgroundFollowsTheImagesWhenTheyChange() {
        const QColor blue(40, 80, 200), orange(240, 140, 30);
        CollageDocument doc;
        doc.add_images({{"a", bordered(40, 30, orange, Qt::white)}, {"b", bordered(40, 30, blue, Qt::white)}});
        // 各一圈，数量相同：取颜色桶编号小的，和 dominant_edge_color 的并列规则一致。
        QCOMPARE(background_color(doc.state()), blue);
        doc.remove_layers({doc.state().images[0].id});
        QCOMPARE(background_color(doc.state()), blue);
    }

    // 圈数一样多时取颜色桶编号小的，不依赖遍历顺序。
    void aTieBetweenEdgeColorsIsBrokenDeterministically() {
        const QColor blue(40, 80, 200), orange(240, 140, 30);
        for (int round = 0; round < 5; ++round) {
            QCOMPARE(dominant_edge_color({bordered(20, 20, orange, Qt::white), bordered(20, 20, blue, Qt::white)}), blue);
            QCOMPARE(dominant_edge_color({bordered(20, 20, blue, Qt::white), bordered(20, 20, orange, Qt::white)}), blue);
        }
    }

    void transparentEdgesAreNotCountedAndAnAllTransparentEdgeGivesWhite() {
        const QColor blue(40, 80, 200);
        const QImage clear_ring = bordered(30, 30, QColor(255, 0, 0, 0), Qt::black);
        QCOMPARE(dominant_edge_color({clear_ring, bordered(10, 10, blue, Qt::white)}), blue);
        QCOMPARE(dominant_edge_color({clear_ring}), QColor(Qt::white));
        QCOMPARE(dominant_edge_color({}), QColor(Qt::white));
    }

    // 相近的颜色算一类，取平均。
    void nearbyEdgeColorsFormOneGroupAndAreAveraged() {
        QImage strip(4, 1, QImage::Format_ARGB32);
        strip.setPixelColor(0, 0, QColor(96, 96, 96));
        strip.setPixelColor(1, 0, QColor(100, 96, 96));
        strip.setPixelColor(2, 0, QColor(96, 96, 96));
        strip.setPixelColor(3, 0, QColor(100, 96, 96));
        QCOMPARE(dominant_edge_color({strip}), QColor(98, 96, 96));
    }

    void aOnePixelImageHasAnEdgeToo() {
        QCOMPARE(dominant_edge_color({solid(1, 1, QColor(8, 16, 24))}), QColor(8, 16, 24));
    }

    void cancellingReturnsNothing() {
        CollageDocument doc;
        filled(doc, {{"a", solid(10, 10, Qt::red)}, {"b", solid(10, 10, Qt::blue)}});
        std::atomic<bool> cancel{true};
        ComposeError error = ComposeError::None;
        QVERIFY(compose(doc.state(), doc.layout(), &cancel, &error).isNull());
        QCOMPARE(error, ComposeError::Canceled);
        cancel = false;
        QVERIFY(!compose(doc.state(), doc.layout(), &cancel, &error).isNull());
        QCOMPARE(error, ComposeError::None);
    }

    void aCanvasTooBigForAnImageIsRefusedWithoutAllocating() {
        CollageDocument doc;
        filled(doc, {{"a", solid(10, 10, Qt::red)}});
        Layout huge = doc.layout();
        huge.canvas = QSize(30000, 30000);
        ComposeError error = ComposeError::None;
        QVERIFY(compose(doc.state(), huge, nullptr, &error).isNull());
        QCOMPARE(error, ComposeError::TooLarge);
    }

    // 缩放时分配不到内存：draw_scaled 返回 false、合成报 OutOfMemory，不是画出空白。
    void anImageThatCannotBeScaledFailsTheCompose() {
#ifndef Q_OS_WIN
        QSKIP("macOS grants a 16 TB allocation and kills the process when it is written");
#else
        QImage target(10, 10, QImage::Format_RGB32);
        QPainter painter(&target);
        // 目标 200 万 × 200 万 × 4 字节（16 TB）分配不出来。
        QVERIFY(!draw_scaled(painter, solid(4, 4, Qt::red), QRect(0, 0, 2000000, 2000000)));
        QVERIFY(draw_scaled(painter, solid(4, 4, Qt::red), QRect(0, 0, 8, 8)));
        painter.end();
        CollageDocument doc;
        filled(doc, {{"a", solid(4, 4, Qt::red)}});
        Layout layout = doc.layout();
        layout.rects[0] = QRect(0, 0, 2000000, 2000000);
        layout.canvas = QSize(100, 100);
        ComposeError error = ComposeError::None;
        QVERIFY(compose(doc.state(), layout, nullptr, &error).isNull());
        QCOMPARE(error, ComposeError::OutOfMemory);
#endif
    }

    // 带设备像素比的图（高分屏复制来的）按像素合成：300×200 的蓝图仍然铺满 300×200，不是 200×133。
    void aHighDpiImageFillsItsWholeRect() {
        CollageDocument doc;
        filled(doc, {{"a", solid(300, 200, Qt::blue)}});
        CollageState state = doc.state();
        state.images[0].pixels.setDevicePixelRatio(1.5);
        const Layout layout = layout_of(state);
        QCOMPARE(layout.canvas, QSize(300, 200));
        const QImage image = compose(state, layout);
        QCOMPARE(image.size(), QSize(300, 200));
        QCOMPARE(at(image, 299, 199), BLUE);
        QCOMPARE(at(image, 150, 100), BLUE);
        // 缩放那条路径同样：画成 150×100 的一半大，右下角仍是蓝的。
        Layout half = layout;
        half.rects[0] = QRect(0, 0, 150, 100);
        half.canvas = QSize(150, 100);
        const QImage small_image = compose(state, half);
        QCOMPARE(at(small_image, 149, 99), BLUE);
    }

    // 自动背景色按图缓存：同一组图再问不重读，换了像素才重读。
    void autoBackgroundScansEachImageOnce() {
        const QColor blue(40, 80, 200), orange(240, 140, 30);
        QList<QImage> images{bordered(40, 30, blue, Qt::white), bordered(50, 30, blue, Qt::white), bordered(60, 30, orange, Qt::white)};
        const int start = edge_scan_count();
        QCOMPARE(dominant_edge_color(images), blue);
        QCOMPARE(edge_scan_count() - start, 3);
        QCOMPARE(dominant_edge_color(images), blue);
        QCOMPARE(edge_scan_count() - start, 3);
        // 拷贝共用同一份像素：不重读。
        const QList<QImage> copies = images;
        QCOMPARE(dominant_edge_color(copies), blue);
        QCOMPARE(edge_scan_count() - start, 3);
        // 改了一张的像素：只重读这一张，结果跟着变（两橙一蓝）。
        for (int x = 0; x < images[0].width(); ++x) {
            images[0].setPixelColor(x, 0, orange);
            images[0].setPixelColor(x, images[0].height() - 1, orange);
        }
        for (int y = 0; y < images[0].height(); ++y) {
            images[0].setPixelColor(0, y, orange);
            images[0].setPixelColor(images[0].width() - 1, y, orange);
        }
        const QColor changed = dominant_edge_color(images);
        QCOMPARE(edge_scan_count() - start, 4);
        // 外圈像素数：40×30 → 136，50×30 → 156，60×30 → 176。橙 136 + 176 = 312，蓝 156。
        QCOMPARE(changed, orange);
    }

    // 缓存跟着现在的图走：不再用的图放掉，图再多也不会每次重读，关窗后一张不留。
    void theEdgeCacheHoldsOnlyTheImagesInUse() {
        QList<QImage> images;
        for (int i = 0; i < 300; ++i) images << solid(4, 4, QColor(i % 256, 0, 0));
        int start = edge_scan_count();
        dominant_edge_color(images);
        QCOMPARE(edge_scan_count() - start, 300);
        dominant_edge_color(images);
        QCOMPARE(edge_scan_count() - start, 300);
        dominant_edge_color(images.mid(0, 1));
        start = edge_scan_count();
        dominant_edge_color(images.mid(0, 3));
        QCOMPARE(edge_scan_count() - start, 2);
        forget_edge_colors();
        start = edge_scan_count();
        dominant_edge_color(images.mid(0, 3));
        QCOMPARE(edge_scan_count() - start, 3);
    }

    void anInvalidLayoutIsRefused() {
        CollageDocument doc;
        ComposeError error = ComposeError::None;
        QVERIFY(compose(doc.state(), doc.layout(), nullptr, &error).isNull());
        QCOMPARE(error, ComposeError::Invalid);
    }

    // 透明背景存成 JPG：空白处是白色，不是黑色。
    void aTransparentCollageSavedAsJpgIsWhiteWhereItWasEmpty() {
        CollageDocument doc;
        filled(doc, {{"r", solid(40, 40, Qt::red)}, {"b", solid(80, 40, Qt::blue)}});
        doc.set_align(Align::Start);
        doc.set_background({BackgroundKind::Transparent});
        const QImage image = compose(doc.state(), doc.layout());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("collage.jpg");
        QVERIFY(SaveService::save_qimage_to_path(image, path, "JPG", SaveOptions()));
        const QImage loaded(path);
        QVERIFY(!loaded.isNull());
        const QColor empty = loaded.pixelColor(60, 10);
        QVERIFY2(empty.red() > 240 && empty.green() > 240 && empty.blue() > 240, qPrintable(empty.name()));
        const QColor red = loaded.pixelColor(10, 10);
        QVERIFY(red.red() > 200 && red.green() < 60);
    }
};

QTEST_MAIN(CollageComposeTests)
#include "test_collage_compose.moc"

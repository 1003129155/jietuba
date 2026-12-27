#include "logic_tests.h"
#include "test_fonts.h"
#include "ocr/ocr_bands.h"
#include "ocr/ocr_manager.h"
#include "settings/tool_settings.h"
#include <QDir>
#include <QFontDatabase>
#include <QMap>
#include <QPainter>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <atomic>

using namespace jietuba;

namespace {
// Lines drawn as filled rectangles whose colour carries their number.
QRgb bar_colour(int id) { return qRgb(id & 0xff, id >> 8, 0); }

QImage draw_bars(int width, int height, const QMap<int, QRect> &bars) {
    QImage image(width, height, QImage::Format_ARGB32);
    image.fill(Qt::white);
    for (auto it = bars.cbegin(); it != bars.cend(); ++it)
        for (int y = it.value().top(); y <= it.value().bottom(); ++y)
            for (int x = it.value().left(); x <= it.value().right(); ++x) image.setPixel(x, y, bar_colour(it.key()));
    return image;
}

// A stand-in engine: one line per rectangle it sees, named by its number, with a * when the band's
// edge cuts it, as an engine misreads a line cut in half.
QVector<OcrLine> read_bars(const QImage &band) {
    QMap<int, QRect> seen;
    for (int y = 0; y < band.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(band.constScanLine(y));
        for (int x = 0; x < band.width(); ++x)
            if (qBlue(row[x]) == 0) seen[qRed(row[x]) | qGreen(row[x]) << 8] |= QRect(x, y, 1, 1);
    }
    QVector<OcrLine> lines;
    for (auto it = seen.cbegin(); it != seen.cend(); ++it) {
        const QRect r = it.value();
        OcrLine line;
        line.text = QString::number(it.key()) + (r.top() == 0 || r.bottom() == band.height() - 1 ? "*" : "");
        line.box = {QPointF(r.left(), r.top()), QPointF(r.right() + 1, r.top()), QPointF(r.right() + 1, r.bottom() + 1), QPointF(r.left(), r.bottom() + 1)};
        lines.append(line);
    }
    return lines;
}
}

// Long images go to the Snipping Tool OCR in bands: past about 2500 px along its long side the engine
// shrinks the image and loses small text.
class OcrBandsTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        get_tool_settings_manager(new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this));
        QVERIFY(QFontDatabase::addApplicationFont(system_font_file("arial.ttf")) >= 0);
    }

    void cleanupTestCase() { release_ocr_engine(); }

    // Every line comes back once, whole and in the image's coordinates: those across a split, those
    // a band's edge cuts (centred on 2150, 2350, ...) and one 190 px tall centred on a split.
    void eachLineComesFromTheBandThatHoldsItWhole() {
        QMap<int, QRect> bars;
        int id = 1;
        for (int y = 20; y + 16 < 9000; y += 32) bars[id++] = QRect(10, y, 80, 16);
        for (const int centre : {2150, 2250, 2350, 4400, 4500, 4600, 6650, 6750, 6850}) bars[id++] = QRect(110, centre - 8, 80, 16);
        bars[id] = QRect(210, 4405, 80, 190);
        int calls = 0;
        const auto lines = recognize_in_bands(draw_bars(300, 9000, bars), 2500, 100, [&calls](const QImage &band) {
            ++calls;
            return read_bars(band);
        });
        QCOMPARE(calls, 4);
        QMap<int, QRect> read;
        for (const auto &line : lines) {
            bool ok = false;
            const int number = line.text.toInt(&ok);
            QVERIFY2(ok, qPrintable("a cut line came back: " + line.text));
            QVERIFY2(!read.contains(number), qPrintable("twice: " + line.text));
            read[number] = QPolygonF(line.box).boundingRect().toRect();
        }
        QCOMPARE(read.keys(), bars.keys());
        for (auto it = bars.cbegin(); it != bars.cend(); ++it) QCOMPARE(read[it.key()], it.value());
    }

    void cancellingStopsBeforeTheNextBand() {
        std::atomic_bool cancelled = false;
        int calls = 0;
        const auto lines = recognize_in_bands(draw_bars(200, 9000, {{1, QRect(10, 100, 80, 16)}, {2, QRect(10, 8000, 80, 16)}}), 2500, 100,
                                              [&](const QImage &band) {
                                                  ++calls;
                                                  cancelled = true;
                                                  return read_bars(band);
                                              },
                                              &cancelled);
        QCOMPARE(calls, 1);
        QVERIFY(lines.isEmpty());
    }
};

LOGIC_SUITE(OcrBandsTests)
#include "test_ocr_bands.moc"

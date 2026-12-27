#include "camera_video.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "gif/camera_bubble.h"
#include "gif/camera_feed.h"
#include "settings/tool_settings.h"
#include "video/camera_worker.h"
#include <QApplication>
#include <QFile>
#include <QPainter>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#ifndef Q_OS_WIN
#include "mac_test_video.h"
#endif

using namespace jietuba;

namespace {
constexpr QRect AREA{100, 50, 1600, 900};
// Its lines need padding.
constexpr QSize FILMED{318, 180};

// Red at the left, blue at the right, and a green band along the top.
QImage filmed() {
    QImage image(FILMED, QImage::Format_BGR888);
    image.fill(Qt::red);
    QPainter painter(&image);
    painter.fillRect(FILMED.width() / 2, 0, FILMED.width(), FILMED.height(), Qt::blue);
    painter.fillRect(0, 0, FILMED.width(), 40, Qt::green);
    return image;
}

QStringList worker() { return {QStringLiteral(JIETUBA_APP_PATH), "--camera-worker"}; }

// The byte itself: pixelColor() calls any RGB32 pixel opaque, but one of 0 is see-through in a window with transparency.
bool is_opaque(const QImage &image) {
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (image.constScanLine(y)[4 * x + 3] != 255) return false;
    return true;
}

bool near(const QColor &a, const QColor &b) { return std::abs(a.red() - b.red()) < 24 && std::abs(a.green() - b.green()) < 24 && std::abs(a.blue() - b.blue()) < 24; }
}

class CameraTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        I18nManager::load_language("zh");
        QVERIFY(dir_.isValid());
#ifndef Q_OS_WIN
        QVERIFY(mac_test::write_video(video(), filmed(), 40));
        // On a busy virtual machine the system's decoder may refuse the first process that asks it.
        const auto readable = [this] {
            CameraFeed feed(worker());
            QSignalSpy pictures(&feed, &CameraFeed::picture), failures(&feed, &CameraFeed::failed);
            feed.set_shape({64, 64}, false);
            feed.start(video());
            return QTest::qWaitFor([&] { return !pictures.isEmpty() || !failures.isEmpty(); }, 10000) && failures.isEmpty();
        };
        QVERIFY(readable() || readable());
#else
        QFile file(video());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(video_of(filmed(), 40));
        // Watched for coverage, a program takes longer to start the first time than a camera is given.
        QProcess::execute(worker().first(), worker().mid(1));
#endif
    }
    void init() {
        auto *config = get_tool_settings_manager();
        config->set_camera_circle(true);
        config->set_camera_mirror(false);
        config->set_camera_size(0.22);
        config->set_camera_x(-1);
        config->set_camera_y(-1);
    }

    void aCameraThatDoesNotStartIsReported() {
        CameraBubble bubble({"none"});
        bubble.set_area(AREA);
        QSignalSpy failed(&bubble, &CameraBubble::failed);
        bubble.open({"id", "Camera"});
        QVERIFY(!failed.isEmpty() || failed.wait(5000));
        QCOMPARE(failed.first().first().toString(), "camera");
        QVERIFY(!bubble.isVisible() && !bubble.on());
    }

    // The real process, reading a file.
    void picturesAreCroppedTurnedTheRightWayAndMirrored() {
        CameraFeed feed(worker());
        QSignalSpy pictures(&feed, &CameraFeed::picture), failures(&feed, &CameraFeed::failed);
        feed.set_shape({90, 90}, false);
        feed.start(video());
        const auto next = [&] {
            pictures.clear();
            if (!pictures.wait(10000)) return QImage();
            return pictures.last().first().value<QImage>();
        };
        const auto image = next();
        QVERIFY2(!image.isNull(), qPrintable(failures.isEmpty() ? "timed out" : failures.first().at(1).toString()));
        QCOMPARE(image.size(), QSize(90, 90));
        QVERIFY(is_opaque(image));
        QVERIFY2(near(image.pixelColor(45, 5), Qt::green), qPrintable(image.pixelColor(45, 5).name()));
        QVERIFY2(near(image.pixelColor(10, 80), Qt::red), qPrintable(image.pixelColor(10, 80).name()));
        QVERIFY2(near(image.pixelColor(80, 80), Qt::blue), qPrintable(image.pixelColor(80, 80).name()));
        feed.set_shape({160, 90}, true);
        next();
        const auto mirrored = next();
        QCOMPARE(mirrored.size(), QSize(160, 90));
        QVERIFY(is_opaque(mirrored));
        QVERIFY(near(mirrored.pixelColor(20, 80), Qt::blue));
        QVERIFY(near(mirrored.pixelColor(140, 80), Qt::red));
        QVERIFY(near(mirrored.pixelColor(80, 5), Qt::green));
        // Larger than any picture that is sent: smaller, in the same shape.
        feed.set_shape({2304, 1296}, false);
        next();
        const auto large = next();
        QCOMPARE(large.size(), QSize(1280, 720));
        QVERIFY(is_opaque(large));
        // The file ends as a camera that is pulled out does.
        QVERIFY(!failures.isEmpty() || failures.wait(10000));
        QCOMPARE(failures.first().first().toString(), "camera_missing");
        QVERIFY(!feed.running());
    }

    void theSameCameraCanBeChosenAgainAtOnce() {
        CameraFeed feed(worker());
        QSignalSpy pictures(&feed, &CameraFeed::picture), failures(&feed, &CameraFeed::failed);
        feed.set_shape({64, 64}, false);
        for (int i = 0; i < 3; ++i) {
            feed.start(video());
            feed.stop();
        }
        feed.start(video());
        QVERIFY(pictures.wait(10000));
        QVERIFY(failures.isEmpty());
        feed.stop();
        pictures.clear();
        QTest::qWait(300);
        QCOMPARE(pictures.size(), 0);
    }

private:
    QString video() const { return dir_.filePath(ON_MAC ? "camera.mov" : "camera.avi"); }
    QTemporaryDir dir_;
};

QTEST_MAIN(CameraTest)
#include "test_camera.moc"

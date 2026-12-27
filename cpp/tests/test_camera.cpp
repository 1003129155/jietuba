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

void drag(QWidget &window, const QPoint &by) {
    const QPoint from = window.rect().center(), start = window.mapToGlobal(from);
    const auto send = [&](QEvent::Type type, const QPoint &global, Qt::MouseButton button, Qt::MouseButtons held) {
        QMouseEvent event(type, window.mapFromGlobal(global), global, button, held, Qt::NoModifier);
        QApplication::sendEvent(&window, &event);
    };
    send(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, start + by / 2, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseMove, start + by, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, start + by, Qt::LeftButton, Qt::NoButton);
}

void scroll(QWidget &window, int delta) {
    const QPointF at = window.rect().center();
    QWheelEvent event(at, window.mapToGlobal(at), {}, {0, delta}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&window, &event);
}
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

    void aSmoothModeOfTheRightSizeIsPreferred() {
        const std::vector<video::CameraMode> modes{
            {1920, 1080, 5, 0}, {640, 480, 30, 0}, {1280, 720, 10, 0}, {1920, 1080, 30, 1}, {1280, 720, 30, 2}, {1280, 720, 30, 1}, {1280, 720, 60, 1},
        };
        QCOMPARE(video::camera_modes_by_preference(modes), (std::vector<int>{5, 6, 4, 3, 1, 2, 0}));
        // Cameras report 29.97 or 23.976 as well.
        QCOMPARE(video::camera_modes_by_preference({{640, 480, 30, 0}, {1280, 720, 23.976, 0}}).front(), 1);
    }

    void itStartsInTheLowerRightCorner() {
        CameraBubble bubble({"none"});
        bubble.set_area(AREA);
        QCOMPARE(bubble.size(), QSize(198, 198));
        QVERIFY(AREA.contains(bubble.geometry()));
        QCOMPARE(AREA.right() - bubble.geometry().right(), AREA.bottom() - bubble.geometry().bottom());
        QVERIFY(AREA.right() - bubble.geometry().right() > 0);
    }

    void itIsDraggedInsideTheAreaAndComesBackThere() {
        QRect left;
        {
            CameraBubble bubble({"none"});
            bubble.set_area(AREA);
            const auto before = bubble.geometry();
            drag(bubble, {-300, -200});
            QCOMPARE(bubble.geometry(), before.translated(-300, -200));
            left = bubble.geometry();
            // A larger area keeps the place in it.
            bubble.set_area(QRect(0, 0, 3200, 1800));
            QVERIFY((bubble.geometry().center() - (left.center() - AREA.topLeft()) * 2).manhattanLength() < 6);
        }
        CameraBubble again({"none"});
        again.set_area(AREA);
        QCOMPARE(again.geometry(), left);
        for (const QPoint by : {QPoint(5000, 5000), QPoint(-5000, 0), QPoint(0, -5000)}) {
            drag(again, by);
            QVERIFY(AREA.contains(again.geometry()));
        }
        QCOMPARE(again.geometry().topLeft(), AREA.topLeft());
    }

    void scrollingResizesItWithinLimits() {
        CameraBubble bubble({"none"});
        bubble.set_area(AREA);
        drag(bubble, {-500, -300});
        const auto before = bubble.geometry();
        scroll(bubble, 120);
        QVERIFY(bubble.width() > before.width());
        QVERIFY((bubble.geometry().center() - before.center()).manhattanLength() < 4);
        // Half notches of a fine wheel add up.
        const int width = bubble.width();
        scroll(bubble, -60);
        QCOMPARE(bubble.width(), width);
        scroll(bubble, -60);
        QVERIFY(bubble.width() < width);
        for (int i = 0; i < 40; ++i) scroll(bubble, 120);
        QCOMPARE(bubble.height(), 540);
        QVERIFY(AREA.contains(bubble.geometry()));
        for (int i = 0; i < 60; ++i) scroll(bubble, -120);
        QCOMPARE(bubble.height(), 90);
        CameraBubble again({"none"});
        again.set_area(AREA);
        QCOMPARE(again.geometry(), bubble.geometry());
    }

    void itFitsAnyArea_data() {
        QTest::addColumn<QRect>("area");
        QTest::newRow("tiny") << QRect(10, 10, 40, 30);
        QTest::newRow("tall") << QRect(10, 10, 80, 900);
        QTest::newRow("flat") << QRect(10, 10, 1900, 50);
    }
    void itFitsAnyArea() {
        QFETCH(QRect, area);
        for (const bool circle : {true, false}) {
            get_tool_settings_manager()->set_camera_circle(circle);
            CameraBubble bubble({"none"});
            bubble.set_area(area);
            QVERIFY2(area.contains(bubble.geometry()), qPrintable(QString::number(bubble.width())));
            for (int i = 0; i < 20; ++i) scroll(bubble, 120);
            QVERIFY(area.contains(bubble.geometry()));
        }
    }

    void aRectangleIsWide() {
        CameraBubble bubble({"none"});
        bubble.set_area(AREA);
        get_tool_settings_manager()->set_camera_circle(false);
        bubble.apply_look();
        QCOMPARE(bubble.size(), QSize(352, 198));
        QVERIFY(AREA.contains(bubble.geometry()));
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

    void aCameraThatIsGoneIsReported() {
        CameraFeed feed(worker());
        QSignalSpy failures(&feed, &CameraFeed::failed);
        feed.start(R"(\\?\usb#vid_0000&pid_0000&mi_00#none#{e5323777-f976-4f5b-9b55-b94699c46e44}\global)");
        QVERIFY(failures.wait(10000));
        // Where the system allows no camera at all, it says so before it looks for this one.
        const auto code = failures.first().first().toString();
        QVERIFY2(code == "camera_missing" || code == "camera_denied", qPrintable(code + ' ' + failures.first().at(1).toString()));
    }

    void theBubbleShowsTheCamera() {
        CameraBubble bubble(worker());
        bubble.set_area(AREA);
        const auto shown = [&bubble] {
            QImage image(bubble.size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            bubble.render(&image, {}, {}, QWidget::DrawChildren);
            return image;
        };
        bubble.open({video(), "Camera"});
        QCOMPARE(shown().pixelColor(0, 0).alpha(), 0);
        QVERIFY(QTest::qWaitFor([&] { return near(shown().pixelColor(60, 120), Qt::red); }, 10000));
        QVERIFY(near(shown().pixelColor(140, 120), Qt::blue));
        QCOMPARE(shown().pixelColor(0, 0).alpha(), 0);
        bubble.close_camera();
        QVERIFY(!bubble.isVisible());
    }
private:
    QString video() const { return dir_.filePath(ON_MAC ? "camera.mov" : "camera.avi"); }
    QTemporaryDir dir_;
};

QTEST_MAIN(CameraTest)
#include "test_camera.moc"

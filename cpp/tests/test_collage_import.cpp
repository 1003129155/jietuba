#include "collage/collage_import.h"
#include "logic_tests.h"
#include <atomic>
#include <future>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImageWriter>
#include <QMimeData>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

using namespace jietuba;
using namespace jietuba::collage;

namespace {
QImage solid(int width, int height, QColor color, QImage::Format format = QImage::Format_RGB32) {
    QImage image(width, height, format);
    image.fill(color);
    return image;
}
}

class CollageImportTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QString path(const QString &name) const { return dir_.filePath(name); }
    void save(const QString &name, const QImage &image) { QVERIFY(image.save(path(name))); }
    // 只有签名、IHDR 和一个空 IDAT 的 PNG：声明 width × height、RGBA 8 位，后面没有像素。
    static QByteArray png_header(int width) {
        return QByteArray::fromHex(width == 20000 ? "89504e470d0a1a0a0000000d4948445200004e2000004e200806000000e3704639000000004944415435af061e"
                                                  : "89504e470d0a1a0a0000000d4948445200000bb800000bb808060000007115f579000000004944415435af061e");
    }

    bool write_file(const QString &name, const QByteArray &data) {
        QFile file(path(name));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    }

private slots:
    void initTestCase() { QVERIFY(dir_.isValid()); }

    // 声明的像素数超过上限（2.68 亿）：不读，单独记成「太大」，不和读不出来混在一起。
    void anImageOverTheReadLimitIsReportedAsTooLarge() {
        // 20000 × 20000 = 4 亿像素。
        QVERIFY(write_file("huge.png", png_header(20000)));
        ReadFailure failure = ReadFailure::None;
        QVERIFY(read_image_file(path("huge.png"), &failure).isNull());
        QCOMPARE(failure, ReadFailure::TooLarge);
        const auto result = import_files({path("huge.png")});
        QVERIFY(result.images.isEmpty());
        QCOMPARE(result.too_large, 1);
        QCOMPARE(result.unreadable, 0);
        QVERIFY(!result.is_empty());
        // 上限本身：1 GB / 4 字节 = 268435456 像素。
        QCOMPARE(READ_LIMIT_PIXELS, qint64(268435456));
    }

    // 放到上限为止，从放不下的那张起都不读，后面的小图也不插队。
    void importStopsWhenTheCollageIsFull() {
        QImage picture(100, 100, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QStringList paths;
        for (int i = 0; i < 4; ++i) {
            paths << path(QString("room%1.png").arg(i));
            QVERIFY(picture.save(paths.last()));
        }
        QVERIFY(picture.scaled(10, 10).save(path("small.png")));
        paths << path("small.png");
        const auto result = import_files(paths, 25000);
        QCOMPARE(result.images.size(), 2);
        QCOMPARE(result.no_room, 3);
        QCOMPARE(result.unreadable, 0);
        QVERIFY(!result.is_empty());
        QCOMPARE(import_files(paths, 40100).images.size(), 5);
        ReadFailure failure = ReadFailure::None;
        QVERIFY(read_image_file(paths[0], &failure, 9999).isNull());
        QCOMPARE(failure, ReadFailure::NoRoom);
    }

    // 头里的尺寸没超限、但数据是坏的：是「读不出来」，不是「太大」。
    void aTruncatedImageIsUnreadableNotTooLarge() {
        QVERIFY(write_file("cut.png", png_header(3000)));
        ReadFailure failure = ReadFailure::None;
        QVERIFY(read_image_file(path("cut.png"), &failure).isNull());
        QCOMPARE(failure, ReadFailure::Unreadable);
        const auto result = import_files({path("cut.png")});
        QCOMPARE(result.unreadable, 1);
        QCOMPARE(result.too_large, 0);
        QVERIFY(read_image_file(path("missing.png"), &failure).isNull());
        QCOMPARE(failure, ReadFailure::Unreadable);
    }

    // Qt 默认只肯解码 256 MB（6710 万像素）；8200 × 8200 = 6724 万像素超过它，现在放宽到 1 GB 后能读。
    void anImageAboveTheDefaultQtLimitStillLoads() {
        save("big.png", solid(8200, 8200, Qt::darkGreen));
        ReadFailure failure = ReadFailure::Unreadable;
        const QImage image = read_image_file(path("big.png"), &failure);
        QCOMPARE(failure, ReadFailure::None);
        QCOMPARE(image.size(), QSize(8200, 8200));
        QCOMPARE(image.pixelColor(8199, 8199), QColor(Qt::darkGreen));
        QFile::remove(path("big.png"));
    }

    void exifOrientationIsAppliedWhenReading() {
        QImageWriter writer(path("rotated.jpg"));
        writer.setTransformation(QImageIOHandler::TransformationRotate90);
        QVERIFY(writer.write(solid(40, 20, Qt::red)));
        const auto result = import_files({path("rotated.jpg")});
        QCOMPARE(result.images.size(), 1);
        QCOMPARE(result.images[0].image.size(), QSize(20, 40));
    }

    // 剪贴板给了 PNG 时只取原始数据，解码留到后台；数据坏了算读不出来。
    void clipboardPngIsTakenEncodedAndDecodedLater() {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(solid(21, 13, Qt::green).save(&buffer, "PNG"));
        QMimeData mime;
        mime.setData("image/png", bytes);
        const auto content = take_mime(&mime);
        QVERIFY(content.image.isNull());
        QCOMPARE(content.encoded, bytes);
        const auto result = read_mime(content, "pasted");
        QCOMPARE(result.images.size(), 1);
        QCOMPARE(result.images[0].name, QString("pasted"));
        QCOMPARE(result.images[0].image.size(), QSize(21, 13));
        QCOMPARE(result.images[0].image.format(), QImage::Format_RGB32);
        QMimeData broken;
        broken.setData("image/png", bytes.left(30));
        QCOMPARE(read_mime(take_mime(&broken), "x").unreadable, 1);
    }

    // 界面线程只取走要做的事：写文件、等解码都不在这时候发生。
    void takingAnInProgramDragNeitherWritesNorWaits() {
        std::atomic<int> written{0};
        DragOutContent several;
        for (int i = 0; i < 2; ++i)
            several.made_files.append({"same.png", [&written, i](const QString &file) {
                                           ++written;
                                           QImage image(10 + i, 10, QImage::Format_RGB32);
                                           image.fill(Qt::red);
                                           return image.save(file);
                                       }});
        const DragOutMimeData files(several, path("drag"));
        const auto taken = take_mime(&files);
        QCOMPARE(written.load(), 0);
        const auto result = read_mime(taken, "x");
        QCOMPARE(written.load(), 2);
        // 重名的两个各是各的。
        QCOMPARE(result.images.size(), 2);
        QCOMPARE(result.images[0].image.width(), 10);
        QCOMPARE(result.images[1].image.width(), 11);

        std::promise<QImage> decoding;
        DragOutContent single;
        single.image = decoding.get_future().share();
        single.made_files = {{"one.jpg", [](const QString &) { return false; }}};
        const DragOutMimeData image(single, path("drag"));
        // 还没解码完就放下：马上返回。
        const auto waiting = take_mime(&image);
        QVERIFY(waiting.has_image);
        decoding.set_value(QImage(7, 5, QImage::Format_ARGB32));
        QCOMPARE(read_mime(waiting, "x").images.value(0).image.size(), QSize(7, 5));
    }

    // 从本程序拖来的，有一张写不出来、有一张出错：只少那两张。
    void aDraggedFileThatCannotBeMadeOnlyLosesItself() {
        QImage picture(12, 10, QImage::Format_RGB32);
        picture.fill(Qt::red);
        DragOutContent content;
        content.made_files = {{"gone.png", [](const QString &) { return false; }},
                              {"broken.png", [](const QString &) -> bool { throw std::runtime_error("disk"); }},
                              {"note.txt", [](const QString &) { return true; }},
                              {"good.png", [picture](const QString &file) { return picture.save(file); }}};
        const DragOutMimeData drag(content, path("drag"));
        const auto result = read_mime(take_mime(&drag), "x");
        QCOMPARE(result.images.size(), 1);
        QCOMPARE(result.unreadable, 2);
        QCOMPARE(result.unsupported_kinds, QStringList{".txt"});

        std::promise<QImage> decoding;
        DragOutContent single;
        single.image = decoding.get_future().share();
        const DragOutMimeData image(single, path("drag"));
        const auto waiting = take_mime(&image);
        decoding.set_exception(std::make_exception_ptr(std::runtime_error("decode")));
        QCOMPARE(read_mime(waiting, "x").unreadable, 1);
    }
};

LOGIC_SUITE(CollageImportTests)
#include "test_collage_import.moc"

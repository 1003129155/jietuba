// Playing and re-exporting a recorded MP4 through the real worker process: this
// executable is also the worker, as the application is.
#include "core/constants.h"
#include "core/save_locations.h"
#include "gif/_widgets.h"
#include "gif/click_effects.h"
#include "gif/cursor_tracker.h"
#include "gif/playback_toolbar.h"
#include "gif/recording_files.h"
#include "settings/tool_settings.h"
#include "gif/video_exporter.h"
#include "gif/video_playback.h"
#include "gif/video_player.h"
#include "gif/video_surface.h"
#include "gif/worker_link.h"
#include "video/player_worker.h"
#include "ui/toast.h"
#include "recycle_bin_stub.h"
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QWindow>
#include <iostream>
#include <stdexcept>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include "capture/mac_screen.h"
#include "core/permissions.h"
#include "mac_test_video.h"
#endif

using namespace jietuba;

namespace {
// 90 numbered pictures at 30 a second with sound.
const QString RECORDING = QStringLiteral(JIETUBA_FIXTURE_DIR "/numbered.mp4");
constexpr qint64 SECOND = 10'000'000;

QStringList own_worker(const char *mode = "--video-player-worker") { return {QCoreApplication::applicationFilePath(), mode}; }

// The fixture's 326x246 pictures carry their number in 24 pixel blocks along the top, white
// for a set bit, the lowest one first.
int number_in(const QImage &image) {
    int number = 0;
    for (int bit = 0; bit < 10; ++bit)
        if (qGray(image.pixel(image.width() * (24 * bit + 12) / 326, image.height() * 12 / 246)) > 128) number |= 1 << bit;
    return number;
}

VideoExport half_second(const QString &output) {
    VideoExport task;
    task.source = RECORDING;
    task.output = output;
    task.end = SECOND / 2;
    task.bitrate = 1'000'000;
    task.hardware = false;
    return task;
}

[[noreturn]] void sleep_forever() {
    for (;;) QThread::sleep(1000);
}

// A worker that misbehaves as told.
int fake_worker(const std::string &how, const std::string &task) {
    if (how == "crash") return 3;
    if (how == "deaf") sleep_forever();
    if (how == "full") {
        std::cout << "{\"event\":\"error\",\"data\":{\"code\":\"disk_full\"}}\n" << std::flush;
        return 0;
    }
    // Plays until its file is gone, or exports without an end until told to stop.
    if (how == "lost") {
        std::cout << "{\"event\":\"ready\",\"data\":{\"width\":326,\"height\":246,\"duration\":30000000,\"audio\":false}}\n" << std::flush;
        while (QFile::exists(QString::fromStdString(task))) QThread::msleep(20);
        return 3;
    }
    // Its player fails once <recording>.fail exists, its export completes once <recording>.go does.
    // Neither outlives the recording.
    const auto wait_for = [](const QString &recording, const char *name) {
        while (QFile::exists(recording) && !QFile::exists(recording + name)) QThread::msleep(5);
        return QFile::exists(recording);
    };
    if (how == "trips" && !task.empty()) {
        std::cout << "{\"event\":\"ready\",\"data\":{\"width\":326,\"height\":246,\"duration\":30000000,\"audio\":false}}\n" << std::flush;
        if (!wait_for(QString::fromStdString(task), ".fail")) return 1;
        std::cout << "{\"event\":\"error\",\"data\":{\"code\":\"backend\"}}\n" << std::flush;
        return 1;
    }
    if (how == "trips") {
        std::string line;
        std::getline(std::cin, line);
        const auto wanted = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const auto write = [&](const char *part) {
            QFile file(wanted.value("output").toString());
            return file.open(QIODevice::Append) && file.write(part) > 0;
        };
        if (!write("half")) return 1;
        if (!wait_for(wanted.value("source").toString(), ".go")) return 1;
        std::cout << (write(" and half") ? "{\"event\":\"complete\",\"data\":{}}\n" : "{\"event\":\"error\",\"data\":{}}\n") << std::flush;
        return 0;
    }
    // Saves what it was asked for.
    if (how == "asked") {
        std::string line;
        std::getline(std::cin, line);
        QFile file(QJsonDocument::fromJson(QByteArray::fromStdString(line)).object().value("output").toString());
        if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray::fromStdString(line)) <= 0) return 1;
        file.close();
        std::cout << "{\"event\":\"complete\",\"data\":{}}\n" << std::flush;
        return 0;
    }
    if (how == "endless") {
        std::cout << "{\"event\":\"progress\",\"data\":{\"part\":0.25}}\n" << std::flush;
        std::string line;
        while (std::getline(std::cin, line)) {}
        std::cout << "{\"event\":\"cancelled\",\"data\":{}}\n" << std::flush;
        return 0;
    }
    if (how == "chatter") {
        std::cout << "not json\n{\"event\":\"progress\",\"data\":{\"part\":0.5}}\n{\"event\":\"comp" << std::flush;
        QThread::msleep(50);
        std::cout << "lete\",\"data\":{}}\n{\"event\":\"error\",\"data\":{\"code\":\"late\"}}\n" << std::flush;
        return 0;
    }
    // Has the file written before the end of its input, which it answers with success.
    std::string line;
    std::getline(std::cin, line);
    QFile file(QJsonDocument::fromJson(QByteArray::fromStdString(line)).object().value("output").toString());
    if (!file.open(QIODevice::WriteOnly) || file.write("video") != 5) return 1;
    file.close();
    std::cout << "{\"event\":\"progress\",\"data\":{\"part\":1}}\n" << std::flush;
    while (std::getline(std::cin, line)) {}
    std::cout << "{\"event\":\"complete\",\"data\":{}}\n" << std::flush;
    return 0;
}

CursorSample at(int ms, int x, int press = 0, int scroll = 0, bool visible = true) { return {ms, {x, 50, press, visible, scroll}}; }

// The longest time in which nothing else got its turn.
class Heartbeat {
public:
    Heartbeat() {
        QObject::connect(&timer_, &QTimer::timeout, &timer_, [this] { beat(); });
        clock_.start();
        timer_.start(5);
    }
    qint64 longest() {
        beat();
        return longest_;
    }
private:
    void beat() { longest_ = std::max(longest_, clock_.restart()); }
    QTimer timer_;
    QElapsedTimer clock_;
    qint64 longest_ = 0;
};

// How long something hangs at least, and far above what drawing takes on a busy machine.
constexpr int HANG_MS = 700, SMOOTH_MS = 500;

// A recording in a folder of its own, played back as the recording window does it.
struct Playback {
    explicit Playback(std::vector<CursorSample> clicks = {}, QStringList worker = own_worker(), RecordedKeys keys = {}, bool ask_where = false, const QString &name = {})
        : view(*new VideoPlayback({file(), 30, 1'000'000, false, std::move(clicks), std::move(keys), ask_where, name}, AREA, [this](QWidget *) { ++placed; }, nullptr, worker)) {
        QFile::copy(RECORDING, file());
        QFile::setPermissions(file(), QFile::ReadOwner | QFile::WriteOwner);
    }
    ~Playback() { delete alive.data(); }
    bool open() {
        view.open();
        return QTest::qWaitFor([this] { return opened.count() + failed.count() > 0; }, 20000) && !opened.isEmpty();
    }
    QString file() const { return QDir::toNativeSeparators(dir.filePath("clip.mp4")); }
    QStringList files() const { return QDir(dir.path()).entryList(QDir::Files); }
    PlaybackToolbar *toolbar() const { return view.playback_toolbar(); }
    // The window with the picture.
    QWidget *stage() const {
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->findChild<VideoSurface *>()) return widget;
        return nullptr;
    }
    QPushButton *button(const char *tip) const {
        for (auto *button : toolbar()->findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8(tip)) return button;
        return nullptr;
    }
    void choose_keys(const char *text) const {
        QTest::mouseClick(button("按键显示"), Qt::LeftButton);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        for (auto *action : menu->actions())
            if (action->text() == QString::fromUtf8(text)) action->trigger();
        menu->close();
    }
    // The dialog that saving asks for the place with.
    QFileDialog *place_dialog() const {
        for (auto *dialog : toolbar()->findChildren<QFileDialog *>())
            if (dialog->isVisible()) return dialog;
        return nullptr;
    }
    static void accept(QFileDialog &dialog, const QString &path) {
        // The name stays as it is while its field has the keys.
        dialog.selectFile(path);
        dialog.findChild<QLineEdit *>("fileNameEdit")->setText(QFileInfo(path).fileName());
        static_cast<QDialog &>(dialog).accept();
    }
    bool pick(const QString &path) const {
        button("保存")->click();
        auto *dialog = place_dialog();
        if (!dialog) return false;
        accept(*dialog, path);
        QCoreApplication::processEvents();
        return true;
    }
    // The task that the file was saved for, by the worker which keeps that.
    QJsonObject saved_task() const {
        QFile saved(file());
        return saved.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(saved.readAll()).object() : QJsonObject();
    }
    static inline const QRect AREA{100, 100, 328, 248};
    RecycleBin bin;
    QTemporaryDir dir;
    int placed = 0;
    VideoPlayback &view;
    QPointer<VideoPlayback> alive{&view};
    QSignalSpy opened{&view, &VideoPlayback::opened}, failed{&view, &VideoPlayback::failed}, closing{&view, &VideoPlayback::close_requested},
        finished{&view, &VideoPlayback::finished};
};

const RecordedKeys COPIED{true, {{500, 550, {"Ctrl", "C"}}}};

qint64 length_of(const QString &path) {
    VideoPlayer player(nullptr, own_worker());
    QSignalSpy opened(&player, &VideoPlayer::opened);
    player.open(path, nullptr);
    return QTest::qWaitFor([&] { return !opened.isEmpty(); }, 20000) ? player.duration() : 0;
}

QString visible_toast() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *toast = qobject_cast<Toast *>(widget); toast && toast->isVisible()) return toast->label->text();
    return {};
}

QDialog *visible_dialog() {
    for (auto *widget : QApplication::topLevelWidgets()) {
        if (auto *dialog = qobject_cast<QDialog *>(widget); dialog && dialog->isVisible()) return dialog;
        for (auto *dialog : widget->findChildren<QDialog *>())
            if (dialog->isVisible()) return dialog;
    }
    return nullptr;
}

QByteArray content_of(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

class UrlCatcher : public QObject {
    Q_OBJECT
public:
    UrlCatcher() { QDesktopServices::setUrlHandler("file", this, "open"); }
    ~UrlCatcher() override { QDesktopServices::unsetUrlHandler("file"); }
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls << url; }
};
}

class VideoPlaybackTests : public QObject {
    Q_OBJECT
private slots:
    void theRecordingOpensPausedOnItsFirstPicture() {
        VideoPlayer player(nullptr, own_worker());
        QSignalSpy opened(&player, &VideoPlayer::opened), failed(&player, &VideoPlayer::failed);
        player.open(RECORDING, nullptr);
        QVERIFY(!player.is_open());
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(player.size(), QSize(326, 246));
        QVERIFY2(qAbs(player.duration() - 3 * SECOND) < SECOND / 10, qPrintable(QString::number(player.duration())));
        QVERIFY(player.has_audio());
        QVERIFY(!player.playing());
        QCOMPARE(player.position(), 0);
        player.close();
        QVERIFY(!player.is_open());
        QCOMPARE(player.size(), QSize());
    }

    void seekingLandsOnThePictureAskedFor() {
        VideoPlayer player(nullptr, own_worker());
        QSignalSpy opened(&player, &VideoPlayer::opened);
        player.open(RECORDING, nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        for (const int frame : {45, 10, 89, 0}) {
            const qint64 time = frame * SECOND / 30;
            player.seek(time + 1000);
            QTRY_VERIFY2_WITH_TIMEOUT(player.position() >= time && player.position() < time + SECOND / 30,
                                      qPrintable(QString("%1: %2").arg(frame).arg(player.position())), 20000);
            QVERIFY(!player.playing());
        }
    }

    void playingStaysInTheRangeAndStartsOverAfterTheEnd() {
        VideoPlayer player(nullptr, own_worker());
        QSignalSpy opened(&player, &VideoPlayer::opened), frames(&player, &VideoPlayer::frame_changed), ended(&player, &VideoPlayer::playback_finished);
        player.open(RECORDING, nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        player.set_muted(true);
        player.set_rate(2.0);
        player.set_range(SECOND, 2 * SECOND);
        player.seek(SECOND);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(player.position() - SECOND) < 1000, 20000);
        frames.clear();
        QElapsedTimer clock;
        clock.start();
        player.play();
        QVERIFY(player.playing());
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        // One second at twice the speed.
        QVERIFY2(clock.elapsed() > 350, qPrintable(QString::number(clock.elapsed())));
        QVERIFY(!player.playing());
        QVERIFY(frames.count() > 5);
        for (const auto &frame : frames) {
            const auto time = frame[0].toLongLong();
            QVERIFY2(time >= SECOND - 1000 && time < 2 * SECOND, qPrintable(QString::number(time)));
        }
        player.play();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 2, 10000);
        player.play();
        player.pause();
        QVERIFY(!player.playing());
        QTest::qWait(200);
        QCOMPARE(ended.count(), 2);
    }

    void aFileThatIsNotAVideoFailsAndCloses() {
        QTemporaryDir directory;
        const auto path = directory.filePath("broken.mp4");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("not a video") > 0);
        file.close();
        VideoPlayer player(nullptr, own_worker());
        QSignalSpy failed(&player, &VideoPlayer::failed), opened(&player, &VideoPlayer::opened);
        player.open(path, nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 20000);
        QVERIFY(!failed[0][0].toString().isEmpty() && !failed[0][1].toString().isEmpty());
        QCOMPARE(opened.count(), 0);
        QVERIFY(!player.is_open());
        // The same player can go on to another file.
        player.open(RECORDING, nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        QCOMPARE(failed.count(), 1);
    }

    void aPlayerProcessThatEndsOrIsMissingIsAFailure() {
        if (ON_MAC) QSKIP("The player has no process of its own on macOS");
        for (const auto &command : {own_worker("--fake-worker=crash"), QStringList{"no-such-program.exe"}}) {
            VideoPlayer player(nullptr, command);
            QSignalSpy failed(&player, &VideoPlayer::failed);
            player.open(RECORDING, nullptr);
            QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
            QCOMPARE(failed[0][0].toString(), "process_crashed");
        }
    }

    void closingEndsTheProcess() {
#ifndef Q_OS_WIN
        QSKIP("The player has no process of its own on macOS");
#else
        WorkerLink link;
        QSignalSpy received(&link, &WorkerLink::received), ended(&link, &WorkerLink::ended);
        link.start(own_worker() + QStringList{"play", RECORDING});
        QTRY_VERIFY_WITH_TIMEOUT(!received.isEmpty(), 20000);
        const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(link.process_id()));
        QVERIFY(process);
        QCOMPARE(WaitForSingleObject(process, 0), DWORD(WAIT_TIMEOUT));
        link.release();
        QVERIFY(!link.running());
        const bool gone = QTest::qWaitFor([process] { return WaitForSingleObject(process, 0) == WAIT_OBJECT_0; }, 3000);
        CloseHandle(process);
        QVERIFY(gone);
        QCOMPARE(ended.count(), 0);
#endif
    }

    void theExportHoldsOnlyTheChosenPart() {
        QTemporaryDir directory;
        const auto output = directory.filePath(QString::fromUtf8("剪过的.mp4"));
        auto task = half_second(output);
        task.start = SECOND;
        task.end = 2 * SECOND;
        task.rate = 2.0;
        task.audio = false;
        QImage image(20, 10, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::red);
        task.pictures = {{image}, {{SECOND, 2 * SECOND, 0, {8, 8}}}};
        VideoExporter exporter(nullptr, own_worker());
        QSignalSpy progress(&exporter, &VideoExporter::progress), completed(&exporter, &VideoExporter::completed), failed(&exporter, &VideoExporter::failed);
        exporter.start(task);
        QVERIFY(exporter.active());
        QTRY_VERIFY_WITH_TIMEOUT(completed.count() + failed.count() > 0, 30000);
        QVERIFY2(failed.isEmpty(), qPrintable(failed.value(0).value(1).toString()));
        QCOMPARE(completed[0][0].toString(), output);
        QVERIFY(!exporter.active());
        double last = 0;
        for (const auto &part : progress) {
            QVERIFY(part[0].toDouble() >= last && part[0].toDouble() <= 1);
            last = part[0].toDouble();
        }
        QVERIFY(last > 0.5);

        VideoPlayer player(nullptr, own_worker());
        QSignalSpy opened(&player, &VideoPlayer::opened);
        player.open(output, nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        QCOMPARE(player.size(), QSize(326, 246));
        QVERIFY(!player.has_audio());
        QVERIFY2(qAbs(player.duration() - SECOND / 2) < SECOND / 15, qPrintable(QString::number(player.duration())));
    }

    void theExportedPicturesAndSoundAreTheChosenOnes_data() {
        QTest::addColumn<double>("rate");
        QTest::addColumn<bool>("hardware");
        QTest::newRow("as recorded") << 1.0 << false;
        QTest::newRow("twice as fast") << 2.0 << true;
        QTest::newRow("at half the speed") << 0.5 << false;
    }
    void theExportedPicturesAndSoundAreTheChosenOnes() {
#ifdef Q_OS_WIN
        QSKIP("Tested with the recorder on Windows");
#else
        QFETCH(const double, rate);
        QFETCH(const bool, hardware);
        const QTemporaryDir directory;
        auto task = half_second(directory.filePath("part.mp4"));
        // From the middle of picture 30 to the start of picture 60.
        task.start = SECOND + SECOND / 60;
        task.end = 2 * SECOND;
        task.rate = rate;
        task.hardware = hardware;
        QImage solid(20, 20, QImage::Format_RGBA8888_Premultiplied), half(20, 20, QImage::Format_RGBA8888_Premultiplied);
        solid.fill(Qt::red);
        half.fill(QColor(0, 0, 255, 128));
        // On pictures 40 to 49. The second one runs over the edge.
        const qint64 from = 40 * SECOND / 30, to = 50 * SECOND / 30;
        task.pictures = {{solid, half}, {{from, to, 0, {100, 100}}, {from, to, 1, {316, 236}}}};
        VideoExporter exporter(nullptr, own_worker());
        QSignalSpy completed(&exporter, &VideoExporter::completed), failed(&exporter, &VideoExporter::failed);
        exporter.start(task);
        QTRY_VERIFY_WITH_TIMEOUT(completed.count() + failed.count() > 0, 30000);
        QVERIFY2(failed.isEmpty(), qPrintable(failed.value(0).value(1).toString()));

        const auto video = mac_test::read_video(task.output);
        const double length = (task.end - task.start) / rate;
        QVERIFY2(qAbs(video.duration - length) < SECOND / 100, qPrintable(QString::number(video.duration)));
        // As long as the pictures, but for what the encoder adds.
        QVERIFY2(qAbs(video.sound_frames - length * 48000 / SECOND) <= 2 * 1024, qPrintable(QString::number(video.sound_frames)));
        QCOMPARE(number_in(video.pictures.front().second), 30);
        QCOMPARE(video.pictures.front().first, 0);
        // Played faster, as many pictures as before are left of each second.
        QVERIFY2(qAbs(qsizetype(video.pictures.size()) - (rate > 1 ? 15 : 30)) <= 1, qPrintable(QString::number(video.pictures.size())));
        int last = 29, marked = 0;
        for (const auto &[time, picture] : video.pictures) {
            const int number = number_in(picture);
            QVERIFY2(number > last && number <= last + (rate > 1 ? 3 : 1), qPrintable(QString("%1 after %2").arg(number).arg(last)));
            last = number;
            const double due = qMax(0.0, (number * SECOND / 30.0 - task.start) / rate);
            QVERIFY2(qAbs(time - due) < SECOND / 1000, qPrintable(QString("%1 at %2").arg(number).arg(time)));
            const QColor in(picture.pixel(110, 110)), edge(picture.pixel(323, 243)), beside(picture.pixel(130, 110)), above(picture.pixel(323, 230));
            const bool shown = number >= 40 && number < 50;
            marked += shown;
            const QString seen = QString("%1: %2 %3 %4 %5").arg(number).arg(in.name(), edge.name(), beside.name(), above.name());
            QVERIFY2((in.red() > 200 && in.green() < 60 && in.blue() < 60) == shown, qPrintable(seen));
            QVERIFY2((edge.blue() - above.blue() > 40) == shown, qPrintable(seen));
            QVERIFY2(qAbs(beside.red() - above.red()) < 12 && qAbs(beside.green() - above.green()) < 12, qPrintable(seen));
        }
        QCOMPARE(last, 59);
        QVERIFY(marked >= (rate > 1 ? 4 : 10));
#endif
    }

    void aCancelledExportLeavesNoFile() {
        QTemporaryDir directory;
        const auto output = directory.filePath("cancelled.mp4");
        VideoExporter exporter(nullptr, own_worker());
        QSignalSpy progress(&exporter, &VideoExporter::progress), cancelled(&exporter, &VideoExporter::cancelled), completed(&exporter, &VideoExporter::completed),
            failed(&exporter, &VideoExporter::failed);
        auto task = half_second(output);
        task.end = 3 * SECOND;
        // Cancelled before the process has even read its task.
        exporter.start(task);
        exporter.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(cancelled.count(), 1, 20000);
        QVERIFY(!QFile::exists(output));
        // Cancelled on the way.
        exporter.start(task);
        connect(&exporter, &VideoExporter::progress, &exporter, &VideoExporter::cancel, Qt::SingleShotConnection);
        QTRY_COMPARE_WITH_TIMEOUT(cancelled.count(), 2, 20000);
        QVERIFY(!progress.isEmpty());
        QVERIFY(!QFile::exists(output));
        QCOMPARE(completed.count(), 0);
        QCOMPARE(failed.count(), 0);
    }

    void cancellingTooLateStillLeavesNoFile() {
        QTemporaryDir directory;
        const auto output = directory.filePath("finished.mp4");
        VideoExporter exporter(nullptr, own_worker("--fake-worker=finish"));
        QSignalSpy progress(&exporter, &VideoExporter::progress), cancelled(&exporter, &VideoExporter::cancelled), completed(&exporter, &VideoExporter::completed);
        exporter.start(half_second(output));
        QTRY_COMPARE_WITH_TIMEOUT(progress.count(), 1, 10000);
        QVERIFY(QFile::exists(output));
        exporter.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(cancelled.count(), 1, 10000);
        QVERIFY(!QFile::exists(output));
        QCOMPARE(completed.count(), 0);
        // The next export is not held back by it.
        exporter.start(half_second(output));
        QTRY_COMPARE_WITH_TIMEOUT(progress.count(), 2, 10000);
        QVERIFY(exporter.active());
    }

    void cancellingAProcessThatDoesNotAnswerIsNoFailure() {
        VideoExporter exporter(nullptr, own_worker("--fake-worker=deaf"));
        QSignalSpy cancelled(&exporter, &VideoExporter::cancelled), failed(&exporter, &VideoExporter::failed);
        exporter.start(half_second("somewhere.mp4"));
        exporter.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(cancelled.count() + failed.count(), 1, WorkerLink::GRACE + 10000);
        QCOMPARE(failed.count(), 0);
        QVERIFY(!exporter.active());
    }

    void anExportNeverReplacesAFile() {
        QTemporaryDir directory;
        const auto output = directory.filePath("taken.mp4");
        QFile file(output);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("mine") == 4);
        file.close();
        VideoExporter exporter(nullptr, own_worker());
        QSignalSpy failed(&exporter, &VideoExporter::failed);
        exporter.start(half_second(output));
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 20000);
        QCOMPARE(failed[0][0].toString(), "output_exists");
        QCOMPARE(QFileInfo(output).size(), 4);
        // Nor does a task that makes no sense start one.
        auto task = half_second(directory.filePath("other.mp4"));
        task.pictures.marks = {{0, SECOND, 3, {0, 0}}};
        exporter.start(task);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 2, 20000);
        QCOMPARE(failed[1][0].toString(), "arguments");
        QVERIFY(!QFile::exists(directory.filePath("other.mp4")));
    }

    void onlyTheFirstOutcomeCounts() {
        VideoExporter exporter(nullptr, own_worker("--fake-worker=chatter"));
        QSignalSpy progress(&exporter, &VideoExporter::progress), completed(&exporter, &VideoExporter::completed), failed(&exporter, &VideoExporter::failed);
        exporter.start(half_second("somewhere.mp4"));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 10000);
        QCOMPARE(progress.count(), 1);
        QTest::qWait(200);
        QCOMPARE(completed.count(), 1);
        QCOMPARE(failed.count(), 0);
    }

    // Needs the real desktop: the picture is composed by the system.
    // Without a change the file is there already: saving is only the word that it stays.
    void anUnchangedVideoIsSavedAtOnce() {
        Playback playback({at(100, 40, 1), at(110, 40)});
        QVERIFY(playback.open());
        auto *toolbar = playback.toolbar();
        QVERIFY(toolbar && toolbar->isVisible());
        QCOMPARE(playback.placed, 1);
        const auto [start, end] = toolbar->get_trim_range();
        QCOMPARE(start, 0);
        QVERIFY2(qAbs(end - 3000) < 100, qPrintable(QString::number(end)));
        // Changed and changed back.
        playback.button("关闭声音")->click();
        playback.button("打开声音")->click();
        auto *clicks = playback.button("显示点击效果");
        QVERIFY(clicks->isEnabled() && !clicks->isChecked());
        clicks->click();
        clicks->click();
        emit toolbar->trim_changed(500, end);
        emit toolbar->trim_changed(0, end);
        QVERIFY(visible_toast().isEmpty());
        playback.button("保存")->click();
        QCOMPARE(playback.finished.count(), 1);
        QCOMPARE(playback.closing.count(), 0);
        QCOMPARE(visible_toast(), QString("Saved: clip.mp4"));
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QCOMPARE(content_of(playback.file()), content_of(RECORDING));
        QVERIFY(playback.bin.taken().isEmpty());
    }

    void thePictureLiesOverWhatWasRecorded() {
        Playback playback;
        QVERIFY(playback.open());
        auto *stage = playback.stage();
        QVERIFY(stage && stage->isVisible());
        QCOMPARE(stage->windowHandle()->geometry(), Playback::AREA);
        const auto *surface = stage->findChild<VideoSurface *>();
        QCOMPARE(QRect(surface->mapToGlobal(QPoint()), surface->size()), Playback::AREA.adjusted(1, 1, -1, -1));
    }

    void whatTheRecordingLacksCannotBeSwitched() {
        QTemporaryDir dir;
        VideoExport silent = half_second(dir.filePath("silent.mp4"));
        silent.audio = false;
        VideoExporter exporter(nullptr, own_worker());
        QSignalSpy completed(&exporter, &VideoExporter::completed);
        exporter.start(silent);
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 20000);
        Playback playback;
        QVERIFY(QFile::remove(playback.file()));
        QVERIFY(QFile::rename(silent.output, playback.file()));
        QVERIFY(playback.open());
        QVERIFY(playback.button("视频没有声音") && !playback.button("视频没有声音")->isEnabled());
        QVERIFY(playback.button("录制时没有点击") && !playback.button("录制时没有点击")->isEnabled());
    }

    void thePictureFollowsTheTrimHandlesAndPlaysTheRest() {
        Playback playback;
        QVERIFY(playback.open());
        auto *toolbar = playback.toolbar();
        auto *player = playback.view.player();
        const int end = toolbar->get_trim_range().second;
        const auto stands_at = [player](qint64 ms) { return qAbs(player->position() - ms * 10000) < SECOND / 15; };
        emit toolbar->trim_changed(1000, end);
        QTRY_VERIFY_WITH_TIMEOUT(stands_at(1000), 20000);
        emit toolbar->trim_changed(1000, 1500);
        QTRY_VERIFY_WITH_TIMEOUT(stands_at(1500), 20000);
        // From the end there is nothing left, so it plays the whole part.
        QSignalSpy frames(player, &VideoPlayer::frame_changed), ended(player, &VideoPlayer::playback_finished);
        playback.button("播放")->click();
        QVERIFY(player->playing());
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QVERIFY2(frames.count() > 5, qPrintable(QString::number(frames.count())));
        QVERIFY(!player->playing());
        QVERIFY(playback.button("播放"));
        QTRY_VERIFY_WITH_TIMEOUT(stands_at(1000), 20000);
        playback.button("播放")->click();
        playback.button("暂停")->click();
        QVERIFY(!player->playing());
    }

    void anEndMovedBehindThePlayheadStopsIt() {
        Playback playback;
        QVERIFY(playback.open());
        auto *player = playback.view.player();
        QSignalSpy ended(player, &VideoPlayer::playback_finished);
        playback.button("播放")->click();
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > SECOND, 20000);
        QVERIFY(player->playing());
        emit playback.toolbar()->trim_changed(0, 500);
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 700);
        QVERIFY(!player->playing());
        QTRY_VERIFY_WITH_TIMEOUT(player->position() < SECOND / 15, 20000);
    }

    // The new video takes the recording's name, and the recording goes into the recycle bin.
    void savingTakesThePlaceOfTheRecording() {
        Playback playback({at(100, 40, 1), at(110, 40)});
        QVERIFY(playback.open());
        emit playback.toolbar()->trim_changed(1000, 2000);
        playback.button("显示点击效果")->click();
        playback.button("保存")->click();
        QVERIFY(playback.view.exporting());
        QVERIFY(!playback.button("播放")->isEnabled());
        QVERIFY(!playback.toolbar()->slider()->isEnabled());
        QVERIFY(playback.button("取消保存")->isEnabled());
        emit playback.toolbar()->copy_requested();
        emit playback.toolbar()->rerecord();
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 30000);
        // It is gone again after a moment.
        QCOMPARE(visible_toast(), QString("Saved: clip.mp4"));
        QTRY_COMPARE(playback.bin.taken(), QStringList{"clip_original.mp4"});
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        const auto length = length_of(playback.file());
        QVERIFY2(qAbs(length - SECOND) < SECOND / 10, qPrintable(QString::number(length)));
        QCOMPARE(content_of(playback.bin.path("clip_original.mp4")), content_of(RECORDING));
    }

    // The recording is without its keys, so saving has something to write unless they are switched off.
    void theWholeVideoIsSavedWithItsKeys() {
        Playback playback({}, own_worker(), COPIED);
        QVERIFY(playback.open());
        playback.button("保存")->click();
        QVERIFY(playback.view.exporting());
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 30000);
        QTRY_COMPARE(playback.bin.taken(), QStringList{"clip_original.mp4"});
        const auto length = length_of(playback.file());
        QVERIFY2(qAbs(length - 3 * SECOND) < SECOND / 10, qPrintable(QString::number(length)));

        Playback without({}, own_worker(), COPIED);
        QVERIFY(without.open());
        without.choose_keys("不显示按键");
        without.button("保存")->click();
        QCOMPARE(without.finished.count(), 1);
    }

    // Leaving writes nothing, not even the keys; what becomes of the recording is up to whoever shows this.
    void closingSavesNothing() {
        Playback playback({}, own_worker(), COPIED);
        QVERIFY(playback.open());
        playback.button("关闭")->click();
        QCOMPARE(playback.closing.count(), 1);
        QCOMPARE(playback.finished.count(), 0);
        QVERIFY(!playback.view.exporting());
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
    }

    void savingKeepsKeysAndClicks() {
        get_tool_settings_manager()->set_recording_keys_at_top(true);
        const auto restore = qScopeGuard([] { get_tool_settings_manager()->set_recording_keys_at_top(false); });
        Playback playback({at(100, 40, 1), at(110, 40)}, own_worker("--fake-worker=asked"), COPIED);
        QVERIFY(playback.open());
        playback.button("显示点击效果")->click();
        emit playback.toolbar()->trim_changed(0, 2000);
        playback.button("保存")->click();
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 20000);
        const auto task = playback.saved_task();
        QCOMPARE(task["end"].toInteger(), 2 * SECOND);
        const auto marks = task["marks"].toArray();
        const int images = task["images"].toArray().size();
        QCOMPARE(marks[0][0].toInteger(), SECOND / 10);
        for (int i = 0; i < marks.size(); ++i) {
            QVERIFY(marks[i][2].toInt() < images);
            QVERIFY(i == 0 || marks[i - 1][0].toInteger() <= marks[i][0].toInteger());
            if (marks[i][0].toInteger() >= SECOND / 2) QVERIFY(marks[i][4].toInt() < 50);
        }
        QVERIFY(marks.last()[0].toInteger() >= SECOND / 2);
    }

    // As on a network drive.
    void withoutARecycleBinOnlyTheSavedVideoIsLeft() {
        Playback playback;
        playback.bin.full = true;
        QVERIFY(playback.open());
        playback.button("关闭声音")->click();
        playback.button("复制到剪贴板")->click();
        QVERIFY(playback.view.exporting());
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 30000);
        QTRY_COMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(content_of(playback.file()) != content_of(RECORDING));
        const auto urls = QApplication::clipboard()->mimeData()->urls();
        QCOMPARE(urls.size(), 1);
        QCOMPARE(QFileInfo(urls.first().toLocalFile()).fileName(), QString("clip.mp4"));
    }

    void copyingAndOpeningTheFolderKeepTheVideo() {
        Playback copied;
        QVERIFY(copied.open());
        copied.button("复制到剪贴板")->click();
        QCOMPARE(copied.finished.count(), 1);
        QCOMPARE(QFileInfo(QApplication::clipboard()->mimeData()->urls().value(0).toLocalFile()), QFileInfo(copied.file()));
        QCOMPARE(copied.files(), QStringList{"clip.mp4"});

        UrlCatcher catcher;
        Playback shown({}, own_worker("--fake-worker=asked"), COPIED);
        QVERIFY(shown.open());
        shown.button("打开文件夹")->click();
        QVERIFY(catcher.urls.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(shown.finished.count(), 1, 20000);
        QCOMPARE(catcher.urls.size(), 1);
        QCOMPARE(QFileInfo(catcher.urls.first().toLocalFile()), QFileInfo(shown.dir.path()));
        QVERIFY(!shown.saved_task()["marks"].toArray().isEmpty());
    }

    // ── Thrown away ──

    void aDroppedRecordingGoesIntoTheRecycleBin_data() {
        QTest::addColumn<bool>("opened");
        QTest::newRow("playing") << true;
        QTest::newRow("still opening") << false;
    }
    void aDroppedRecordingGoesIntoTheRecycleBin() {
        QFETCH(const bool, opened);
        Playback playback;
        if (opened) {
            QVERIFY(playback.open());
            playback.button("播放")->click();
        } else {
            playback.view.open();
        }
        playback.view.drop();
        QVERIFY(!playback.toolbar());
        QTRY_VERIFY_WITH_TIMEOUT(!playback.alive, 10000);
        QTRY_COMPARE(playback.bin.taken(), QStringList{"clip.mp4"});
        QVERIFY(playback.files().isEmpty());
        QCoreApplication::processEvents();
        QVERIFY(!visible_dialog());
    }

    void whatTheRecycleBinRefusesIsDeleted_data() {
        QTest::addColumn<bool>("in_use");
        QTest::newRow("refused") << false;
        QTest::newRow("used by another program") << true;
    }
    void whatTheRecycleBinRefusesIsDeleted() {
        QFETCH(const bool, in_use);
        RecycleBin bin;
        bin.full = true;
        QTemporaryDir dir;
        QFile file(dir.filePath("clip.mp4"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        if (!in_use) file.close();
        discard_recording(file.fileName());
        QTRY_VERIFY(!background_tasks::busy());
        QCoreApplication::processEvents();
        // macOS deletes a file that is open.
        QCOMPARE(file.exists(), in_use && !ON_MAC);
        QVERIFY(!visible_dialog());
    }

    // Nobody waits for the recycle bin: not the window, not a click, not the file that was saved.
    void theRecycleBinMayHang_data() {
        QTest::addColumn<bool>("saving");
        QTest::newRow("thrown away") << false;
        QTest::newRow("saved again") << true;
    }
    void theRecycleBinMayHang() {
        QFETCH(const bool, saving);
        Playback playback({}, own_worker("--fake-worker=asked"), COPIED);
        playback.bin.hangs = true;
        QVERIFY(playback.open());
        Heartbeat heart;
        if (saving) playback.button("保存")->click();
        else playback.view.drop();
        QTRY_VERIFY_WITH_TIMEOUT(playback.bin.called.available() == 1, 20000);
        if (saving) {
            QTRY_COMPARE(playback.finished.count(), 1);
            QVERIFY(!playback.saved_task().isEmpty());
        } else {
            QTRY_VERIFY(!playback.alive);
        }
        QTest::qWait(HANG_MS);
        QVERIFY(background_tasks::busy());
        QVERIFY2(heart.longest() < SMOOTH_MS, qPrintable(QString::number(heart.longest())));
        // The next recording is not held up either.
        Playback next;
        QVERIFY(next.open());
        next.button("保存")->click();
        QCOMPARE(next.finished.count(), 1);
        playback.bin.resume.release();
        QTRY_COMPARE(playback.bin.taken().size(), 1);
    }

    // The program ends while a recording is on its way into the recycle bin.
    void leavingBeforeARecordingIsGoneIsNoCrash_data() {
        QTest::addColumn<QString>("bin");
        for (const char *bin : {"never", "late", "breaks late"}) QTest::newRow(bin) << bin;
    }
    void leavingBeforeARecordingIsGoneIsNoCrash() {
        QFETCH(const QString, bin);
        QTemporaryDir dir;
        const QString file = dir.filePath("clip.mp4");
        QVERIFY(QFile::copy(RECORDING, file));
        QElapsedTimer clock;
        clock.start();
        QProcess program;
        program.start(QCoreApplication::applicationFilePath(), {"--leaves-while-discarding", bin, file});
        QVERIFY(program.waitForFinished(20000));
        QCOMPARE(program.exitStatus(), QProcess::NormalExit);
        QCOMPARE(program.exitCode(), 0);
        QVERIFY2(clock.elapsed() < 10000, qPrintable(QString::number(clock.elapsed())));
        // Whatever was not thrown away before that is still whole.
        QVERIFY(!QFileInfo::exists(file) || content_of(file) == content_of(RECORDING));
    }

    // ── A place picked when saving ──

    void savingAsksForThePlace() {
        Playback playback({}, own_worker(), {}, true);
        QVERIFY(playback.open());
        // Given up, nothing has happened.
        playback.button("保存")->click();
        auto *dialog = playback.place_dialog();
        QVERIFY(dialog);
        QCOMPARE(QFileInfo(dialog->selectedFiles().value(0)).fileName(), QString("clip.mp4"));
        dialog->reject();
        QCoreApplication::processEvents();
        QCOMPARE(playback.finished.count(), 0);
        QVERIFY(playback.button("保存")->isEnabled());
        // On the same drive it is only renamed. A missing ending is added.
        QVERIFY(QDir(playback.dir.path()).mkdir("picked"));
        QVERIFY(playback.pick(playback.dir.filePath("picked/mine")));
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 10000);
        QTRY_COMPARE(visible_toast(), QString("Saved: mine.mp4"));
        QVERIFY(playback.files().isEmpty());
        QCOMPARE(content_of(playback.dir.filePath("picked/mine.mp4")), content_of(RECORDING));
        QVERIFY(playback.bin.taken().isEmpty());
        QCOMPARE(QFileInfo(get_tool_settings_manager()->get_recording_last_dir()), QFileInfo(playback.dir.filePath("picked")));
    }

    // The recording waits under another name than it is to have.
    void aRecordingGetsTheNameItIsMeantToHave_data() {
        QTest::addColumn<bool>("changed");
        QTest::newRow("as recorded") << false;
        QTest::newRow("with its keys") << true;
    }
    void aRecordingGetsTheNameItIsMeantToHave() {
        QFETCH(const bool, changed);
        Playback playback({}, own_worker("--fake-worker=asked"), changed ? COPIED : RecordedKeys(), true, "named.mp4");
        QVERIFY(playback.open());
        save_locations::remember_folder(*get_tool_settings_manager(), save_locations::Recording, playback.dir.path());
        const auto suggested = [&playback] {
            playback.button("保存")->click();
            auto *dialog = playback.place_dialog();
            const QString name = dialog ? QFileInfo(dialog->selectedFiles().value(0)).fileName() : QString();
            if (dialog) dialog->reject();
            QCoreApplication::processEvents();
            return name;
        };
        QCOMPARE(suggested(), QString("named.mp4"));
        // Another file keeps its name.
        QFile taken(playback.dir.filePath("named.mp4"));
        QVERIFY(taken.open(QIODevice::WriteOnly) && taken.write("mine") == 4);
        taken.close();
        QCOMPARE(suggested(), QString("named_1.mp4"));
        // Nobody is asked for the clipboard.
        playback.button("复制到剪贴板")->click();
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 20000);
        QCOMPARE(QFileInfo(QApplication::clipboard()->mimeData()->urls().value(0).toLocalFile()), QFileInfo(playback.dir.filePath("named_1.mp4")));
        QTRY_COMPARE(playback.files(), (QStringList{"named.mp4", "named_1.mp4"}));
        QCOMPARE(content_of(taken.fileName()), QByteArray("mine"));
        QCOMPARE(content_of(playback.dir.filePath("named_1.mp4")).contains("marks"), changed);
        QTRY_COMPARE(playback.bin.taken(), changed ? QStringList{"clip.mp4"} : QStringList());
    }

    void theVideoMayStayWhereItIs() {
        Playback playback({}, own_worker(), {}, true);
        QVERIFY(playback.open());
        QVERIFY(playback.pick(playback.file()));
        QTRY_COMPARE(playback.finished.count(), 1);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.bin.taken().isEmpty());
        // The clipboard takes it from anywhere.
        Playback copied({}, own_worker(), {}, true);
        QVERIFY(copied.open());
        copied.button("复制到剪贴板")->click();
        QCOMPARE(copied.finished.count(), 1);
    }

    void anotherFileIsOnlyReplacedWhenToldTo() {
        Playback playback({}, own_worker(), {}, true);
        QVERIFY(playback.open());
        const QString other = playback.dir.filePath("other.mp4");
        QFile file(other);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("mine") == 4);
        file.close();
        answer_question(false);
        QVERIFY(playback.pick(other));
        QTRY_VERIFY(!QApplication::activeModalWidget());
        QCOMPARE(content_of(other), QByteArray("mine"));
        QCOMPARE(playback.finished.count(), 0);
        answer_question(true);
        // Where the recycle bin does not take the old one, it is gone all the same.
        playback.bin.full = true;
        QVERIFY(playback.pick(other));
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 10000);
        QCOMPARE(content_of(other), content_of(RECORDING));
        QTRY_COMPARE(playback.files(), QStringList{"other.mp4"});
    }

    void aChangedVideoIsWrittenToThePlacePicked() {
        Playback playback({}, own_worker("--fake-worker=asked"), COPIED, true);
        QVERIFY(playback.open());
        QVERIFY(QDir(playback.dir.path()).mkdir("picked"));
        QVERIFY(playback.pick(playback.dir.filePath("picked/mine.mp4")));
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 20000);
        QCOMPARE(QDir(playback.dir.filePath("picked")).entryList(QDir::Files), QStringList{"mine.mp4"});
        QVERIFY(content_of(playback.dir.filePath("picked/mine.mp4")).contains("marks"));
        // The recording was only waiting there.
        QTRY_COMPARE(playback.bin.taken(), QStringList{"clip.mp4"});
        QVERIFY(playback.files().isEmpty());
    }

    void toAnotherDriveTheVideoIsCopied_data() {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("copied") << false;
        QTest::newRow("cancelled") << true;
    }
    void toAnotherDriveTheVideoIsCopied() {
        QFETCH(const bool, cancel);
        Playback playback({}, own_worker(), {}, true);
        playback.view.same_drive = [](const QString &, const QString &) { return false; };
        QVERIFY(playback.open());
        QVERIFY(QDir(playback.dir.path()).mkdir("picked"));
        const QDir picked(playback.dir.filePath("picked"));
        QSignalSpy finished(&playback.view, &PlaybackController::finished);
        playback.button("保存")->click();
        auto *dialog = playback.place_dialog();
        QVERIFY(dialog);
        Playback::accept(*dialog, picked.filePath("mine.mp4"));
        if (cancel) {
            // Its slot runs from the queue; the click follows before the copy can report back.
            QMetaObject::invokeMethod(&playback.view, [&playback] { playback.button("取消保存")->click(); }, Qt::QueuedConnection);
        }
        if (cancel) {
            QTRY_VERIFY_WITH_TIMEOUT(playback.button("关闭"), 10000);
            QVERIFY(!playback.view.exporting());
            QCOMPARE(finished.count(), 0);
            QVERIFY(picked.entryList(QDir::Files).isEmpty());
            QCOMPARE(playback.files(), QStringList{"clip.mp4"});
            QVERIFY(!visible_dialog());
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 10000);
        QCOMPARE(picked.entryList(QDir::Files), QStringList{"mine.mp4"});
        QCOMPARE(content_of(picked.filePath("mine.mp4")), content_of(RECORDING));
        QVERIFY(playback.files().isEmpty());
        QVERIFY(playback.bin.taken().isEmpty());
    }

    void aPlaceThatCannotBeWrittenToIsRefused() {
        Playback playback({}, own_worker(), {}, true);
        QVERIFY(playback.open());
        QFile file(playback.dir.filePath("file"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        playback.button("保存")->click();
        auto *dialog = playback.place_dialog();
        QVERIFY(dialog);
        emit dialog->fileSelected(playback.dir.filePath("file/mine.mp4"));
        dialog->reject();
        QTRY_VERIFY(visible_dialog() && !qobject_cast<QFileDialog *>(visible_dialog()));
        visible_dialog()->close();
        QCOMPARE(playback.finished.count(), 0);
        QVERIFY(playback.button("保存")->isEnabled());
        QVERIFY(playback.files().contains("clip.mp4"));
    }

    void aCopyIsWholeOrNotThere() {
        QTemporaryDir dir;
        const QString to = dir.filePath("copy.mp4");
        std::atomic_bool stop = false;
        std::atomic<qint64> copied = 0;
        QCOMPARE(copy_recording(RECORDING, to, stop, copied), CopyEnd::Done);
        QCOMPARE(content_of(to), content_of(RECORDING));
        QCOMPARE(copied.load(), QFileInfo(RECORDING).size());
        // Never over another file.
        QCOMPARE(copy_recording(RECORDING, to, stop, copied), CopyEnd::Failed);
        QCOMPARE(content_of(to), content_of(RECORDING));
        QCOMPARE(copy_recording(dir.filePath("missing.mp4"), dir.filePath("other.mp4"), stop, copied), CopyEnd::Failed);
        stop = true;
        QCOMPARE(copy_recording(RECORDING, dir.filePath("other.mp4"), stop, copied), CopyEnd::Stopped);
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files), QStringList{"copy.mp4"});
    }

    // Another program that has the recording open does not cost the new video.
    void aFileInUseKeepsItsName() {
        if (ON_MAC) QSKIP("macOS renames a file that is open");
        RecycleBin bin;
        QTemporaryDir dir;
        const auto write = [&dir](const char *name) {
            QFile file(dir.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(name) > 0;
        };
        QVERIFY(write("clip.mp4") && write("new.mp4"));
        QFile in_use(dir.filePath("clip.mp4"));
        QVERIFY(in_use.open(QIODevice::ReadOnly));
        const auto put = put_recording(dir.filePath("new.mp4"), dir.filePath("clip.mp4"));
        QCOMPARE(QFileInfo(put).fileName(), QString("clip_1.mp4"));
        QCOMPARE(content_of(put), QByteArray("new.mp4"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files), (QStringList{"clip.mp4", "clip_1.mp4"}));
        QVERIFY(on_same_drive(put, dir.filePath("clip.mp4")));
    }

    // Cancelling goes back to the playback; closing the window meanwhile waits for the end of it.
    void aSaveCanBeCancelled_data() {
        QTest::addColumn<bool>("closing");
        QTest::newRow("cancelled") << false;
        QTest::newRow("cancelled while closing") << true;
    }
    void aSaveCanBeCancelled() {
        QFETCH(const bool, closing);
        Playback playback({}, own_worker("--fake-worker=endless"));
        QVERIFY(playback.open());
        playback.button("关闭声音")->click();
        playback.button("保存")->click();
        QVERIFY(playback.view.exporting());
        if (closing) playback.view.close_after_export();
        QTest::qWait(200);
        QVERIFY(playback.view.exporting());
        playback.button("取消保存")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!playback.view.exporting(), 10000);
        QCOMPARE(playback.finished.count(), closing ? 1 : 0);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.bin.taken().isEmpty());
        if (closing) return;
        QVERIFY(playback.button("保存")->isEnabled());
        QVERIFY(playback.button("播放")->isEnabled());
        // The second click of a double click must not throw the recording away.
        playback.button("关闭")->click();
        QCOMPARE(playback.closing.count(), 0);
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        playback.button("关闭")->click();
        QCOMPARE(playback.closing.count(), 1);
    }

    void aFailedSaveIsReportedAndKeepsTheRecording() {
        Playback playback({}, own_worker("--fake-worker=full"));
        QVERIFY(playback.open());
        playback.button("关闭声音")->click();
        playback.button("保存")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!playback.view.exporting(), 10000);
        auto *dialog = visible_dialog();
        QVERIFY(dialog);
        dialog->close();
        QCOMPARE(playback.finished.count(), 0);
        QCOMPARE(playback.failed.count(), 0);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.button("保存")->isEnabled());
    }

    void aVideoThatCannotBePlayedIsGivenUp() {
        Playback playback;
        QFile file(playback.file());
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("not a video") > 0);
        file.close();
        QVERIFY(!playback.open());
        QCOMPARE(playback.failed.count(), 1);
        QCOMPARE(playback.opened.count(), 0);
        QVERIFY(!playback.toolbar());
        // The file is not this one's to throw away.
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.bin.taken().isEmpty());
    }

    void aPlayerThatEndsTakesThePlaybackDown() {
        if (ON_MAC) QSKIP("The player has no process of its own on macOS");
        Playback refused({}, own_worker("--fake-worker=crash"));
        QVERIFY(!refused.open());
        QCOMPARE(refused.failed.count(), 1);
        QVERIFY(!refused.toolbar());
        Playback lost({}, own_worker("--fake-worker=lost"));
        QVERIFY(lost.open());
        QVERIFY(lost.toolbar());
        QVERIFY(QFile::remove(lost.file()));
        QTRY_COMPARE_WITH_TIMEOUT(lost.failed.count(), 1, 10000);
        QVERIFY(!lost.toolbar());
    }

    // The picture comes a moment after the mouse; the playhead must not wait for it or fall back to it.
    void aPlayerLostWhileSavingLeavesTheExportToFinish() {
        if (ON_MAC) QSKIP("The player has no process of its own on macOS");
        Playback playback({}, own_worker("--fake-worker=trips"));
        QVERIFY(playback.open());
        const auto signal_worker = [&](const char *name) { return QFile(playback.file() + name).open(QIODevice::WriteOnly); };
        QSignalSpy released(playback.view.findChild<VideoPlayer *>(), &VideoPlayer::released);
        emit playback.toolbar()->trim_changed(0, 1000);
        playback.button("保存")->click();
        QTRY_COMPARE_WITH_TIMEOUT(playback.files().size(), 2, 20000);
        QVERIFY(signal_worker(".fail"));
        QTRY_COMPARE_WITH_TIMEOUT(released.count(), 1, 20000);
        QVERIFY(playback.view.exporting());
        QVERIFY(playback.bin.taken().isEmpty());
        QVERIFY(signal_worker(".go"));
        QTRY_COMPARE_WITH_TIMEOUT(playback.finished.count(), 1, 20000);
        QFile saved(playback.file());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), QByteArray("half and half"));
    }

    void theDraggedPlayheadStaysUnderTheMouse() {
        RangeSlider slider;
        slider.resize(210, RangeSlider::BASE_HEIGHT);
        slider.set_range(1001);
        slider.set_trim(200, 800);
        QSignalSpy seeks(&slider, &RangeSlider::seek_requested);
        // The track runs from 10 to 200.
        const auto at = [](int index) { return QPoint(10 + index * 190 / 1000, RangeSlider::BASE_HEIGHT / 2); };
        const auto stands_at = [&slider](int index) { return qAbs(slider.playhead() - index) <= 5; };
        QTest::mousePress(&slider, Qt::LeftButton, {}, at(500));
        QVERIFY(stands_at(500));
        QCOMPARE(seeks.count(), 1);
        slider.set_playhead(300);
        QVERIFY(stands_at(500));
        QTest::mouseMove(&slider, at(600));
        QVERIFY(stands_at(600));
        QCOMPARE(seeks.count(), 2);
        QCOMPARE(seeks.last().first().toInt(), slider.playhead());
        // Not past what is cut off, and nothing to ask for there.
        QTest::mouseMove(&slider, at(950));
        QCOMPARE(slider.playhead(), 800);
        QTest::mouseMove(&slider, at(990));
        QCOMPARE(slider.playhead(), 800);
        QCOMPARE(seeks.count(), 3);
        QTest::mouseRelease(&slider, Qt::LeftButton, {}, at(990));
        slider.set_playhead(300);
        QCOMPARE(slider.playhead(), 300);
        // The handles do not hold it.
        QTest::mousePress(&slider, Qt::LeftButton, {}, at(200));
        QTest::mouseMove(&slider, at(250));
        slider.set_playhead(400);
        QCOMPARE(slider.playhead(), 400);
        QTest::mouseRelease(&slider, Qt::LeftButton, {}, at(250));
    }

    void whatFollowsWaitsForThePaint() {
        int ran = 0;
        QWidget widget;
        when_painted(widget, this, [&ran] { ++ran; });
        QTest::qWait(20);
        QCOMPARE(ran, 0);
        widget.show();
        QCOMPARE(ran, 0);
        QTRY_COMPARE(ran, 1);
        widget.update();
        QTest::qWait(50);
        QCOMPARE(ran, 1);
        // Nothing for one that is gone.
        auto *context = new QObject;
        when_painted(widget, context, [&ran] { ++ran; });
        delete context;
        widget.update();
        QTest::qWait(50);
        QCOMPARE(ran, 1);
    }

    // Every button in one row without a gap: as wide as its parts.
    void theToolbarIsAsWideAsItsButtons() {
        PlaybackToolbar video(PlaybackToolbar::Kind::Video), gif;
        for (auto *toolbar : {&video, &gif}) {
            toolbar->show();
            QCOMPARE(toolbar->height(), PlaybackToolbar::BASE_HEIGHT);
            auto buttons = toolbar->findChildren<QPushButton *>();
            const auto left = [toolbar](const QWidget *widget) { return widget->mapTo(toolbar, QPoint()).x(); };
            std::sort(buttons.begin(), buttons.end(), [&](auto *a, auto *b) { return left(a) < left(b); });
            for (int i = 3; i < buttons.size(); ++i) {
                const int gap = left(buttons[i]) - left(buttons[i - 1]) - buttons[i - 1]->width();
                QVERIFY2(gap >= 0 && gap <= 20, qPrintable(QString("%1: %2").arg(buttons[i]->toolTip()).arg(gap)));
            }
            QCOMPARE(left(buttons.last()) + buttons.last()->width() + 10, toolbar->width());
        }
        QVERIFY(gif.width() < video.width());
    }

    // The burst follows the pressed cursor, spreads for 80 ms once it is let go and gives way to the next click.
    void clicksAndWheelTurnsBecomeMarks() {
        const auto effects = click_effects({at(100, 40, 1), at(110, 40, 1), at(120, 45, 1), at(130, 45), at(150, 60, 2), at(160, 60), at(500, 70, 0, 1), at(550, 70, 0, 1), at(600, 80, 0, -1),
                                            at(900, 5, 1, 0, false), at(910, 5)});
        QStringList marks;
        for (const auto &mark : effects.marks) {
            const auto centre = mark.position + QPoint(effects.images[mark.image].width() / 2, effects.images[mark.image].height() / 2);
            marks << QString("%1-%2 #%3 %4,%5").arg(mark.start / 10000).arg(mark.end / 10000).arg(mark.image).arg(mark.image < 6 ? centre.x() : mark.position.x()).arg(centre.y());
        }
        QCOMPARE(marks, (QStringList{"100-120 #0 46,56", "120-140 #0 51,56", "140-150 #1 51,56", "150-190 #3 66,56", "190-230 #4 66,56", "230-270 #5 66,56",
                                     "500-550 #6 104,62", "550-600 #6 104,62", "600-750 #7 114,62"}));
        QCOMPARE(effects.images.size(), 8);
        for (const auto &image : effects.images) QVERIFY(!image.isNull());
        QVERIFY(click_effects({}).marks.empty());
    }

    // A video of a screen with twice the pixels: everything is twice as large in it, and as large as ever over the playback.
    void clicksFollowTheDensityOfTheVideo() {
        const std::vector<CursorSample> samples{at(100, 40, 1), at(150, 40), at(500, 70, 0, 1)};
        const auto plain = click_effects(samples), dense = click_effects(samples, 2);
        QCOMPARE(dense.marks.size(), plain.marks.size());
        for (size_t i = 0; i < plain.marks.size(); ++i) {
            const auto &a = plain.marks[i], &b = dense.marks[i];
            QCOMPARE(b.start, a.start);
            QCOMPARE(b.end, a.end);
            QCOMPARE(b.image, a.image);
            const auto centre = [](const PictureMarks &marks, const PictureMark &mark) { return QRect(mark.position, marks.images[mark.image].size()).center(); };
            const auto off = centre(dense, b) - centre(plain, a) * 2;
            QVERIFY2(off.manhattanLength() <= 4, qPrintable(QString("%1: %2,%3").arg(i).arg(off.x()).arg(off.y())));
            const double larger = static_cast<double>(dense.images[b.image].width()) / plain.images[a.image].width();
            QVERIFY2(larger > 1.75 && larger <= 2, qPrintable(QString::number(larger)));
        }
    }

    void theOverlayDrawsTheMarksOfTheMoment_data() {
        QTest::addColumn<double>("density");
        QTest::newRow("as recorded") << 1.0;
        QTest::newRow("twice as dense") << 2.0;
    }
    void theOverlayDrawsTheMarksOfTheMoment() {
        QFETCH(const double, density);
        const auto effects = click_effects({at(100, 40, 1), at(150, 40)}, density);
        MarkOverlay overlay(effects, density);
        overlay.resize(200, 120);
        overlay.show();
        const auto drawn = [&overlay] {
            const auto image = overlay.grab().toImage().convertToFormat(QImage::Format_ARGB32);
            const auto alpha = [&image](int x, int y) { return qAlpha(image.pixel(QPoint(x, y) * image.devicePixelRatio())); };
            return alpha(46, 56) > 100 && alpha(100, 56) == 0;
        };
        overlay.set_time(1'200'000);
        QVERIFY(!drawn());
        overlay.set_shown(true);
        QVERIFY(drawn());
        overlay.set_time(4'000'000);
        QVERIFY(!drawn());
        overlay.set_time(1'000'000);
        QVERIFY(drawn());
        overlay.set_shown(false);
        QVERIFY(!drawn());
    }

    // However long the recording, only clicks and what ends them are kept.
    void onlyClicksAreKeptOfAnMp4() {
        CursorTracker tracker;
        const auto times = [&tracker] {
            QList<int> kept;
            for (const auto &sample : tracker.samples()) kept << sample.elapsed_ms;
            return kept;
        };
        tracker.start({0, 0, 100, 100}, true);
        for (const auto &sample : {at(0, 1), at(10, 2), at(20, 3, 1), at(30, 4, 1), at(40, 5), at(50, 6), at(60, 7, 0, 1), at(70, 8), at(80, 9)}) tracker.add(sample);
        QCOMPARE(times(), (QList<int>{20, 30, 40, 60, 70}));
        tracker.shift(-15);
        QCOMPARE(times(), (QList<int>{5, 15, 25, 45, 55}));
        tracker.shift(7, 25);
        QCOMPARE(times(), (QList<int>{5, 15, 32, 52, 62}));
        tracker.start({0, 0, 100, 100});
        for (const auto &sample : {at(0, 1), at(10, 2)}) tracker.add(sample);
        QCOMPARE(times(), (QList<int>{0, 10}));
        tracker.stop();
    }

    void theClockFollowsWhatTheRecordingReports() {
        ReportedClock clock;
        clock.start();
        // Reports come late; one from ahead or from far behind is right.
        QCOMPARE(clock.report(0), 0);
        const int ahead = clock.report(5000);
        QVERIFY2(ahead > 4900 && ahead <= 5000, qPrintable(QString::number(ahead)));
        QVERIFY(clock.elapsed() >= 5000);
        QCOMPARE(clock.report(4950), 0);
        QVERIFY(clock.report(1000) <= -4000);
        QVERIFY2(clock.elapsed() < 1200, qPrintable(QString::number(clock.elapsed())));
        // A pause is reported exactly, though late: what was read before it stays right.
        clock.pause();
        QCOMPARE(clock.report(900), 0);
        QTest::qWait(30);
        QCOMPARE(clock.elapsed(), 900);
        // Going on is reported late as well; that concerns only the times read since.
        clock.resume();
        QCOMPARE(clock.since(), 900);
        const int resumed = clock.report(940);
        QVERIFY2(resumed > 20 && resumed <= 40, qPrintable(QString::number(resumed)));
        QCOMPARE(clock.since(), 900);
        QVERIFY(clock.elapsed() >= 940);
        QVERIFY(clock.report(100) < -800);
        QCOMPARE(clock.since(), 0);
        // The first report may come with the pause and show that the clock was behind.
        clock.start();
        clock.pause();
        const int behind = clock.report(400);
        QVERIFY2(behind > 350 && behind <= 400, qPrintable(QString::number(behind)));
        QCOMPARE(clock.elapsed(), 400);
    }

    void thePictureShowsInTheWindowAndFollowsItsSize() {
        if (QGuiApplication::platformName() == "offscreen") QSKIP("Composition needs a real window");
#ifndef Q_OS_WIN
        if (!permissions::allowed(permissions::Kind::ScreenRecording)) QSKIP("needs the Screen Recording permission");
#endif
        QWidget window(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        const auto area = QGuiApplication::primaryScreen()->availableGeometry();
        window.setGeometry(area.right() - 360, area.bottom() - 280, 346, 266);
        VideoSurface surface(&window);
        surface.setGeometry(10, 10, 326, 246);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        VideoPlayer player(nullptr, own_worker());
        QSignalSpy opened(&player, &VideoPlayer::opened), failed(&player, &VideoPlayer::failed);
        player.open(RECORDING, &surface);
        QTRY_VERIFY_WITH_TIMEOUT(opened.count() + failed.count() > 0, 20000);
        QCOMPARE(failed.count(), 0);
        const auto shown = [&] {
            const auto at = surface.mapToGlobal(QPoint());
#ifdef Q_OS_WIN
            return number_in(window.screen()->grabWindow(0, at.x() - window.screen()->geometry().x(), at.y() - window.screen()->geometry().y(), surface.width(), surface.height()).toImage());
#else
            return number_in(mac::capture_region(QRect(at, surface.size())));
#endif
        };
        QTRY_COMPARE_WITH_TIMEOUT(shown(), 0, 3000);
        player.seek(77 * SECOND / 30 + 1000);
        QTRY_COMPARE_WITH_TIMEOUT(shown(), 77, 3000);
        surface.resize(163, 123);
        QTRY_COMPARE_WITH_TIMEOUT(shown(), 77, 3000);
        player.close();
        QTRY_VERIFY_WITH_TIMEOUT(shown() != 77, 3000);
    }
};

// A program that is left while it throws a recording away.
int leave_while_discarding(int argc, char **argv) {
    QApplication app(argc, argv);
    const std::string bin = argv[2];
    static QSemaphore called;
    recycle_bin() = [bin](const QString &) -> bool {
        called.release();
        if (bin == "never") sleep_forever();
        QThread::msleep(400);
        if (bin == "breaks late") throw std::runtime_error("the recycle bin is broken");
        return false;
    };
    discard_recording(QString::fromLocal8Bit(argv[3]));
    called.acquire();
    // As the application does when it quits.
    background_tasks::wait_idle(0.2);
    return 0;
}

int main(int argc, char **argv) {
    const std::string first = argc > 1 ? argv[1] : "";
    // One that only fails at exporting plays as it should.
    const bool half_real = (first == "--fake-worker=full" || first == "--fake-worker=endless" || first == "--fake-worker=asked") && argc > 2 && std::string(argv[2]) == "play";
    if (first == "--leaves-while-discarding") return leave_while_discarding(argc, argv);
    if (first.starts_with("--fake-worker=") && !half_real) return fake_worker(first.substr(14), argc > 3 ? argv[3] : "");
    if (first == "--video-player-worker" || half_real) {
#ifdef Q_OS_WIN
        std::vector<std::string> args;
        int count = 0;
        if (LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
            for (int i = 2; i < count; ++i) args.push_back(QString::fromWCharArray(wide[i]).toStdString());
            LocalFree(wide);
        }
        return video::player_main(args);
#else
        return video::player_main({argv + 2, argv + argc});
#endif
    }
    // Qt's own file dialog can be driven from the test.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    VideoPlaybackTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "test_video_playback.moc"

// Playing and re-exporting a recorded MP4 through the real worker process: this
// executable is also the worker, as the application is.
#include "gif/_widgets.h"
#include "gif/click_effects.h"
#include "gif/cursor_tracker.h"
#include "gif/playback_toolbar.h"
#include "settings/tool_settings.h"
#include "gif/video_exporter.h"
#include "gif/video_playback.h"
#include "gif/video_player.h"
#include "gif/video_surface.h"
#include "gif/worker_link.h"
#include "video/player_worker.h"
#include "ui/toast.h"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <iostream>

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

// A worker that misbehaves as told.
int fake_worker(const std::string &how, const std::string &task) {
    if (how == "crash") return 3;
    if (how == "deaf") Sleep(INFINITE);
    if (how == "full") {
        std::cout << "{\"event\":\"error\",\"data\":{\"code\":\"disk_full\"}}\n" << std::flush;
        return 0;
    }
    // Plays until its file is gone, or exports without an end until told to stop.
    if (how == "lost") {
        std::cout << "{\"event\":\"ready\",\"data\":{\"width\":326,\"height\":246,\"duration\":30000000,\"audio\":false}}\n" << std::flush;
        while (QFile::exists(QString::fromStdString(task))) Sleep(20);
        return 3;
    }
    // Its player fails once <recording>.fail exists, its export completes once <recording>.go does.
    // Neither outlives the recording.
    const auto wait_for = [](const QString &recording, const char *name) {
        while (QFile::exists(recording) && !QFile::exists(recording + name)) Sleep(5);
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
        Sleep(50);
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

// A recording in a folder of its own, played back as the recording window does it.
struct Playback {
    explicit Playback(std::vector<CursorSample> clicks = {}, QStringList worker = own_worker(), RecordedKeys keys = {})
        : view({file(), 30, 1'000'000, false, std::move(clicks), std::move(keys)}, AREA, [this](QWidget *) { ++placed; }, nullptr, worker) {
        QFile::copy(RECORDING, file());
        QFile::setPermissions(file(), QFile::ReadOwner | QFile::WriteOwner);
        // Nothing goes into the recycle bin of whoever runs the tests.
        view.discard = [this](const QString &path) {
            discarded << path;
            return can_discard && QFile::rename(path, dir.filePath("discarded.mp4"));
        };
    }
    bool open() {
        view.open();
        return QTest::qWaitFor([this] { return opened.count() + failed.count() > 0; }, 20000) && !opened.isEmpty();
    }
    QString file() const { return QDir::toNativeSeparators(dir.filePath("clip.mp4")); }
    QStringList files() const { return QDir(dir.path()).entryList(QDir::Files); }
    PlaybackToolbar *toolbar() const { return view.playback_toolbar(); }
    QPushButton *button(const char *tip) const {
        for (auto *button : toolbar()->findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8(tip)) return button;
        return nullptr;
    }
    bool can_save() const { return button("保存")->isEnabled(); }
    void choose_keys(const char *text) const {
        QTest::mouseClick(button("按键显示"), Qt::LeftButton);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        for (auto *action : menu->actions())
            if (action->text() == QString::fromUtf8(text)) action->trigger();
        menu->close();
    }
    // The task that the file was saved for, by the worker which keeps that.
    QJsonObject saved_task() const {
        QFile saved(file());
        return saved.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(saved.readAll()).object() : QJsonObject();
    }
    static inline const QRect AREA{100, 100, 328, 248};
    QTemporaryDir dir;
    int placed = 0;
    bool can_discard = true;
    QStringList discarded;
    VideoPlayback view;
    QSignalSpy opened{&view, &VideoPlayback::opened}, failed{&view, &VideoPlayback::failed}, closing{&view, &VideoPlayback::close_requested};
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
        for (const auto &command : {own_worker("--fake-worker=crash"), QStringList{"no-such-program.exe"}}) {
            VideoPlayer player(nullptr, command);
            QSignalSpy failed(&player, &VideoPlayer::failed);
            player.open(RECORDING, nullptr);
            QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
            QCOMPARE(failed[0][0].toString(), "process_crashed");
        }
    }

    void closingEndsTheProcess() {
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
    // The toolbar starts out for the video as recorded; saving is offered only while something differs from it.
    void savingIsOfferedOnceSomethingWasChanged() {
        Playback playback({at(100, 40, 1), at(110, 40)});
        QVERIFY(playback.open());
        auto *toolbar = playback.toolbar();
        QVERIFY(toolbar && toolbar->isVisible());
        QCOMPARE(playback.placed, 1);
        const auto [start, end] = toolbar->get_trim_range();
        QCOMPARE(start, 0);
        QVERIFY2(qAbs(end - 3000) < 100, qPrintable(QString::number(end)));
        QVERIFY(!playback.can_save());
        QVERIFY(playback.button("关闭声音")->isEnabled());

        playback.button("关闭声音")->click();
        QVERIFY(playback.can_save());
        playback.button("打开声音")->click();
        QVERIFY(!playback.can_save());
        auto *clicks = playback.button("显示点击效果");
        QVERIFY(clicks->isEnabled() && !clicks->isChecked());
        clicks->click();
        QVERIFY(playback.can_save());
        clicks->click();
        QVERIFY(!playback.can_save());
        emit toolbar->trim_changed(500, end);
        QVERIFY(playback.can_save());
        emit toolbar->trim_changed(0, end);
        QVERIFY(!playback.can_save());
        // Saving without a change does nothing, however it is asked for.
        emit toolbar->save_requested();
        QVERIFY(!playback.view.exporting());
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

    // The new video takes the recording's name, and the recording goes where discard() puts it.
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
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 1, 30000);
        // It is gone again after a moment.
        QCOMPARE(visible_toast(), QString("Saved: clip.mp4"));
        QCOMPARE(playback.discarded, QStringList{playback.file()});
        QCOMPARE(playback.files(), (QStringList{"clip.mp4", "discarded.mp4"}));
        const auto length = length_of(playback.file());
        QVERIFY2(qAbs(length - SECOND) < SECOND / 10, qPrintable(QString::number(length)));
        QCOMPARE(QFileInfo(playback.dir.filePath("discarded.mp4")).size(), QFileInfo(RECORDING).size());
    }

    // The recording on disk is without its keys, so it is saved with them unless they are switched off.
    void aVideoWithKeysIsSavedWithThemOnClosing() {
        Playback playback({at(100, 40, 1), at(110, 40)}, own_worker("--fake-worker=asked"), COPIED);
        QVERIFY(playback.open());
        QVERIFY(playback.can_save());
        QVERIFY(playback.view.saves_on_close());
        playback.choose_keys("不显示按键");
        QVERIFY(!playback.can_save());
        QVERIFY(!playback.view.saves_on_close());
        playback.choose_keys("显示在下方");
        QVERIFY(playback.view.saves_on_close());
        // What was tried in the playback but not saved is dropped, as always.
        emit playback.toolbar()->trim_changed(1000, 2000);
        playback.button("关闭声音")->click();
        playback.button("显示点击效果")->click();
        playback.button("关闭")->click();
        QCOMPARE(playback.closing.count(), 1);
        // The window answers with this.
        playback.view.save_to_close();
        QVERIFY(playback.view.exporting());
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 2, 20000);
        QVERIFY(!playback.view.saves_on_close());
        QCOMPARE(playback.discarded, QStringList{playback.file()});
        const auto task = playback.saved_task();
        QCOMPARE(task["start"].toInteger(), 0);
        QVERIFY(qAbs(task["end"].toInteger() - 3 * SECOND) < SECOND / 10);
        QCOMPARE(task["rate"].toDouble(), 1.0);
        QVERIFY(task["audio"].toBool());
        const auto marks = task["marks"].toArray();
        QCOMPARE(marks[0][0].toInteger(), SECOND / 2);
        for (const auto mark : marks) QVERIFY(mark[4].toInt() > 150);
    }

    // Everything on the toolbar goes into a file saved by hand, and closing has nothing left to save.
    void savingByHandKeepsKeysAndClicks() {
        get_tool_settings_manager()->set_recording_keys_at_top(true);
        const auto restore = qScopeGuard([] { get_tool_settings_manager()->set_recording_keys_at_top(false); });
        Playback playback({at(100, 40, 1), at(110, 40)}, own_worker("--fake-worker=asked"), COPIED);
        QVERIFY(playback.open());
        playback.button("显示点击效果")->click();
        emit playback.toolbar()->trim_changed(0, 2000);
        playback.button("保存")->click();
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 1, 20000);
        QVERIFY(!playback.view.saves_on_close());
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

    // It is tried once: afterwards closing closes, with the recording as it was.
    void closingIsNotHeldUpByASaveThatDoesNotWork_data() {
        QTest::addColumn<QString>("worker");
        QTest::newRow("cancelled") << "--fake-worker=endless";
        QTest::newRow("failed") << "--fake-worker=full";
    }
    void closingIsNotHeldUpByASaveThatDoesNotWork() {
        QFETCH(const QString, worker);
        Playback playback({}, own_worker(qPrintable(worker)), COPIED);
        QVERIFY(playback.open());
        playback.view.save_to_close();
        if (worker.endsWith("endless")) playback.button("取消保存")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!playback.view.exporting(), 10000);
        if (auto *dialog = visible_dialog()) dialog->close();
        QCOMPARE(playback.closing.count(), 0);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.can_save());
        QVERIFY(!playback.view.saves_on_close());
        // Choosing them again asks for them again.
        playback.choose_keys("显示在下方");
        QVERIFY(playback.view.saves_on_close());
    }

    void theWholeVideoIsSavedWithItsKeys() {
        Playback playback({}, own_worker(), COPIED);
        QVERIFY(playback.open());
        playback.view.save_to_close();
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 1, 30000);
        QCOMPARE(playback.files(), (QStringList{"clip.mp4", "discarded.mp4"}));
        const auto length = length_of(playback.file());
        QVERIFY2(qAbs(length - 3 * SECOND) < SECOND / 10, qPrintable(QString::number(length)));
    }

    // Nothing is lost where the recording cannot be taken away, as on a drive without a recycle bin.
    void aRecordingThatCannotBeDiscardedStays() {
        Playback playback;
        playback.can_discard = false;
        QVERIFY(playback.open());
        playback.button("关闭声音")->click();
        playback.button("复制到剪贴板")->click();
        QVERIFY(playback.view.exporting());
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 1, 30000);
        QCOMPARE(playback.files(), (QStringList{"clip.mp4", "clip_1.mp4"}));
        QCOMPARE(QFileInfo(playback.file()).size(), QFileInfo(RECORDING).size());
        const auto urls = QApplication::clipboard()->mimeData()->urls();
        QCOMPARE(urls.size(), 1);
        QCOMPARE(QFileInfo(urls.first().toLocalFile()).fileName(), QString("clip_1.mp4"));
    }

    void anUnchangedVideoIsCopiedAsItIs() {
        Playback playback;
        QVERIFY(playback.open());
        playback.button("复制到剪贴板")->click();
        QCOMPARE(playback.closing.count(), 1);
        QVERIFY(!playback.view.exporting());
        QCOMPARE(QFileInfo(QApplication::clipboard()->mimeData()->urls().value(0).toLocalFile()), QFileInfo(playback.file()));
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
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
        QCOMPARE(playback.closing.count(), closing ? 1 : 0);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.discarded.isEmpty());
        if (closing) return;
        QVERIFY(playback.can_save());
        QVERIFY(playback.button("播放")->isEnabled());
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
        QCOMPARE(playback.closing.count(), 0);
        QCOMPARE(playback.failed.count(), 0);
        QCOMPARE(playback.files(), QStringList{"clip.mp4"});
        QVERIFY(playback.can_save());
    }

    void aPlayerThatEndsTakesThePlaybackDown() {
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
        QVERIFY(playback.discarded.isEmpty());
        QVERIFY(signal_worker(".go"));
        QTRY_COMPARE_WITH_TIMEOUT(playback.closing.count(), 1, 20000);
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

    void theOverlayDrawsTheMarksOfTheMoment() {
        const auto effects = click_effects({at(100, 40, 1), at(150, 40)});
        MarkOverlay overlay(effects);
        overlay.resize(200, 120);
        overlay.show();
        const auto drawn = [&overlay] {
            const auto image = overlay.grab().toImage().convertToFormat(QImage::Format_ARGB32);
            return qAlpha(image.pixel(46, 56)) > 100;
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
        if (QGuiApplication::platformName() != "windows") QSKIP("Composition needs a real window");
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
            return number_in(window.screen()->grabWindow(0, at.x() - window.screen()->geometry().x(), at.y() - window.screen()->geometry().y(), surface.width(), surface.height()).toImage());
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

int main(int argc, char **argv) {
    const std::string first = argc > 1 ? argv[1] : "";
    // One that only fails at exporting plays as it should.
    const bool half_real = (first == "--fake-worker=full" || first == "--fake-worker=endless" || first == "--fake-worker=asked") && argc > 2 && std::string(argv[2]) == "play";
    if (first.starts_with("--fake-worker=") && !half_real) return fake_worker(first.substr(14), argc > 3 ? argv[3] : "");
    if (first == "--video-player-worker" || half_real) {
        std::vector<std::string> args;
        int count = 0;
        if (LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
            for (int i = 2; i < count; ++i) args.push_back(QString::fromWCharArray(wide[i]).toStdString());
            LocalFree(wide);
        }
        return video::player_main(args);
    }
    QApplication app(argc, argv);
    VideoPlaybackTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "test_video_playback.moc"

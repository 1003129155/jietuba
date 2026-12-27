#include "core/constants.h"
#include "core/native.h"
#include "core/ui_scale.h"
#include "gif/composer.h"
#include "gif/cursor_overlay.h"
#include "gif/frame_recorder.h"
#include "gif/gifrecorder.h"
#include "gif/gif_playback.h"
#include "gif/playback_engine.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "gif/record_window.h"
#include "gif/recording_settings.h"
#include "gif/video_recorder.h"
#include "gif/video_settings.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/toast.h"
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QImageReader>
#include <QLabel>
#include <QTest>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <mutex>
#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#undef near
#endif

using namespace jietuba;

namespace {
constexpr int W = 16;
constexpr int H = 12;
const QList<QColor> COLORS = {QColor(220, 30, 30), QColor(30, 200, 40), QColor(40, 60, 210)};
const QList<int> ELAPSED = {0, 125, 250};

std::shared_ptr<gifrecorder::FrameStore> solid_store() {
    auto store = std::make_shared<gifrecorder::FrameStore>(W, H, 8);
    for (int i = 0; i < COLORS.size(); ++i) {
        QByteArray rgb;
        for (int p = 0; p < W * H; ++p) rgb.append(static_cast<char>(COLORS[i].red())).append(static_cast<char>(COLORS[i].green())).append(static_cast<char>(COLORS[i].blue()));
        char error[256] = {};
        if (jb_frame_store_push_rgb(store->handle(), reinterpret_cast<const uint8_t *>(rgb.constData()), static_cast<size_t>(rgb.size()),
                                    static_cast<uint32_t>(ELAPSED[i]), error, sizeof error) != 1)
            qFatal("push_rgb: %s", error);
    }
    return store;
}

bool near(const QColor &a, const QColor &b) {
    return std::abs(a.red() - b.red()) <= 8 && std::abs(a.green() - b.green()) <= 8 && std::abs(a.blue() - b.blue()) <= 8;
}

// The disk under the recordings of a test, which can hang or fail.
struct Disk {
    std::mutex mutex;
    std::condition_variable changed;
    bool stuck = false, broken = false;
    // Reads and writes held up right now, all there were, writes let through, and how many more will fail.
    int held = 0, asked = 0, written = 0, failing = 0;

    static Disk &get() {
        static Disk disk;
        return disk;
    }
    static bool before(bool writing) {
        auto &disk = get();
        std::unique_lock lock(disk.mutex);
        ++disk.held;
        ++disk.asked;
        disk.changed.wait(lock, [&disk] { return !disk.stuck; });
        --disk.held;
        if (disk.broken || disk.failing > 0) {
            disk.failing = std::max(0, disk.failing - 1);
            return false;
        }
        if (writing) ++disk.written;
        return true;
    }
    void set(bool is_stuck, bool is_broken = false, int failures = 0) {
        const std::scoped_lock lock(mutex);
        stuck = is_stuck;
        broken = is_broken;
        failing = failures;
        changed.notify_all();
    }
    template <class Value>
    Value read(Value Disk::*value) {
        const std::scoped_lock lock(mutex);
        return this->*value;
    }
};

// Grey frames, each a shade of its own, 10 ms apart. The first ones stay in memory, the others go to the disk.
constexpr int SPILLED = 24;
int shade(int frame) { return frame * 10; }

void push_shade(gifrecorder::FrameStore &store, int frame) {
    const QByteArray rgb(W * H * 3, static_cast<char>(shade(frame)));
    jb_frame_store_push_rgb(store.handle(), reinterpret_cast<const uint8_t *>(rgb.constData()), static_cast<size_t>(rgb.size()), static_cast<uint32_t>(frame * 10), nullptr, 0);
}

std::shared_ptr<gifrecorder::FrameStore> spilled_store(quint64 max_backlog = 1 << 30, quint64 keep_free = 0) {
    {
        auto &disk = Disk::get();
        const std::scoped_lock lock(disk.mutex);
        disk.asked = disk.written = 0;
    }
    auto store = std::make_shared<gifrecorder::FrameStore>(jb_frame_store_new_for_test(W, H, 100, 2000, max_backlog, keep_free, Disk::before));
    for (int i = 0; i < SPILLED; ++i) push_shade(*store, i);
    return store;
}

// Until all but the last frame can only come from the disk.
bool wait_until_written() {
    int before = -1;
    return QTest::qWaitFor([&before] {
        const int now = Disk::get().read(&Disk::written);
        return std::exchange(before, now) == now && now >= SPILLED - 5;
    }, 5000);
}

QStringList temporary_files() { return QDir(QDir::tempPath()).entryList({QString("jietuba-gif-%1-*").arg(QCoreApplication::applicationPid())}, QDir::Files); }
// How many of them a recording in use has: its file keeps a name only on Windows.
#ifdef Q_OS_WIN
constexpr int NAMED_FILES = 1;
#else
constexpr int NAMED_FILES = 0;
#endif

// The longest this thread went without coming back to its events.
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

struct Playback {
    explicit Playback(std::shared_ptr<gifrecorder::FrameStore> store) {
        recorder.load_for_test(std::move(store));
        view = new GifPlayback(QRect(100, 100, W + 2, H + 2), &recorder, [](QWidget *) {});
        view->start_playback();
        QObject::connect(view->engine(), &PlaybackEngine::frame_ready, view, [this](const QImage &image, int frame) {
            shown << frame;
            slider << view->engine()->current_index();
            right = right && std::abs(image.pixelColor(4, 4).red() - shade(frame)) <= 3;
        });
    }
    ~Playback() { delete view; }
    PlaybackToolbar *toolbar() const { return view->playback_toolbar(); }
    QPushButton *button(const char *tip) const {
        for (auto *button : toolbar()->findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8(tip)) return button;
        return nullptr;
    }
    FrameRecorder recorder;
    QPointer<GifPlayback> view;
    // The frames shown since the start, where the slider was then, and whether each had its own picture.
    QList<int> shown, slider;
    bool right = true;
};

#ifdef Q_OS_WIN
// What this process holds of the system.
struct Open {
    int handles = 0, threads = 0;
};
Open open_now() {
    Open open;
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    open.handles = static_cast<int>(handles);
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 thread{};
    thread.dwSize = sizeof thread;
    for (BOOL more = Thread32First(all, &thread); more; more = Thread32Next(all, &thread)) open.threads += thread.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(all);
    return open;
}
#endif

std::pair<QImage, int> wait_for_frame(QSignalSpy &spy) {
    if (spy.isEmpty() && !spy.wait(3000)) return {QImage(), -1};
    const auto args = spy.takeFirst();
    return {args.at(0).value<QImage>(), args.at(1).toInt()};
}
}

class GifPlaybackTests : public QObject {
    Q_OBJECT
    // The settings manager keeps the settings it is given first.
    QTemporaryDir settings_dir_;
    QSettings settings_{settings_dir_.filePath("settings.ini"), QSettings::IniFormat};
    ToolSettingsManager *const config_ = get_tool_settings_manager(&settings_);
private slots:
    // A GIF is saved as the recording location says: straight to the folder, named in a message as the window closes, or
    // to the file asked for. A folder that cannot be written to asks as well.
    void savingFollowsTheRecordingLocation() {
        QTemporaryDir dir;
        auto *config = config_;
        config->set_screenshot_save_path(dir.filePath("shots"));
        QString asked_in;
        const auto save = [&](const QString &answer) {
            asked_in.clear();
            FrameRecorder recorder;
            recorder.load_for_test(solid_store());
            GifPlayback playback(QRect(100, 100, W + 2, H + 2), &recorder, [](QWidget *) {});
            playback.start_playback();
            QSignalSpy closed(&playback, &PlaybackController::finished);
            QTimer picker;
            QObject::connect(&picker, &QTimer::timeout, &picker, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                auto *edit = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
                if (!edit || !dialog->isVisible()) return;
                picker.stop();
                asked_in = dialog->directory().absolutePath();
                if (answer.isEmpty()) return dialog->reject();
                dialog->setDirectory(QFileInfo(answer).absolutePath());
                edit->setText(QFileInfo(answer).fileName());
                static_cast<QDialog *>(dialog)->accept();
            });
            picker.start(20);
            emit playback.playback_toolbar()->save_requested();
            const bool saved = playback.exporting() && (!closed.isEmpty() || closed.wait(10000));
            playback.teardown();
            return saved;
        };
        const auto gifs = [&dir](const QString &folder) { return QDir(dir.filePath(folder)).entryList({"*.gif"}, QDir::Files); };

        QVERIFY(save({}));
        QVERIFY(asked_in.isEmpty());
        QCOMPARE(gifs("shots").size(), 1);
        const QString name = gifs("shots").first();
        QVERIFY2(QRegularExpression("^jietuba_gif_\\d{8}_\\d{6}\\.gif$").match(name).hasMatch(), qPrintable(name));
        QCOMPARE(QImageReader(dir.filePath("shots/" + name)).imageCount(), 3);
        bool told = false;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *toast = qobject_cast<Toast *>(widget)) told |= toast->isVisible() && toast->label->text().startsWith("Saved: jietuba_gif");
        QVERIFY(told);

        config->set_recording_save_location("ask");
        QVERIFY(QDir().mkpath(dir.filePath("picked")));
        QVERIFY(!save({}));
        QCOMPARE(asked_in, dir.filePath("shots"));
        QVERIFY(save(dir.filePath("picked/mine.gif")));
        QCOMPARE(gifs("picked"), QStringList{"mine.gif"});
        // Asked again, it starts where the last one went.
        QVERIFY(!save({}));
        QCOMPARE(asked_in, dir.filePath("picked"));

        config->set_recording_save_location("custom");
        config->set_recording_save_path(dir.filePath("picked/mine.gif"));
        QVERIFY(!save({}));
        QCOMPARE(asked_in, dir.filePath("picked"));
        QCOMPARE(gifs("shots").size(), 1);
    }

    // Saved and copied as what it was recorded for, with nothing to pick afterwards; a name typed with the other suffix is
    // that format.
    void aRecordingIsSavedInTheFormatItWasMadeFor() {
        using gifrecorder::AnimationFormat;
        QTemporaryDir dir;
        config_->set_screenshot_save_path(dir.path());
        config_->set_recording_save_location("screenshot");
        const auto restore = qScopeGuard([this] { config_->set_recording_save_location("screenshot"); });
        QString suggested;
        const auto finish = [&](AnimationFormat format, bool copied, const QString &typed) {
            FrameRecorder recorder;
            recorder.load_for_test(solid_store());
            GifPlayback playback(QRect(100, 100, W + 2, H + 2), &recorder, [](QWidget *) {});
            playback.start_playback(true, format);
            auto *toolbar = playback.playback_toolbar();
            for (const auto *button : toolbar->findChildren<QPushButton *>())
                if (button->text() == "GIF" || button->text() == "WebP") return false;
            QTimer picker;
            QObject::connect(&picker, &QTimer::timeout, &picker, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                auto *edit = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
                if (!edit || !dialog->isVisible()) return;
                picker.stop();
                suggested = edit->text();
                edit->setText(typed);
                static_cast<QDialog *>(dialog)->accept();
            });
            picker.start(20);
            QSignalSpy closed(&playback, &PlaybackController::finished);
            if (copied) emit toolbar->copy_requested();
            else emit toolbar->save_requested();
            const bool done = !closed.isEmpty() || closed.wait(10000);
            playback.teardown();
            return done;
        };
        const auto files = [&dir](const char *filter) { return QDir(dir.path()).entryInfoList({filter}, QDir::Files); };

        QVERIFY(finish(AnimationFormat::Gif, false, {}));
        QCOMPARE(files("*.gif").size(), 1);
        QCOMPARE(files("*.webp").size(), 0);
        QVERIFY(finish(AnimationFormat::WebP, false, {}));
        QCOMPARE(files("*.webp").size(), 1);
        QVERIFY(finish(AnimationFormat::WebP, true, {}));
        QCOMPARE(files("*.webp").size(), 2);
        QCOMPARE(files("*.gif").size(), 1);
        QVERIFY(QApplication::clipboard()->mimeData()->hasFormat("image/webp"));

        // An empty folder: the dialog asks before it replaces a file saved in the same second.
        config_->set_screenshot_save_path(dir.filePath("asked"));
        config_->set_recording_save_location("ask");
        QVERIFY(finish(AnimationFormat::WebP, false, "typed.gif"));
        QVERIFY2(suggested.endsWith(".webp"), qPrintable(suggested));
        QCOMPARE(QImageReader(dir.filePath("asked/typed.gif")).format(), "gif");

        QImageReader reader(files("jietuba*.webp").first().filePath());
        QCOMPARE(reader.format(), "webp");
        QCOMPARE(reader.imageCount(), 3);
        QCOMPARE(reader.loopCount(), -1);
        for (const auto &colour : COLORS) {
            const auto frame = reader.read();
            QCOMPARE(frame.size(), QSize(W, H));
            QCOMPARE(reader.nextImageDelay(), 125);
            QVERIFY2(near(frame.pixelColor(2, 2), colour), qPrintable(frame.pixelColor(2, 2).name()));
        }
    }

    // Only what changed is written, so every picture is made of parts of several frames.
    void anAnimatedWebpShowsTheRecordedPictures() {
        constexpr int width = 150, height = 90, count = 20;
        gifrecorder::FrameStore store(width, height, 10, 90);
        for (int i = 0; i < count; ++i) {
            QImage picture(width, height, QImage::Format_RGB888);
            picture.fill(QColor(245, 245, 245));
            QPainter painter(&picture);
            for (int y = 6; y < height; y += 14) painter.fillRect(8, y, 100, 3, QColor(40, 40, 60));
            painter.fillRect(10 + i * 6, 5 + i * 3, 21, 17, QColor(200, 70, 40));
            painter.fillRect(130, 60, 12, 12, QColor(60, 120, 200 - i * 8));
            painter.end();
            QByteArray rgb;
            for (int y = 0; y < height; ++y) rgb.append(reinterpret_cast<const char *>(picture.constScanLine(y)), width * 3);
            QCOMPARE(jb_frame_store_push_rgb(store.handle(), reinterpret_cast<const uint8_t *>(rgb.constData()), size_t(rgb.size()), uint32_t(i * 100), nullptr, 0), 1);
        }
        QTemporaryDir dir;
        const QString path = dir.filePath("moving.webp");
        store.export_animation(gifrecorder::AnimationFormat::WebP, path);
        QImageReader reader(path);
        QCOMPARE(reader.imageCount(), count);
        for (int i = 0; i < count; ++i) {
            const auto shown = reader.read().convertToFormat(QImage::Format_RGB888);
            QCOMPARE(shown.size(), QSize(width, height));
            const auto stored = store.get_frame_rgb(i);
            // By 8 x 8 blocks: a part left over from an older frame would stand out in one of them.
            for (int top = 0; top + 8 <= height; top += 8)
                for (int left = 0; left + 8 <= width; left += 8) {
                    int difference = 0;
                    for (int y = top; y < top + 8; ++y)
                        for (int x = left * 3; x < (left + 8) * 3; ++x) difference += std::abs(shown.constScanLine(y)[x] - uchar(stored[(y * width) * 3 + x]));
                    QVERIFY2(difference < 8 * 8 * 3 * 22, qPrintable(QString("frame %1 at %2,%3: %4").arg(i).arg(left).arg(top).arg(difference / 192.0)));
                }
        }
    }

    // Playback and the exported file start from the recording's cursor switch; changing it there is for this GIF only.
    void theCursorIsShownAsItWasRecorded_data() {
        QTest::addColumn<bool>("recorded");
        QTest::addColumn<bool>("toggled");
        QTest::newRow("recorded") << true << false;
        QTest::newRow("left out") << false << false;
        QTest::newRow("recorded, then hidden") << true << true;
        QTest::newRow("left out, then shown") << false << true;
    }
    void theCursorIsShownAsItWasRecorded() {
        QFETCH(const bool, recorded);
        QFETCH(const bool, toggled);
        const bool shown = recorded != toggled;
        QTemporaryDir dir;
        config_->set_screenshot_save_path(dir.path());
        config_->set_recording_save_location("screenshot");
        config_->set_video_record_cursor(recorded);
        const auto restore = qScopeGuard([this] { config_->set_video_record_cursor(true); });
        FrameRecorder recorder;
        recorder.load_for_test(solid_store());
        for (auto &frame : recorder.frames()) frame.cursor = CursorSnapshot{2, 2};
        GifPlayback playback(QRect(100, 100, W + 2, H + 2), &recorder, [](QWidget *) {});
        playback.start_playback(recorded);
        QPushButton *button = nullptr;
        for (auto *candidate : playback.playback_toolbar()->findChildren<QPushButton *>())
            if (candidate->toolTip() == QString::fromUtf8("显示鼠标光标")) button = candidate;
        QVERIFY(button);
        QCOMPARE(button->isChecked(), recorded);
        QCOMPARE(playback.cursor_overlay()->is_cursor_visible(), recorded);
        if (toggled) button->click();
        QCOMPARE(playback.cursor_overlay()->is_cursor_visible(), shown);
        QCOMPARE(config_->get_video_record_cursor(), recorded);

        QSignalSpy closed(&playback, &PlaybackController::finished);
        emit playback.playback_toolbar()->save_requested();
        QVERIFY(!closed.isEmpty() || closed.wait(10000));
        playback.teardown();
        const auto files = QDir(dir.path()).entryInfoList({"*.gif"}, QDir::Files);
        QCOMPARE(files.size(), 1);
        QImageReader reader(files.first().filePath());
        for (const auto &colour : COLORS) {
            const auto frame = reader.read();
            QCOMPARE(frame.size(), QSize(W, H));
            int other = 0;
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) other += !near(frame.pixelColor(x, y), colour);
            QCOMPARE(other > 0, shown);
        }
    }

    void compositionReturnsBeforeCompletionAndSurvivesAClosedReceiver() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("frames.gif");
        ComposeOptions options;
        options.store = solid_store();
        options.frame_end = 2;
        options.path = path;
        QPointer<ComposerProgressDialog> dialog = new ComposerProgressDialog;
        QSignalSpy completed(dialog, &ComposerProgressDialog::composed);
        bool stale_callback = false;
        {
            QObject receiver;
            connect(dialog, &ComposerProgressDialog::composed, &receiver, [&] { stale_callback = true; });
            dialog->start(std::move(options), QPoint(100, 100));
            QCOMPARE(completed.size(), 0);
        }
        QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 10000);
        QTRY_VERIFY(!dialog);
        QVERIFY(!stale_callback);
        QImageReader saved(path);
        QVERIFY(saved.canRead());
        QCOMPARE(saved.imageCount(), 3);
    }

    void playbackShowsEveryFrameAtTheDisplaySize() {
        auto store = solid_store();
        PlaybackEngine engine;
        engine.load(store);
        engine.set_display_size(8, 6);
        QSignalSpy shown(&engine, &PlaybackEngine::frame_ready);
        QSignalSpy finished(&engine, &PlaybackEngine::playback_finished);
        engine.play();
        for (int i = 0; i < COLORS.size(); ++i) {
            const auto [image, index] = wait_for_frame(shown);
            QCOMPARE(index, i);
            QCOMPARE(image.size(), QSize(8, 6));
            QVERIFY2(near(image.pixelColor(4, 3), COLORS[i]), qPrintable(image.pixelColor(4, 3).name()));
        }
        QVERIFY(finished.count() == 1 || finished.wait(3000));
    }

    // The recording has to stop, and everything up to then can be played and saved.
    void aFailingDiskKeepsWhatWasRecorded() {
        const auto free = qScopeGuard([] { Disk::get().set(false); });
        Disk::get().set(false, true);
        const auto store = spilled_store(5000);
        QTRY_VERIFY(store->trouble() != gifrecorder::StoreTrouble::None);
        QString reason;
        // It may have been too slow before it failed.
        const auto trouble = store->trouble(&reason);
        QVERIFY(trouble == gifrecorder::StoreTrouble::WriteFailed || trouble == gifrecorder::StoreTrouble::DiskTooSlow);
        QVERIFY(!reason.isEmpty());
        Playback playback(store);
        playback.button("播放")->click();
        QSignalSpy finished(playback.view->engine(), &PlaybackEngine::playback_finished);
        QVERIFY(finished.wait(5000));
        QVERIFY(playback.right && playback.shown.contains(SPILLED - 1));
        QTemporaryDir dir;
        store->export_animation(gifrecorder::AnimationFormat::Gif, dir.filePath("all.gif"));
        QCOMPARE(QImageReader(dir.filePath("all.gif")).imageCount(), SPILLED);
    }

    // The recording stops by itself, is there to be played, and a message names the reason.
    void aDiskInTroubleEndsTheRecording_data() {
        using gifrecorder::StoreTrouble;
        QTest::addColumn<StoreTrouble>("trouble");
        QTest::addColumn<QString>("message");
#ifdef Q_OS_WIN
        QTest::newRow("full") << StoreTrouble::DiskFull << "存放临时文件的磁盘空间不足，已录好的部分都还在。";
#endif
        QTest::newRow("failing") << StoreTrouble::WriteFailed << "临时文件写不进磁盘，已录好的部分都还在。";
        QTest::newRow("slow") << StoreTrouble::DiskTooSlow << "磁盘写入太慢，跟不上录制，已录好的部分都还在。";
    }
    void aDiskInTroubleEndsTheRecording() {
        using gifrecorder::StoreTrouble;
        QFETCH(const StoreTrouble, trouble);
        QFETCH(const QString, message);
        const auto free = qScopeGuard([] { Disk::get().set(false); });
        config_->set_app_setting("recording_delay", 0);
        QPointer window = new GifRecordWindow(QRect(0, 0, 400, 300));
        const auto close = qScopeGuard([&window] { if (window) window->close_all(); });
        const auto shown = [](auto *kind) {
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *found = qobject_cast<decltype(kind)>(widget); found && found->isVisible()) return found;
            return decltype(kind){};
        };
        emit shown(static_cast<RecordToolbar *>(nullptr))->record_clicked();
        auto *recorder = window->findChild<FrameRecorder *>();
        if (!QTest::qWaitFor([recorder] { return recorder->state() == RecordState::RECORDING; })) QSKIP("No screen to record here.");

        Disk::get().set(trouble == StoreTrouble::DiskTooSlow, trouble == StoreTrouble::WriteFailed);
        auto store = spilled_store(30000, trouble == StoreTrouble::DiskFull ? std::numeric_limits<quint64>::max() : 0);
        QTRY_VERIFY(Disk::get().read(&Disk::asked) >= 1);
        recorder->load_for_test(store);
        QTest::qWait(100);
        // What waits for the disk still fits in memory.
        QVERIFY(recorder->state() == RecordState::RECORDING && store->trouble() == StoreTrouble::None);
        int frames = SPILLED;
        while (store->trouble() == StoreTrouble::None && frames < 200) push_shade(*store, frames++);
        QCOMPARE(store->trouble(), trouble);

        QTRY_VERIFY(shown(static_cast<PlaybackToolbar *>(nullptr)));
        QCOMPARE(recorder->state(), RecordState::STOPPED);
        QCOMPARE(window->findChild<GifPlayback *>()->engine()->frame_count(), frames);
        const auto *dialog = shown(static_cast<StandardDialog *>(nullptr));
        QVERIFY(dialog);
        QCOMPARE(dialog->title_label->text(), "录制已自动停止");
        QCOMPARE(dialog->label->text(), message);
        window->close_all();
        QTRY_VERIFY(!window);
        Disk::get().set(false);
        store.reset();
        QTRY_COMPARE(temporary_files(), QStringList());
    }

#ifdef Q_OS_WIN
    // Whatever becomes of a recording, nothing it opened stays: what is held after 5 rounds is all there is after 20.
    void nothingStaysOpen_data() {
        QTest::addColumn<QString>("way");
        for (const char *way : {"saved", "left while the disk hangs", "left while saving", "never written"}) QTest::newRow(way) << way;
    }
    void nothingStaysOpen() {
        QFETCH(const QString, way);
        const auto free = qScopeGuard([] { Disk::get().set(false); });
        QTemporaryDir dir;
        config_->set_screenshot_save_path(dir.path());
        config_->set_recording_save_location("screenshot");
        const auto round = [&] {
            Disk::get().set(false, way == "never written");
            auto store = spilled_store(5000);
            if (way == "never written") QTRY_VERIFY(store->trouble() != gifrecorder::StoreTrouble::None);
            else QVERIFY(wait_until_written());
            Playback playback(std::move(store));
            Disk::get().set(way.startsWith("left"), way == "never written");
            if (way != "left while saving") playback.button("播放")->click();
            emit playback.toolbar()->seek_requested(SPILLED - 2);
            QTRY_VERIFY(way.startsWith("left") ? Disk::get().read(&Disk::held) >= 1 : !playback.shown.isEmpty());
            if (way == "saved" || way == "left while saving") {
                QSignalSpy closed(playback.view, &PlaybackController::finished);
                emit playback.toolbar()->save_requested();
                if (way == "left while saving") playback.view->close_after_export();
                Disk::get().set(false);
                QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 10000);
            }
            playback.view->teardown();
        };
        for (int i = 0; i < 5 && !QTest::currentTestFailed(); ++i) round();
        Disk::get().set(false);
        QTest::qWait(300);
        const auto before = open_now();
        for (int i = 0; i < 15 && !QTest::currentTestFailed(); ++i) round();
        Disk::get().set(false);
        // The system starts and ends a few threads of its own.
        const auto more = [&before](const Open &now) { return std::max(now.handles - before.handles, now.threads - before.threads); };
        if (!QTest::qWaitFor([&more] { return more(open_now()) < 8; }))
            QFAIL(qPrintable(QString("%1 handles and %2 threads, %3 and %4 before").arg(open_now().handles).arg(open_now().threads).arg(before.handles).arg(before.threads)));
        QTRY_COMPARE(temporary_files(), QStringList());
    }
#endif

    void eachFrameGetsTheMouseOfItsOwnMoment() {
        const auto at = [](int elapsed_ms, int x, int press = 0, int scroll = 0) { return CursorSample{elapsed_ms, CursorSnapshot{x, 0, press, true, scroll}}; };
        // Between 100 and 400 frames were left out: the click and the wheel turn in there go to the frame at 400.
        const auto cursors = cursors_at({0, 100, 400, 500}, {at(5, 1), at(50, 2), at(100, 3), at(200, 4, 1), at(300, 5, 0, -1), at(390, 6), at(450, 7)});
        QCOMPARE(cursors.size(), size_t{4});
        const auto check = [&](size_t frame, int x, int press, int scroll) {
            QVERIFY(cursors[frame]);
            QCOMPARE(cursors[frame]->x, x);
            QCOMPARE(cursors[frame]->press, press);
            QCOMPARE(cursors[frame]->scroll, scroll);
        };
        check(0, 1, 0, 0);
        check(1, 3, 0, 0);
        check(2, 6, 1, -1);
        check(3, 7, 0, 0);
        for (const auto &cursor : cursors_at({0, 100}, {})) QVERIFY(!cursor);
    }

#ifdef Q_OS_WIN
    // A worker that only writes down its arguments.
    void theRecorderIsStartedWithTheBitrateOfTheQuality() {
        QTemporaryDir dir;
        QFile script(dir.filePath("worker.cmd"));
        QVERIFY(script.open(QIODevice::WriteOnly));
        script.write("@echo %*> \"%~dp0arguments.txt\"\r\n");
        script.close();
        VideoRecorder recorder(nullptr, {"C:/Windows/System32/cmd.exe", "/c", QDir::toNativeSeparators(script.fileName())});
        QSignalSpy finished(&recorder, &VideoRecorder::finished);
        RecordingOptions options;
        options.quality = VideoQuality::Highest;
        QVERIFY(recorder.start(QRect(0, 0, 1922, 1082), dir.filePath("a.mp4"), options));
        QVERIFY(finished.wait(10000));
        QFile arguments(dir.filePath("arguments.txt"));
        QVERIFY(arguments.open(QIODevice::ReadOnly));
        const QString text = QString::fromLocal8Bit(arguments.readAll());
        QVERIFY2(text.contains("--width 1920 --height 1080 ") && text.contains("--bitrate 16000000 "), qPrintable(text));
    }
#endif

    // Settings saved before there were quality levels hold a bitrate alone: the old default becomes the middle level, another stays.
    void anOlderBitrateIsKept() {
        config_->set_video_record_quality("");
        config_->set_video_record_bitrate(4000000);
        QVERIFY(RecordingOptions::from_config(config_).quality == VideoQuality::High);
        config_->set_video_record_bitrate(12000000);
        auto options = RecordingOptions::from_config(config_);
        QVERIFY(options.quality == VideoQuality::Custom);
        QCOMPARE(options.bitrate_for(QSize(640, 480)), 12000000);
        options.quality = VideoQuality::Standard;
        options.save_to_config(config_);
        QVERIFY(RecordingOptions::from_config(config_).quality == VideoQuality::Standard);
        RecordingOptions().save_to_config(config_);
    }

    // The number dialog is a window of its own: it follows the window scale and not the toolbar's.
    void theNumberDialogFollowsTheWindowScale() {
        config_->set_recording_format("mp4");
        const auto size = [this](int window_scale, int panel_scale) {
            get_dialog_scale().set_percent(window_scale);
            get_ui_scale().set_percent(panel_scale);
            RecordToolbar toolbar;
            toolbar.show();
            for (auto *button : toolbar.findChildren<QPushButton *>())
                if (button->toolTip() == QString::fromUtf8("画质")) button->click();
            auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!popup) return QSize();
            popup->actions().last()->trigger();
            popup->close();
            auto *dialog = toolbar.findChild<StandardDialog *>();
            if (!dialog) return QSize();
            // The size it asks for: the offscreen screen is too small to give it all.
            const QSize result(dialog->sizeHint().width(), dialog->findChild<QDoubleSpinBox *>()->height());
            dialog->reject();
            return result;
        };
        const QSize normal = size(100, 100);
        QVERIFY(normal.isValid());
        QCOMPARE(size(100, 150), normal);
        const QSize large = size(150, 100);
        QVERIFY2(large.width() >= normal.width() * 1.4 && large.height() >= normal.height() * 1.4,
                 qPrintable(QString("%1x%2 from %3x%4").arg(large.width()).arg(large.height()).arg(normal.width()).arg(normal.height())));
        get_dialog_scale().set_percent(100);
        config_->set_recording_format("gif");
    }

    // The buttons keep their places however narrow the screen is, here with the toolbar at twice its size.
    void theRecordingToolbarIsNotSqueezedOnANarrowScreen() {
        get_ui_scale().set_percent(200);
        for (const char *format : {"gif", "mp4"}) {
            config_->set_recording_format(format);
            RecordToolbar toolbar;
            toolbar.show();
            int last_right = 0;
            auto buttons = toolbar.findChildren<QPushButton *>();
            buttons.removeIf([](const QPushButton *button) { return !button->isVisible(); });
            QVERIFY(buttons.size() > 10);
            std::sort(buttons.begin(), buttons.end(), [](const QPushButton *a, const QPushButton *b) { return a->x() < b->x(); });
            for (const auto *button : buttons) {
                QVERIFY2(button->x() >= last_right, qPrintable(QString("%1: %2 starts at %3, before %4").arg(format, button->toolTip()).arg(button->x()).arg(last_right)));
                last_right = button->geometry().right() + 1;
            }
            QVERIFY2(last_right <= toolbar.width(), qPrintable(QString("%1: %2 of %3").arg(format).arg(last_right).arg(toolbar.width())));
        }
        get_ui_scale().set_percent(100);
    }
};

QTEST_MAIN(GifPlaybackTests)
#include "test_gif_playback.moc"

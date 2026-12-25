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
#include <QTest>
#include <algorithm>
#include <cstdlib>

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

std::vector<FrameData> solid_frames() {
    std::vector<FrameData> frames;
    for (const int elapsed : ELAPSED) frames.push_back(FrameData{elapsed, W, H, {}, std::nullopt});
    return frames;
}

// Frames of one colour captured at these times.
std::pair<std::shared_ptr<gifrecorder::FrameStore>, std::vector<FrameData>> frames_captured_at(const std::vector<int> &times) {
    auto store = std::make_shared<gifrecorder::FrameStore>(W, H, 60);
    std::vector<FrameData> frames;
    const QByteArray rgb(W * H * 3, '\x50');
    for (const int time : times) {
        char error[256] = {};
        if (jb_frame_store_push_rgb(store->handle(), reinterpret_cast<const uint8_t *>(rgb.constData()), static_cast<size_t>(rgb.size()),
                                    static_cast<uint32_t>(time), error, sizeof error) != 1)
            qFatal("push_rgb: %s", error);
        frames.push_back(FrameData{time, W, H, {}, std::nullopt});
    }
    return {store, frames};
}

bool near(const QColor &a, const QColor &b) {
    return std::abs(a.red() - b.red()) <= 8 && std::abs(a.green() - b.green()) <= 8 && std::abs(a.blue() - b.blue()) <= 8;
}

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
            QSignalSpy closed(&playback, &PlaybackController::close_requested);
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
            QSignalSpy closed(&playback, &PlaybackController::close_requested);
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

        QSignalSpy closed(&playback, &PlaybackController::close_requested);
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

    void theDecoderHandsOverEachFrameWithItsPixelsAndTime_data() {
        QTest::addColumn<int>("display_w");
        QTest::addColumn<int>("display_h");
        QTest::addColumn<bool>("blocking");
        QTest::newRow("original size") << 0 << 0 << true;
        QTest::newRow("scaled") << 8 << 6 << true;
        QTest::newRow("scaled, without waiting") << 8 << 6 << false;
    }

    void theDecoderHandsOverEachFrameWithItsPixelsAndTime() {
        QFETCH(int, display_w);
        QFETCH(int, display_h);
        QFETCH(bool, blocking);
        const auto store = solid_store();
        const auto decoder = store->start_decoder(display_w, display_h, 2);
        const int w = display_w ? display_w : W, h = display_h ? display_h : H;
        for (int i = 0; i < COLORS.size(); ++i) {
            std::optional<std::pair<QByteArray, int>> frame;
            if (blocking) {
                frame = decoder->next_frame();
            } else {
                QTest::qWaitFor([&] { return (frame = decoder->try_next_frame()).has_value(); }, 3000);
            }
            QVERIFY(frame);
            QCOMPARE(frame->first.size(), static_cast<qsizetype>(w) * h * 3);
            QCOMPARE(frame->first, store->get_frame_rgb(i, display_w, display_h));
            QCOMPARE(frame->second, ELAPSED[i]);
        }
        if (blocking) QVERIFY(!decoder->next_frame());
        else QVERIFY(QTest::qWaitFor([&] { return decoder->is_finished(); }, 3000) && !decoder->try_next_frame());
    }

    void playbackShowsEveryFrameAtTheDisplaySize() {
        auto store = solid_store();
        auto frames = solid_frames();
        PlaybackEngine engine;
        engine.load(&frames, store);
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

    // Frames left out while recording leave a longer gap, not a faster playback.
    void playbackTakesAsLongAsTheRecording_data() {
        QTest::addColumn<double>("speed");
        QTest::addColumn<int>("expected");
        QTest::newRow("normal") << 1.0 << 600;
        QTest::newRow("double speed") << 2.0 << 300;
    }

    void playbackTakesAsLongAsTheRecording() {
        QFETCH(double, speed);
        QFETCH(int, expected);
        auto [store, frames] = frames_captured_at({0, 40, 400, 440, 600});
        PlaybackEngine engine;
        engine.load(&frames, store);
        engine.set_display_size(W, H);
        engine.set_speed(speed);
        QElapsedTimer clock;
        QList<qint64> shown;
        connect(&engine, &PlaybackEngine::frame_ready, this, [&](const QImage &, int) {
            if (shown.isEmpty()) clock.start();
            shown.append(clock.elapsed());
        });
        QSignalSpy finished(&engine, &PlaybackEngine::playback_finished);
        engine.play();
        QVERIFY(finished.wait(5000));
        QVERIFY2(shown.last() >= expected - 5 && shown.last() < expected + 200, qPrintable(QString::number(shown.last())));
    }

    // A preview that cannot keep up leaves frames out instead of falling behind.
    void playbackLeavesFramesOutWhenDrawingIsSlow() {
        std::vector<int> times;
        for (int i = 0; i < 60; ++i) times.push_back(i * 10);
        auto [store, frames] = frames_captured_at(times);
        PlaybackEngine engine;
        engine.load(&frames, store);
        engine.set_display_size(W, H);
        QElapsedTimer clock;
        QList<int> shown;
        connect(&engine, &PlaybackEngine::frame_ready, this, [&](const QImage &, int index) {
            if (shown.isEmpty()) clock.start();
            shown.append(index);
            QTest::qSleep(30);
        });
        QSignalSpy finished(&engine, &PlaybackEngine::playback_finished);
        engine.play();
        QVERIFY(finished.wait(5000));
        // Every frame drawn would take 1800 ms.
        QVERIFY2(clock.elapsed() < 1200, qPrintable(QString::number(clock.elapsed())));
        QCOMPARE(shown.first(), 0);
        QCOMPARE(shown.last(), 59);
        QVERIFY2(shown.size() >= 12 && shown.size() < 45, qPrintable(QString::number(shown.size())));
        QVERIFY(std::is_sorted(shown.begin(), shown.end()));
    }

    void pausingFromAFrameSignalHoldsAndSeekingShowsTheFrameAtOnce() {
        auto [store, frames] = frames_captured_at({0, 20, 5000, 5020, 5040});
        PlaybackEngine engine;
        engine.load(&frames, store);
        engine.set_display_size(W, H);
        QSignalSpy shown(&engine, &PlaybackEngine::frame_ready);
        const auto pause = connect(&engine, &PlaybackEngine::frame_changed, &engine, &PlaybackEngine::pause);
        engine.play();
        QCOMPARE(wait_for_frame(shown).second, 0);
        QTest::qWait(100);
        QVERIFY(shown.isEmpty());
        disconnect(pause);
        engine.play();
        QCOMPARE(engine.state(), PlayState::PLAYING);
        while (shown.size() < 1) QVERIFY(shown.wait(1000));
        // Five seconds before the next frame is due, the seek does not wait for it.
        shown.clear();
        QSignalSpy finished(&engine, &PlaybackEngine::playback_finished);
        engine.seek(3);
        QVERIFY(finished.wait(1500));
        QCOMPARE(shown.first().at(1).toInt(), 3);
    }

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

    void resizingWhilePausedKeepsTheFramesWhole() {
        auto store = solid_store();
        auto frames = solid_frames();
        PlaybackEngine engine;
        engine.load(&frames, store);
        engine.set_display_size(W, H);
        QSignalSpy shown(&engine, &PlaybackEngine::frame_ready);
        engine.play();
        QCOMPARE(wait_for_frame(shown).first.size(), QSize(W, H));
        engine.pause();
        shown.clear();
        engine.set_display_size(8, 6);
        engine.play();
        const auto [image, index] = wait_for_frame(shown);
        QVERIFY(index > 0);
        QCOMPARE(image.size(), QSize(W, H));
        QVERIFY2(near(image.pixelColor(W - 1, H - 1), COLORS[index]), qPrintable(image.pixelColor(W - 1, H - 1).name()));
    }

    void theQualityLevelsFollowTheSizeAndTheFrameRate() {
        RecordingOptions options;
        options.bitrate = 6500000;
        struct Case {
            VideoQuality quality;
            QSize size;
            int fps;
            double megabits;
        };
        const QSize full_hd(1920, 1080), uhd(3840, 2160), small(800, 500);
        for (const auto &c : {Case{VideoQuality::High, full_hd, 30, 8}, Case{VideoQuality::Standard, full_hd, 30, 4}, Case{VideoQuality::Highest, full_hd, 30, 16},
                              Case{VideoQuality::High, full_hd, 60, 12}, Case{VideoQuality::High, uhd, 30, 32}, Case{VideoQuality::Highest, uhd, 60, 50},
                              Case{VideoQuality::High, small, 30, 4}, Case{VideoQuality::Standard, small, 1, 2}, Case{VideoQuality::Highest, small, 30, 8},
                              Case{VideoQuality::Custom, uhd, 60, 6.5}}) {
            options.quality = c.quality;
            options.fps = c.fps;
            const double megabits = options.bitrate_for(c.size) / 1e6;
            QVERIFY2(std::abs(megabits - c.megabits) < 0.01, qPrintable(QString("%1x%2 at %3: %4, not %5").arg(c.size.width()).arg(c.size.height()).arg(c.fps).arg(megabits).arg(c.megabits)));
        }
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

    // The quality menu tells how large a minute gets for the area being recorded; a bitrate of one's own joins the levels.
    void theQualityMenuShowsTheSizeOfAMinute() {
        config_->set_recording_format("mp4");
        RecordingOptions().save_to_config(config_);
        RecordToolbar toolbar;
        toolbar.show();
        QPushButton *quality = nullptr;
        for (auto *button : toolbar.findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8("画质")) quality = button;
        QVERIFY(quality && quality->isVisible());
        // The entries as "text|detail", the chosen one starred; picked is triggered.
        const auto menu = [quality](const QString &picked = {}) {
            quality->click();
            auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QStringList entries;
            if (!popup) return entries;
            QAction *chosen = nullptr;
            for (auto *action : popup->actions()) {
                entries << (action->isChecked() ? "*" : "") + action->text().replace('\t', '|');
                if (!picked.isEmpty() && action->text().startsWith(picked)) chosen = action;
            }
            if (chosen) chosen->trigger();
            popup->close();
            return entries;
        };
        const auto texts = [](std::initializer_list<const char *> entries) {
            QStringList list;
            for (const char *entry : entries) list << QString::fromUtf8(entry);
            return list;
        };
        // One pixel on each side is the frame around the area.
        toolbar.set_record_rect(QRect(0, 0, 1922, 1082));
        QCOMPARE(menu(), texts({"标准画质|30 MB/分", "*高画质|60 MB/分", "最高画质|120 MB/分", "自定义码率…"}));
        toolbar.set_record_rect(QRect(0, 0, 3842, 2162));
        QCOMPARE(menu(QString::fromUtf8("标准画质")), texts({"标准画质|120 MB/分", "*高画质|240 MB/分", "最高画质|375 MB/分", "自定义码率…"}));
        QCOMPARE(quality->text(), QString::fromUtf8("标准画质"));
        QCOMPARE(config_->get_video_record_quality(), QString("standard"));

        // The dialog starts at the bitrate in use, without needless decimals.
        const auto ask = [&] {
            menu(QString::fromUtf8("自定义码率…"));
            for (auto *dialog : toolbar.findChildren<StandardDialog *>())
                if (dialog->isVisible()) return dialog;
            return static_cast<StandardDialog *>(nullptr);
        };
        auto *dialog = ask();
        QVERIFY(dialog);
        QCOMPARE(dialog->findChild<QDoubleSpinBox *>()->text(), QString("16 Mbps"));
        dialog->reject();
        QCOMPARE(quality->text(), QString::fromUtf8("标准画质"));
        dialog = ask();
        QVERIFY(dialog);
        dialog->findChild<QDoubleSpinBox *>()->setValue(6.5);
        QTest::keyClick(dialog->findChild<QDoubleSpinBox *>(), Qt::Key_Return);
        QVERIFY(!dialog->isVisible());
        QCOMPARE(quality->text(), QString("6.5 Mbps"));
        QCOMPARE(menu(), texts({"标准画质|120 MB/分", "高画质|240 MB/分", "最高画质|375 MB/分", "*6.5 Mbps|49 MB/分", "自定义码率…"}));

        // The settings window owns hardware encoding: the toolbar follows it and never writes it back.
        config_->set_video_record_hardware(false);
        menu(QString::fromUtf8("高画质"));
        QVERIFY(!config_->get_video_record_hardware());
        QVERIFY(!toolbar.settings().video().hardware);
        config_->set_video_record_hardware(true);
        config_->set_recording_format("gif");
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

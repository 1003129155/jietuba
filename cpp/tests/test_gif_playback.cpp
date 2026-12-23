#include "core/native.h"
#include "gif/composer.h"
#include "gif/frame_recorder.h"
#include "gif/gifrecorder.h"
#include "gif/playback_controller.h"
#include "gif/playback_engine.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "settings/tool_settings.h"
#include "ui/toast.h"
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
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
            RecordToolbar toolbar;
            PlaybackController playback;
            playback.set_context(QRect(100, 100, W + 2, H + 2), &recorder, &toolbar, [](QWidget *) {});
            playback.start_playback(recorder.frames());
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
        std::vector<FrameData> frames(static_cast<size_t>(COLORS.size()), FrameData{0, W, H, {}, std::nullopt});
        PlaybackEngine engine;
        engine.load(&frames, 30, store);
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

    void resizingWhilePausedKeepsTheFramesWhole() {
        auto store = solid_store();
        std::vector<FrameData> frames(static_cast<size_t>(COLORS.size()), FrameData{0, W, H, {}, std::nullopt});
        PlaybackEngine engine;
        engine.load(&frames, 30, store);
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

    // The buttons keep their places however narrow the screen is, here with the toolbar at twice its size.
    void theRecordingToolbarIsNotSqueezedOnANarrowScreen() {
        config_->set_ui_scale_percent(200);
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
        config_->set_ui_scale_percent(100);
    }
};

QTEST_MAIN(GifPlaybackTests)
#include "test_gif_playback.moc"

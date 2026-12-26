#include "gif/record_toolbar.h"
#include "gif/recording_session.h"
#include "gif/recording_settings.h"
#include "settings/tool_settings.h"
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <stdexcept>

using namespace jietuba;
Q_DECLARE_METATYPE(jietuba::RecordingPhase)

namespace {
const QRect AREA(10, 20, 300, 200);

// Records what it is asked for and answers when the test says so.
class FakeBackend : public RecordingBackend {
public:
    explicit FakeBackend(bool file) : file_(file) {}
    bool needs_file() const override { return file_; }
    void prepare() override { ++prepared; }
    std::shared_future<void> release() override {
        ++released;
        capture = {};
        if (gives_back) capture.set_value();
        return capture.get_future().share();
    }
    void start(const QRect &area, const RecordingSettings &settings, const QString &file) override {
        starts << QString("%1x%2 %3 fps %4").arg(area.width()).arg(area.height()).arg(settings.fps()).arg(file).trimmed();
        busy = true;
    }
    void pause(bool paused) override { pauses << paused; }
    void stop() override { ++stops; }
    bool must_finish() const override { return file_ && busy; }
    void finish() {
        busy = false;
        emit finished();
    }
    void fail(const QString &message) {
        busy = false;
        emit failed(message);
    }
    std::promise<void> capture;
    bool gives_back = true;
    bool busy = false;
    int prepared = 0, released = 0, stops = 0;
    QStringList starts;
    QList<bool> pauses;
private:
    bool file_;
};

struct Fixture {
    FakeBackend *gif = new FakeBackend(false);
    FakeBackend *mp4 = new FakeBackend(true);
    RecordingSession session{gif, mp4};
    QSignalSpy files{&session, &RecordingSession::file_needed};
    QSignalSpy failures{&session, &RecordingSession::failed};
    QSignalSpy closed{&session, &RecordingSession::closed};
    Fixture() { session.set_area(AREA); }
    RecordingPhase phase() const { return session.status().phase; }
};
}

class RecordingSessionTests : public QObject {
    Q_OBJECT
    // The settings manager keeps the settings it is given first.
    QTemporaryDir settings_dir_;
    QSettings settings_{settings_dir_.filePath("settings.ini"), QSettings::IniFormat};
    ToolSettingsManager *const config_ = get_tool_settings_manager(&settings_);
private slots:
    void init() {
        config_->set_recording_format("gif");
        config_->set_recording_delay(0);
        config_->set_gif_fps(24);
        RecordingOptions().save_to_config(config_);
    }

    // The saved format decides whose frame rate counts; values no longer offered fall back.
    void theSettingsFollowTheSavedOnes() {
        config_->set_recording_delay(5);
        {
            RecordingSettings settings;
            QVERIFY(!settings.is_mp4());
            QCOMPARE(settings.fps(), 24);
            QCOMPARE(settings.start_delay(), 5);
        }
        config_->set_recording_format("mp4");
        config_->set_video_record_fps(48);
        config_->set_recording_delay(7);
        config_->set_gif_fps(17);
        RecordingSettings settings;
        QVERIFY(settings.is_mp4());
        QCOMPARE(settings.fps(), 48);
        QCOMPARE(settings.start_delay(), 0);
        // Each format keeps a rate of its own, and a change is saved at once.
        settings.set_fps(37);
        QCOMPARE(config_->get_video_record_fps(), 37);
        settings.set_format(RecordingFormat::Gif);
        QCOMPARE(config_->get_recording_format(), QString("gif"));
        QCOMPARE(settings.fps(), 5);
        settings.set_fps(10);
        QCOMPARE(config_->get_gif_fps(), 10);
        QCOMPARE(config_->get_video_record_fps(), 37);
        // A WebP is recorded like a GIF.
        settings.set_format(RecordingFormat::WebP);
        QCOMPARE(config_->get_recording_format(), QString("webp"));
        QVERIFY(!settings.is_mp4());
        QCOMPARE(settings.fps(), 10);
        QCOMPARE(RecordingSettings().format(), RecordingFormat::WebP);
        config_->set_recording_format("avi");
        QCOMPARE(RecordingSettings().format(), RecordingFormat::Gif);
        // The settings window owns hardware encoding.
        config_->set_video_record_hardware(false);
        QVERIFY(!settings.video().hardware);
        config_->set_video_record_hardware(true);
        QVERIFY(settings.video().hardware);
    }

    void aGifIsRecordedPausedAndRecordedAgain() {
        Fixture f;
        QCOMPARE(f.gif->prepared, 1);
        QVERIFY(!f.session.area_locked());
        f.session.toggle();
        QCOMPARE(f.gif->starts, QStringList{"300x200 24 fps"});
        QCOMPARE(f.phase(), RecordingPhase::Preparing);
        QVERIFY(f.session.area_locked());
        QVERIFY(!f.session.making_file());
        // The button does nothing until the recorder answers.
        f.session.toggle();
        QCOMPARE(f.gif->starts.size(), 1);
        QCOMPARE(f.gif->stops, 0);
        emit f.gif->started();
        QCOMPARE(f.phase(), RecordingPhase::Recording);

        f.session.toggle_pause();
        QCOMPARE(f.phase(), RecordingPhase::Recording);
        QVERIFY(f.session.status().switching);
        f.session.toggle_pause();
        QCOMPARE(f.gif->pauses, QList<bool>{true});
        emit f.gif->paused_changed(true);
        QCOMPARE(f.phase(), RecordingPhase::Paused);
        QVERIFY(!f.session.status().switching);
        f.session.toggle_pause();
        emit f.gif->paused_changed(false);
        QCOMPARE(f.gif->pauses, (QList<bool>{true, false}));
        QCOMPARE(f.phase(), RecordingPhase::Recording);

        f.session.toggle();
        f.session.toggle();
        f.session.toggle_pause();
        QCOMPARE(f.phase(), RecordingPhase::Stopping);
        QCOMPARE(f.gif->stops, 1);
        QCOMPARE(f.gif->pauses.size(), 2);
        f.gif->finish();
        QCOMPARE(f.phase(), RecordingPhase::Finished);
        QCOMPARE(f.session.status().file, QString());
        QVERIFY(!f.session.area_locked());
        // The result stays until another recording is asked for.
        f.session.toggle();
        QCOMPARE(f.phase(), RecordingPhase::Finished);
        QCOMPARE(f.gif->prepared, 1);
        f.session.reset();
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QCOMPARE(f.gif->prepared, 2);
        QCOMPARE(f.failures.size(), 0);
    }

    void theCountdownRunsOutOrIsCancelled() {
        config_->set_recording_delay(1);
        Fixture f;
        f.session.toggle();
        QCOMPARE(f.phase(), RecordingPhase::Countdown);
        QCOMPARE(f.session.status().countdown, 1);
        QVERIFY(f.session.area_locked());
        f.session.toggle();
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QTest::qWait(1200);
        QCOMPARE(f.gif->starts.size(), 0);
        f.session.toggle();
        QTRY_COMPARE_WITH_TIMEOUT(f.gif->starts.size(), 1, 3000);
        QCOMPARE(f.phase(), RecordingPhase::Preparing);
    }

    void theLimitStopsOnce() {
        Fixture f;
        f.session.toggle();
        emit f.gif->started();
        emit f.gif->limit_reached();
        emit f.gif->limit_reached();
        QCOMPARE(f.phase(), RecordingPhase::Stopping);
        QCOMPARE(f.gif->stops, 1);
    }

    // An MP4 asks for its file, then waits for the capture session GIF had prepared.
    void anMp4StartsOnceItHasAFileAndTheCapture() {
        Fixture f;
        f.gif->gives_back = false;
        f.session.settings().set_format(RecordingFormat::Mp4);
        QCOMPARE(f.gif->released, 1);
        f.session.toggle();
        QCOMPARE(f.files.size(), 1);
        QVERIFY(f.session.making_file());
        f.session.cancel();
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QVERIFY(!f.session.making_file());

        f.session.toggle();
        f.session.set_file("clip.mp4");
        f.session.set_file("other.mp4");
        // The file is settled: only the countdown can still be cancelled.
        f.session.cancel();
        QTest::qWait(80);
        QCOMPARE(f.phase(), RecordingPhase::Preparing);
        QCOMPARE(f.mp4->starts.size(), 0);
        QCOMPARE(f.gif->released, 1);
        f.gif->capture.set_value();
        QTRY_COMPARE(f.mp4->starts, QStringList{"300x200 30 fps clip.mp4"});
        emit f.mp4->started();
        QVERIFY(f.session.making_file());
        f.session.toggle();
        f.mp4->finish();
        QCOMPARE(f.phase(), RecordingPhase::Finished);
        QCOMPARE(f.session.status().file, QString("clip.mp4"));
        QVERIFY(!f.session.making_file());
        f.session.reset();
        QCOMPARE(f.session.status().file, QString());
        // Closing now must not throw the finished recording away.
        QCOMPARE(f.session.file(), QString());
    }

    void aCaptureThatDoesNotComeBackIsReported() {
        config_->set_recording_format("mp4");
        Fixture f;
        QCOMPARE(f.gif->prepared, 0);
        f.gif->gives_back = false;
        f.session.release_timeout = 60;
        f.session.toggle();
        f.session.set_file("clip.mp4");
        QTRY_COMPARE(f.failures.size(), 1);
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QCOMPARE(f.mp4->starts.size(), 0);
        // Released with an error.
        f.session.toggle();
        f.session.set_file("clip.mp4");
        f.gif->capture.set_exception(std::make_exception_ptr(std::runtime_error("lost")));
        QTRY_COMPARE(f.failures.size(), 2);
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        // The next attempt asks for it again.
        f.gif->gives_back = true;
        f.session.toggle();
        f.session.set_file("clip.mp4");
        QCOMPARE(f.mp4->starts.size(), 1);
    }

    // Back to GIF, which prepares only after the session it gave away has come back.
    void changingTheFormatBackWaitsForTheCapture() {
        Fixture f;
        f.gif->gives_back = false;
        f.session.settings().set_format(RecordingFormat::Mp4);
        f.session.settings().set_format(RecordingFormat::Gif);
        QVERIFY(f.session.status().waiting);
        QVERIFY(!f.session.area_locked());
        f.session.toggle();
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QCOMPARE(f.gif->prepared, 1);
        f.gif->capture.set_value();
        QTRY_VERIFY(!f.session.status().waiting);
        QCOMPARE(f.gif->prepared, 2);
        f.session.toggle();
        QCOMPARE(f.gif->starts.size(), 1);
    }

    void changingBetweenGifAndWebpKeepsTheCapture() {
        Fixture f;
        f.session.settings().set_format(RecordingFormat::WebP);
        QCOMPARE(f.gif->prepared, 1);
        QCOMPARE(f.gif->released, 0);
        QVERIFY(!f.session.status().waiting);
        f.session.toggle();
        QCOMPARE(f.gif->starts.size(), 1);
        QCOMPARE(f.files.size(), 0);
    }

    void aFailureReturnsToTheStart_data() {
        QTest::addColumn<RecordingPhase>("phase");
        QTest::newRow("starting") << RecordingPhase::Preparing;
        QTest::newRow("recording") << RecordingPhase::Recording;
        QTest::newRow("paused") << RecordingPhase::Paused;
        QTest::newRow("saving") << RecordingPhase::Stopping;
    }
    void aFailureReturnsToTheStart() {
        QFETCH(const RecordingPhase, phase);
        config_->set_recording_format("mp4");
        Fixture f;
        f.session.toggle();
        f.session.set_file("clip.mp4");
        if (phase != RecordingPhase::Preparing) emit f.mp4->started();
        if (phase == RecordingPhase::Paused) {
            f.session.toggle_pause();
            emit f.mp4->paused_changed(true);
        }
        if (phase == RecordingPhase::Stopping) f.session.toggle();
        QCOMPARE(f.phase(), phase);
        f.mp4->fail("disk full");
        QCOMPARE(f.phase(), RecordingPhase::Idle);
        QCOMPARE(f.failures.value(0).value(0).toString(), QString("disk full"));
        f.session.toggle();
        QCOMPARE(f.phase(), RecordingPhase::Preparing);
        QCOMPARE(f.files.size(), 2);
    }

    void closingDropsWhatHasNoFileYet() {
        config_->set_recording_delay(1);
        config_->set_recording_format("mp4");
        Fixture f;
        f.session.toggle();
        f.session.set_file("clip.mp4");
        QCOMPARE(f.phase(), RecordingPhase::Countdown);
        QVERIFY(f.session.close());
        QVERIFY(!f.session.making_file());
        QTest::qWait(1200);
        QCOMPARE(f.mp4->starts.size(), 0);
        QCOMPARE(f.closed.size(), 0);
    }

    // A GIF closes at once, even while its thread is stopping; what that thread reports later reaches nobody.
    void closingAGifDoesNotWait() {
        Fixture f;
        f.session.toggle();
        emit f.gif->started();
        f.session.toggle();
        QSignalSpy changes(&f.session, &RecordingSession::status_changed);
        QVERIFY(f.session.close());
        QCOMPARE(f.gif->released, 1);
        f.gif->finish();
        QCOMPARE(changes.size(), 0);
    }

    void closingAnMp4WaitsForTheFile_data() {
        QTest::addColumn<bool>("recording");
        QTest::addColumn<bool>("fails");
        QTest::newRow("recording") << true << false;
        QTest::newRow("starting") << false << false;
        QTest::newRow("the file fails") << true << true;
    }
    void closingAnMp4WaitsForTheFile() {
        QFETCH(const bool, recording);
        QFETCH(const bool, fails);
        config_->set_recording_format("mp4");
        Fixture f;
        f.session.toggle();
        f.session.set_file("clip.mp4");
        if (recording) emit f.mp4->started();
        QVERIFY(!f.session.close());
        QVERIFY(!f.session.close());
        QCOMPARE(f.session.file(), QString("clip.mp4"));
        QCOMPARE(f.phase(), RecordingPhase::Stopping);
        QCOMPARE(f.mp4->stops, 1);
        QCOMPARE(f.closed.size(), 0);
        if (fails) f.mp4->fail("disk full");
        else f.mp4->finish();
        QCOMPARE(f.closed.size(), 1);
        QCOMPARE(f.failures.size(), 0);
        QVERIFY(f.session.close());
    }

    // What the toolbar offers at each stage.
    void theToolbarShowsEachStage_data() {
        QTest::addColumn<QString>("format");
        QTest::addColumn<RecordingPhase>("phase");
        QTest::addColumn<bool>("switching");
        QTest::addColumn<QString>("record");
        QTest::addColumn<QString>("pause");
        QTest::addColumn<QString>("time");
        QTest::addColumn<bool>("editable");
        const auto text = [](const char *utf8) { return QString::fromUtf8(utf8); };
        // A dash in front marks a button that does not work.
        QTest::newRow("idle") << "gif" << RecordingPhase::Idle << false << text("开始录制") << text("-暂停录制") << "00:00" << true;
        QTest::newRow("preparing") << "mp4" << RecordingPhase::Preparing << false << text("-停止录制") << text("-暂停录制") << text("正在准备…") << false;
        QTest::newRow("countdown") << "gif" << RecordingPhase::Countdown << false << text("停止录制") << text("-暂停录制") << text("倒计时 3") << false;
        QTest::newRow("recording") << "gif" << RecordingPhase::Recording << false << text("停止录制") << text("暂停录制") << "01:05" << false;
        QTest::newRow("pausing") << "mp4" << RecordingPhase::Recording << true << text("停止录制") << text("-暂停录制") << text("正在暂停…") << false;
        QTest::newRow("paused") << "gif" << RecordingPhase::Paused << false << text("停止录制") << text("恢复录制") << "01:05" << false;
        QTest::newRow("resuming") << "mp4" << RecordingPhase::Paused << true << text("停止录制") << text("-恢复录制") << text("正在恢复…") << false;
        QTest::newRow("stopping a GIF") << "gif" << RecordingPhase::Stopping << false << text("-停止录制") << text("-暂停录制") << "01:05" << false;
        QTest::newRow("saving an MP4") << "mp4" << RecordingPhase::Stopping << false << text("-停止录制") << text("-暂停录制") << text("正在保存…") << false;
    }
    void theToolbarShowsEachStage() {
        QFETCH(const QString, format);
        QFETCH(const RecordingPhase, phase);
        QFETCH(const bool, switching);
        QFETCH(const QString, record);
        QFETCH(const QString, pause);
        QFETCH(const QString, time);
        QFETCH(const bool, editable);
        config_->set_recording_format(format);
        RecordToolbar toolbar;
        toolbar.show();
        const auto button = [&toolbar](std::initializer_list<const char *> tips) -> QPushButton * {
            for (auto *candidate : toolbar.findChildren<QPushButton *>())
                for (const char *tip : tips)
                    if (candidate->toolTip().startsWith(QString::fromUtf8(tip))) return candidate;
            return nullptr;
        };
        auto *record_button = button({"开始录制"}), *pause_button = button({"暂停录制"}), *time_button = button({"录制延迟"});
        QVERIFY(record_button && pause_button && time_button);
        const auto described = [](const QPushButton *widget) { return (widget->isEnabled() ? "" : "-") + widget->toolTip(); };

        RecordingStatus status;
        if (phase != RecordingPhase::Idle) {
            status.phase = RecordingPhase::Recording;
            toolbar.show_session(status);
            QCOMPARE(time_button->text(), QString("00:00"));
            toolbar.set_elapsed(65.4);
        }
        status.phase = phase;
        status.switching = switching;
        status.countdown = 3;
        toolbar.show_session(status);
        QCOMPARE(described(record_button), record);
        QCOMPARE(described(pause_button), pause);
        QCOMPARE(time_button->text(), time);
        QCOMPARE(time_button->isEnabled(), editable);
        QCOMPARE(button({"录制格式"})->isEnabled(), editable);
        QCOMPARE(button({"画质"})->isEnabled(), editable);
        QCOMPARE(button({"录制鼠标指针"})->isEnabled(), editable);
    }

    // One switch, offered with either format and saved at once.
    void theCursorSwitchServesBothFormats() {
        RecordToolbar toolbar;
        toolbar.show();
        QPushButton *cursor = nullptr;
        for (auto *button : toolbar.findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8("录制鼠标指针")) cursor = button;
        QVERIFY(cursor);
        QVERIFY(cursor->isVisible());
        QVERIFY(cursor->isChecked());
        cursor->click();
        QVERIFY(!config_->get_video_record_cursor());
        QVERIFY(!toolbar.settings().cursor());

        config_->set_recording_format("mp4");
        RecordToolbar mp4;
        mp4.show();
        for (auto *button : mp4.findChildren<QPushButton *>())
            if (button->toolTip() == QString::fromUtf8("录制鼠标指针")) cursor = button;
        QVERIFY(cursor->isVisible());
        QVERIFY(!cursor->isChecked());
        QVERIFY(!mp4.settings().video().cursor);
        cursor->click();
        QVERIFY(config_->get_video_record_cursor());
        QVERIFY(mp4.settings().video().cursor);
    }

    // As wide as its buttons whatever was chosen before, with no gap left by the ones that went.
    void theToolbarFitsWhatItShows() {
        config_->set_recording_format("mp4");
        RecordingSettings settings;
        RecordToolbar toolbar(&settings);
        toolbar.show();
        QStringList problems;
        const auto check = [&](const char *step) {
            const int taken = toolbar.width();
            QApplication::processEvents();
            const int needed = toolbar.sizeHint().width();
            if (taken != needed) problems << QString("%1: %2 wide, needs %3").arg(step).arg(taken).arg(needed);
            return needed;
        };
        const int mp4 = check("MP4");
        settings.set_format(RecordingFormat::Gif);
        const int gif = check("to GIF");
        QVERIFY(gif < mp4);
        settings.set_format(RecordingFormat::Mp4);
        QCOMPARE(check("back to MP4"), mp4);
        auto video = settings.video();
        video.fps = 120;
        settings.set_video(video);
        check("a longer frame rate");
        video.fps = 5;
        settings.set_video(video);
        check("a shorter frame rate");
        settings.set_format(RecordingFormat::Gif);
        check("to GIF again");

        RecordingStatus status;
        status.phase = RecordingPhase::Finished;
        status.file = "clip.mp4";
        toolbar.show_session(status);
        check("the finished file");
        toolbar.show_video_copied();
        toolbar.show_session({});
        QCOMPARE(check("recording again"), gif);
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void theToolbarOffersTheFinishedFile() {
        RecordToolbar toolbar;
        toolbar.show();
        const auto shows = [&toolbar](const char *text) {
            for (auto *button : toolbar.findChildren<QPushButton *>())
                if (button->isVisible() && (button->text() == QString::fromUtf8(text) || button->toolTip() == QString::fromUtf8(text))) return true;
            return false;
        };
        RecordingStatus status;
        status.phase = RecordingPhase::Finished;
        status.file = "clip.mp4";
        toolbar.show_session(status);
        QVERIFY(shows("复制文件") && !shows("开始录制"));
        toolbar.show_video_copied();
        QVERIFY(shows("已复制"));
        toolbar.show_session(status);
        QVERIFY(shows("复制文件"));
        toolbar.show_session({});
        QVERIFY(shows("开始录制") && !shows("复制文件"));
    }
};

QTEST_MAIN(RecordingSessionTests)
#include "test_recording_session.moc"

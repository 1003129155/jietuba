#pragma once
#include "gif/cursor_tracker.h"
#include "gif/key_tracker.h"
#include "gif/recording_session.h"
#include <QStringList>
#include <QTimer>

// The two recorders as the recording session drives them.
namespace jietuba {
class FrameRecorder;
class VideoRecorder;

// Frames in memory for playback and export, captured in this process.
class GifBackend : public RecordingBackend {
    Q_OBJECT
public:
    // The recorder is the caller's: playback reads its frames.
    explicit GifBackend(FrameRecorder *recorder, QObject *parent = nullptr);
    bool needs_file() const override { return false; }
    void prepare() override;
    std::shared_future<void> release() override;
    void start(const QRect &area, const RecordingSettings &settings, const QString &file) override;
    void pause(bool paused) override;
    void stop() override;
    bool must_finish() const override { return false; }
private:
    void on_stopped();
    FrameRecorder *recorder_;
};

// A video file, written by a process of its own.
class Mp4Backend : public RecordingBackend {
    Q_OBJECT
public:
    // worker_command is an injection point for automated tests.
    explicit Mp4Backend(QObject *parent = nullptr, QStringList worker_command = {});
    bool needs_file() const override { return true; }
    void start(const QRect &area, const RecordingSettings &settings, const QString &file) override;
    void pause(bool paused) override;
    void stop() override;
    bool must_finish() const override;
    // The clicks and wheel turns of the last recording, on its own time. Empty where an MP4 cannot be played back.
    const std::vector<CursorSample> &clicks() const { return clicks_.samples(); }
    // The keys pressed in it, likewise.
    RecordedKeys keys() const { return keys_.recorded(); }
    // How long the microphone was gone during the last recording, in seconds.
    double microphone_lost() const { return microphone_lost_; }
signals:
    void microphone_changed(double level, bool connected);
    // As KeyTracker::admin_in_front().
    void admin_in_front();
private:
    void on_started();
    void on_paused(bool paused);
    void on_progress(double seconds);
    void stop_sampling();

    VideoRecorder *recorder_;
    QRect area_;
    CursorTracker clicks_;
    KeyDisplay wanted_keys_ = KeyDisplay::Off;
    KeyTracker keys_;
    ReportedClock clock_;
    QTimer sampling_;
    double microphone_lost_ = 0;
};
}

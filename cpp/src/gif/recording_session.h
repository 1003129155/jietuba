#pragma once
#include <QElapsedTimer>
#include <QObject>
#include <QRect>
#include <QString>
#include <QTimer>
#include <future>

// One recording from the record button to its result: the only place that knows how far it is.
// The window and the toolbar show status() and pass on what the user asks for; a backend records.
namespace jietuba {
class RecordingSettings;

enum class RecordingPhase {
    Idle,
    // The file is being chosen, or the recorder is starting.
    Preparing,
    Countdown,
    Recording,
    Paused,
    // The recorder is finishing the frames or the file.
    Stopping,
    // The result is shown until the user records again.
    Finished,
};

struct RecordingStatus {
    RecordingPhase phase = RecordingPhase::Idle;
    // Idle, but the capture session is still on its way back after a change of format.
    bool waiting = false;
    // Pausing or resuming, not confirmed yet.
    bool switching = false;
    // Seconds left.
    int countdown = 0;
    // The finished file; empty when the result is frames in memory.
    QString file;
};

// A way of recording. Its signals answer the request that is under way.
class RecordingBackend : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // Whether it records into a file, which has to be chosen first and must not be lost.
    virtual bool needs_file() const = 0;
    // Drops the last recording and gets ready, so that the next one starts at once.
    virtual void prepare() {}
    // Gives back what prepare() took, in the background; invalid when there was nothing.
    virtual std::shared_future<void> release() { return {}; }
    virtual void start(const QRect &area, const RecordingSettings &settings, const QString &file) = 0;
    virtual void pause(bool paused) = 0;
    virtual void stop() = 0;
    // Recording or writing: it has to end before the window may go.
    virtual bool must_finish() const = 0;
signals:
    void started();
    void progress(double seconds);
    void paused_changed(bool paused);
    void limit_reached();
    // The end of a recording, after which the backend is free again.
    void finished();
    // The message is for the user.
    void failed(const QString &message);
};

class RecordingSession : public QObject {
    Q_OBJECT
public:
    // Takes over the backends.
    RecordingSession(RecordingBackend *gif, RecordingBackend *mp4, QObject *parent = nullptr);
    RecordingSettings &settings() const { return *settings_; }
    const RecordingStatus &status() const { return status_; }
    // The area stays as it is from the start of a recording to its end.
    bool area_locked() const { return status_.phase != RecordingPhase::Idle && status_.phase != RecordingPhase::Finished; }
    // A file is being made: closing or quitting waits for it.
    bool making_file() const { return area_locked() && backend_->needs_file(); }
    // Of the recording under way or finished; empty without one.
    const QString &file() const { return file_; }
    void set_area(const QRect &area) { area_ = area; }
    // The record button: starts, cancels the countdown or stops.
    void toggle();
    void toggle_pause();
    // The answers to file_needed().
    void set_file(const QString &path);
    void cancel();
    // Drops the result for another recording.
    void reset();
    // True when the window may close now; otherwise closed() follows once the file is written.
    bool close();
    // Milliseconds to wait for the capture session.
    int release_timeout = 30000;
signals:
    void status_changed();
    // Recorded so far, without pauses.
    void progress(double seconds);
    void file_needed();
    void failed(const QString &message);
    void closed();
private:
    void set_phase(RecordingPhase phase);
    void start();
    void stop();
    void enter_idle();
    void wait_for_capture();
    void check_capture();
    void begin_countdown();
    void advance_countdown();
    void launch();
    void on_format_changed();
    void on_started();
    void on_paused_changed(bool paused);
    void on_finished();
    void on_failed(const QString &message);

    RecordingSettings *settings_;
    RecordingBackend *gif_;
    RecordingBackend *mp4_;
    // Of the current format.
    RecordingBackend *backend_;
    RecordingStatus status_;
    QRect area_;
    QString file_;
    bool closing_ = false;
    QTimer countdown_timer_;
    // Valid while GIF still has to give the capture session back: one display takes one.
    std::shared_future<void> capture_release_;
    QElapsedTimer waited_;
    QTimer release_timer_;
};
}

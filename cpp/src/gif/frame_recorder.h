#pragma once
#include "gif/cursor_tracker.h"
#include "gif/key_tracker.h"
#include <QObject>
#include <QRect>
#include <QTimer>
#include <QVariantList>
#include <future>
#include <memory>
#include <optional>
#include <vector>

// Frame capture controller over the native gifrecorder.
//
// Recording: a native thread grabs the screen, compresses to JPEG and stores frames;
// here a QTimer samples the mouse and tells the UI the time, and never touches pixels.
// After stopping, store() holds every frame and frames() the per-frame metadata
// (elapsed_ms and annotations); PlaybackEngine decodes images from the store.
namespace jietuba {
namespace gifrecorder {
class FrameStore;
class RecordSession;
}

enum class RecordState { IDLE, RECORDING, PAUSED, STOPPED };
QString record_state_name(RecordState state);

// One frame's metadata; images are decoded on demand from the store.
struct FrameData {
    int elapsed_ms = 0;
    // The recording region's size after even alignment.
    int width = 0;
    int height = 0;
    QVariantList annotations;
    std::optional<CursorSnapshot> cursor;
};

// Grabs the screen at the configured rate through a native RecordSession, which keeps the time.
class FrameRecorder : public QObject {
    Q_OBJECT
public:
    explicit FrameRecorder(QObject *parent = nullptr);
    RecordState state() const { return state_; }
    std::vector<FrameData> &frames() { return frames_; }
    int fps() const { return fps_; }
    // Shared by recording, playback and export.
    std::shared_ptr<gifrecorder::FrameStore> store() const { return store_; }
    int total_duration_ms() const;
    // The recording size (width, height).
    std::pair<int, int> rec_size() const { return {rec_width_, rec_height_}; }
    void set_rect(const QRect &rect) { rect_ = rect; }
    void set_fps(int fps);
    // Which pressed keys the next recording takes down.
    void set_keys(KeyDisplay keys) { wanted_keys_ = keys; }
    KeyTracker &key_tracker() { return key_tracker_; }
    // When the recording window opens or recording restarts: prepares the capture thread
    // in the background so the first frame comes at once. Each display allows one
    // duplication, so the capture session is lent first and given back in release(),
    // both on the capture session thread. DXGI is used exactly when captures use it
    // (uses_hdr_engine); otherwise GDI, without lending.
    void prepare();
    // When the recording window closes: stops prepared or running threads and gives the
    // capture session back, all in the background. Switching to MP4 may wait for the
    // result so the recording process never captures alongside a prepared GIF session.
    std::shared_future<void> release();
    // Starts recording: the native thread grabs (DXGI first, GDI fallback) into the store.
    void start();
    void pause();
    void resume();
    // Stops synchronously.
    std::vector<FrameData> &stop();
    // Stops without blocking: the timer stops now, a worker thread waits for the native
    // capture thread, then stop_finished is emitted.
    void stop_async();
    // Resets the recorder (GUI thread).
    void reset();
    // Takes a store as a finished recording, without capturing the screen.
    void load_for_test(std::shared_ptr<gifrecorder::FrameStore> store);
signals:
    // Recorded so far, without pauses.
    void progress(double seconds);
    // "IDLE" / "RECORDING" / ...
    void state_changed(const QString &state);
    // The store takes no more frames, for the reason in its trouble(); stopping follows.
    void limit_reached();
    void stop_finished();
private:
    // Stops the native capture session and waits for its thread.
    void stop_session();
    // Takes timestamps from the store into frames and binds the cursor track.
    void sync_frames_from_store();
    void tick();
    void on_stop_worker_done();

    QRect rect_;
    int fps_ = 16;
    std::vector<FrameData> frames_;
    RecordState state_ = RecordState::IDLE;
    QTimer timer_;
    std::shared_ptr<gifrecorder::FrameStore> store_;
    std::shared_ptr<gifrecorder::RecordSession> session_;
    std::optional<std::shared_future<std::shared_ptr<gifrecorder::RecordSession>>> prepared_;
    // Whether the capture session is lent to the recording thread.
    bool hdr_lent_ = false;
    int rec_width_ = 0;
    int rec_height_ = 0;
    CursorTracker cursor_tracker_;
    KeyDisplay wanted_keys_ = KeyDisplay::Off;
    KeyTracker key_tracker_;
    int reported_ms_ = 0;
};
}

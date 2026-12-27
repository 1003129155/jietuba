#pragma once
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QTimer>
#include <memory>
#include <optional>
#include <vector>

// Playback driven by the native gifrecorder: speed, trimmed range and looping.
// Playing starts FrameStore::start_decoder (JPEG to RGB24 ahead of time on native
// threads); each frame is due at its own capture time, when it becomes a QImage in frame_ready.
// Seeking decodes from the target frame on, since every frame is its own JPEG.
// Pictures may have to come from the disk, so nothing here waits for one: a timer on this thread asks whether it
// is there, and nothing in the background knows this object.
namespace jietuba {
namespace gifrecorder {
class FrameDecoder;
class FrameStore;
}

enum class PlayState { IDLE, PLAYING, PAUSED };

class PlaybackEngine : public QObject {
    Q_OBJECT
public:
    explicit PlaybackEngine(QObject *parent = nullptr);
    ~PlaybackEngine() override;
    void load(std::shared_ptr<gifrecorder::FrameStore> store);
    void set_display_size(int width, int height);
    PlayState state() const { return state_; }
    bool is_playing() const { return state_ == PlayState::PLAYING; }
    int frame_count() const { return static_cast<int>(times_.size()); }
    int current_index() const { return current_; }
    int trim_start() const { return trim_start_; }
    int trim_end() const { return trim_end_; }
    void play();
    void pause();
    void stop();
    // Stops only the timer (GUI thread), before close_all starts its background thread.
    void stop_timer() { timer_.stop(); }
    // Releases the native resources; may run off the Qt thread, so the timer must already be stopped.
    void cleanup(bool blocking = false);
    // Its picture follows in frame_ready, unless another seek overtakes it.
    void seek(int index);
    void set_speed(double speed);
    void set_trim(int start, int end);
    // Decodes one frame while the caller waits: for the first one, which is always in memory.
    QImage get_frame_image(int index, int display_width, int display_height) const;
signals:
    // A picture to show and the frame it is. While the user drags on, that may be one they have left already.
    void frame_ready(const QImage &image, int index);
    // Where the playback is now.
    void frame_changed(int index);
    // Playback reached trim_end.
    void playback_finished();
private:
    // Shows the current frame at once; playback time runs from then on.
    void restart_clock();
    // How long until this frame is due; zero or less once it is.
    int due_in(int index) const;
    void stop_decoder();
    // Shows the frames from this one on, or only this one when not playing. A decoder hands over its first frame before
    // the next one starts: a drag over a slow disk neither piles up threads nor goes without pictures.
    void decode_from(int index);
    void start_decoder(int index);
    // Shows the frame that is due and waits for the next one.
    void advance();

    // When each frame was captured.
    std::vector<int> times_;
    std::shared_ptr<gifrecorder::FrameStore> store_;
    double speed_ = 1.0;
    int current_ = 0;
    int trim_start_ = 0;
    int trim_end_ = 0;
    int display_w_ = 0;
    int display_h_ = 0;
    int decoder_w_ = 0;
    int decoder_h_ = 0;
    PlayState state_ = PlayState::IDLE;
    std::unique_ptr<gifrecorder::FrameDecoder> decoder_;
    int decoder_start_ = 0;
    // Its first frame is not here yet; the timer runs, whatever the state.
    bool starting_ = false;
    // Where to decode from after that, or -1.
    int next_start_ = -1;
    QTimer timer_;
    QElapsedTimer clock_;
    // The capture time playback started from.
    int clock_from_ms_ = 0;
};
}

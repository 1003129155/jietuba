#pragma once
#include "gif/cursor_tracker.h"
#include "gif/key_tracker.h"
#include "gif/playback_controller.h"
#include <QStringList>
#include <utility>

// Plays back a recorded MP4 and saves it again once something about it was changed: a part of it,
// another speed, no sound, or the clicks or keys drawn in.
namespace jietuba {
class VideoExporter;
class VideoPlayer;
class VideoSurface;
class WaitBar;

// A finished recording, and what it was made with.
struct VideoClip {
    QString file;
    int fps = 30, bitrate = 0;
    bool hardware = true;
    std::vector<CursorSample> clicks;
    RecordedKeys keys;
};

// Moves edited to the place of original, which discard takes away, and returns where edited is now. Where the
// original cannot be taken away both are kept, and edited gets a free name next to it.
QString replace_video(const QString &original, const QString &edited, const std::function<bool(const QString &path)> &discard);

class VideoPlayback : public PlaybackController {
    Q_OBJECT
public:
    // Milliseconds; so little is left of a video at least.
    static constexpr int MIN_LENGTH = 100;
    // worker_command is an injection point for automated tests.
    VideoPlayback(VideoClip clip, const QRect &rect, RepositionFn reposition_fn, QObject *parent = nullptr, QStringList worker_command = {});
    ~VideoPlayback() override;
    // Nothing shows until opened(), on the first picture; failed() follows instead where the video cannot be played.
    void open();
    bool saves_on_close() const override { return shows_keys() && !keys_settled_; }
    void save_to_close() override;
    void teardown() override;
    VideoPlayer *player() const { return player_; }
    // Takes a replaced original away: into the recycle bin.
    std::function<bool(const QString &path)> discard;
signals:
    void opened();
    // The video cannot be played, or no longer. The playback is off the screen by then.
    void failed();
    void folder_requested();
protected:
    void toggle_play() override;
    void set_speed(double speed) override;
    void seek(int ms) override;
    void set_trim(int start, int end) override;
    void save() override;
    void copy() override;
    // Cancels a save that is under way.
    void close() override;
    void keys_changed() override;
private:
    void on_opened();
    void on_frame(qint64 time);
    void on_player_failed(const QString &code, const QString &message);
    // The recording's time at a place on the slider.
    qint64 time_at(int ms) const;
    void set_clicks_shown(bool shown);
    bool changed() const;
    void show_changed();
    // With everything chosen on the toolbar, or of the whole recording with only the keys added.
    void start_export(bool edited);
    void on_exported(const QString &output);
    void put_in_place();
    void on_export_stopped(const QString &code, const QString &message);
    void drop_wait_bar();

    const VideoClip clip_;
    VideoPlayer *player_;
    VideoExporter *exporter_;
    // The window it is on, before it shows.
    QWidget *stage_ = nullptr;
    MarkOverlay *clicks_ = nullptr;
    WaitBar *wait_bar_ = nullptr;
    // Of the slider, in milliseconds.
    int last_ = 0;
    std::pair<int, int> trim_;
    // Written but not yet in place of the recording.
    QString exported_;
    bool copy_afterwards_ = false;
    // The keys are in the file, or closing has tried that.
    bool keys_settled_ = false;
    // The player ended while a file was being written.
    bool player_lost_ = false;
};
}

#pragma once
#include "gif/cursor_tracker.h"
#include "gif/key_tracker.h"
#include "gif/playback_controller.h"
#include <QPointer>
#include <QStringList>
#include <atomic>
#include <memory>
#include <utility>

class QFileDialog;

// Plays back a recorded MP4, whose file the recording has left, until the user keeps it or throws it away. It is written
// again if something about it was changed: a part of it, another speed, no sound, or the clicks or keys drawn in.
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
    // The user picks the place for it when saving. The file only waits until then if there is a name, which it gets.
    bool ask_where = false;
    QString name;
};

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
    void teardown() override;
    void drop() override;
    VideoPlayer *player() const { return player_; }
    // An injection point for automated tests.
    std::function<bool(const QString &file, const QString &other)> same_drive;
signals:
    void opened();
    // The video cannot be played, or no longer. The playback is off the screen by then.
    void failed();
protected:
    void toggle_play() override;
    void set_speed(double speed) override;
    void seek(int ms) override;
    void set_trim(int start, int end) override;
    void save() override;
    void copy() override;
    void cancel_export() override;
private:
    // What follows once the video is where it stays.
    enum class Then { Tell, Copy, OpenFolder };
    void on_opened();
    void on_frame(qint64 time);
    void on_player_failed(const QString &code, const QString &message);
    // The recording's time at a place on the slider.
    qint64 time_at(int ms) const;
    // Whether the file is without something that was chosen on the toolbar.
    bool changed() const;
    void keep(Then then);
    // The path of its own name there; another file keeps that name.
    QString named_in(const QString &folder) const;
    void ask_where();
    void on_place_chosen(QString path);
    // Has the video at target_ in the end; without anything to write it is only renamed, or stays as it is.
    void save_to(const QString &target);
    void start_export();
    void start_copy();
    void on_written();
    void on_released();
    void put_in_place();
    void finish(const QString &saved);
    // Without a code nothing went wrong.
    void on_export_stopped(const QString &code, const QString &message);
    void drop_wait_bar();

    const VideoClip clip_;
    VideoPlayer *player_;
    VideoExporter *exporter_;
    // The window it is on, before it shows.
    QWidget *stage_ = nullptr;
    MarkOverlay *clicks_ = nullptr;
    WaitBar *wait_bar_ = nullptr;
    QPointer<QFileDialog> place_dialog_;
    // Of the slider, in milliseconds.
    int last_ = 0;
    std::pair<int, int> trim_;
    Then then_ = Then::Tell;
    // Where the video goes, and what is renamed to that once the player has let go of the recording.
    QString target_, written_;
    bool complete_ = false;
    struct Copy {
        std::atomic_bool stop = false;
        std::atomic<qint64> copied = 0;
    };
    // While the recording is being copied to another drive.
    std::shared_ptr<Copy> copy_;
    bool dropped_ = false;
    // The player ended while a file was being written.
    bool player_lost_ = false;
};
}

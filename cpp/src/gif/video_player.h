#pragma once
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QStringList>
#include <QTimer>
#ifdef Q_OS_WIN
#include "gif/worker_link.h"
#else
#include <memory>
#endif

// Plays a recorded MP4. On Windows decoding, sound and drawing live in a process of their own, so closing the playback
// gives back all of its memory; on macOS the system's player does that by itself. Times are in 100 ns units.
namespace jietuba {
class VideoSurface;

// The command line of this executable's player and export processes.
QStringList player_worker_command();

class VideoPlayer : public QObject {
    Q_OBJECT
public:
    static constexpr int OPEN_TIMEOUT = 20000;
    // worker_command is an injection point for automated tests.
    explicit VideoPlayer(QObject *parent = nullptr, QStringList worker_command = {});
    ~VideoPlayer() override;
    // Opens path paused on its first picture, shown on surface; without one only the sound plays.
    void open(const QString &path, VideoSurface *surface);
    void close();
    bool is_open() const { return duration_ > 0; }
    // Closed, but released() is still to come.
    bool letting_go() const;
    QSize size() const { return size_; }
    qint64 duration() const { return duration_; }
    bool has_audio() const { return has_audio_; }
    // Where the picture on the surface is; after a seek, the time asked for.
    qint64 position() const { return position_; }
    bool playing() const { return playing_; }
    // At the end of the range this starts over.
    void play();
    void pause();
    // Lands exactly on the picture shown at time; a newer seek replaces one still waiting.
    void seek(qint64 time);
    // Plays the pictures from start up to but not including end.
    void set_range(qint64 start, qint64 end);
    void set_rate(double rate);
    void set_muted(bool muted);
signals:
    void opened();
    void frame_changed(qint64 time);
    void playback_finished();
    // After close(): nothing holds the file any more. Only where letting go of it takes time.
    void released();
    // The player is closed by then.
    void failed(const QString &code, const QString &message);
private:
    void fail(const QString &code, const QString &message);
    // Ends what plays the file.
    void let_go();

    QTimer open_timer_;
    QPointer<VideoSurface> surface_;
    QSize size_;
    qint64 duration_ = 0;
    qint64 position_ = 0;
    bool has_audio_ = false;
    bool playing_ = false;
#ifdef Q_OS_WIN
    void on_received(const QString &event, const QJsonObject &data);

    QStringList worker_command_;
    WorkerLink link_;
#else
    struct Native;
    // Takes in what the system's player has done since, which it tells on threads of its own or not at all.
    void look();
    void look_at_opening();
    void look_at_playing();
    // Goes on looking until there is nothing to wait for.
    void watch();
    void begin_seek();

    std::unique_ptr<Native> native_;
    QTimer look_timer_;
#endif
};
}

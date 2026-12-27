#include "gif/video_player.h"
#include "gif/video_surface.h"
#include <QCoreApplication>

namespace jietuba {
QStringList player_worker_command() { return {QCoreApplication::applicationFilePath(), "--video-player-worker"}; }

void VideoPlayer::close() {
    open_timer_.stop();
    let_go();
    if (surface_) surface_->clear_surface();
    surface_ = nullptr;
    size_ = {};
    duration_ = position_ = 0;
    has_audio_ = playing_ = false;
}

void VideoPlayer::fail(const QString &code, const QString &message) {
    close();
    emit failed(code, message);
}

#ifdef Q_OS_WIN
VideoPlayer::VideoPlayer(QObject *parent, QStringList worker_command)
    : QObject(parent), open_timer_(this), worker_command_(worker_command.isEmpty() ? player_worker_command() : std::move(worker_command)), link_(this) {
    connect(&link_, &WorkerLink::received, this, &VideoPlayer::on_received);
    connect(&link_, &WorkerLink::ended, this, [this] { fail("process_crashed", "The player process ended unexpectedly"); });
    connect(&link_, &WorkerLink::gone, this, &VideoPlayer::released);
    open_timer_.setSingleShot(true);
    connect(&open_timer_, &QTimer::timeout, this, [this] { fail("start_timeout", "The player process did not answer"); });
}

VideoPlayer::~VideoPlayer() = default;

void VideoPlayer::open(const QString &path, VideoSurface *surface) {
    close();
    surface_ = surface;
    open_timer_.start(OPEN_TIMEOUT);
    link_.start(worker_command_ + QStringList{"play", path});
}

void VideoPlayer::let_go() { link_.release(); }

bool VideoPlayer::letting_go() const { return link_.leaving() > 0; }

void VideoPlayer::play() {
    if (!is_open() || playing_) return;
    playing_ = true;
    link_.send({{"command", "play"}});
}

void VideoPlayer::pause() {
    if (!playing_) return;
    playing_ = false;
    link_.send({{"command", "pause"}});
}

void VideoPlayer::seek(qint64 time) { link_.send({{"command", "seek"}, {"time", time}}); }

void VideoPlayer::set_range(qint64 start, qint64 end) { link_.send({{"command", "range"}, {"start", start}, {"end", end}}); }

void VideoPlayer::set_rate(double rate) { link_.send({{"command", "rate"}, {"value", rate}}); }

void VideoPlayer::set_muted(bool muted) { link_.send({{"command", "mute"}, {"value", muted}}); }

void VideoPlayer::on_received(const QString &event, const QJsonObject &data) {
    if (event == "frame") {
        position_ = data.value("time").toInteger();
        emit frame_changed(position_);
    } else if (event == "finished") {
        playing_ = false;
        emit playback_finished();
    } else if (event == "ready") {
        open_timer_.stop();
        size_ = {data.value("width").toInt(), data.value("height").toInt()};
        if (surface_ && !surface_->show_surface(link_.process_id(), static_cast<quintptr>(data.value("surface").toInteger()), size_)) {
            fail("playback", "The picture cannot be shown");
            return;
        }
        duration_ = data.value("duration").toInteger();
        has_audio_ = data.value("audio").toBool();
        emit opened();
    } else if (event == "error") {
        fail(data.value("code").toString("backend"), data.value("message").toString());
    }
}
#endif
}

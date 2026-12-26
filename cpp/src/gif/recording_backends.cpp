#include "gif/recording_backends.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "gif/frame_recorder.h"
#include "gif/recording_settings.h"
#include "gif/video_player.h"
#include "gif/video_recorder.h"
#include <QCoreApplication>

namespace jietuba {
GifBackend::GifBackend(FrameRecorder *recorder, QObject *parent) : RecordingBackend(parent), recorder_(recorder) {
    connect(recorder, &FrameRecorder::progress, this, &GifBackend::progress);
    connect(recorder, &FrameRecorder::limit_reached, this, &GifBackend::limit_reached);
    connect(recorder, &FrameRecorder::stop_finished, this, &GifBackend::on_stopped);
}

void GifBackend::prepare() {
    recorder_->reset();
    recorder_->prepare();
}

std::shared_future<void> GifBackend::release() { return recorder_->release(); }

void GifBackend::start(const QRect &area, const RecordingSettings &settings, const QString &) {
    log_info(T("开始录制, fps={fps}, 区域={rect}", {{"fps", settings.fps()}, {"rect", QString("QRect(%1, %2, %3, %4)").arg(area.x()).arg(area.y()).arg(area.width()).arg(area.height())}}), "GIF");
    recorder_->set_fps(settings.fps());
    recorder_->set_keys(settings.keys());
    recorder_->set_rect(area);
    recorder_->start();
    if (recorder_->state() == RecordState::RECORDING) emit started();
    // The recorder has logged why.
    else emit failed(i18n_tr("The recording is empty. Please record again.", "GifRecorder"));
}

void GifBackend::pause(bool paused) {
    log_debug(paused ? T("录制暂停") : T("录制恢复"), "GIF");
    if (paused) recorder_->pause();
    else recorder_->resume();
    emit paused_changed(recorder_->state() == RecordState::PAUSED);
}

void GifBackend::stop() { recorder_->stop_async(); }

void GifBackend::on_stopped() {
    const auto frame_count = static_cast<qlonglong>(recorder_->frames().size());
    if (recorder_->store()) log_info(T("停止录制, 共 {frame_count} 帧, store=有", {{"frame_count", frame_count}}), "GIF");
    else log_info(T("停止录制, 共 {frame_count} 帧, store=无", {{"frame_count", frame_count}}), "GIF");
    if (frame_count) {
        emit finished();
        return;
    }
    log_warning(T("录制帧为空，不进入回放"), "GIF");
    emit failed(i18n_tr("The recording is empty. Please record again.", "GifRecorder"));
}

Mp4Backend::Mp4Backend(QObject *parent, QStringList worker_command)
    : RecordingBackend(parent), recorder_(new VideoRecorder(this, std::move(worker_command))), clicks_(this), keys_(this), sampling_(this) {
    connect(recorder_, &VideoRecorder::ready, this, &Mp4Backend::on_started);
    connect(recorder_, &VideoRecorder::progress, this, &Mp4Backend::on_progress);
    connect(recorder_, &VideoRecorder::paused_changed, this, &Mp4Backend::on_paused);
    connect(recorder_, &VideoRecorder::microphone_changed, this, [this](double level, bool connected, double lost_seconds) {
        microphone_lost_ = lost_seconds;
        emit microphone_changed(level, connected);
    });
    connect(recorder_, &VideoRecorder::completed, this, [this] {
        stop_sampling();
        emit finished();
    });
    connect(recorder_, &VideoRecorder::failed, this, [this](const QString &code, const QString &message) {
        stop_sampling();
        log_error(T("视频录制失败: {code}: {message}", {{"code", code}, {"message", message}}), "Video");
        emit failed(failure_message(code, message));
    });
    connect(&keys_, &KeyTracker::admin_in_front, this, &Mp4Backend::admin_in_front);
    connect(qApp, &QCoreApplication::aboutToQuit, recorder_, &VideoRecorder::shutdown);
    sampling_.setTimerType(Qt::PreciseTimer);
    sampling_.setInterval(CursorTracker::INTERVAL);
    connect(&sampling_, &QTimer::timeout, this, [this] { clicks_.sample(clock_.elapsed()); });
}

void Mp4Backend::start(const QRect &area, const RecordingSettings &settings, const QString &file) {
    area_ = recorded_rect(area);
    wanted_keys_ = settings.keys();
    microphone_lost_ = 0;
    recorder_->start(area, file, settings.video());
}

void Mp4Backend::on_started() {
    if constexpr (VideoPlayer::SUPPORTED) {
        clicks_.start(area_, true);
        clock_.start();
        keys_.start(wanted_keys_, [this] { return clock_.elapsed(); });
        sampling_.start();
    }
    emit started();
}

void Mp4Backend::on_paused(bool paused) {
    if (paused) {
        sampling_.stop();
        keys_.set_paused(true);
        clock_.pause();
    } else if (VideoPlayer::SUPPORTED) {
        clock_.resume();
        keys_.set_paused(false);
        sampling_.start();
    }
    emit paused_changed(paused);
}

void Mp4Backend::on_progress(double seconds) {
    if (const int moved = clock_.report(qRound(seconds * 1000))) {
        clicks_.shift(moved, clock_.since());
        keys_.shift(moved, clock_.since());
    }
    emit progress(seconds);
}

void Mp4Backend::stop_sampling() {
    sampling_.stop();
    clicks_.stop();
    keys_.stop();
}

void Mp4Backend::pause(bool paused) { recorder_->pause(paused); }
void Mp4Backend::stop() {
    stop_sampling();
    recorder_->stop();
}
bool Mp4Backend::must_finish() const { return recorder_->active(); }
}

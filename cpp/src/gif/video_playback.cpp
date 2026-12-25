#include "gif/video_playback.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/save_locations.h"
#include "core/ui_theme.h"
#include "gif/click_effects.h"
#include "gif/playback_toolbar.h"
#include "gif/video_exporter.h"
#include "gif/video_player.h"
#include "gif/video_recorder.h"
#include "gif/video_surface.h"
#include "ui/dialogs.h"
#include "ui/wait_bar.h"
#include <QFile>
#include <QFileInfo>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecordWindow"); }

constexpr int PROGRESS_STEPS = 1000;
}

QString replace_video(const QString &original, const QString &edited, const std::function<bool(const QString &path)> &discard) {
    if (discard(original) && QFile::rename(edited, original)) return original;
    const QFileInfo info(original);
    const QString beside = save_locations::first_free_path(info.absolutePath(), info.completeBaseName(), "." + info.suffix());
    return QFile::rename(edited, beside) ? beside : edited;
}

VideoPlayback::VideoPlayback(VideoClip clip, const QRect &rect, RepositionFn reposition_fn, QObject *parent, QStringList worker_command)
    : PlaybackController(rect, std::move(reposition_fn), parent), discard([](const QString &path) { return QFile::moveToTrash(path); }), clip_(std::move(clip)),
      player_(new VideoPlayer(this, worker_command)), exporter_(new VideoExporter(this, worker_command)) {
    connect(player_, &VideoPlayer::opened, this, &VideoPlayback::on_opened);
    connect(player_, &VideoPlayer::frame_changed, this, &VideoPlayback::on_frame);
    connect(player_, &VideoPlayer::playback_finished, this, [this] {
        playback_toolbar_->set_playing(false);
        seek(trim_.first);
    });
    connect(player_, &VideoPlayer::failed, this, &VideoPlayback::on_player_failed);
    connect(player_, &VideoPlayer::released, this, &VideoPlayback::put_in_place);
    connect(exporter_, &VideoExporter::progress, this, [this](double part) {
        if (wait_bar_) wait_bar_->set_progress(static_cast<int>(part * PROGRESS_STEPS), PROGRESS_STEPS);
    });
    connect(exporter_, &VideoExporter::completed, this, &VideoPlayback::on_exported);
    connect(exporter_, &VideoExporter::cancelled, this, [this] { on_export_stopped({}, {}); });
    connect(exporter_, &VideoExporter::failed, this, &VideoPlayback::on_export_stopped);
}

VideoPlayback::~VideoPlayback() { VideoPlayback::teardown(); }

void VideoPlayback::open() {
    stage_ = new QWidget;
    prepare_layer(*stage_);
    set_own_style(stage_, "background: black;");
    stage_->setGeometry(rect_);
    auto *surface = new VideoSurface(stage_);
    // Pixel for pixel over what was recorded.
    surface->setGeometry(recorded_rect(rect_).translated(-rect_.topLeft()));
    player_->open(clip_.file, surface);
}

void VideoPlayback::on_opened() {
    last_ = std::max(1, static_cast<int>((player_->duration() + TICKS_PER_MS - 1) / TICKS_PER_MS));
    trim_ = {0, last_};
    clicks_ = new MarkOverlay(click_effects(clip_.clicks));
    clicks_->setGeometry(recorded_rect(rect_));

    auto *toolbar = new PlaybackToolbar(PlaybackToolbar::Kind::Video);
    toolbar->set_total_frames(last_ + 1, 1000, last_, MIN_LENGTH);
    toolbar->set_has_audio(player_->has_audio());
    toolbar->set_has_clicks(!clicks_->marks().marks.empty());
    connect(toolbar, &PlaybackToolbar::muted_toggled, this, [this](bool muted) {
        player_->set_muted(muted);
        show_changed();
    });
    connect(toolbar, &PlaybackToolbar::clicks_toggled, this, &VideoPlayback::set_clicks_shown);
    connect(toolbar, &PlaybackToolbar::folder_requested, this, &VideoPlayback::folder_requested);
    set_keys(clip_.keys, recorded_rect(rect_));
    show_layers(std::exchange(stage_, nullptr), clicks_, toolbar);
    show_changed();
    log_info(QString("MP4 playback: %1 ms, %2x%3, %4 click marks, %5 keys").arg(last_).arg(player_->size().width()).arg(player_->size().height())
                 .arg(clicks_->marks().marks.size()).arg(clip_.keys.strokes.size()), "GIF");
    emit opened();
}

void VideoPlayback::teardown() {
    player_->close();
    drop_wait_bar();
    // Only until it is shown; the base takes it from there.
    if (stage_) std::exchange(stage_, nullptr)->deleteLater();
    clicks_ = nullptr;
    PlaybackController::teardown();
}

void VideoPlayback::on_player_failed(const QString &code, const QString &message) {
    log_warning(QString("MP4 playback failed: %1: %2").arg(code, message), "GIF");
    player_lost_ = true;
    // The file being written does not need the player.
    if (exporting()) return;
    teardown();
    emit failed();
}

// ── Playback ──

qint64 VideoPlayback::time_at(int ms) const { return ms >= last_ ? player_->duration() : static_cast<qint64>(ms) * TICKS_PER_MS; }

void VideoPlayback::on_frame(qint64 time) {
    const int ms = static_cast<int>(time / TICKS_PER_MS);
    playback_toolbar_->set_playhead(ms, std::nullopt, std::nullopt, ms);
    clicks_->set_time(time);
    if (keys_layer_) keys_layer_->set_time(time);
}

void VideoPlayback::toggle_play() {
    if (player_->playing()) {
        player_->pause();
        return;
    }
    // From the last picture there is nothing left to play.
    if (player_->position() + qint64{10000000} / clip_.fps >= time_at(trim_.second)) seek(trim_.first);
    player_->play();
}

void VideoPlayback::set_speed(double speed) {
    player_->set_rate(speed);
    show_changed();
}

void VideoPlayback::seek(int ms) { player_->seek(time_at(std::clamp(ms, trim_.first, trim_.second))); }

void VideoPlayback::set_trim(int start, int end) {
    const bool start_moved = start != trim_.first;
    trim_ = {start, end};
    player_->set_range(time_at(start), time_at(end));
    // Standing still, the picture follows the handle to show what is cut.
    if (!player_->playing()) seek(start_moved ? start : end);
    else if (player_->position() < time_at(start)) seek(start);
    show_changed();
}

void VideoPlayback::set_clicks_shown(bool shown) {
    clicks_->set_shown(shown);
    show_changed();
}

bool VideoPlayback::changed() const {
    return trim_ != std::pair(0, last_) || playback_toolbar_->speed() != 1.0 || playback_toolbar_->muted() || playback_toolbar_->clicks_shown() || shows_keys();
}

void VideoPlayback::keys_changed() {
    keys_settled_ = false;
    show_changed();
}

void VideoPlayback::show_changed() { playback_toolbar_->set_changed(changed()); }

// ── Saving ──

void VideoPlayback::save() {
    if (exporting() || !changed()) return;
    copy_afterwards_ = false;
    start_export(true);
}

void VideoPlayback::copy() {
    if (exporting()) return;
    if (changed()) {
        copy_afterwards_ = true;
        start_export(true);
        return;
    }
    copy_file(clip_.file);
    emit close_requested();
}

void VideoPlayback::close() {
    if (exporting()) exporter_->cancel();
    else emit close_requested();
}

void VideoPlayback::save_to_close() {
    keys_settled_ = true;
    copy_afterwards_ = false;
    start_export(false);
}

void VideoPlayback::start_export(bool edited) {
    player_->pause();
    playback_toolbar_->set_playing(false);
    const QFileInfo info(clip_.file);
    VideoExport task;
    task.source = clip_.file;
    // Next to the recording, so that taking its place is only a new name.
    task.output = exported_ = save_locations::first_free_path(info.absolutePath(), info.completeBaseName() + ".part", ".mp4");
    task.start = edited ? time_at(trim_.first) : 0;
    task.end = edited ? time_at(trim_.second) : player_->duration();
    if (edited) task.rate = playback_toolbar_->speed();
    task.fps = clip_.fps;
    task.bitrate = clip_.bitrate;
    task.audio = player_->has_audio() && !(edited && playback_toolbar_->muted());
    task.hardware = clip_.hardware;
    // The mouse is above the keys.
    if (shows_keys()) task.pictures = keys_layer_->marks();
    if (edited && playback_toolbar_->clicks_shown()) task.pictures.append(clicks_->marks());
    log_info(QString("Saving the MP4 again: %1-%2 ms at %3x, sound %4, %5 marks").arg(task.start / TICKS_PER_MS).arg(task.end / TICKS_PER_MS).arg(task.rate)
                 .arg(task.audio).arg(task.pictures.marks.size()), "GIF");
    begin_export();
    wait_bar_ = new WaitBar;
    wait_bar_->set_progress(0, PROGRESS_STEPS);
    wait_bar_->center_on(rect_.center());
    wait_bar_->show_after(0);
    exporter_->start(task);
}

void VideoPlayback::on_exported(const QString &) {
    // The player still has the recording open; released() goes on.
    if (player_->is_open()) player_->close();
    else put_in_place();
}

void VideoPlayback::put_in_place() {
    // A player lost during an export lets go of the recording before the new file is complete.
    if (!exporting() || exporter_->active()) return;
    const QString saved = replace_video(clip_.file, exported_, discard);
    log_info(QString("Saved the MP4 again: %1").arg(saved), "GIF");
    drop_wait_bar();
    keys_settled_ = true;
    if (copy_afterwards_) copy_file(saved);
    else tell_saved(saved);
    end_export(true);
}

void VideoPlayback::on_export_stopped(const QString &code, const QString &message) {
    drop_wait_bar();
    QFile::remove(exported_);
    if (!code.isEmpty()) {
        log_error(QString("Saving the MP4 again failed: %1: %2").arg(code, message), "GIF");
        show_modeless_warning_dialog(playback_toolbar_, tr_text("视频保存失败"),
                                     code == "disk_full" ? failure_message(code, message) : tr_text("无法保存修改后的视频，原来的视频没有改动。"));
    }
    end_export(false);
    // Closing may have been asked for meanwhile.
    if (!player_lost_ || !playback_toolbar_) return;
    teardown();
    emit failed();
}

void VideoPlayback::drop_wait_bar() {
    if (!wait_bar_) return;
    wait_bar_->dismiss();
    wait_bar_->deleteLater();
    wait_bar_ = nullptr;
}
}

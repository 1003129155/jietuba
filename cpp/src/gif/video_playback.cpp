#include "gif/video_playback.h"
#include "core/background_tasks.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/save_locations.h"
#include "core/ui_theme.h"
#include "gif/click_effects.h"
#include "gif/playback_toolbar.h"
#include "gif/recording_files.h"
#include "gif/video_exporter.h"
#include "gif/video_player.h"
#include "gif/video_recorder.h"
#include "gif/video_surface.h"
#include "settings/data_folder.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/wait_bar.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecordWindow"); }

constexpr int PROGRESS_STEPS = 1000;
constexpr int COPY_PROGRESS_INTERVAL = 50;
// A new name is given in no time, unless the player is slow to let go.
constexpr int RENAME_WAIT = 400;
}

VideoPlayback::VideoPlayback(VideoClip clip, const QRect &rect, RepositionFn reposition_fn, QObject *parent, QStringList worker_command)
    : PlaybackController(rect, std::move(reposition_fn), parent), same_drive(&on_same_drive), clip_(std::move(clip)),
      player_(new VideoPlayer(this, worker_command)), exporter_(new VideoExporter(this, worker_command)) {
    connect(player_, &VideoPlayer::opened, this, &VideoPlayback::on_opened);
    connect(player_, &VideoPlayer::frame_changed, this, &VideoPlayback::on_frame);
    connect(player_, &VideoPlayer::playback_finished, this, [this] {
        playback_toolbar_->set_playing(false);
        seek(trim_.first);
    });
    connect(player_, &VideoPlayer::failed, this, &VideoPlayback::on_player_failed);
    connect(player_, &VideoPlayer::released, this, &VideoPlayback::on_released);
    connect(exporter_, &VideoExporter::progress, this, [this](double part) {
        if (wait_bar_) wait_bar_->set_progress(static_cast<int>(part * PROGRESS_STEPS), PROGRESS_STEPS);
    });
    connect(exporter_, &VideoExporter::completed, this, &VideoPlayback::on_written);
    connect(exporter_, &VideoExporter::cancelled, this, [this] { on_export_stopped({}, {}); });
    connect(exporter_, &VideoExporter::failed, this, &VideoPlayback::on_export_stopped);
}

VideoPlayback::~VideoPlayback() {
    if (copy_) copy_->stop = true;
    VideoPlayback::teardown();
}

void VideoPlayback::open() {
    stage_ = new QWidget;
    // Before there is a native window, which until it is shown would give the widget back the size it was made with.
    stage_->setGeometry(rect_);
    prepare_layer(*stage_);
    set_own_style(stage_, "background: black;");
    auto *surface = new VideoSurface(stage_);
    // Pixel for pixel over what was recorded.
    surface->setGeometry(recorded_rect(rect_).translated(-rect_.topLeft()));
    player_->open(clip_.file, surface);
}

void VideoPlayback::on_opened() {
    last_ = std::max(1, static_cast<int>((player_->duration() + TICKS_PER_MS - 1) / TICKS_PER_MS));
    trim_ = {0, last_};
    const QRect area = recorded_rect(rect_);
    // A video of a dense screen has more pixels than the area on it.
    const double density = static_cast<double>(player_->size().width()) / area.width();
    clicks_ = new MarkOverlay(click_effects(clip_.clicks, density), density);
    clicks_->setGeometry(area);

    auto *toolbar = new PlaybackToolbar(PlaybackToolbar::Kind::Video);
    toolbar->set_total_frames(last_ + 1, 1000, last_, MIN_LENGTH);
    toolbar->set_has_audio(player_->has_audio());
    toolbar->set_has_clicks(!clicks_->marks().marks.empty());
    connect(toolbar, &PlaybackToolbar::muted_toggled, player_, &VideoPlayer::set_muted);
    connect(toolbar, &PlaybackToolbar::clicks_toggled, clicks_, &MarkOverlay::set_shown);
    connect(toolbar, &PlaybackToolbar::folder_requested, this, [this] { keep(Then::OpenFolder); });
    set_keys(clip_.keys, area, density);
    show_layers(std::exchange(stage_, nullptr), clicks_, toolbar);
    log_info(QString("MP4 playback: %1 ms, %2x%3, %4 click marks, %5 keys").arg(last_).arg(player_->size().width()).arg(player_->size().height())
                 .arg(clicks_->marks().marks.size()).arg(clip_.keys.strokes.size()), "GIF");
    emit opened();
}

void VideoPlayback::teardown() {
    player_->close();
    drop_wait_bar();
    if (place_dialog_) place_dialog_->reject();
    // Only until it is shown; the base takes it from there.
    if (stage_) std::exchange(stage_, nullptr)->deleteLater();
    clicks_ = nullptr;
    PlaybackController::teardown();
}

void VideoPlayback::drop() {
    dropped_ = true;
    // Whoever shows this may go meanwhile.
    setParent(nullptr);
    teardown();
    if (!player_->letting_go()) on_released();
}

void VideoPlayback::on_released() {
    if (dropped_) {
        discard_recording(clip_.file);
        deleteLater();
    } else if (complete_) {
        put_in_place();
    }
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

void VideoPlayback::set_speed(double speed) { player_->set_rate(speed); }

void VideoPlayback::seek(int ms) { player_->seek(time_at(std::clamp(ms, trim_.first, trim_.second))); }

void VideoPlayback::set_trim(int start, int end) {
    const bool start_moved = start != trim_.first;
    trim_ = {start, end};
    player_->set_range(time_at(start), time_at(end));
    // Standing still, the picture follows the handle to show what is cut.
    if (!player_->playing()) seek(start_moved ? start : end);
    else if (player_->position() < time_at(start)) seek(start);
}

bool VideoPlayback::changed() const {
    return trim_ != std::pair(0, last_) || playback_toolbar_->speed() != 1.0 || playback_toolbar_->muted() || playback_toolbar_->clicks_shown() || shows_keys();
}

// ── Saving ──

void VideoPlayback::save() { keep(Then::Tell); }

void VideoPlayback::copy() { keep(Then::Copy); }

void VideoPlayback::cancel_export() {
    if (copy_) copy_->stop = true;
    else exporter_->cancel();
}

void VideoPlayback::keep(Then then) {
    if (exporting()) return;
    then_ = then;
    if (clip_.ask_where && then != Then::Copy) return ask_where();
    // For the clipboard any place will do, though not any name.
    save_to(clip_.ask_where ? named_in(QFileInfo(clip_.file).absolutePath()) : clip_.file);
}

QString VideoPlayback::named_in(const QString &folder) const {
    const QFileInfo named(clip_.name);
    return clip_.name.isEmpty() ? clip_.file : save_locations::first_free_path(folder, named.completeBaseName(), "." + named.suffix());
}

void VideoPlayback::ask_where() {
    const QString folder = save_locations::dialog_folder(*get_tool_settings_manager(), save_locations::Recording);
    auto *dialog = video_file_dialog(playback_toolbar_, folder, QFileInfo(named_in(folder)).fileName());
    place_dialog_ = dialog;
    // What follows may ask something itself, which has to wait until this one is gone.
    connect(dialog, &QFileDialog::fileSelected, this, &VideoPlayback::on_place_chosen, Qt::QueuedConnection);
    come_forward_for(*dialog);
    dialog->open();
}

void VideoPlayback::on_place_chosen(QString path) {
    if (!playback_toolbar_ || exporting()) return;
    // The system's dialog on macOS always asks before it hands out the name of an existing file.
    bool agreed = ON_MAC && !QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    if (!path.endsWith(".mp4", Qt::CaseInsensitive)) {
        path += ".mp4";
        agreed = false;
    }
    save_locations::remember_file(*get_tool_settings_manager(), save_locations::Recording, path);
    if (QFileInfo(path) == QFileInfo(clip_.file)) return save_to(clip_.file);
    if (!data_folder::folder_writable(QFileInfo(path).absolutePath())) {
        show_modeless_warning_dialog(playback_toolbar_, tr_text("视频保存失败"), tr_text("无法保存到所选位置，请换个位置再试。"));
        return;
    }
    const QPointer<VideoPlayback> alive(this);
    if ((agreed || confirm_replace_file(playback_toolbar_, path)) && alive && playback_toolbar_ && !exporting()) save_to(path);
}

void VideoPlayback::save_to(const QString &target) {
    target_ = target;
    const bool moves = target != clip_.file;
    if (!changed() && !moves) {
        finish(clip_.file);
        return;
    }
    player_->pause();
    playback_toolbar_->set_playing(false);
    begin_export();
    const bool copies = !changed() && !same_drive(clip_.file, target);
    const QFileInfo info(target);
    // Next to the target, so that taking its place is only a new name.
    written_ = changed() || copies ? save_locations::first_free_path(info.absolutePath(), info.completeBaseName() + ".part", ".mp4") : clip_.file;
    wait_bar_ = new WaitBar;
    wait_bar_->set_progress(0, PROGRESS_STEPS);
    wait_bar_->center_on(rect_.center());
    wait_bar_->show_after(copies || changed() ? 0 : RENAME_WAIT);
    if (copies) start_copy();
    else if (changed()) start_export();
    else on_written();
}

void VideoPlayback::start_export() {
    VideoExport task;
    task.source = clip_.file;
    task.output = written_;
    task.start = time_at(trim_.first);
    task.end = time_at(trim_.second);
    task.rate = playback_toolbar_->speed();
    task.fps = clip_.fps;
    task.bitrate = clip_.bitrate;
    task.audio = player_->has_audio() && !playback_toolbar_->muted();
    task.hardware = clip_.hardware;
    // The mouse is above the keys.
    if (shows_keys()) task.pictures = keys_layer_->marks();
    if (playback_toolbar_->clicks_shown()) task.pictures.append(clicks_->marks());
    log_info(QString("Saving the MP4 again: %1-%2 ms at %3x, sound %4, %5 marks").arg(task.start / TICKS_PER_MS).arg(task.end / TICKS_PER_MS).arg(task.rate)
                 .arg(task.audio).arg(task.pictures.marks.size()), "GIF");
    exporter_->start(task);
}

void VideoPlayback::start_copy() {
    const qint64 size = QFileInfo(clip_.file).size();
    if (const QStorageInfo drive(QFileInfo(written_).absolutePath()); drive.isValid() && drive.bytesAvailable() < size) {
        on_export_stopped("disk_full", {});
        return;
    }
    log_info(QString("Copying the MP4 to another drive: %1 bytes").arg(size), "GIF");
    copy_ = std::make_shared<Copy>();
    auto *timer = new QTimer(wait_bar_);
    connect(timer, &QTimer::timeout, this, [this, size] {
        if (copy_ && size > 0) wait_bar_->set_progress(static_cast<int>(copy_->copied * PROGRESS_STEPS / size), PROGRESS_STEPS);
    });
    timer->start(COPY_PROGRESS_INTERVAL);
    background_tasks::run_async<CopyEnd>(
        this, "CopyRecording", [state = copy_, from = clip_.file, to = written_] { return copy_recording(from, to, state->stop, state->copied); },
        [this](const CopyEnd &end) {
            const bool stopped = std::exchange(copy_, nullptr)->stop;
            if (end == CopyEnd::Done && !stopped) on_written();
            else on_export_stopped(stopped ? QString() : "copy", {});
        });
}

void VideoPlayback::on_written() {
    complete_ = true;
    player_->close();
    // A lost player may have let go of the recording before.
    if (!player_->letting_go()) on_released();
}

void VideoPlayback::put_in_place() {
    complete_ = false;
    const bool moves = target_ != clip_.file;
    // Replacing another file was agreed to when it was chosen.
    const QString saved = put_recording(written_, target_);
    log_info(QString("Saved the MP4: %1").arg(saved), "GIF");
    if (moves && written_ != clip_.file) {
        if (changed()) discard_recording(clip_.file);
        else QFile::remove(clip_.file);
    }
    drop_wait_bar();
    finish(saved);
}

void VideoPlayback::finish(const QString &saved) {
    switch (then_) {
    case Then::Copy: copy_file(saved); break;
    case Then::OpenFolder:
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(saved).absolutePath()))) break;
        [[fallthrough]];
    case Then::Tell: tell_saved(saved); break;
    }
    end_export(true);
}

void VideoPlayback::on_export_stopped(const QString &code, const QString &message) {
    drop_wait_bar();
    // Only a copy removes what it could not complete.
    if (written_ != clip_.file) QFile::remove(written_);
    if (!code.isEmpty()) {
        log_error(QString("Saving the MP4 failed: %1: %2").arg(code, message), "GIF");
        show_modeless_warning_dialog(playback_toolbar_, tr_text("视频保存失败"),
                                     code == "disk_full" ? failure_message(code, message)
                                     : code == "copy"    ? tr_text("无法保存到所选位置，请换个位置再试。")
                                                         : tr_text("无法保存修改后的视频，原来的视频没有改动。"));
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

#include "gif/record_window.h"
#include "canvas/smart_edit_controller.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/ui_scale.h"
#include "gif/_widgets.h"
#include "gif/camera_bubble.h"
#include "gif/drawing_view.h"
#include "gif/frame_recorder.h"
#include "gif/overlay.h"
#include "gif/gif_playback.h"
#include "gif/gifrecorder.h"
#include "gif/playback_toolbar.h"
#include "gif/record_toolbar.h"
#include "gif/recording_backends.h"
#include "gif/recording_files.h"
#include "gif/recording_session.h"
#include "gif/recording_settings.h"
#include "gif/video_playback.h"
#include "gif/video_recorder.h"
#include "settings/tool_settings.h"
#include "core/file_names.h"
#include "core/save_locations.h"
#include "tools/controller.h"
#include "tools/number.h"
#include "ui/dialogs.h"
#include "ui/wait_bar.h"
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QMimeData>
#include <QPointer>
#include <QScreen>
#include <QUrl>
#include <QWindow>
#include <utility>

namespace jietuba {
namespace {
QString gif_tr(const char *text) { return i18n_tr(text, "GifRecorder"); }
QString tr_text(const char *text) { return i18n_tr(text, "GifRecordWindow"); }

QString rect_text(const QRect &rect) { return QString("QRect(%1, %2, %3, %4)").arg(rect.x()).arg(rect.y()).arg(rect.width()).arg(rect.height()); }
}

QPointer<GifRecordWindow> &active_gif_window() {
    static QPointer<GifRecordWindow> window;
    return window;
}

GifRecordWindow::GifRecordWindow(const QRect &capture_rect, QObject *parent) : QObject(parent), rect_(capture_rect) {
    log_info(T("GifRecordWindow 初始化, 区域={capture_rect}", {{"capture_rect", rect_text(capture_rect)}}), "GIF");

    // Prepares the capture while the selection is adjusted, so recording starts at once.
    recorder_ = new FrameRecorder(this);
    mp4_ = new Mp4Backend;
    session_ = new RecordingSession(new GifBackend(recorder_), mp4_, this);
    session_->set_area(rect_);
    connect(session_, &RecordingSession::status_changed, this, &GifRecordWindow::show_session);
    connect(session_, &RecordingSession::file_needed, this, &GifRecordWindow::on_file_needed);
    connect(session_, &RecordingSession::failed, this, &GifRecordWindow::on_failed);
    connect(session_, &RecordingSession::closed, this, &GifRecordWindow::close_all);

    // Three window layers.
    overlay_ = new CaptureOverlay(rect_);
    connect(overlay_, &CaptureOverlay::rect_changed, this, &GifRecordWindow::on_rect_changed);

    // The drawing layer reuses the screenshot canvas and tools.
    drawing_view_ = new GifDrawingView(rect_);
    set_keeps_front(*drawing_view_);

    record_toolbar_ = new RecordToolbar(&session_->settings());
    connect_record_toolbar();
    drawing_view_->set_panel_host(record_toolbar_);
    connect(drawing_view_, &GifDrawingView::came_forward, this, &GifRecordWindow::raise_over_drawing);
    connect(drawing_view_, &GifDrawingView::passthrough_changed, this, &GifRecordWindow::leave_keys);
    drawing_view_->set_tool_selector([toolbar = QPointer<RecordToolbar>(record_toolbar_)](const QString &tool_id) { return toolbar && toolbar->select_tool(tool_id); });
    drawing_view_->set_shortcut_scope([toolbar = QPointer<RecordToolbar>(record_toolbar_)](const QWidget *window) { return toolbar && toolbar->owns_window(window); });

    overlay_->show();
    drawing_view_->show();
    record_toolbar_->show();
    record_toolbar_->set_record_rect(rect_);
    reposition_toolbar(record_toolbar_);

    // Toolbars recompute their own sizes on scale changes, but the side they stick to is decided here.
    connect(&get_ui_scale(), &UIScaleManager::scale_changed, this, &GifRecordWindow::reposition_current_toolbar);

    show_session();
    log_debug(T("GifRecordWindow 初始化完成"), "GIF");
}

GifRecordWindow::~GifRecordWindow() = default;

bool GifRecordWindow::video_busy() const { return (playback_ && playback_->exporting()) || session_->making_file(); }

bool GifRecordWindow::overlay_visible() const { return overlay_ && overlay_->isVisible(); }

QWidget *GifRecordWindow::current_toolbar() const {
    if (playback_ && playback_->playback_toolbar()) return playback_->playback_toolbar();
    return record_toolbar_;
}

void GifRecordWindow::reposition_current_toolbar() { reposition_toolbar(current_toolbar()); }

// ── Signal wiring ──

void GifRecordWindow::connect_record_toolbar() {
    auto *tb = record_toolbar_;
    connect(tb, &RecordToolbar::record_clicked, session_, &RecordingSession::toggle);
    connect(tb, &RecordToolbar::pause_clicked, session_, &RecordingSession::toggle_pause);
    connect(tb, &RecordToolbar::camera_selected, this, &GifRecordWindow::on_camera_selected);
    connect(tb, &RecordToolbar::camera_look_changed, this, [this] {
        if (camera_) camera_->apply_look();
    });
    connect(session_, &RecordingSession::progress, tb, &RecordToolbar::set_elapsed);
    connect(mp4_, &Mp4Backend::microphone_changed, tb, &RecordToolbar::show_microphone);
    connect(mp4_, &Mp4Backend::admin_in_front, tb, &RecordToolbar::tell_admin_in_front);
    connect(&recorder_->key_tracker(), &KeyTracker::admin_in_front, tb, &RecordToolbar::tell_admin_in_front);
    // The toolbar has taken the new format's size by then.
    connect(&session_->settings(), &RecordingSettings::format_changed, this, &GifRecordWindow::reposition_current_toolbar);
    connect(tb, &RecordToolbar::move_requested, this, &GifRecordWindow::on_move_requested);
    connect(tb, &RecordToolbar::drag_ended, this, &GifRecordWindow::on_drag_ended);
    connect(tb, &RecordToolbar::close_requested, this, &GifRecordWindow::on_close_clicked);
    connect(tb, &RecordToolbar::video_open_requested, this, [this] { use_video_result("open"); });
    connect(tb, &RecordToolbar::video_folder_requested, this, [this] { use_video_result("folder"); });
    connect(tb, &RecordToolbar::video_copy_requested, this, [this] { use_video_result("copy"); });
    connect(tb, &RecordToolbar::video_rerecord_requested, this, &GifRecordWindow::rerecord);
    // Drawing tools.
    connect(tb, &RecordToolbar::tool_selected, this, &GifRecordWindow::on_drawing_tool_selected);
    connect(tb, &RecordToolbar::deactivate_requested, this, [this] {
        log_debug(T("退出绘制模式"), "GIF");
        leave_drawing();
    });
    connect(tb, &RecordToolbar::undo_requested, drawing_view_, &CanvasView::undo);
    connect(tb, &RecordToolbar::redo_requested, drawing_view_, &CanvasView::redo);
    // A selected annotation and the tool both take a style, unless the selection belongs to another tool.
    connect(tb, &RecordToolbar::color_changed, drawing_view_, &CanvasView::apply_toolbar_color);
    connect(tb, &RecordToolbar::width_changed, drawing_view_, [view = drawing_view_](int width) { view->apply_toolbar_width(width); });
    connect(tb, &RecordToolbar::opacity_changed, drawing_view_, [view = drawing_view_](int opacity) { view->apply_toolbar_opacity(opacity / 255.0); });
    // Text tool signals go to SmartEditController.
    connect(tb, &RecordToolbar::font_changed, this, [this](const QFont &font) {
        if (drawing_view_->smart_edit_controller) drawing_view_->smart_edit_controller->on_text_font_changed(font);
    });
    connect(tb, &RecordToolbar::background_changed, this, [this](bool enabled, const QColor &color, int opacity) {
        if (drawing_view_->smart_edit_controller) drawing_view_->smart_edit_controller->on_text_background_changed(enabled, color, opacity);
    });
    connect(tb, &RecordToolbar::outline_changed, this, [this](bool enabled, const QColor &color, double width) {
        if (drawing_view_->smart_edit_controller) drawing_view_->smart_edit_controller->on_text_outline_changed(enabled, color, width);
    });
    connect(tb, &RecordToolbar::shadow_changed, this, [this](bool enabled, const QColor &color) {
        if (drawing_view_->smart_edit_controller) drawing_view_->smart_edit_controller->on_text_shadow_changed(enabled, color);
    });
    // Styles.
    connect(tb, &RecordToolbar::arrow_style_changed, this, [this](const QString &style) { drawing_view_->apply_arrow_style_change_to_selection(style); });
    connect(tb, &RecordToolbar::line_style_changed, this, [this](const QString &style) { drawing_view_->apply_line_style_change_to_selection(style); });
    connect(tb, &RecordToolbar::number_next_changed, this, [this](int next) { NumberTool::set_next_number_and_refresh(drawing_view_->canvas_scene, next); });
    connect(tb, &RecordToolbar::number_style_changed, this, [this](const QString &style) {
        NumberTool::apply_style_change(style, drawing_view_, drawing_view_->canvas_scene->undo_stack);
    });
    connect(tb, &RecordToolbar::menu_closed, this, &GifRecordWindow::leave_keys);
    // On macOS, where it has its native window by now, a click anywhere on it takes the keys.
    if (auto *window = tb->windowHandle()) window->installEventFilter(this);
}

bool GifRecordWindow::eventFilter(QObject *watched, QEvent *event) {
    // Before a widget has it, which a disabled button never does.
    if (event->type() == QEvent::MouseButtonRelease) QMetaObject::invokeMethod(this, &GifRecordWindow::leave_keys, Qt::QueuedConnection);
    return QObject::eventFilter(watched, event);
}

// ── The recording ──

void GifRecordWindow::show_session() {
    const auto &status = session_->status();
    if (resumes_ && !status.switching) {
        resumes_ = false;
        if (status.phase == RecordingPhase::Paused) return session_->toggle_pause();
    }
    if (status.phase == RecordingPhase::Stopping && !session_->making_file()) show_stop_progress();
    else dismiss_stop_progress();
    if (status.phase != RecordingPhase::Finished) {
        unplayable_ = false;
    } else if (status.file.isEmpty()) {
        play_gif();
        tell_why_it_stopped();
        warn_camera_lost();
        return;
    } else if (!unplayable_) {
        play_video();
        warn_microphone_lost();
        warn_camera_lost();
        return;
    }
    const bool locked = session_->area_locked();
    if (status.phase == RecordingPhase::Recording || status.phase == RecordingPhase::Paused) overlay_->set_recording(true, status.phase == RecordingPhase::Paused);
    else if (!locked) overlay_->set_recording(false);
    overlay_->set_mode(locked ? OverlayMode::PASSTHROUGH : OverlayMode::RESIZE);
    record_toolbar_->show_session(status);
    if (locked) return;
    warn_camera_lost();
    leave_drawing();
    reposition_current_toolbar();
    if (status.phase == RecordingPhase::Finished) request_trim_working_set(1000);
}

void GifRecordWindow::tell_why_it_stopped() {
    QString reason;
    switch (recorder_->store()->trouble()) {
    case gifrecorder::StoreTrouble::None: return;
    case gifrecorder::StoreTrouble::DiskFull: reason = tr_text("存放临时文件的磁盘空间不足，已录好的部分都还在。"); break;
    case gifrecorder::StoreTrouble::WriteFailed: reason = tr_text("临时文件写不进磁盘，已录好的部分都还在。"); break;
    case gifrecorder::StoreTrouble::DiskTooSlow: reason = tr_text("磁盘写入太慢，跟不上录制，已录好的部分都还在。"); break;
    }
    show_modeless_warning_dialog(current_toolbar(), tr_text("录制已自动停止"), reason);
}

void GifRecordWindow::warn_microphone_lost() {
    const int seconds = qRound(mp4_->microphone_lost());
    if (seconds < 1) return;
    show_modeless_warning_dialog(current_toolbar(), tr_text("麦克风断开过"), tr_text("录制中麦克风断开过，有 {seconds} 秒没录到。").replace("{seconds}", QString::number(seconds)));
}

// ── The camera ──

void GifRecordWindow::on_camera_selected(const Camera &camera) {
    camera_lost_ = false;
    record_toolbar_->show_camera(camera);
    if (camera.id.isEmpty()) {
        if (camera_) camera_->close_camera();
        return;
    }
    if (!camera_) {
        camera_ = new CameraBubble;
        connect(camera_, &CameraBubble::failed, this, &GifRecordWindow::on_camera_failed);
    }
    camera_->set_area(recorded_rect(rect_));
    camera_->open(camera);
    raise_over_drawing();
}

void GifRecordWindow::on_camera_failed(const QString &code, const QString &message) {
    record_toolbar_->show_camera({});
    if (session_->area_locked()) camera_lost_ = true;
    else show_modeless_warning_dialog(record_toolbar_, tr_text("摄像头无法使用"), failure_message(code, message));
}

void GifRecordWindow::warn_camera_lost() {
    if (std::exchange(camera_lost_, false))
        show_modeless_warning_dialog(current_toolbar(), tr_text("摄像头断开过"), tr_text("录制中摄像头断开了，之后的画面里没有摄像头。"));
}

void GifRecordWindow::rest_camera() {
    if (!camera_ || !camera_->on()) return;
    resting_camera_ = std::make_unique<Camera>(camera_->camera());
    camera_->close_camera();
}

void GifRecordWindow::resume_camera() {
    if (const auto camera = std::exchange(resting_camera_, nullptr)) on_camera_selected(*camera);
}

void GifRecordWindow::raise_over_drawing() {
    if (camera_ && camera_->isVisible()) raise_in_place(*camera_);
    record_toolbar_->raise_with_panels();
}

void GifRecordWindow::leave_drawing() {
    drawing_view_->activate_tool("cursor");
    record_toolbar_->highlight_tool(std::nullopt);
}

void GifRecordWindow::leave_keys() {
    // Already before the first picture.
    if (!session_->area_locked() || session_->status().phase == RecordingPhase::Stopping) return;
    // What the click has opened needs them.
    if (save_dialog_ || asking_ || QApplication::activePopupWidget()) return;
    if (drawing_view_ && drawing_view_->passthrough()) give_keys_back();
}

void GifRecordWindow::on_failed(const QString &message) {
    const QString title = session_->settings().is_mp4() ? tr_text("视频录制失败") : gif_tr("Recording error");
    show_modeless_warning_dialog(record_toolbar_, title, message);
    request_trim_working_set(1000);
}

// ── Geometry ──

void GifRecordWindow::sync_geometry(const QRect &rect, bool reposition) {
    rect_ = rect;
    session_->set_area(rect);
    overlay_->update_rect(rect);
    if (drawing_view_) drawing_view_->update_rect(rect);
    if (camera_) camera_->set_area(recorded_rect(rect));
    // The recording area decides which side the panels open on.
    record_toolbar_->set_record_rect(rect_);
    if (reposition) reposition_current_toolbar();
    record_toolbar_->reposition_panels();
}

void GifRecordWindow::reposition_toolbar(QWidget *toolbar) {
    if (!toolbar) return;
    const QRect r = rect_;
    const int tw = toolbar->width();
    const int th = toolbar->height();
    const int gap = scaled(4);

    // The screen under the recording area's centre, not always the primary one.
    QScreen *screen = QApplication::screenAt(r.center());
    if (!screen) screen = QApplication::primaryScreen();
    const QRect screen_rect = screen->geometry();

    // The tallest settings panel is placed together with the toolbar.
    auto *record_toolbar = qobject_cast<RecordToolbar *>(toolbar);
    const int panel_extra = record_toolbar ? record_toolbar->get_max_panel_height() : 0;

    // Horizontally centred x for the above / below placements.
    int x_center = r.left() + python_floordiv(r.width() - tw, 2);
    x_center = std::max(screen_rect.left(), std::min(x_center, screen_rect.right() - tw));

    int x, y;
    bool toolbar_below;
    const int y_below = r.bottom() + gap;
    if (y_below + th + panel_extra <= screen_rect.bottom()) {
        // Below the recording area.
        x = x_center, y = y_below, toolbar_below = true;
    } else if (r.top() - th - gap >= screen_rect.top()) {
        // Above it.
        x = x_center, y = r.top() - th - gap, toolbar_below = false;
    } else {
        // Left or right when the area fills the screen height, vertically centred on it.
        int y_mid = r.top() + python_floordiv(r.height() - th, 2);
        y_mid = std::max(screen_rect.top(), std::min(y_mid, screen_rect.bottom() - th));
        if (r.left() - tw - gap >= screen_rect.left()) {
            x = r.left() - tw - gap, y = y_mid, toolbar_below = false;
        } else if (r.right() + gap + tw <= screen_rect.right()) {
            x = r.right() + gap, y = y_mid, toolbar_below = true;
        } else {
            // Nothing fits outside (a full-screen area): inside along the bottom edge, above the taskbar.
            const int bottom = std::min(r.bottom(), screen->availableGeometry().bottom());
            x = x_center;
            y = std::max(screen_rect.top(), bottom - th - scaled(10));
            toolbar_below = false;
        }
    }
    if (record_toolbar) record_toolbar->set_toolbar_side(toolbar_below);
    else if (auto *playback_toolbar = qobject_cast<PlaybackToolbar *>(toolbar)) playback_toolbar->set_toolbar_side(toolbar_below);
    toolbar->move(x, y);
}

void GifRecordWindow::on_rect_changed(const QRect &rect) {
    if (session_->area_locked() || playback_) return;
    sync_geometry(rect);
    leave_drawing();
}

void GifRecordWindow::on_move_requested(const QPoint &delta) {
    if (session_->area_locked() || playback_) return;
    // While dragging the toolbar follows without smart placement; on_drag_ended aligns it.
    sync_geometry(rect_.translated(delta), false);
    record_toolbar_->move(record_toolbar_->pos() + delta);
}

void GifRecordWindow::on_drag_ended() { reposition_current_toolbar(); }

void GifRecordWindow::show_stop_progress() {
    if (stop_bar_) return;
    auto *bar = new WaitBar;
    bar->set_progress(0, 0);
    bar->center_on(rect_.center());
    // The bar shows after about 400 ms so capture has stopped and it is not recorded.
    bar->show_after(400);
    stop_bar_ = bar;
}

void GifRecordWindow::dismiss_stop_progress() {
    if (!stop_bar_) return;
    auto *bar = stop_bar_.data();
    stop_bar_ = nullptr;
    bar->set_progress(1, 1);
    bar->dismiss();
    bar->deleteLater();
}

// ── The video file ──

void GifRecordWindow::on_file_needed() {
    auto *config = get_tool_settings_manager();
    const QString stem = file_names::stem(*config, file_names::Video);
    QString path = save_locations::direct_path(*config, save_locations::Recording, stem, ".mp4");
    ask_where_ = path.isEmpty();
    asked_name_ = ON_MAC ? stem + ".mp4" : QString();
    // Saving it asks, after the playback. The recording waits under another name on macOS, where the system would ask
    // whether to replace it.
    if (ask_where_) path = save_locations::waiting_path(*config, save_locations::Recording, ON_MAC ? stem + "_original" : stem, ".mp4");
    if (!path.isEmpty()) {
        session_->set_file(path);
        return;
    }
    // Opened without a nested event loop: the window may close while it is up.
    auto *dialog = video_file_dialog(record_toolbar_, save_locations::dialog_folder(*config, save_locations::Recording), stem + ".mp4");
    connect(dialog, &QDialog::accepted, this, &GifRecordWindow::on_file_chosen);
    connect(dialog, &QDialog::rejected, session_, &RecordingSession::cancel);
    save_dialog_ = dialog;
    come_forward_for(*dialog);
    dialog->open();
}

void GifRecordWindow::on_file_chosen() {
    QString path = save_dialog_->selectedFiles().value(0);
    if (path.isEmpty()) {
        session_->cancel();
        return;
    }
    if (!path.toLower().endsWith(".mp4")) path += ".mp4";
    save_locations::remember_file(*get_tool_settings_manager(), save_locations::Recording, path);
    if (QFileInfo::exists(path)) {
        session_->cancel();
        show_modeless_warning_dialog(record_toolbar_, tr_text("视频录制"), tr_text("目标文件已存在，请选择新的文件名。"));
        return;
    }
    session_->set_file(path);
}

void GifRecordWindow::use_video_result(const QString &action) {
    const QString path = session_->status().file;
    if (path.isEmpty()) return;
    if (!QFileInfo(path).isFile()) {
        show_modeless_warning_dialog(current_toolbar(), tr_text("视频录制"), tr_text("视频文件不存在，可能已被移动或删除。"));
        return;
    }
    if (action == "copy") {
        auto *mime = new QMimeData;
        mime->setUrls({QUrl::fromLocalFile(path)});
        QApplication::clipboard()->setMimeData(mime);
        record_toolbar_->show_video_copied();
        return;
    }
    const QString target = action == "folder" ? QFileInfo(path).absolutePath() : path;
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(target)))
        show_modeless_warning_dialog(current_toolbar(), tr_text("视频录制"), tr_text("无法打开，请检查默认播放器或文件管理器。"));
}

bool GifRecordWindow::confirm_discard() {
    if (asking_) return false;
    asking_ = true;
    // The question must not get into the recording.
    const bool pauses = session_->status().phase == RecordingPhase::Recording;
    if (pauses) session_->toggle_pause();
    const QPointer<GifRecordWindow> alive(this);
    const bool sure = confirm_unless_remembered(current_toolbar(), RememberedQuestion::DISCARD_RECORDING, tr_text("不保留这段录像？"),
                                                session_->settings().is_mp4() ? tr_text(ON_MAC ? "录像会移到废纸篓。" : "录像会移到回收站。") : tr_text("丢弃后无法找回。"));
    if (!alive || !overlay_) return false;
    asking_ = false;
    if (!sure && pauses) {
        // Answered before it has paused, it goes on once it has.
        resumes_ = session_->status().switching;
        if (session_->status().phase == RecordingPhase::Paused) session_->toggle_pause();
    }
    return sure;
}

void GifRecordWindow::on_close_clicked() {
    const auto phase = session_->status().phase;
    const bool kept = phase == RecordingPhase::Finished && !playback_;
    const bool recorded = phase == RecordingPhase::Recording || phase == RecordingPhase::Paused || phase == RecordingPhase::Stopping || playback_;
    if (recorded && !confirm_discard()) return;
    if (auto *playback = std::exchange(playback_, nullptr)) {
        playback->disconnect(this);
        playback->drop();
    } else if (!kept) {
        unwanted_ = session_->file();
    }
    close_all();
}

void GifRecordWindow::rerecord() {
    if (video_busy() || (playback_ && !confirm_discard())) return;
    log_info(T("重新录制"), "GIF");
    // The toolbars change places without a gap between them.
    if (auto *done = std::exchange(playback_, nullptr)) {
        done->disconnect(this);
        when_painted(*record_toolbar_, done, [done] { done->drop(); });
    }
    drawing_view_->clear_all();
    drawing_view_->update_rect(rect_);
    drawing_view_->show();
    session_->reset();
    record_toolbar_->show();
    // It may not have been hidden yet, and the playback goes with its next paint.
    record_toolbar_->update();
    reposition_toolbar(record_toolbar_);
    resume_camera();
}

// ── Drawing tools ──

void GifRecordWindow::on_drawing_tool_selected(const QString &tool_id) {
    log_debug(T("绘制工具: {tool_id}", {{"tool_id", tool_id}}), "GIF");
    drawing_view_->activate_tool(tool_id);
    record_toolbar_->restore_active_tool_state(tool_id, &drawing_view_->tool_controller()->ctx, drawing_view_->canvas_scene);
}

// ── Playback ──

void GifRecordWindow::set_playback(PlaybackController *playback) {
    playback_ = playback;
    connect(playback, &PlaybackController::close_requested, this, &GifRecordWindow::on_close_clicked);
    connect(playback, &PlaybackController::finished, this, &GifRecordWindow::close_all);
    connect(playback, &PlaybackController::rerecord_requested, this, &GifRecordWindow::rerecord);
}

void GifRecordWindow::drop_playback() {
    if (!playback_) return;
    playback_->teardown();
    // It may have asked for this itself.
    std::exchange(playback_, nullptr)->deleteLater();
}

void GifRecordWindow::make_room_for_playback() {
    // Nothing goes until the playback is there: no gap between the toolbars, and what was drawn is in the picture too.
    when_painted(*playback_->playback_toolbar(), this, [this, playback = playback_] {
        // Already left again: the recording layers are in use.
        if (playback_ != playback) return;
        record_toolbar_->hide();
        drawing_view_->hide();
        rest_camera();
    });
    leave_drawing();
    overlay_->set_recording(false);
    overlay_->set_mode(OverlayMode::PASSTHROUGH);
}

void GifRecordWindow::play_gif() {
    auto *playback = new GifPlayback(rect_, recorder_, [this](QWidget *toolbar) { reposition_toolbar(toolbar); }, this);
    set_playback(playback);
    const auto &settings = session_->settings();
    playback->start_playback(settings.cursor(), settings.format() == RecordingFormat::WebP ? gifrecorder::AnimationFormat::WebP : gifrecorder::AnimationFormat::Gif);
    make_room_for_playback();
}

void GifRecordWindow::play_video() {
    const auto options = session_->settings().video();
    const VideoClip clip{session_->status().file, options.fps, options.bitrate_for(recorded_pixels(rect_)), options.hardware, mp4_->clicks(), mp4_->keys(), ask_where_, asked_name_};
    auto *playback = new VideoPlayback(clip, rect_, [this](QWidget *toolbar) { reposition_toolbar(toolbar); }, this);
    set_playback(playback);
    // Until then the toolbar still says that the video is being saved.
    connect(playback, &VideoPlayback::opened, this, [this] {
        make_room_for_playback();
        request_trim_working_set(1000);
    });
    // The recording itself is safe: the toolbar offers to open it elsewhere.
    connect(playback, &VideoPlayback::failed, this, [this] {
        drop_playback();
        unplayable_ = true;
        rest_camera();
        drawing_view_->show();
        record_toolbar_->show();
        show_session();
    });
    playback->open();
}

// ── Closing ──

void GifRecordWindow::close_all() {
    if (playback_ && playback_->exporting()) {
        playback_->close_after_export();
        return;
    }
    if (!overlay_) return;
    // Closing it gives the recording up.
    if (save_dialog_) save_dialog_->reject();
    // An MP4 is written to its end first; closed() comes back here.
    const bool closes = session_->close();
    // A recording that is thrown away is out of sight before that.
    if (closes || !unwanted_.isEmpty()) {
        for (QWidget *w : std::initializer_list<QWidget *>{overlay_, drawing_view_, camera_, record_toolbar_})
            if (w) w->hide();
    }
    if (!closes) return;
    if (QFileInfo::exists(unwanted_)) discard_recording(unwanted_);
    log_info(T("关闭 GIF 窗口"), "GIF");
    dismiss_stop_progress();
    disconnect(session_, nullptr, this, nullptr);

    drop_playback();
    auto *overlay = overlay_;
    auto *drawing_view = drawing_view_;
    auto *camera = camera_;
    auto *record_toolbar = record_toolbar_;

    overlay_ = nullptr;
    drawing_view_ = nullptr;
    camera_ = nullptr;
    record_toolbar_ = nullptr;

    if (active_gif_window() == this) {
        active_gif_window() = nullptr;
        log_debug(T("清除 app._gif_window"), "GIF");
    }

    for (QObject *w : std::initializer_list<QObject *>{overlay, drawing_view, camera, record_toolbar})
        if (w) w->deleteLater();

    request_trim_working_set(1000);
    emit closed();
    deleteLater();
}
}

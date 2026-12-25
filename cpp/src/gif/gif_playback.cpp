#include "gif/gif_playback.h"
#include "core/file_names.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/save_locations.h"
#include "core/ui_theme.h"
#include "gif/composer.h"
#include "gif/cursor_overlay.h"
#include "gif/frame_recorder.h"
#include "gif/playback_engine.h"
#include "gif/playback_toolbar.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QPixmap>
#include <QPointer>
#include <algorithm>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "GifRecorder"); }

bool is_webp(const QString &path) { return path.endsWith(".webp", Qt::CaseInsensitive); }
}

GifPlayback::GifPlayback(const QRect &rect, FrameRecorder *recorder, RepositionFn reposition_fn, QObject *parent)
    : PlaybackController(rect, std::move(reposition_fn), parent), recorder_(recorder) {}

GifPlayback::~GifPlayback() { GifPlayback::teardown(); }

QLabel *GifPlayback::preview_label() const { return static_cast<QLabel *>(picture_); }

CursorOverlay *GifPlayback::cursor_overlay() const { return static_cast<CursorOverlay *>(mouse_); }

void GifPlayback::start_playback(bool show_cursor, gifrecorder::AnimationFormat format) {
    format_ = format;
    auto &frames = recorder_->frames();
    log_info(T("切换到回放模式, {frame_count} 帧", {{"frame_count", static_cast<qlonglong>(frames.size())}}), "GIF");

    auto *preview = new QLabel;
    prepare_layer(*preview);
    preview->setAttribute(Qt::WA_TranslucentBackground, false);
    set_own_style(preview, "background: black;");
    preview->setAlignment(Qt::AlignCenter);
    preview->setGeometry(rect_);

    auto *cursor = new CursorOverlay;
    cursor->update_rect(rect_);
    cursor->set_cursor_visible(show_cursor);

    auto *toolbar = new PlaybackToolbar(PlaybackToolbar::Kind::Gif);
    toolbar->set_cursor_shown(show_cursor);
    toolbar->set_total_frames(static_cast<int>(frames.size()), recorder_->fps(), recorder_->total_duration_ms());
    connect(toolbar, &PlaybackToolbar::cursor_toggled, cursor, &CursorOverlay::set_cursor_visible);

    engine_ = new PlaybackEngine(this);
    engine_->load(&frames, recorder_->store());
    engine_->set_display_size(preview->width(), preview->height());
    connect(engine_, &PlaybackEngine::frame_ready, this, &GifPlayback::on_frame_ready);
    connect(engine_, &PlaybackEngine::frame_changed, this, &GifPlayback::on_playback_frame_index);
    connect(engine_, &PlaybackEngine::playback_finished, this, &GifPlayback::on_playback_finished);

    // The first frame is there before its window is.
    preview->setPixmap(QPixmap::fromImage(engine_->get_frame_image(0, preview->width(), preview->height())));
    // The recorder leaves out the outermost pixels.
    set_keys(recorder_->key_tracker().recorded(), rect_.adjusted(1, 1, -1, -1));
    show_layers(preview, cursor, toolbar);
    update_overlays_for_frame(0);
}

void GifPlayback::teardown() {
    PlaybackController::teardown();
    if (!engine_) return;
    disconnect(engine_, nullptr, this, nullptr);
    engine_->cleanup();
    engine_->deleteLater();
    engine_ = nullptr;
}

// ── Playback ──

void GifPlayback::toggle_play() {
    if (!engine_) return;
    if (engine_->is_playing()) {
        log_debug(T("回放暂停"), "GIF");
        engine_->pause();
    } else {
        log_debug(T("回放开始"), "GIF");
        engine_->play();
    }
}

void GifPlayback::set_speed(double speed) {
    if (engine_) engine_->set_speed(speed);
}

void GifPlayback::seek(int index) {
    log_debug(T("跳转帧: {index}", {{"index", index}}), "GIF");
    if (!engine_) return;
    engine_->seek(index);
    if (!engine_->is_playing()) render_frame(index);
}

void GifPlayback::set_trim(int start, int end) {
    if (engine_) engine_->set_trim(start, end);
}

void GifPlayback::render_frame(int index) {
    if (!engine_ || !preview_label()) return;
    try {
        const int w = preview_label()->width();
        const int h = preview_label()->height();
        const QImage img = engine_->get_frame_image(index, w, h);
        if (img.isNull()) return;
        preview_label()->setPixmap(QPixmap::fromImage(img));
        update_overlays_for_frame(index);
    } catch (const std::exception &e) {
        log_error(T("帧渲染失败 index={index}: {e}", {{"index", index}, {"e", QString::fromUtf8(e.what())}}), "GIF");
    }
}

void GifPlayback::on_frame_ready(const QImage &image, int index) {
    if (preview_label()) preview_label()->setPixmap(QPixmap::fromImage(image));
    update_overlays_for_frame(index);
    update_playhead(index);
}

void GifPlayback::on_playback_frame_index(int index) {
    if (engine_ && !engine_->is_playing()) update_playhead(index);
}

void GifPlayback::update_playhead(int index) {
    if (!playback_toolbar_) return;
    const auto &frames = recorder_->frames();
    const int total = static_cast<int>(frames.size());
    const int fps = recorder_->fps();
    const int current_ms = index < total ? frames[static_cast<size_t>(index)].elapsed_ms : -1;
    playback_toolbar_->set_playhead(index, total, fps, current_ms);
}

void GifPlayback::on_playback_finished() {
    log_debug(T("回放结束"), "GIF");
    const int start = engine_ ? engine_->trim_start() : 0;
    if (engine_) {
        engine_->seek(start);
        render_frame(start);
    }
    if (playback_toolbar_) playback_toolbar_->set_playing(false);
    update_playhead(start);
}

void GifPlayback::update_overlays_for_frame(int index) {
    if (!cursor_overlay()) return;
    const auto &frames = recorder_->frames();
    const bool known = 0 <= index && index < static_cast<int>(frames.size());
    cursor_overlay()->set_frame_cursor(known ? frames[static_cast<size_t>(index)].cursor : std::nullopt);
    if (known && keys_layer_) keys_layer_->set_time(frames[static_cast<size_t>(index)].elapsed_ms * TICKS_PER_MS);
}

// ── Export: save / copy ──

void GifPlayback::save() {
    if (exporting() || !playback_toolbar_) return;
    auto &config = *get_tool_settings_manager();
    const QString stem = file_names::stem(config, file_names::Gif);
    const QString ext = extension();
    QString path = save_locations::direct_path(config, save_locations::Recording, stem, ext);
    if (path.isEmpty()) {
        const QPointer<GifPlayback> alive(this);
        const QString suggested = QDir(save_locations::dialog_folder(config, save_locations::Recording)).filePath(stem + ext);
        path = (is_webp(ext) ? get_save_file_name(playback_toolbar_, tr_text("Save WebP"), suggested, tr_text("WebP animation (*.webp)"))
                             : get_save_file_name(playback_toolbar_, tr_text("Save GIF"), suggested, tr_text("GIF animation (*.gif)")))
                   .first;
        if (!alive || !playback_toolbar_ || exporting()) return;
        if (path.isEmpty()) {
            log_debug(T("保存取消"), "GIF");
            return;
        }
        save_locations::remember_file(config, save_locations::Recording, path);
    }
    log_info(T("保存 GIF: {path}", {{"path", path}}), "GIF");
    compose_and_export(path, false);
}

void GifPlayback::copy() {
    if (exporting() || !playback_toolbar_) return;
    const QString out = make_save_path(extension());
    log_info(T("复制 GIF → {out}", {{"out", out}}), "GIF");
    compose_and_export(out, true);
}

void GifPlayback::compose_and_export(const QString &output_path, bool copy_to_clipboard) {
    const auto &frames = recorder_->frames();
    const auto store = recorder_->store();
    const auto copy_text = copy_to_clipboard ? QString("True") : QString("False");
    if (store)
        log_info(T("开始导出 GIF: frames={frame_count}, copy={copy_to_clipboard}, store=有", {{"frame_count", static_cast<qlonglong>(frames.size())}, {"copy_to_clipboard", copy_text}}), "GIF");
    else
        log_info(T("开始导出 GIF: frames={frame_count}, copy={copy_to_clipboard}, store=无", {{"frame_count", static_cast<qlonglong>(frames.size())}, {"copy_to_clipboard", copy_text}}), "GIF");

    if (frames.empty()) {
        log_warning(T("帧列表为空，中止导出"), "GIF");
        return;
    }

    // The trim range.
    const int last = static_cast<int>(frames.size()) - 1;
    auto [trim_start, trim_end] = playback_toolbar_->get_trim_range();
    trim_start = std::max(0, std::min(trim_start, last));
    trim_end = std::max(trim_start, std::min(trim_end, last));
    log_info(T("导出裁剪范围: [{trim_start}, {trim_end}]，共 {frame_count} 帧", {{"trim_start", trim_start}, {"trim_end", trim_end}, {"frame_count", trim_end - trim_start + 1}}), "GIF");

    // Cursor export parameters.
    ComposeOptions options;
    // A name typed with the other suffix is that format.
    options.format = is_webp(output_path) ? gifrecorder::AnimationFormat::WebP : gifrecorder::AnimationFormat::Gif;
    options.path = output_path;
    options.store = store;
    options.frame_start = trim_start;
    options.frame_end = trim_end;
    // Read from the toolbar, which a new recording builds afresh.
    options.speed_multiplier = playback_toolbar_->speed();
    if (shows_keys()) options.pictures = keys_layer_->marks();
    if (playback_toolbar_->cursor_shown() && store) {
        const int src_w = store->width();
        const int gif_width = DEFAULT_GIF_WIDTH;
        const double scale = src_w > 0 && gif_width > 0 ? static_cast<double>(gif_width) / src_w : 1.0;

        options.cursor_sprites = rasterize_cursor_sprites(scale);

        std::vector<std::optional<CursorSnapshot>> cursors;
        cursors.reserve(frames.size());
        for (const auto &frame : frames) cursors.push_back(frame.cursor);
        const auto burst_states = compute_burst_states(cursors);
        std::vector<std::optional<gifrecorder::CursorInfo>> cursor_infos;
        cursor_infos.reserve(cursors.size());
        for (size_t i = 0; i < cursors.size(); ++i) {
            const auto &cur = cursors[i];
            if (!cur || !cur->visible) {
                cursor_infos.emplace_back(std::nullopt);
            } else {
                const auto [bf, bs] = burst_states[i];
                cursor_infos.emplace_back(gifrecorder::CursorInfo{static_cast<int>(cur->x * scale), static_cast<int>(cur->y * scale), cur->press, cur->scroll, bf, bs});
            }
        }

        int n_active = 0;
        for (int i = trim_start; i <= trim_end; ++i)
            if (cursor_infos[static_cast<size_t>(i)]) ++n_active;
        log_info(T("鼠标导出: {n_active}/{frame_count} 帧有光标", {{"n_active", n_active}, {"frame_count", trim_end - trim_start + 1}}), "GIF");
        options.cursor_infos = std::move(cursor_infos);
    }

    // Closing or re-recording clears the store that the encoder is still reading.
    begin_export();
    auto *dialog = new ComposerProgressDialog;
    connect(dialog, &ComposerProgressDialog::composed, this, [this, output_path, copy_to_clipboard](const ComposeResult &result) {
        if (std::holds_alternative<std::monostate>(result)) {
            log_warning(T("GIF 导出取消或失败"), "GIF");
            end_export(false);
            return;
        }
        log_info(T("GIF 导出完成: {result}", {{"result", output_path}}), "GIF");
        // A saved file is named in a message: the window closes, and nothing else shows where it went.
        if (copy_to_clipboard) copy_file(output_path, is_webp(output_path) ? "image/webp" : "image/gif");
        else tell_saved(output_path);
        end_export(true);
    });
    dialog->start(std::move(options), rect_.center());
}

QString GifPlayback::make_save_path(const QString &ext) {
    QString save_dir;
    try {
        save_dir = save_locations::folder(*get_tool_settings_manager(), save_locations::Recording);
    } catch (const std::exception &e) {
        log_exception(e, T("获取截图保存路径"));
        save_dir = QDir(QDir::homePath()).filePath("Desktop");
    }
    QDir().mkpath(save_dir);
    return save_locations::first_free_path(save_dir, file_names::stem(*get_tool_settings_manager(), file_names::Gif), ext);
}
}

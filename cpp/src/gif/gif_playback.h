#pragma once
#include "gif/gifrecorder.h"
#include "gif/playback_controller.h"
#include <QImage>
#include <utility>

class QLabel;

// Plays back the frames of a GIF or WebP recording in memory, and writes the file the user asks for.
namespace jietuba {
class CursorOverlay;
class FrameRecorder;
class PlaybackEngine;

class GifPlayback : public PlaybackController {
    Q_OBJECT
public:
    GifPlayback(const QRect &rect, FrameRecorder *recorder, RepositionFn reposition_fn, QObject *parent = nullptr);
    ~GifPlayback() override;
    // Shows the first frame of the recorder's recording, with the cursor switch as given; it is saved and copied as format.
    void start_playback(bool show_cursor = true, gifrecorder::AnimationFormat format = gifrecorder::AnimationFormat::Gif);
    void teardown() override;
    PlaybackEngine *engine() const { return engine_; }
    CursorOverlay *cursor_overlay() const;
protected:
    void toggle_play() override;
    void set_speed(double speed) override;
    void seek(int index) override;
    void set_trim(int start, int end) override;
    void save() override;
    void copy() override;
private:
    // A still preview of one frame (seek / first frame / after pausing), decoded from the store.
    void render_frame(int index);
    // The resident decoder produced a frame: show it.
    void on_frame_ready(const QImage &image, int index);
    // frame_changed: only the progress (seek / paused).
    void on_playback_frame_index(int index);
    void update_playhead(int index);
    void on_playback_finished();
    void update_overlays_for_frame(int index);
    // Shows the progress bar while exporting, then writes the file or copies it.
    void compose_and_export(const QString &output_path, bool copy_to_clipboard);
    // A path in the screenshot save directory (created if missing).
    static QString make_save_path(const QString &ext);
    QString extension() const { return format_ == gifrecorder::AnimationFormat::WebP ? ".webp" : ".gif"; }

    QLabel *preview_label() const;
    PlaybackEngine *engine_ = nullptr;
    FrameRecorder *recorder_;
    gifrecorder::AnimationFormat format_ = gifrecorder::AnimationFormat::Gif;
};
}

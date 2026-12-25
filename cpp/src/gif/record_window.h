#pragma once
#include <QEventLoopLocker>
#include <QObject>
#include <QPointer>
#include <QRect>

class QFileDialog;

// The recording window: the selection border, the drawing layer and the toolbar around one area, and what they
// show at each stage of the RecordingSession. PlaybackController holds what follows: the playback and its export.
namespace jietuba {
class CaptureOverlay;
class FrameRecorder;
class GifDrawingView;
class Mp4Backend;
class PlaybackController;
class RecordingSession;
class RecordToolbar;
class WaitBar;

class GifRecordWindow : public QObject {
    Q_OBJECT
public:
    explicit GifRecordWindow(const QRect &capture_rect, QObject *parent = nullptr);
    // A file is being recorded or exported, which closing or quitting must not lose.
    bool video_busy() const;
    bool overlay_visible() const;
    void close_all();
signals:
    void closed();
private:
    // The playback's while there is one.
    QWidget *current_toolbar() const;
    void reposition_current_toolbar();
    void connect_record_toolbar();
    // Shows the stage of the recording on every layer.
    void show_session();
    // Back to pass-through.
    void leave_drawing();
    void sync_geometry(const QRect &rect, bool reposition = true);
    // Below the selection first, then above, left, right; inside its bottom edge when it fills the screen.
    void reposition_toolbar(QWidget *toolbar);
    void on_rect_changed(const QRect &rect);
    // The drag handle moves the selection and the toolbar together.
    void on_move_requested(const QPoint &delta);
    void on_drag_ended();
    void on_file_needed();
    void on_file_chosen();
    void on_failed(const QString &message);
    // Told after the recording, so that the warning is not in the picture.
    void warn_microphone_lost();
    // A frameless progress bar, shown late so it is not recorded at the end.
    void show_stop_progress();
    void dismiss_stop_progress();
    void use_video_result(const QString &action);
    void rerecord();
    void on_drawing_tool_selected(const QString &tool_id);
    // Takes the place of the recording layers.
    void make_room_for_playback();
    void play_gif();
    void play_video();
    void set_playback(PlaybackController *playback);
    void drop_playback();

    // The application lives until the recording is saved or dropped.
    QEventLoopLocker hold_;
    QRect rect_;
    // The session's GIF recorder, whose frames playback shows.
    FrameRecorder *recorder_ = nullptr;
    RecordingSession *session_ = nullptr;
    Mp4Backend *mp4_ = nullptr;
    QPointer<QFileDialog> save_dialog_;
    QPointer<WaitBar> stop_bar_;
    CaptureOverlay *overlay_ = nullptr;
    GifDrawingView *drawing_view_ = nullptr;
    RecordToolbar *record_toolbar_ = nullptr;
    // From the end of a recording to the next one.
    PlaybackController *playback_ = nullptr;
    // The video could not be played: the toolbar's result row stands in.
    bool unplayable_ = false;
};

// The single recording window, kept here so it outlives the screenshot window that opened it.
QPointer<GifRecordWindow> &active_gif_window();
}

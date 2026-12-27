#pragma once
#include <QEventLoopLocker>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <memory>

class QFileDialog;

// The recording window: the selection border, the drawing layer and the toolbar around one area, and what they
// show at each stage of the RecordingSession. PlaybackController holds what follows: the playback and its export.
namespace jietuba {
class CameraBubble;
class CaptureOverlay;
class FrameRecorder;
class GifDrawingView;
class Mp4Backend;
class PlaybackController;
class RecordingSession;
class RecordToolbar;
class WaitBar;
struct Camera;

class GifRecordWindow : public QObject {
    Q_OBJECT
public:
    explicit GifRecordWindow(const QRect &capture_rect, QObject *parent = nullptr);
    ~GifRecordWindow() override;
    // A file is being recorded or exported.
    bool video_busy() const;
    bool overlay_visible() const;
    // Asks nothing: the file of a video stays, even if it has not been saved.
    void close_all();
signals:
    void closed();
protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    // The playback's while there is one.
    QWidget *current_toolbar() const;
    void reposition_current_toolbar();
    void connect_record_toolbar();
    // Shows the stage of the recording on every layer.
    void show_session();
    // Back to pass-through.
    void leave_drawing();
    // What is typed next belongs to the program being recorded, and is shown only there.
    void leave_keys();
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
    void tell_why_it_stopped();
    void warn_microphone_lost();
    void on_camera_selected(const Camera &camera);
    // While recording it only leaves the picture; told once that has ended.
    void on_camera_failed(const QString &code, const QString &message);
    void warn_camera_lost();
    // The camera is off while there is something to play, and back for the next recording.
    void rest_camera();
    void resume_camera();
    // The drawing layer covers both when it comes to the front.
    void raise_over_drawing();
    // A frameless progress bar, shown late so it is not recorded at the end.
    void show_stop_progress();
    void dismiss_stop_progress();
    void use_video_result(const QString &action);
    // The user leaves: what is not saved is thrown away.
    void on_close_clicked();
    // False also when this closes meanwhile.
    bool confirm_discard();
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
    // From the first time a camera is chosen.
    CameraBubble *camera_ = nullptr;
    std::unique_ptr<Camera> resting_camera_;
    bool camera_lost_ = false;
    RecordToolbar *record_toolbar_ = nullptr;
    // From the end of a recording to the next one.
    PlaybackController *playback_ = nullptr;
    // The video could not be played: the toolbar's result row stands in, which says that it is saved.
    bool unplayable_ = false;
    // The video is not where the user wants it yet, and what to suggest then.
    bool ask_where_ = false;
    QString asked_name_;
    bool asking_ = false;
    // The recording was to pause only for a question, which has been answered.
    bool resumes_ = false;
    // The file of a recording to throw away once it is finished.
    QString unwanted_;
};

// The single recording window, kept here so it outlives the screenshot window that opened it.
QPointer<GifRecordWindow> &active_gif_window();
}

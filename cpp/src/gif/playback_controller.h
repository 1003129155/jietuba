#pragma once
#include "gif/key_tracker.h"
#include "gif/marks.h"
#include <QElapsedTimer>
#include <QObject>
#include <QRect>
#include <QString>
#include <functional>

class QWidget;

// Playing back a finished recording over its area: the picture, the layers for the keys and the mouse above it and the toolbar.
// It lasts until the recording is saved or thrown away; GifPlayback and VideoPlayback know the material.
namespace jietuba {
class PlaybackToolbar;
enum class KeyPlace;

class PlaybackController : public QObject {
    Q_OBJECT
public:
    using RepositionFn = std::function<void(QWidget *)>;
    // reposition_fn places the toolbar next to the area.
    PlaybackController(const QRect &rect, RepositionFn reposition_fn, QObject *parent = nullptr);
    ~PlaybackController() override;
    PlaybackToolbar *playback_toolbar() const { return playback_toolbar_; }
    // A file is being written, which closing waits for.
    bool exporting() const { return exporting_; }
    void close_after_export() { close_after_export_ = true; }
    // Takes everything off the screen.
    virtual void teardown();
    // The same, and throws the recording away. This deletes itself afterwards.
    virtual void drop();
signals:
    // The user leaves without having saved.
    void close_requested();
    // The recording is saved, or closing was waiting for an export that has ended: the whole window should close.
    void finished();
    // The playback stays on the screen until it is torn down or dropped.
    void rerecord_requested();
protected:
    // Makes layer a window of its own over the area.
    static void prepare_layer(QWidget &layer);
    // For show_layers(): the keys of the recording, shown over area if any were asked for. density is the MarkOverlay's.
    void set_keys(RecordedKeys keys, const QRect &area, double density = 1);
    bool shows_keys() const { return keys_layer_ && !keys_layer_->marks().marks.empty(); }
    // Puts the layers and the toolbar on the screen; they belong to this from here on.
    void show_layers(QWidget *picture, QWidget *mouse, PlaybackToolbar *toolbar);
    void begin_export();
    // Goes back to the playback, or finishes when it is done or closing was asked for meanwhile.
    void end_export(bool done);
    // Puts the file on the clipboard, with its bytes as mime_type if one is given and it is not too large for that.
    static void copy_file(const QString &path, const QString &mime_type = {});
    // Names the file in a message by the cursor.
    static void tell_saved(const QString &path);

    // From the toolbar; positions are the slider's.
    virtual void toggle_play() = 0;
    virtual void set_speed(double speed) = 0;
    virtual void seek(int position) = 0;
    virtual void set_trim(int start, int end) = 0;
    virtual void save() = 0;
    virtual void copy() = 0;
    // end_export() follows once that is done.
    virtual void cancel_export() = 0;

    const QRect rect_;
    QWidget *picture_ = nullptr;
    QWidget *mouse_ = nullptr;
    MarkOverlay *keys_layer_ = nullptr;
    PlaybackToolbar *playback_toolbar_ = nullptr;
private:
    // While a file is being written, gives that up.
    void close();
    void rerecord();
    void show_keys(KeyPlace place);

    RecordedKeys keys_;
    double density_ = 1;
    RepositionFn reposition_fn_;
    bool exporting_ = false;
    bool close_after_export_ = false;
    // Since an export was given up or failed.
    QElapsedTimer export_stopped_;
};
}

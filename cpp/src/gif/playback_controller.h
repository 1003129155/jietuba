#pragma once
#include "gif/key_tracker.h"
#include "gif/marks.h"
#include <QObject>
#include <QRect>
#include <QString>
#include <functional>

class QWidget;

// Playing back a finished recording over its area: the picture, the layers for the keys and the mouse above it and the toolbar.
// It lasts until the recording is saved, closed or made again; GifPlayback and VideoPlayback know the material.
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
    // The recording on disk is without the keys it is played with, and closing should put them in first.
    virtual bool saves_on_close() const { return false; }
    // Does that; close_requested() follows. Where it does not work the playback stays, and closing no longer saves.
    virtual void save_to_close() {}
    // Takes everything off the screen.
    virtual void teardown();
    // Names the file in a message by the cursor, or in the corner of corner_area.
    static void tell_saved(const QString &path, const QRect &corner_area = {});
signals:
    // The user is done or the recording is saved: the whole window should close.
    void close_requested();
    // The playback stays on the screen until it is torn down.
    void rerecord_requested();
protected:
    // Makes layer a window of its own over the area.
    static void prepare_layer(QWidget &layer);
    // For show_layers(): the keys of the recording, shown over area if any were asked for.
    void set_keys(RecordedKeys keys, const QRect &area);
    bool shows_keys() const { return keys_layer_ && !keys_layer_->marks().marks.empty(); }
    // Another place was chosen for the keys, or none.
    virtual void keys_changed() {}
    // Puts the layers and the toolbar on the screen; they belong to this from here on.
    void show_layers(QWidget *picture, QWidget *mouse, PlaybackToolbar *toolbar);
    void begin_export();
    // Goes back to the playback, or closes when it is done or closing was asked for meanwhile.
    void end_export(bool done);
    // Puts the file on the clipboard, with its bytes as mime_type if one is given and it is not too large for that.
    static void copy_file(const QString &path, const QString &mime_type = {});

    // From the toolbar; positions are the slider's.
    virtual void toggle_play() = 0;
    virtual void set_speed(double speed) = 0;
    virtual void seek(int position) = 0;
    virtual void set_trim(int start, int end) = 0;
    virtual void save() = 0;
    virtual void copy() = 0;
    virtual void close() { emit close_requested(); }

    const QRect rect_;
    QWidget *picture_ = nullptr;
    QWidget *mouse_ = nullptr;
    MarkOverlay *keys_layer_ = nullptr;
    PlaybackToolbar *playback_toolbar_ = nullptr;
private:
    void rerecord();
    void show_keys(KeyPlace place);

    RecordedKeys keys_;
    RepositionFn reposition_fn_;
    bool exporting_ = false;
    bool close_after_export_ = false;
};
}

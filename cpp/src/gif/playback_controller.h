#pragma once
#include <QObject>
#include <QRect>
#include <QString>
#include <functional>

class QWidget;

// Playing back a finished recording over its area: the picture, the layer for the mouse above it and the toolbar.
// It lasts until the recording is saved, closed or made again; GifPlayback and VideoPlayback know the material.
namespace jietuba {
class PlaybackToolbar;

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
    // Puts the layers and the toolbar on the screen; they belong to this from here on.
    void show_layers(QWidget *picture, QWidget *mouse, PlaybackToolbar *toolbar);
    void begin_export();
    // Goes back to the playback, or closes when it is done or closing was asked for meanwhile.
    void end_export(bool done);
    // Puts the file on the clipboard, with its bytes as mime_type if one is given.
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
    PlaybackToolbar *playback_toolbar_ = nullptr;
private:
    void rerecord();

    RepositionFn reposition_fn_;
    bool exporting_ = false;
    bool close_after_export_ = false;
};
}

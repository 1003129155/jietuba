#pragma once
#include "gif/video_settings.h"
#include <QList>
#include <QObject>

// What the next recording is made with, for every format. A change is saved at once.
namespace jietuba {
// GIF and WebP are recorded alike and only differ in the file written afterwards.
enum class RecordingFormat { Gif, WebP, Mp4 };
enum class KeyDisplay;

class RecordingSettings : public QObject {
    Q_OBJECT
public:
    // The delays offered, in seconds.
    static constexpr int START_DELAYS[] = {0, 1, 2, 3, 5, 10};
    explicit RecordingSettings(QObject *parent = nullptr);
    RecordingFormat format() const { return format_; }
    bool is_mp4() const { return format_ == RecordingFormat::Mp4; }
    // Frames a second of the current format; GIF and WebP share theirs.
    int fps() const { return is_mp4() ? video_.fps : gif_fps_; }
    int start_delay() const { return start_delay_; }
    const QList<int> &gif_fps_options() const { return gif_fps_options_; }
    // Whether the pointer is recorded, for every format. A GIF or WebP always samples it; this decides how playback starts.
    bool cursor() const { return video_.cursor; }
    // Which pressed keys are taken down, for every format.
    KeyDisplay keys() const { return keys_; }
    // Hardware encoding belongs to the settings window and is read anew.
    RecordingOptions video() const;
    void set_format(RecordingFormat format);
    void set_fps(int fps);
    void set_start_delay(int seconds);
    void set_cursor(bool recorded);
    void set_keys(KeyDisplay keys);
    void set_video(const RecordingOptions &options);
signals:
    void changed();
    // Follows changed().
    void format_changed();
private:
    RecordingFormat format_ = RecordingFormat::Gif;
    int gif_fps_ = 0;
    QList<int> gif_fps_options_;
    int start_delay_ = 0;
    KeyDisplay keys_;
    RecordingOptions video_;
};
}

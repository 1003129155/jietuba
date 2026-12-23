#pragma once
#include <QSize>
#include <QString>

// MP4 recording parameters, saved apart from the GIF frame cache settings.
namespace jietuba {
class ToolSettingsManager;

enum class VideoQuality { Standard, High, Highest, Custom };

struct RecordingOptions {
    int fps = 30;
    VideoQuality quality = VideoQuality::High;
    // Of VideoQuality::Custom, in bits per second.
    int bitrate = 4000000;
    bool system_audio = true;
    bool hardware = true;
    bool cursor = true;
    // Bits per second for a video of this many pixels.
    int bitrate_for(const QSize &pixels) const;
    // A damaged or outdated single setting falls back alone, leaving the other valid ones.
    static RecordingOptions from_config(const ToolSettingsManager *config);
    // All but hardware, which the settings window saves.
    void save_to_config(ToolSettingsManager *config) const;
};

QString get_recording_mode(const ToolSettingsManager *config);
// Throws std::invalid_argument for anything but "gif" or "mp4".
void set_recording_mode(ToolSettingsManager *config, const QString &mode);
}

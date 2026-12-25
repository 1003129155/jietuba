#pragma once
#include <QSize>
#include <QString>

// MP4 recording parameters, saved apart from the GIF frame cache settings.
namespace jietuba {
class ToolSettingsManager;

enum class VideoQuality { Standard, High, Highest, Custom };

struct RecordingOptions {
    static constexpr int MAX_VOLUME = 400;
    int fps = 30;
    VideoQuality quality = VideoQuality::High;
    // Of VideoQuality::Custom, in bits per second.
    int bitrate = 4000000;
    bool system_audio = true;
    // Empty for none, "default" for the system's choice, or a device id with the name that finds it once the id has changed.
    QString microphone;
    QString microphone_name;
    // In percent, up to MAX_VOLUME.
    int system_volume = 100;
    int microphone_volume = 100;
    bool hardware = true;
    bool cursor = true;
    // Bits per second for a video of this many pixels.
    int bitrate_for(const QSize &pixels) const;
    // A damaged or outdated single setting falls back alone, leaving the other valid ones.
    static RecordingOptions from_config(const ToolSettingsManager *config);
    // All but hardware, which the settings window saves.
    void save_to_config(ToolSettingsManager *config) const;
};
}

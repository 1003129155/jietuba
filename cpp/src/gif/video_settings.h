#pragma once
#include <QString>

// MP4 recording parameters, saved apart from the GIF frame cache settings.
namespace jietuba {
class ToolSettingsManager;

struct RecordingOptions {
    int fps = 30;
    int bitrate = 4000000;
    bool system_audio = true;
    bool hardware = true;
    bool cursor = true;
    // Throws std::invalid_argument when a value is out of range.
    void validate() const;
    // A damaged or outdated single setting falls back alone, leaving the other valid ones.
    static RecordingOptions from_config(const ToolSettingsManager *config);
    void save_to_config(ToolSettingsManager *config) const;
};

QString get_recording_mode(const ToolSettingsManager *config);
// The custom folder when one is chosen, otherwise the screenshot save folder.
QString recording_save_folder(const ToolSettingsManager *config);
// Whether an MP4 asks for its file before each recording.
bool recording_asks_for_file(const ToolSettingsManager *config);
// stem.ext in folder, or the first of stem_1.ext, stem_2.ext ... that does not exist yet.
QString first_free_path(const QString &folder, const QString &stem, const QString &ext);
// Throws std::invalid_argument for anything but "gif" or "mp4".
void set_recording_mode(ToolSettingsManager *config, const QString &mode);
}

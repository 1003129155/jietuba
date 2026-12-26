#include "gif/video_settings.h"
#include "settings/tool_settings.h"
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace jietuba {
namespace {
constexpr int MIN_BITRATE = 500000, MAX_BITRATE = 50000000;
// In the order of VideoQuality.
const QStringList QUALITIES{"standard", "high", "highest", "custom"};
}

int RecordingOptions::bitrate_for(const QSize &pixels) const {
    if (quality == VideoQuality::Custom) return bitrate;
    // 8 Mbps for 1920 x 1080 at 30 frames a second, in proportion to the pixels; doubling the frames adds half.
    // Small areas keep 4 Mbps, below which moving text blurs.
    const double high = std::max(8e6 * pixels.width() * pixels.height() / (1920.0 * 1080.0) * std::pow(fps / 30.0, std::log2(1.5)), 4e6);
    const double factor = quality == VideoQuality::Standard ? 0.5 : quality == VideoQuality::Highest ? 2.0 : 1.0;
    return static_cast<int>(std::min<double>(high * factor, MAX_BITRATE));
}

RecordingOptions RecordingOptions::from_config(const ToolSettingsManager *config) {
    const RecordingOptions defaults;
    RecordingOptions values;
    // Out of range, unreadable text included (it reads as 0), falls back to the default.
    const auto in_range = [](int value, int fallback, int low, int high) { return value >= low && value <= high ? value : fallback; };
    values.fps = in_range(config->get_video_record_fps(defaults.fps), defaults.fps, 1, 60);
    values.bitrate = in_range(config->get_video_record_bitrate(defaults.bitrate), defaults.bitrate, MIN_BITRATE, MAX_BITRATE);
    // Before the quality levels there was only a bitrate: one that was changed stays in use.
    const auto quality = QUALITIES.indexOf(config->get_video_record_quality());
    values.quality = quality >= 0 ? static_cast<VideoQuality>(quality) : values.bitrate == defaults.bitrate ? VideoQuality::High : VideoQuality::Custom;
    values.system_audio = config->get_video_record_system_audio(defaults.system_audio);
    values.system_volume = in_range(config->get_video_record_system_volume(defaults.system_volume), defaults.system_volume, 0, MAX_VOLUME);
    values.microphone = config->get_video_record_microphone();
    values.microphone_name = config->get_video_record_microphone_name();
    values.microphone_volume = in_range(config->get_video_record_microphone_volume(defaults.microphone_volume), defaults.microphone_volume, 0, MAX_VOLUME);
    values.hardware = config->get_video_record_hardware(defaults.hardware);
    values.cursor = config->get_video_record_cursor(defaults.cursor);
    return values;
}

void RecordingOptions::save_to_config(ToolSettingsManager *config) const {
    config->set_video_record_fps(fps);
    config->set_video_record_quality(QUALITIES[static_cast<int>(quality)]);
    config->set_video_record_bitrate(bitrate);
    config->set_video_record_system_audio(system_audio);
    config->set_video_record_system_volume(system_volume);
    config->set_video_record_microphone(microphone);
    config->set_video_record_microphone_name(microphone_name);
    config->set_video_record_microphone_volume(microphone_volume);
    config->set_video_record_cursor(cursor);
}
}

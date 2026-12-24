#include "gif/recording_settings.h"
#include "settings/tool_settings.h"
#include <algorithm>
#include <iterator>

namespace jietuba {
RecordingSettings::RecordingSettings(QObject *parent) : QObject(parent) {
    const auto *config = get_tool_settings_manager();
    if (config->get_recording_format() == "mp4") format_ = RecordingFormat::Mp4;
    for (const auto &fps : config->get_gif_fps_options().toList()) gif_fps_options_ << fps.toInt();
    // An older configuration may hold a value that is no longer offered.
    gif_fps_ = config->get_gif_fps();
    if (!gif_fps_options_.contains(gif_fps_)) gif_fps_ = gif_fps_options_.first();
    start_delay_ = config->get_recording_delay();
    if (std::find(std::begin(START_DELAYS), std::end(START_DELAYS), start_delay_) == std::end(START_DELAYS)) start_delay_ = 0;
    video_ = RecordingOptions::from_config(config);
}

RecordingOptions RecordingSettings::video() const {
    RecordingOptions options = video_;
    options.hardware = get_tool_settings_manager()->get_video_record_hardware();
    return options;
}

void RecordingSettings::set_format(RecordingFormat format) {
    if (format == format_) return;
    format_ = format;
    get_tool_settings_manager()->set_recording_format(is_mp4() ? "mp4" : "gif");
    emit changed();
    emit format_changed();
}

void RecordingSettings::set_fps(int fps) {
    if (is_mp4()) {
        auto options = video_;
        options.fps = fps;
        set_video(options);
        return;
    }
    gif_fps_ = fps;
    get_tool_settings_manager()->set_gif_fps(fps);
    emit changed();
}

void RecordingSettings::set_start_delay(int seconds) {
    start_delay_ = seconds;
    get_tool_settings_manager()->set_recording_delay(seconds);
    emit changed();
}

void RecordingSettings::set_cursor(bool recorded) {
    video_.cursor = recorded;
    get_tool_settings_manager()->set_video_record_cursor(recorded);
    emit changed();
}

void RecordingSettings::set_video(const RecordingOptions &options) {
    video_ = options;
    video_.save_to_config(get_tool_settings_manager());
    emit changed();
}
}

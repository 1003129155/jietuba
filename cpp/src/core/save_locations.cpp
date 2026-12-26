#include "core/save_locations.h"
#include "core/logger.h"
#include "settings/data_folder.h"
#include "settings/tool_settings.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace jietuba::save_locations {
namespace {
using Config = ToolSettingsManager;

struct Settings {
    QString (Config::*location)() const;
    QString (Config::*custom)() const;
    QString (Config::*last)() const;
    void (Config::*set_last)(const QString &);
};

const Settings &settings_of(Kind kind) {
    static const Settings image{nullptr, nullptr, &Config::get_save_dialog_last_dir, &Config::set_save_dialog_last_dir};
    static const Settings collage{&Config::get_collage_save_location, &Config::get_collage_save_path, image.last, image.set_last};
    static const Settings recording{&Config::get_recording_save_location, &Config::get_recording_save_path, &Config::get_recording_last_dir,
                                    &Config::set_recording_last_dir};
    static const Settings recognition{&Config::get_recognition_save_location, &Config::get_recognition_save_path, &Config::get_recognition_last_dir,
                                      &Config::set_recognition_last_dir};
    static const Settings clipboard{&Config::get_clipboard_save_location, &Config::get_clipboard_save_path, &Config::get_clipboard_last_dir,
                                    &Config::set_clipboard_last_dir};
    switch (kind) {
    case Collage: return collage;
    case Recording: return recording;
    case Recognition: return recognition;
    case Clipboard: return clipboard;
    case Image:
    case Pin: break;
    }
    return image;
}

// Empty unless the kind has a folder of its own.
QString custom_folder(const Config &config, Kind kind) {
    const auto &s = settings_of(kind);
    return s.location && (config.*s.location)() == "custom" ? (config.*s.custom)() : QString();
}

// The last folder is the images' one, which would lead away from this kind's own.
bool starts_in_custom_folder(const Config &config, Kind kind) {
    return kind != Image && settings_of(kind).last == settings_of(Image).last && !custom_folder(config, kind).isEmpty();
}
}

QString folder(const Config &config, Kind kind) {
    const QString custom = custom_folder(config, kind);
    return custom.isEmpty() ? config.get_screenshot_save_path() : custom;
}

bool asks(const Config &config, Kind kind) {
    const auto location = settings_of(kind).location;
    return location && (config.*location)() == "ask";
}

QString start_folder(const Config &config, Kind kind) {
    if (!starts_in_custom_folder(config, kind))
        if (const QString last = (config.*settings_of(kind).last)(); Config::is_absolute_save_path(last) && QFileInfo(last).isDir()) return last;
    return folder(config, kind);
}

QString dialog_folder(const Config &config, Kind kind) {
    const QString target = start_folder(config, kind);
    return QDir().mkpath(target) ? target : QDir::homePath();
}

void remember_folder(Config &config, Kind kind, const QString &folder) {
    if (!starts_in_custom_folder(config, kind)) (config.*settings_of(kind).set_last)(QDir::toNativeSeparators(folder));
}

void remember_file(Config &config, Kind kind, const QString &file_path) { remember_folder(config, kind, QFileInfo(file_path).absolutePath()); }

QString direct_path(const Config &config, Kind kind, const QString &stem, const QString &ext) {
    if (asks(config, kind)) return {};
    const QString target = folder(config, kind);
    if (data_folder::folder_writable(target)) return first_free_path(target, stem, ext);
    log_warning(T("无法写入保存文件夹: {folder}", {{"folder", target}}), "Save");
    return {};
}

QString waiting_path(const Config &config, Kind kind, const QString &stem, const QString &ext) {
    for (const QString &target : {dialog_folder(config, kind), QStandardPaths::writableLocation(QStandardPaths::MoviesLocation), QDir::tempPath()})
        if (data_folder::folder_writable(target)) return first_free_path(target, stem, ext);
    return {};
}

QString first_free_path(const QString &folder, const QString &stem, const QString &ext) {
    const QDir dir(folder);
    QString path = dir.filePath(stem + ext);
    for (int i = 1; QFileInfo::exists(path); ++i) path = dir.filePath(stem + "_" + QString::number(i) + ext);
    return QDir::toNativeSeparators(path);
}
}

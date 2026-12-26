#pragma once
#include <QString>

// Where each kind of file the program writes goes.
namespace jietuba {
class ToolSettingsManager;
namespace save_locations {
enum Kind { Image, Pin, Collage, Recording, Recognition, Clipboard };
// The folder the settings give: auto-save's, unless this kind has a custom one.
QString folder(const ToolSettingsManager &config, Kind kind);
// Whether the settings ask for the file each time.
bool asks(const ToolSettingsManager &config, Kind kind);
// The folder a file dialog starts in: the one last picked while it exists, otherwise folder(). Screenshots, pins
// and collages share the last one, except for collages with a custom folder: their dialog always starts there.
QString start_folder(const ToolSettingsManager &config, Kind kind);
// start_folder, made when missing, or the home folder when it cannot be.
QString dialog_folder(const ToolSettingsManager &config, Kind kind);
void remember_folder(ToolSettingsManager &config, Kind kind, const QString &folder);
// remember_folder with the folder of file_path.
void remember_file(ToolSettingsManager &config, Kind kind, const QString &file_path);
// Where to save without asking: a free name in folder(). Empty when the file has to be asked for, either
// by the settings or because the folder cannot be made or written to.
QString direct_path(const ToolSettingsManager &config, Kind kind, const QString &stem, const QString &ext);
// A free name for a file that is made before it is asked for: in dialog_folder, or in the videos or temporary folder where
// that cannot be written to. Empty when none can.
QString waiting_path(const ToolSettingsManager &config, Kind kind, const QString &stem, const QString &ext);
// stem.ext in folder, or the first of stem_1.ext, stem_2.ext ... that does not exist yet.
QString first_free_path(const QString &folder, const QString &stem, const QString &ext);
}
}

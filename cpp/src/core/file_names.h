#pragma once
#include <QDateTime>
#include <QStringList>

namespace jietuba {
class ToolSettingsManager;
namespace file_names {
// Rules are stored in this order: new kinds go last.
enum Kind { Screenshot, Pin, LongScreenshot, Gif, Video, OriginalSuffix, Collage, Recognition, ClipboardExport };
QStringList defaults();
QStringList load(ToolSettingsManager &config);
// Why pattern cannot be a rule, in English for the settings page to translate; empty when it can.
QString problem(const QString &pattern, Kind kind);
QString render(const QString &pattern, const QString &prefix = {}, const QDateTime &time = QDateTime::currentDateTime());
QString stem(ToolSettingsManager &config, Kind kind, const QString &prefix = {});
}
}

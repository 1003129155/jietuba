#include "core/data_location.h"
#include "core/constants.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <iterator>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <mach-o/dyld.h>
#endif

namespace jietuba {
namespace {
const QString SETTINGS_FILE_NAME = "settings.ini";

// Settings are read before QApplication exists, when applicationFilePath() is still empty.
QString program_file() {
#ifdef Q_OS_WIN
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return QDir::fromNativeSeparators(QString::fromWCharArray(path, static_cast<int>(length)));
#else
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    QByteArray path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    return QFile::decodeName(path.constData());
#endif
}
}

QString DataLocation::settings_file() const { return QDir(dir).filePath(SETTINGS_FILE_NAME); }

DataLocation resolve_data_location(const QString &program_dir, const QString &roaming_dir) {
    if (!program_dir.isEmpty() && QFileInfo(QDir(program_dir).filePath(SETTINGS_FILE_NAME)).isFile())
        return {QDir::cleanPath(QDir::fromNativeSeparators(program_dir)), true};
    return {QDir(QDir::fromNativeSeparators(roaming_dir)).filePath("Jietuba"), false};
}

namespace {
DataLocation &current_location() {
    static DataLocation location = resolve_data_location(GREEN_MODE_AVAILABLE && test_sandbox_dir().isEmpty() ? program_dir() : QString(), roaming_app_data_dir());
    return location;
}
}

const DataLocation &data_location() { return current_location(); }

void set_data_location(const DataLocation &location) { current_location() = location; }

QString program_dir() { return QFileInfo(program_file()).absolutePath(); }

QString roaming_app_data_dir() {
    const QString base = qEnvironmentVariable("APPDATA");
    if (!base.isEmpty()) return QDir::fromNativeSeparators(base);
#ifdef Q_OS_WIN
    return QDir(QDir::homePath()).filePath("AppData/Roaming");
#else
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
#endif
}
}

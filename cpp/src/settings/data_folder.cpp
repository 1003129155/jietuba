#include "settings/data_folder.h"
#include "app_version.h"
#include "core/constants.h"
#include "core/elevation.h"
#include "core/logger.h"
#include "core/startup_task.h"
#include "core/updater_process.h"
#include "settings/tool_settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSettings>
#include <QTemporaryFile>
#include <memory>
#include <utility>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace jietuba::data_folder {
namespace {
const QString REGISTRY_ROOT = "HKEY_CURRENT_USER\\";
const QString LOG_MODULE = "Data";

std::vector<std::pair<int, LogMsg>> &deferred() {
    static std::vector<std::pair<int, LogMsg>> messages;
    return messages;
}

void defer(int level, const LogMsg &message) { deferred().emplace_back(level, message); }

QString shown(const QString &path) { return QDir::toNativeSeparators(path); }

bool same_file(const QString &a, const QString &b);
}

QString green_mode_dir() { return test_sandbox_dir().isEmpty() ? program_dir() : QDir(test_sandbox_dir()).filePath("program"); }

QString set_green_mode(ToolSettingsManager &config, bool on) {
    const QString roaming = test_sandbox_dir().isEmpty() ? roaming_app_data_dir() : QDir(test_sandbox_dir()).filePath("roaming");
    return move_settings_file(config, on, green_mode_dir(), roaming);
}

bool folder_writable(const QString &dir) {
    if (dir.isEmpty() || !QDir().mkpath(dir)) return false;
    QTemporaryFile probe(QDir(dir).filePath("write_test_XXXXXX"));
    return probe.open();
}

QString move_settings_file(ToolSettingsManager &config, bool beside_program, const QString &program_dir, const QString &roaming_dir) {
    const DataLocation target = beside_program ? DataLocation{QDir::cleanPath(QDir::fromNativeSeparators(program_dir)), true}
                                               : DataLocation{QDir(QDir::fromNativeSeparators(roaming_dir)).filePath("Jietuba"), false};
    const QString from = config.qsettings.settings().fileName();
    const QString to = target.settings_file();
    if (same_file(from, to)) {
        set_data_location(target);
        return {};
    }
    if (!folder_writable(target.dir)) return QDir::toNativeSeparators(target.dir);
    config.qsettings.sync();
    // Through a temporary name, so a failed copy leaves no half file the next start would pick.
    const QString part = to + ".part";
    QFile::remove(part);
    const bool copied = QFileInfo::exists(from) ? QFile::copy(from, part) : QFile(part).open(QIODevice::WriteOnly);
    if (!copied || (QFileInfo::exists(to) && !QFile::remove(to)) || !QFile::rename(part, to)) {
        QFile::remove(part);
        return QDir::toNativeSeparators(to);
    }
    // A settings file left beside the program would be picked again at the next start.
    if (QFileInfo::exists(from) && !QFile::remove(from) && !beside_program) {
        QFile::remove(to);
        return QDir::toNativeSeparators(from);
    }
    config.use_settings_file(to);
    set_data_location(target);
    log_info(T("设置文件已移到: {path}", {{"path", QDir::toNativeSeparators(to)}}), "Settings");
    return {};
}

namespace {
bool same_file(const QString &a, const QString &b) {
    return !a.isEmpty() && QDir::cleanPath(QDir::fromNativeSeparators(a)).compare(QDir::cleanPath(QDir::fromNativeSeparators(b)), Qt::CaseInsensitive) == 0;
}

// Reading a registry path through QSettings creates the key when it is missing, so it is looked up first.
bool registry_key_exists(const QString &path) {
#ifdef Q_OS_WIN
    if (!path.startsWith(REGISTRY_ROOT, Qt::CaseInsensitive)) return false;
    const QString subkey = path.mid(REGISTRY_ROOT.size());
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<LPCWSTR>(subkey.utf16()), 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
#else
    Q_UNUSED(path);
    return false;
#endif
}

std::unique_ptr<QSettings> open_store(const QString &path) {
    if (path.isEmpty()) return nullptr;
    if (path.startsWith("HKEY_", Qt::CaseInsensitive)) {
        if (!registry_key_exists(path)) return nullptr;
        return std::make_unique<QSettings>(path, QSettings::NativeFormat);
    }
    if (!QFileInfo(path).isFile()) return nullptr;
    return std::make_unique<QSettings>(path, QSettings::IniFormat);
}
}

QList<Source> sources_for(const DataLocation &target) {
    if (target.beside_program) return {};
    return {{LOCAL_SETTINGS_KEY, REGISTRY_ROOT + "Software\\Jietuba\\ClipboardWindow", REGISTRY_ROOT + "Software\\Jietuba\\Migrated"}};
}

QList<Source> default_sources(const DataLocation &target) {
    if (!test_sandbox_dir().isEmpty()) return {};
    return sources_for(target);
}

void migrate(const DataLocation &target, const QList<Source> &sources) {
    QSettings settings(target.settings_file(), QSettings::IniFormat);
    if (!settings.allKeys().isEmpty()) return;
    // Two starts at once would both find the file empty: the second waits here and then finds it filled.
    QDir().mkpath(target.dir);
    QLockFile lock(target.settings_file() + ".migrating");
    lock.tryLock(10'000);
    settings.sync();
    if (!settings.allKeys().isEmpty()) return;
    for (const auto &source : sources) {
        if (same_file(source.settings, target.settings_file())) continue;
        if (registry_key_exists(source.migrated)) {
            defer(LogLevel::Info, T("旧设置已迁移过，不再复制: {source}", {{"source", shown(source.settings)}}));
            continue;
        }
        const auto store = open_store(source.settings);
        // Settings bound to this computer stay in the registry, where SettingsStore reads them.
        QStringList keys;
        if (store)
            for (const auto &key : store->allKeys())
                if (!LOCAL_SETTING_PATHS().contains(key)) keys.append(key);
        if (keys.isEmpty()) continue;
        for (const auto &key : keys) settings.setValue(key, store->value(key));
        if (const auto window = open_store(source.clipboard_window)) {
            for (const auto &key : window->allKeys()) settings.setValue(CLIPBOARD_WINDOW_SETTINGS_GROUP + "/" + key, window->value(key));
        }
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            defer(LogLevel::Warning, T("无法写入设置文件: {path}", {{"path", shown(target.settings_file())}}));
            return;
        }
        if (!source.migrated.isEmpty()) QSettings(source.migrated, QSettings::NativeFormat).setValue("settings_file", shown(target.settings_file()));
        defer(LogLevel::Info, T("已复制设置: {source} → {target}", {{"source", shown(source.settings)}, {"target", shown(target.settings_file())}}));
        return;
    }
}

StartupFix fix_startup(bool autostart, bool run_as_admin, const QString &program, const StartupEntries &entries, const CurrentBuild &build) {
    StartupFix fix{run_as_admin, std::nullopt};
    const auto &run = entries.run_entry;
    if (!autostart) {
        if (run && same_file(*run, program)) fix.run_entry = false;
        return fix;
    }
    if (run_as_admin) {
        if (entries.admin_task) return fix;
        fix.run_as_admin = false;
    }
    const bool other_copy = run && !run->isEmpty() && !same_file(*run, program);
    const bool dangling = other_copy && !QFileInfo::exists(*run);
    // A copy without version information is older than any build that has it.
    const bool older = other_copy && !dangling && build.takes_over && !build.version.isNull() &&
                       (!entries.run_entry_version || entries.run_entry_version->normalized() < build.version.normalized());
    if (!run || dangling || older) fix.run_entry = true;
    fix.replaces_older = older;
    return fix;
}

StartupEntries read_startup_entries(bool run_as_admin) {
    auto run = get_autostart_program();
    std::optional<QVersionNumber> version;
    if (run && !run->isEmpty()) version = file_version(*run);
    return {std::move(run), run_as_admin ? elevation::query_task_command() : std::nullopt, std::move(version)};
}

CurrentBuild this_build() { return {QVersionNumber::fromString(QStringLiteral(JIETUBA_APP_VERSION)), updater_bundled()}; }

void align_startup(ToolSettingsManager &config, const QString &program, const std::function<StartupEntries(bool)> &read_entries,
                   const std::function<void(bool)> &write_run_entry, const CurrentBuild &build) {
    // Until the welcome wizard or the settings page stores the switch, its default decides nothing.
    // The Store build and macOS have no Run entry: the system keeps their startup state.
    if (startup_task::in_use() || !config.qsettings.contains(ToolSettingsManager::app_setting_path("autostart_enabled"))) return;
    const bool autostart = config.get_autostart_enabled();
    const bool run_as_admin = config.get_run_as_admin();
    const auto entries = read_entries(autostart && run_as_admin);
    const auto fix = fix_startup(autostart, run_as_admin, program, entries, build);
    if (fix.run_as_admin != run_as_admin) {
        config.set_run_as_admin(fix.run_as_admin);
        defer(LogLevel::Info, T("这台电脑上没有管理员启动的计划任务，管理员启动已关闭"));
    }
    if (fix.run_entry) {
        write_run_entry(*fix.run_entry);
        if (fix.replaces_older) defer(LogLevel::Info, T("开机自启原先启动的是旧版本 {path}，已改为启动当前程序", {{"path", shown(*entries.run_entry)}}));
        else defer(LogLevel::Info, *fix.run_entry ? T("开机自启已改为启动当前位置的程序") : T("开机自启已关闭，已删除启动项"));
    }
}

void write_deferred_log() {
    auto &logger = get_logger();
    for (const auto &[level, message] : deferred()) {
        if (level >= LogLevel::Warning) logger.warning(message, LOG_MODULE);
        else logger.info(message, LOG_MODULE);
    }
    deferred().clear();
}

QStringList deferred_log_text() {
    QStringList lines;
    for (const auto &entry : deferred()) lines.append(entry.second.render());
    return lines;
}
}

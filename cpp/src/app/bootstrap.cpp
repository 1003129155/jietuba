#include "app/bootstrap.h"
#include "clipboard/ui/windows/clipboard_window.h"
#include "core/shortcut_manager.h"
#include "ui/dialogs.h"
#include "app/welcome/wizard.h"
#include "capture/capture_service.h"
#include "capture/msaa_element_finder.h"
#include "app/auto_update.h"
#include "core/crash_handler.h"
#include "core/drag_out.h"
#include "core/elevation.h"
#include "core/instance_inbox.h"
#include "core/instance_request.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "main_app.h"
#include "ocr/bundled_runtime.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "settings/data_folder.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include <QColorSpace>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QSurfaceFormat>
#include <QThread>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <iterator>
#include <optional>
#include <thread>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include "core/mac_system.h"
#include <crt_externs.h>
#include <cstdlib>
#endif

namespace jietuba {
namespace {
// (pid, create_time); create_time is absent in records from older versions that wrote only the PID.
std::optional<std::pair<qint64, std::optional<quint64>>> read_instance_record(const QString &pid_file) {
    QFile file(pid_file);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return std::nullopt;
    QStringList lines;
    for (const auto &line : QString::fromUtf8(file.readAll()).split('\n'))
        if (!line.trimmed().isEmpty()) lines << line.trimmed();
    if (lines.isEmpty()) return std::nullopt;
    bool ok = false;
    const qint64 pid = lines[0].toLongLong(&ok);
    // A damaged or unknown file counts as no record and is rewritten.
    if (!ok) return std::nullopt;
    std::optional<quint64> create_time;
    if (lines.size() > 1) {
        const quint64 value = lines[1].toULongLong(&ok);
        if (!ok) return std::nullopt;
        create_time = value;
    }
    return std::make_pair(pid, create_time);
}

// Whether the record really is an older instance of this program. The PID file easily
// goes stale (killed or crashed processes never clean it up) and Windows reuses PIDs
// eagerly, so a PID alone could kill an unrelated process.
bool is_our_old_instance(const std::pair<qint64, std::optional<quint64>> &record, qint64 my_pid, const QString &my_image_name) {
    const auto [pid, create_time] = record;
    if (pid == my_pid) return false;
    const auto live = get_process_identity(pid);
    // Gone or inaccessible: a stale record.
    if (!live) return false;
    const auto [live_create_time, live_image_name] = *live;
    // (PID, creation time) identifies one process; the most reliable test.
    if (create_time) return live_create_time == *create_time;
    // Older records lack the creation time: the image name must match this executable.
    if (my_image_name.isEmpty()) return false;
    return live_image_name.toLower() == my_image_name.toLower();
}

// This executable's file name; QCoreApplication does not exist yet.
QString exe_file_name() {
#ifdef Q_OS_WIN
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return QFileInfo(QString::fromWCharArray(path, static_cast<int>(length))).fileName();
#else
    return QFile::decodeName(getprogname());
#endif
}

// How long a new instance waits for the primary instance's mutex after ending the old one.
constexpr unsigned PRIMARY_MUTEX_WAIT_MS = 3000;

// The arguments after the program name, from the system's own copy of the command line.
QStringList command_line_arguments() {
    QStringList args;
#ifdef Q_OS_WIN
    int count = 0;
    LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide) return args;
    for (int i = 1; i < count; ++i) args.append(QString::fromWCharArray(wide[i]));
    LocalFree(wide);
#else
    for (int i = 1; i < *_NSGetArgc(); ++i) args.append(QFile::decodeName((*_NSGetArgv())[i]));
#endif
    return args;
}

QString pid_file_path() {
    // Named after the executable, as the reference's packaged build does.
    return QDir(QDir::tempPath()).filePath(exe_file_name() + ".pid");
}

// Qt reads these once, while QApplication is built.
struct QtVariable {
    const char *name;
    const char *value;
    // What restore_environment() puts back; empty for a variable that was not set.
    QByteArray before;
};
QtVariable qt_variables[] = {
    // Qt's automatic high-DPI scaling is off: at desktop scales other than 100% it makes
    // the capture look wrong.
    {"QT_ENABLE_HIGHDPI_SCALING", "0", {}},
    {"QT_SCALE_FACTOR", "1", {}},
    // DPI is handled manually, so Qt's DPI warnings are noise.
    {"QT_LOGGING_RULES", "qt.qpa.window=false", {}},
};
}

void setup_environment() {
    install_crash_hooks();
    // All of them set as here come from an instance that started this one (an update, a start as
    // administrator), not from the user.
    const bool passed_on = std::all_of(std::begin(qt_variables), std::end(qt_variables), [](const auto &variable) { return qgetenv(variable.name) == variable.value; });
    for (auto &variable : qt_variables) {
        variable.before = passed_on ? QByteArray() : qgetenv(variable.name);
        qputenv(variable.name, variable.value);
    }
    set_dpi_awareness();
#ifdef Q_OS_MACOS
    // Captures are taken in sRGB; windows are drawn in it too, so they look the same on a display with more colours.
    auto format = QSurfaceFormat::defaultFormat();
    format.setColorSpace(QColorSpace::SRgb);
    QSurfaceFormat::setDefaultFormat(format);
    // Starting must not take the keys from the application in use; the windows that need them ask when they show.
    qputenv("QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM", "1");
    mac::keep_arguments_out_of_open_events();
    mac::stay_responsive();
    // Info.plist sets it for this process alone; workers and applications started from here would inherit it.
    qunsetenv("MallocLargeCache");
#endif
}

void restore_environment() {
    for (const auto &variable : qt_variables) {
        if (variable.before.isEmpty()) qunsetenv(variable.name);
        else qputenv(variable.name, variable.before);
    }
}

void ensure_single_instance() {
    const auto pid_file = pid_file_path();
    const qint64 my_pid = QCoreApplication::applicationPid();
    const auto my_identity = get_process_identity(my_pid);
    const std::optional<quint64> my_create_time = my_identity ? std::optional<quint64>(my_identity->first) : std::nullopt;
    const auto my_image_name = my_identity ? my_identity->second : exe_file_name();

    if (const auto record = QFile::exists(pid_file) ? read_instance_record(pid_file) : std::nullopt) {
        if (is_our_old_instance(*record, my_pid, my_image_name)) {
            if (terminate_process_by_pid(record->first)) log_info(T("已终止旧实例 (PID {old_pid})", {{"old_pid", record->first}}), "SingleInstance");
            else log_warning(T("旧实例 (PID {old_pid}) 终止失败", {{"old_pid", record->first}}), "SingleInstance");
        } else {
            log_debug(T("实例记录 (PID {old_pid}) 未通过身份校验，不终止", {{"old_pid", record->first}}), "SingleInstance");
        }
    }
    // Records this instance: PID and creation time.
    QFile file(pid_file);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QByteArray content = QByteArray::number(my_pid) + "\n";
        if (my_create_time) content += QByteArray::number(*my_create_time) + "\n";
        file.write(content);
    } else {
        log_exception(file.errorString(), T("写入实例记录"));
    }
    // Removed on normal exit; a killed or crashed process leaves it to the check above.
    std::atexit([] {
        const auto path = pid_file_path();
        const auto current = read_instance_record(path);
        if (current && current->first == QCoreApplication::applicationPid()) QFile::remove(path);
    });
}

void claim_single_instance(PrimaryInstance &primary) {
    const bool free = primary.try_claim(0);
    ensure_single_instance();
    if (!free && !primary.try_claim(PRIMARY_MUTEX_WAIT_MS)) log_warning(T("旧实例没有及时释放主实例锁，照常启动"), "SingleInstance");
}

bool hand_off_to_admin_task(int poll_ms, int timeout_ms, const QString &pid_file) {
    // The task's own instance is elevated, and after the account drops to a standard user
    // the state is STANDARD, so neither hands off again.
    if (elevation::elevation_state() != elevation::CAN_ELEVATE) return false;
    const auto command = elevation::query_task_command();
    // A task whose program is gone starts nothing: this program starts itself elevated instead,
    // and that instance points the task at its own place (PreloadManager).
    const bool stale = elevation::task_is_stale(command);
    if (!stale && !elevation::points_to_self(command)) return false;
    const QString path = pid_file.isEmpty() ? pid_file_path() : pid_file;
    const auto before = QFile::exists(path) ? read_instance_record(path) : std::nullopt;
    if (stale) {
        log_info(T("管理员计划任务指向的程序已不存在，以管理员身份重新启动并修复"), "Elevation");
        if (!elevation::run_self_elevated()) {
            log_warning(T("无法以管理员身份重新启动，以普通权限启动"), "Elevation");
            return false;
        }
    } else if (!elevation::run_task()) {
        log_warning(T("运行管理员计划任务失败，以普通权限启动"), "Elevation");
        return false;
    }
    const QDeadlineTimer deadline(timeout_ms);
    while (!deadline.hasExpired()) {
        QThread::msleep(static_cast<unsigned long>(poll_ms));
        const auto record = QFile::exists(path) ? read_instance_record(path) : std::nullopt;
        if (record && record != before && record->first != QCoreApplication::applicationPid()) {
            log_info(T("已交给管理员实例 (PID {pid})", {{"pid", record->first}}), "Elevation");
            return true;
        }
    }
    log_warning(T("等待管理员实例超时，以普通权限启动"), "Elevation");
    return false;
}

PreloadManager::PreloadManager(MainApp *app) : app_(app), config_(app->config_manager) {}

void PreloadManager::prepare() {
    unfinished_.emplace();
    if (config_->get_preload_screenshot() && config_->get_smart_selection_mode() == "element") prepare_point_detection();
}

void PreloadManager::start_resident() {
    auto *cfg = config_;
    prepare();
    // Before anything else, a release downloaded in the last run replaces the program; start-up
    // goes on only when that install does not happen.
    steps_.push_back([this] { return app_->auto_updater->install_pending([this] { QTimer::singleShot(0, app_, [this] { run_next(); }); }); });
    // Entry points come first and preloading follows: a capture during preloading costs
    // nothing extra here. The reference registers hotkeys last, because there preloading
    // and a capture compete for the interpreter. Its module-import warm-ups (the GDI grab
    // and the PNG encoder) have nothing to warm in a native build and are left out.
    // An elevated instance points a task left on a program that is gone at itself; schtasks runs
    // on a worker so start-up is not held.
    if (cfg->get_run_as_admin()) steps_.push_back([] {
        std::thread([] { run_thread_guarded("AdminTask", [] { elevation::repair_task(); }); }).detach();
        return false;
    });
    // The Explorer entry follows the setting, the language and where the program is now.
    steps_.push_back([this] {
        app_->sync_explorer_menu();
        return false;
    });
    // Before the engine setting, which resolves the engine by what is installed.
    if (!bundled_runtime::data().isEmpty()) steps_.push_back([this] { return seed_bundled_runtime(); });
    // The engine preference is read here and handed to OCR, so recognition threads never read settings.
    steps_.push_back([this] { return apply_ocr_engine_setting(); });
    // Files of drags from the last run that exited before removing them; nothing can be dragged yet.
    steps_.push_back([] {
        DragOutMimeData::remove_stale_folders(DragOutMimeData::default_temp_root(), 0);
        return false;
    });
    if (cfg->get_preload_clipboard()) steps_.push_back([this] {
        init_clipboard_manager();
        return false;
    });
    steps_.push_back([this] { return register_entry_points(); });
    steps_.push_back([this] {
        app_->start_pin_session();
        return false;
    });
    if (cfg->get_preload_screenshot() && cfg->get_capture_engine() != "mss")
        steps_.push_back([this] { return preload_hdr_session(); });
    if (cfg->get_preload_toolbar()) steps_.push_back([this] { return preload_toolbar_assets(); });
    if (cfg->get_preload_ocr()) steps_.push_back([this] { return preload_ocr_engine(); });
    if (cfg->get_preload_settings()) steps_.push_back([this] {
        preload_settings();
        return false;
    });
    // Last: the main UI, the update schedule (after the wizard's choice) and a working-set trim, always.
    steps_.push_back([this] { return show_main_window_on_start(); });
    steps_.push_back([this] {
        app_->auto_updater->start();
        return false;
    });
    steps_.push_back([] {
        request_trim_working_set(1000);
        return false;
    });
    // Starts after 50 ms so the event loop settles first.
    QTimer::singleShot(50, app_, [this] { run_next(); });
}

void PreloadManager::start_once(const InstanceRequest &request) {
    // No update install, hotkeys, tray, clipboard watcher, wizard or warm-ups: the process ends
    // with the capture. The first run's wizard waits for a normal start.
    prepare();
    steps_.push_back([this, request] {
        app_->run_request(request);
        return false;
    });
    if (!bundled_runtime::data().isEmpty()) steps_.push_back([this] { return seed_bundled_runtime(); });
    steps_.push_back([this] { return apply_ocr_engine_setting(); });
    QTimer::singleShot(0, app_, [this] { run_next(); });
}

void PreloadManager::run_next() {
    if (steps_.empty()) {
        unfinished_.reset();
        return;
    }
    auto step = std::move(steps_.front());
    steps_.pop_front();
    bool is_async = false;
    try {
        is_async = step();
    } catch (const std::exception &e) {
        log_exception(e, T("预加载步骤执行失败"));
        is_async = false;
    }
    // Synchronous (or failed) steps continue one event loop turn later, so the main
    // thread is never held for long.
    if (!is_async) QTimer::singleShot(0, app_, [this] { run_next(); });
}

bool PreloadManager::preload_toolbar_assets() {
    // Warms the capture toolbar on the main thread so the first capture does not stall building it.
    try {
        auto *dummy_parent = new QWidget();
        dummy_parent->hide();
        auto *toolbar = new Toolbar(dummy_parent);
        toolbar->hide();
        toolbar->deleteLater();
        dummy_parent->deleteLater();
        log_debug(T("工具栏预加载完成"), "Preload");
    } catch (const std::exception &e) {
        log_warning(T("工具栏预加载失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "Preload");
    }
    return false;
}

bool PreloadManager::preload_hdr_session() {
    // Builds the HDR session in the background without blocking the UI; under auto only
    // when a display has HDR on.
    warm_up_hdr_session(config_->get_capture_engine());
    return false;
}

bool PreloadManager::seed_bundled_runtime() {
    // A write of some 16 MB, only when models/ has no usable DLL (first start, or after an update
    // from a package that linked ONNX Runtime in); off the main thread.
    auto *thread = QThread::create([] {
        QString written, error;
        switch (bundled_runtime::seed_embedded(&written, &error)) {
        case bundled_runtime::SeedResult::Written: log_info(T("已把内置的 ONNX Runtime 放到 {path}", {{"path", QDir::toNativeSeparators(written)}}), "OCR"); break;
        case bundled_runtime::SeedResult::Failed: log_warning(T("无法放置内置的 ONNX Runtime: {error}", {{"error", error}}), "OCR"); break;
        case bundled_runtime::SeedResult::Unneeded: break;
        }
    });
    thread->setParent(app_);
    ocr_preload_thread_ = thread;
    QObject::connect(thread, &QThread::finished, app_, [this] { run_next(); });
    thread->start();
    return true;
}

bool PreloadManager::apply_ocr_engine_setting() {
    // No download runs yet at startup, so what was left unfinished long ago can go.
    ppocr_models::clean_staging();
    set_ppocr_model(config_->get_ppocr_model());
    set_ocr_engine(config_->get_ocr_engine());
    set_ocr_release_when_idle(config_->get_ocr_release_when_idle() ? OCRManager::IDLE_RELEASE : std::chrono::minutes{0});
    return false;
}

bool PreloadManager::preload_ocr_engine() {
    // Loads the OCR engine on a worker thread so the main thread is never blocked.
    log_info(T("开始在后台线程预加载 OCR 模块和引擎..."), "OCR");
    auto *thread = QThread::create([] {
        try {
            if (!is_ocr_available()) {
                log_debug(T("OCR 模块不可用（无OCR版本）"), "OCR");
                return;
            }
            if (initialize_ocr()) log_info(T("OCR 预加载成功"), "OCR");
            else log_warning(T("OCR 引擎预加载失败"), "OCR");
        } catch (const std::exception &e) {
            log_warning(T("OCR 预加载失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "OCR");
        }
    });
    thread->setParent(app_);
    ocr_preload_thread_ = thread;
    QObject::connect(thread, &QThread::finished, app_, [this] { run_next(); });
    thread->start();
    return true;
}

void PreloadManager::preload_settings() { app_->preload_settings(); }

bool PreloadManager::register_entry_points() {
    // The first run registers them after the welcome wizard, which chooses the hotkeys.
    if (config_->is_first_run()) return false;
    try {
        app_->update_hotkey();
        app_->setup_tray();
        app_->setup_pin_tray_updates();
    } catch (const std::exception &e) {
        log_exception(e, T("启动时显示主界面"));
    }
    return false;
}

bool PreloadManager::show_main_window_on_start() {
    try {
        // The first run shows the welcome wizard.
        const bool resume = config_->get_reopen_wizard();
        if (config_->is_first_run() || resume) {
            app_->hotkey_system->unregister_all();
            config_->set_reopen_wizard(false);
            WelcomeWizard wizard(config_);
            if (resume) wizard.show_permissions();
            exec_dialog(&wizard);
            if (app_->quitting()) return false;
            app_->sync_game_mode_monitor();
            app_->update_hotkey();
            app_->setup_tray();
            app_->setup_pin_tray_updates();
            return false;
        }
        // The clipboard window is built when first opened, in about 0.1 s; built ahead it would hold about 6 MB.
        if (config_->should_show_main_window_on_start()) app_->open_settings();
    } catch (const std::exception &e) {
        log_exception(e, T("启动时显示主界面"));
    }
    config_->mark_as_run();
    return false;
}

void PreloadManager::init_clipboard_manager() { app_->set_clipboard_monitoring_enabled(config_->get_clipboard_enabled()); }

void PreloadManager::wait_for_threads(unsigned long timeout_ms) {
    if (ocr_preload_thread_ && ocr_preload_thread_->isRunning()) ocr_preload_thread_->wait(timeout_ms);
}

bool PreloadManager::threads_running() const { return ocr_preload_thread_ && ocr_preload_thread_->isRunning(); }

int run(int argc, char **argv) {
    // 1. Environment, before Qt.
    setup_environment();
    // 2./3. Module paths and pinning onefile resources do not apply to a native build.
    // 4. The taskbar identity, before QApplication exists.
    set_app_user_model_id("jietuba.app");
    // 5. On the first start with a data folder, what older versions stored elsewhere, before anything reads it.
    data_folder::migrate(data_location(), data_folder::default_sources(data_location()));
    const bool admin = open_local_settings()->value("app/run_as_admin", false).toBool();
    const auto args = command_line_arguments();
    const auto pin = parse_pin_arguments(args);
    const auto capture = parse_capture_arguments(args);
    const bool pin_clipboard = pin_clipboard_requested(args);
    PrimaryInstance primary;
    std::optional<InstanceRequest> once;
    bool own_folder = false;
    if (pin.requested) {
        // 6./7. A start with files to pin gives them to the instance that is running; only without one
        // does this process take over, and then it pins them itself once it is up.
        RouteOptions options;
        if (admin) options.start_elevated = [] { return hand_off_to_admin_task(); };
        switch (route_request(primary, {new_request_id(), PinFiles{pin.files}}, options)) {
        case RequestRoute::Delivered: return 0;
        case RequestRoute::Primary: ensure_single_instance(); break;
        case RequestRoute::TimedOut:
            log_warning(T("正在运行的实例没有响应钉图请求，由本进程接管"), "SingleInstance");
            claim_single_instance(primary);
            break;
        }
    } else if (capture.requested || pin_clipboard) {
        // A malformed option is not guessed at: nothing happens.
        if (!capture.valid || (capture.requested && pin_clipboard)) return 2;
        const InstanceRequest request{new_request_id(), pin_clipboard ? InstanceAction(PinClipboard{}) : InstanceAction(capture.request)};
        // 6./7. The resident instance does it, or a capture-once process that is still running. Without either
        // this process does it once and ends, unelevated and holding neither the mutex nor the instance record:
        // a normal start meanwhile is not held up by it and does not end it. A capture saving to a folder of its
        // own always runs here, where the folder is this process's alone and never reaches the instance's settings.
        own_folder = !capture.request.save_folder.isEmpty();
        if (!own_folder && hand_over_once_request(primary, request)) return 0;
        once = request;
    } else {
        // 6. In admin mode the elevated instance started by the scheduled task runs instead.
        if (admin && hand_off_to_admin_task()) return 0;
        // 7. Single instance.
        claim_single_instance(primary);
    }
    // The inbox for later processes exists before Qt does. A capture-once process has one of its own, so
    // pressing the key again during its capture does not start a second process; one saving to its own
    // folder has none: the captures others ask for would be saved there as well.
    std::optional<InstanceInbox> inbox;
    if (!once) inbox.emplace(own_instance_name());
    else if (!own_folder) inbox.emplace(capture_once_inbox_name());
    // 8. The application.
    MainApp main(argc, argv);
    if (once) main.start_once(*once);
    else main.start_resident();
    if (inbox) main.accept_requests(*inbox);
    if (pin.requested) main.run_request({new_request_id(), PinFiles{pin.files}});
    return main.run();
}
}

#pragma once
#include <QEventLoopLocker>
#include <QPointer>
#include <QThread>
#include <deque>
#include <functional>
#include <optional>

// Start-up in two phases. Before Qt: environment, DPI awareness, crash hooks, single
// instance. After Qt: PreloadManager registers hotkeys and the tray, then warms capture,
// toolbar, OCR and settings in a chain.
namespace jietuba {
class MainApp;
class PrimaryInstance;
struct InstanceRequest;
class ToolSettingsManager;

// Environment variables and DPI awareness; before QApplication exists.
void setup_environment();
// Puts back the Qt variables setup_environment() replaced, once QApplication has read them:
// programs opened from here inherit the environment.
void restore_environment();
// Terminates a confirmed older instance of this program, then records this one. The
// record holds the PID and creation time, since Windows reuses PIDs.
void ensure_single_instance();
// Becomes the primary instance the usual way: ends an older instance, records this one and takes
// the primary instance's mutex, waiting a few seconds for the older instance's end to free it.
// The mutex is taken first, so a process started with --pin cannot become the primary instance in
// the gap; it is not given up for the rest of the process.
void claim_single_instance(PrimaryInstance &primary);
// With admin mode on and this process not elevated: runs the scheduled task so an elevated
// instance takes over, or, when the task's program is gone, starts this program elevated through
// UAC (that instance points the task at itself). True once that instance has rewritten the
// instance record, and this process should exit; a task that cannot run shows as a timeout and
// start-up goes on normally. pid_file defaults to this executable's instance record.
bool hand_off_to_admin_task(int poll_ms = 100, int timeout_ms = 5000, const QString &pid_file = {});

// The chained preloading after start-up. Main-thread steps continue with
// singleShot(0) (one event loop turn in between); worker steps continue on finished.
class PreloadManager {
public:
    explicit PreloadManager(MainApp *app);
    // Builds the steps from the settings and starts them.
    void start_resident();
    // A process started for one request: the request, then only what it may use.
    void start_once(const InstanceRequest &request);
    // Waits for the preload threads, at most timeout_ms each.
    void wait_for_threads(unsigned long timeout_ms);
    // Whether a preload thread still runs (blocks updates).
    bool threads_running() const;
    // Every step has run and no preload thread is left.
    bool finished() const { return steps_.empty() && !threads_running(); }
    void preload_settings();
private:
    // Before either start's steps: holds the application until they have run, and readies element
    // detection for the first capture when it uses it.
    void prepare();
    // Takes the head of the queue and runs it; a step returning true continues itself
    // when its thread finishes.
    void run_next();
    bool preload_toolbar_assets();
    bool preload_hdr_session();
    bool seed_bundled_runtime();
    bool apply_ocr_engine_setting();
    bool preload_ocr_engine();
    // Hotkeys and the tray; after the welcome wizard on the first run.
    bool register_entry_points();
    bool show_main_window_on_start();
    void init_clipboard_manager();

    MainApp *app_;
    ToolSettingsManager *config_;
    std::deque<std::function<bool()>> steps_;
    std::optional<QEventLoopLocker> unfinished_;
    QPointer<QThread> ocr_preload_thread_;
};

// The entry point: start-up preparation, then the application.
int run(int argc, char **argv);
}

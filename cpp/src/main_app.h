#pragma once
#include "app_version.h"
#include "clipboard/core/models.h"
#include "core/instance_request.h"
#include "app/update_controller.h"
#include <QApplication>
#include <QEventLoopLocker>
#include <QIcon>
#include <QImage>
#include <QPointer>
#include <optional>
#include <QRectF>
#include <QSystemTrayIcon>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

// The application: tray icon, global hotkeys, window instances and start-up flow,
// initialised once for the life of the process.
namespace jietuba {
namespace clipboard {
class ClipboardManager;
class ClipboardWindow;
}
class AutoUpdater;
class DisplayChangeWatcher;
class GameModeMonitor;
class GifRecordWindow;
class HotkeySystem;
class InstanceInbox;
class PinRequestQueue;
class PinSession;
class PreloadManager;
class QuickCaptureController;
class ScreenAnnotation;
class ScreenshotCountdown;
class ScreenshotWindow;
class SettingsDialog;
class SmartTranslationController;
class SystemCursor;
class ToolSettingsManager;
class UIThemeManager;
struct UIThemeTokens;

inline const QString APP_VERSION = QStringLiteral(JIETUBA_APP_VERSION);

// A placeholder tray icon so the tray stays visible and clickable when the icon resource
// is missing. Uses no resource or theme manager: reaching it means resources already failed.
QIcon create_fallback_app_icon();
// The application icon from SVG, falling back to the placeholder; always a valid icon,
// since the tray is the only resident entry point.
QIcon create_app_icon();

class MainApp : public QObject, public UpdateHost {
    Q_OBJECT
public:
    MainApp(int &argc, char **argv);
    ~MainApp() override;
    // Tray, hotkeys and the clipboard watcher, until the user quits.
    void start_resident();
    // Only request, with nothing resident set up: a process started for one capture or clipboard pin while no
    // instance ran, or saving to a folder of its own. A capture saving to its own folder sets that folder for the
    // whole process. The process ends once nothing holds it: Qt quits the application when the last
    // QEventLoopLocker lets go, held by start-up, a capture being prepared, taken or open, a recording,
    // background work and each visible window.
    void start_once(const InstanceRequest &request);
    int run();

    // Re-registers every global hotkey (screenshot, clipboard, smart translation).
    // show_error: report failures (on saving settings, not on start-up).
    void update_hotkey(bool show_error = false);
    void set_global_hotkeys_disabled(bool disabled);
    // The tray switch: global input pauses on its own while a game holds the foreground.
    void set_pause_hotkeys_in_games(bool enabled);
    // Starts or stops watching for games as pause_hotkeys_in_games says.
    void sync_game_mode_monitor();
    void setup_tray();
    // Builds the tray menu again from the settings, hotkeys and pins.
    void update_tray_menu();
    void start_screenshot();
    void start_delayed_screenshot();
    // The screen under the cursor, copied and saved like a finished capture, with the sound or message the settings ask for.
    void capture_full_screen();
    // A capture whose selection opens the recording window.
    void start_screen_recording();
    // A capture with the command line's options (--capture=<action>, --full, --region, --delay).
    void start_capture(const CaptureRequest &request);
    // What another process asked for, or this one's command line. Files are pinned in batches at the cursor.
    void run_request(const InstanceRequest &request);
    void open_settings();
    // The requests later processes send to inbox run here (run_request).
    void accept_requests(InstanceInbox &inbox);
    // Makes Explorer's right-click entry match the setting, the interface language and this
    // executable's place.
    void sync_explorer_menu();
    // Opens the settings window on one page (SettingsDialog::on_nav_changed's index and route).
    void open_settings_page(int stack_index, const QString &route_key);
    void open_translator();
    void open_clipboard_window();
    // The collage window, opened or brought to the front.
    void open_collage_window();
    // Creates the clipboard window once, wired to the app; start-up preloading and the hotkey both
    // go through here.
    clipboard::ClipboardWindow *ensure_clipboard_window();
    // The tray switch: saves the setting and starts or stops the watcher. The hotkey and the recorded
    // history stay available.
    void set_clipboard_enabled(bool enabled);
    // Starts or stops the clipboard watcher to match the setting; whether that state was reached.
    // The manager stays once created, so enabling again only restarts its watcher.
    bool set_clipboard_monitoring_enabled(bool enabled);
    // Pins the clipboard image at the cursor; during a capture pins the selection instead.
    void pin_clipboard_image();
    // Starts the screen annotation, or ends the running one; not while a capture is being prepared.
    void toggle_screen_annotation();
    // Admin mode was just turned on here, unelevated: runs the task so the elevated instance takes
    // over (its single-instance check ends this one). Stays when that instance does not come up.
    void hand_off_to_admin();
    bool quit_app() override;
    // Set once the program is leaving: code resumed from a nested loop then starts nothing again.
    bool quitting() const { return quitting_; }
    QString update_busy_reason() override;
    std::pair<bool, QString> prepare_for_update() override;
    void cancel_update_preparation() override;
    // A tray balloon; on_click runs when this balloon, not an earlier one, is clicked.
    void show_tray_message(const QString &title, const QString &text, QSystemTrayIcon::MessageIcon icon, std::function<void()> on_click = {});
    // A one-line balloon under the program's name and icon (the Start menu shortcut gives Windows both).
    void show_tray_line(const QString &text, std::function<void()> on_click = {});
    void setup_pin_tray_updates();
    // Opens the pins of the last run and keeps the open ones for the next, as the setting says.
    void start_pin_session();
    // Creates the capture window once the screen is captured.
    void on_capture_ready(const QImage &image, const QRectF &rect, std::shared_ptr<SystemCursor> cursor = nullptr);
    // Capturing is being prepared or running, or the global mouse drags or grabs.
    bool capture_busy() const;
    // Start-up steps remain or a preload thread still runs.
    bool starting_up() const;
    // Builds the cached settings window (also when switching language or opening settings).
    void preload_settings();
    // After settings are applied: hotkeys and pin appearance follow; a new language or window
    // scale rebuilds the cached settings window.
    void on_settings_accepted(SettingsDialog *accepted_window);

    std::unique_ptr<QApplication> app;
    ToolSettingsManager *config_manager;
    UIThemeManager *ui_theme_manager = nullptr;
    std::unique_ptr<HotkeySystem> hotkey_system;
    // Runs while the game switch is on.
    GameModeMonitor *game_mode_monitor = nullptr;
    QSystemTrayIcon *tray_icon = nullptr;
    QPointer<SettingsDialog> settings_window;
    QPointer<ScreenshotWindow> screenshot_window;
    QPointer<clipboard::ClipboardWindow> clipboard_window;
    // Set once monitoring is first enabled.
    clipboard::ClipboardManager *clipboard_manager = nullptr;
    // The recording whose closing will retry quitting.
    QPointer<GifRecordWindow> recording_quit_pending_;
    QuickCaptureController *quick_capture = nullptr;
    SmartTranslationController *smart_translation_controller = nullptr;
    // Created on first use.
    ScreenAnnotation *screen_annotation = nullptr;
    // Whether a session runs, as the tray menu last showed it.
    bool screen_annotation_running_ = false;
    bool update_preparing = false;
    UpdateController *update_controller = nullptr;
    AutoUpdater *auto_updater = nullptr;

signals:
    // Each recorded clipboard item, on the GUI thread.
    void clipboard_item_received(const jietuba::clipboard::ClipboardItem &item);

private:
    void on_display_changed();
    void on_about_to_quit();
    bool quitting_ = false;
    void on_language_changed(const QString &lang_code);
    void on_ui_theme_changed(const UIThemeTokens &tokens);
    void on_game_mode_changed(bool active);
    void show_hotkey_error(const std::vector<std::pair<QString, QString>> &failed_hotkeys);
    void on_tray_activated(QSystemTrayIcon::ActivationReason reason);
    QString tray_tooltip() const;
    // While an application-modal window exists no capture layer is created that could
    // not take input; the modal window comes to the front instead.
    bool activate_blocking_modal();
    // A clipboard window opened over a capture is owned by it: it stays above the capture when the
    // capture takes the focus back (a click, a paste). Released when the capture ends.
    void attach_clipboard_to_capture();
    void release_clipboard_from_capture();
    void request_screenshot(const CaptureRequest &request);
    void capture_and_prepare_window();
    // Full and Region: taken at once and handed to the action, with no capture window unless the action needs one.
    void capture_area(const CaptureRequest &request, bool full_screen = false);
    // The settings window asks for the wizard: hide it and unregister hotkeys while the wizard runs.
    void on_wizard_requested();
    // Rebuilds the cached settings UI after a process-wide UI setting changes. reopen unset
    // keeps the old window's visibility; applying asks for true, saving on close for false,
    // so rebuilding the cache does not cancel the user's close.
    void recreate_settings_window(std::optional<bool> reopen = std::nullopt);
    // Rebuilds the cached clipboard manager window after a window scale change.
    void recreate_clipboard_manage_dialog();
    void on_clipboard_item_received(const clipboard::ClipboardItem &item);
    // A downloaded release: the tray says it installs at the next start, and a click installs it now.
    // Waits while a capture is open, so the balloon does not cover it.
    void notify_update_ready(const ReleaseInfo &release);
    // The Start menu shortcut that names the program, in the interface language, on its notifications.
    void update_notification_identity();

    std::function<void()> tray_message_click_;
    // A capture asked for and not yet on screen: what it is for, holding the application meanwhile.
    struct PendingCapture {
        CaptureRequest request;
        QEventLoopLocker hold;
    };
    std::optional<PendingCapture> pending_capture_;
    QPointer<ScreenshotCountdown> screenshot_countdown_;
    DisplayChangeWatcher *display_watcher_ = nullptr;
    PinRequestQueue *pin_requests_ = nullptr;
    // Null in a capture-once process, whose pins end with it.
    PinSession *pin_session_ = nullptr;
    std::unique_ptr<PreloadManager> preloader_;
};
}

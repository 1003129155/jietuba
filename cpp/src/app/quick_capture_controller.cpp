#include "app/quick_capture_controller.h"
#include "barcode/result_window.h"
#include "canvas/scene.h"
#include "capture/capture_service.h"
#include "capture/system_cursor.h"
#include "core/clipboard_utils.h"
#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/last_capture_region.h"
#include "core/logger.h"
#include "core/permissions.h"
#include "core/platform_utils.h"
#include "core/qt_utils.h"
#include "core/quick_capture_input.h"
#include "core/shortcut_manager.h"
#include "main_app.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "stitch/scroll_window.h"
#include "text_recognition/result_window.h"
#include "tools/watermark.h"
#include "translation/translation_manager.h"
#include "app/quick_capture_overlay.h"
#include "app/screenshot_window.h"
#include "ui/toast.h"
#include <QApplication>
#include <QFile>
#include <QPixmap>
#include <QScreen>
#include <utility>
#include <algorithm>
#include <stdexcept>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#else
#include "core/mac_system.h"
#endif

namespace jietuba {
namespace {
std::function<void()> capture_sound_override;

// Played from memory at the app's own volume, apart from the system sounds the user may have muted.
// The system plays it after this returns, so the bytes stay loaded; a new sound cuts off the last one.
void play_capture_sound() {
    if (capture_sound_override) return capture_sound_override();
#ifdef Q_OS_WIN
    static const QByteArray wave = capture_sound_wave();
    if (!wave.isEmpty()) PlaySoundW(reinterpret_cast<LPCWSTR>(wave.constData()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#else
    static const QByteArray wave = capture_sound_wave();
    if (!wave.isEmpty()) mac::play_sound(wave);
#endif
}

// Capture actions: (copy to clipboard, pin).
std::optional<std::pair<bool, bool>> capture_action(const QString &action) {
    if (action == "copy" || action == "copy_only" || action == "copy_save") return std::make_pair(true, false);
    if (action == "pin") return std::make_pair(false, true);
    if (action == "copy_pin") return std::make_pair(true, true);
    return std::nullopt;
}

bool is_text_action(const QString &action) { return action == "translate" || action == "ocr" || action == "formula_recognize"; }

// The capture window opens over the whole desktop, so the selection can still change.
bool opens_capture_window(const QString &action) { return action == "edit" || action == "record"; }

QString action_tr(const char *text) { return i18n_tr(text, "ActionTools"); }

QRect screen_area(const QRect &region) {
    auto *screen = QApplication::screenAt(region.center());
    return screen ? screen->availableGeometry() : region;
}

// Shown as the image goes to the clipboard and the save folder, without waiting for either.
Toast *show_full_screen_toast(const QRect &region, ToolSettingsManager *config, const QString &trigger) {
    const bool saved = auto_save_enabled(config, trigger);
    return show_corner_toast(saved ? action_tr("Screenshot copied and saved") : action_tr("Screenshot copied"), screen_area(region));
}

QStringList sorted(QStringList list) {
    std::sort(list.begin(), list.end());
    return list;
}
}

QRect desktop_bounds() {
    QRect bounds;
    for (auto *screen : QApplication::screens()) bounds = bounds.united(screen->geometry());
    return bounds;
}

void flush_desktop() { wait_for_composition(); }

void set_capture_sound_for_test(std::function<void()> player) { capture_sound_override = std::move(player); }

QByteArray capture_sound_wave() {
    QFile file(":/sounds/shutter.wav");
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void translate_quick_capture(const QImage &image, const QPoint &position, ToolSettingsManager *config) {
    if (config->get_screenshot_translate_mode() == "compare") {
        TranslationManager::instance()->translate_from_image(QPixmap::fromImage(as_pixels(image)), config->get_translation_request_params());
    } else if (auto *pin = PinManager::instance()->create_pin(image, position, config)) {
        // Ends in a pin, as the long screenshot's overlay translation: saved by the pin auto-save switch, not copied.
        deliver_screenshot(as_pixels(image), config, false, "pin");
        pin->start_overlay_translation();
    }
}

void QuickCaptureWorker::run() {
    try {
        flush_desktop();
        if (isInterruptionRequested()) return;
        if (include_cursor) cursor = SystemCursor::grab();
        CaptureService service;
        QImage image;
        QRectF bounds;
        if (opens_capture_window(action)) {
            std::tie(image, bounds) = service.capture_all_screens(cursor);
        } else {
            image = service.capture_region(region, cursor);
            bounds = QRectF(region);
        }
        if (image.isNull()) throw std::runtime_error("The captured image is empty");
        if (isInterruptionRequested()) return;
        if (sound) play_capture_sound();
        // Decoded on this thread from the region alone; an interrupted capture drops it.
        if (action == "scan_code") codes = read_codes(image);
        if (!isInterruptionRequested()) emit captured(image, bounds);
    } catch (const std::exception &e) {
        emit failed(QString::fromUtf8(e.what()));
    }
}

QuickCaptureController::QuickCaptureController(MainApp *app) : QObject(app), main_app(app) {
    input = new QuickCaptureInput(this);
    connect(input, &QuickCaptureInput::event, this, &QuickCaptureController::on_input, Qt::QueuedConnection);
    connect(input, &QuickCaptureInput::moved, this, &QuickCaptureController::on_moved, Qt::QueuedConnection);
    connect(input, &QuickCaptureInput::failure, this, [this](const QString &message) { on_failure(message); }, Qt::QueuedConnection);
}

void QuickCaptureController::refresh() {
    cancel();
    auto *config = main_app->config_manager;
    actions_ = get_quick_capture_bindings(config);
    enabled_ = !actions_.empty() && !closed_ && !ShortcutManager::instance()->global_hotkeys_suppressed();
    sync_input_availability();
    std::vector<std::pair<QStringList, QString>> bindings;
    QStringList gestures;
    for (const auto &[binding, action] : actions_) {
        bindings.push_back(binding);
        gestures << QString("%1+%2=%3").arg(sorted(binding.first).join('+'), binding.second, action);
    }
    input->configure(bindings, enabled_);
    log_debug(QString("Quick capture bindings applied: [%1], enabled=%2").arg(gestures.join(", "), enabled_ ? "True" : "False"), "QuickCapture");
}

void QuickCaptureController::suspend() {
    cancel();
    enabled_ = false;
    input->configure({}, false);
}

bool QuickCaptureController::blocked() const {
    auto *screenshot = main_app->screenshot_window.data();
    return main_app->update_preparing || blocking_modal() != nullptr || active_scroll_capture() || (screenshot && screenshot->session_active());
}

void QuickCaptureController::set_capture_pending(bool pending) {
    // The last capture's message must not show in the next one.
    if (pending && capture_toast_) capture_toast_->close();
    capture_pending_ = pending;
    sync_input_availability();
}

void QuickCaptureController::sync_input_availability() {
    if (closed_) return;
    if (auto *window = active_scroll_capture())
        connect(window, &QObject::destroyed, this, &QuickCaptureController::sync_input_availability, Qt::UniqueConnection);
    input->set_blocked(capture_pending_ || blocked());
}

void QuickCaptureController::on_input(const QString &kind, int token, int x, int y) {
    if (kind != "cancel" && !input->accepts(token)) return;
    if (kind == "start") {
        std::optional<QString> action;
        if (const auto binding = input->gesture_binding(token)) {
            for (const auto &[candidate, name] : actions_)
                if (sorted(candidate.first) == binding->first && candidate.second == binding->second) {
                    action = name;
                    break;
                }
        }
        if (!enabled_ || !action || busy() || blocked()) {
            log_debug("Quick capture ignored: disabled, busy, or a capture/modal window is active", "QuickCapture");
            input->cancel();
            return;
        }
        // Said as the drag starts, not after it ends in nothing.
        if (!permissions::ensure(permissions::Kind::ScreenRecording)) {
            input->cancel();
            return;
        }
        bounds_ = desktop_bounds();
        start_ = QPoint(x, y);
        if (!bounds_.contains(start_)) {
            input->cancel();
            return;
        }
        active_ = token;
        active_action_ = *action;
        if (capture_toast_) capture_toast_->close();
        if (!overlay) overlay = new QuickCaptureOverlay(main_app->config_manager);
        overlay->show_selection(start_, start_, bounds_);
    } else if (active_ && token == *active_) {
        if (kind == "cancel") {
            cancel();
        } else if (kind == "finish") {
            const auto region = selection_rect(start_, QPoint(x, y), desktop_bounds());
            hide_selection();
            if (region.width() >= 2 && region.height() >= 2 && !blocked()) capture(region);
            else schedule_working_set_trim();
        }
    }
}

void QuickCaptureController::on_moved(int token) {
    const auto position = input->take_position(token);
    if (!position || !active_ || token != *active_) return;
    if (blocked()) {
        cancel();
        return;
    }
    overlay->show_selection(start_, *position, bounds_);
}

bool QuickCaptureController::hide_selection() {
    const bool was_active = active_.has_value();
    active_.reset();
    if (overlay) overlay->dismiss();
    return was_active;
}

void QuickCaptureController::schedule_working_set_trim() {
    if (!closed_ && !busy()) request_trim_working_set(1500);
}

void QuickCaptureController::cancel() {
    input->cancel();
    if (hide_selection()) schedule_working_set_trim();
    result_valid_ = false;
    if (worker_) worker_->requestInterruption();
}

void QuickCaptureController::capture_area(const QRect &region, const QString &action, bool full_screen) {
    if (busy() || blocked()) {
        log_debug("Area capture ignored: busy, or a capture/modal window is active", "QuickCapture");
        return;
    }
    active_action_ = action;
    active_full_screen_ = full_screen;
    capture(region);
}

void QuickCaptureController::capture(const QRect &region) {
    const bool full_screen = std::exchange(active_full_screen_, false);
    if (capture_toast_) capture_toast_->close();
    if (active_action_ == "long_screenshot") {
        // The long screenshot window takes its own first frame; no still capture runs.
        if (start_scroll_capture(region, main_app->config_manager)) set_last_region(region);
        sync_input_availability();
        return;
    }
    result_valid_ = true;
    const auto action = active_action_;
    auto *worker = new QuickCaptureWorker(region, action, this);
    // Recognition, translation and code scanning read the content; a drawn pointer would only cover it.
    worker->include_cursor = !is_text_action(action) && action != "scan_code" && main_app->config_manager->get_capture_include_cursor();
#ifdef Q_OS_MACOS
    // AppKit hands out the pointer's picture on the main thread only; taken here, a moment before the screen.
    if (std::exchange(worker->include_cursor, false)) worker->cursor = SystemCursor::grab();
#endif
    // An opened capture window shows itself; the rest only report by sound and message.
    worker->sound = full_screen && action != "edit" && main_app->config_manager->get_fullscreen_capture_sound();
    worker->full_screen = full_screen;
    worker_ = worker;
    connect(worker, &QuickCaptureWorker::captured, this, &QuickCaptureController::deliver, Qt::QueuedConnection);
    connect(worker, &QuickCaptureWorker::failed, this, [this, full_screen](const QString &message) { on_failure(message, full_screen); }, Qt::QueuedConnection);
    connect(worker, &QThread::finished, this, [this, worker] { worker_finished(worker); });
    worker->start();
}

void QuickCaptureController::deliver(const QImage &screen_image, const QRectF &bounds) {
    auto *worker = worker_;
    if (!result_valid_ || closed_ || !worker || blocked()) return;
    // The question about a small pin runs the event loop, in which the finished worker is deleted: what follows
    // it uses copies, and the application is held here in the worker's place.
    const QEventLoopLocker hold;
    auto region = worker->region;
    const auto action = worker->action;
    const bool full_screen = worker->full_screen;
    auto *config = main_app->config_manager;
    // Only what stays on screen, a pin or the capture window, needs to know the screen's pixel ratio.
    const auto captured_image = as_pixels(screen_image);
    try {
        if (opens_capture_window(action)) {
            region = region.intersected(bounds.toAlignedRect());
            if (region.isEmpty()) return;
            open_normal_capture(screen_image, bounds, worker->cursor, region, action == "record" ? action : QString());
        } else if (action == "quick_save") {
            const auto image = WatermarkTool::apply_to_image(screen_image, config);
            quick_save(as_pixels(image), image.cacheKey() != screen_image.cacheKey() ? captured_image : QImage(), full_screen, region);
        } else if (action == "translate") {
            translate_quick_capture(screen_image, region.topLeft(), config);
        } else if (action == "ocr") {
            // As the toolbar's text recognition: a result window or a direct copy per settings.
            if (config->get_ocr_copy_directly_enabled()) copy_text_recognition(captured_image);
            else show_text_recognition(captured_image, region);
        } else if (action == "formula_recognize") {
            if (!check_formula_model(nullptr)) return;
            recognize_formula_image(captured_image, config->get_ocr_copy_directly_enabled(), region);
        } else if (action == "scan_code") {
            show_barcode_result(captured_image, worker->codes, config->get_barcode_copy_single_enabled());
        } else {
            auto [copy, pin] = capture_action(action).value_or(std::make_pair(false, false));
            // Declining a small pin still copies when the action copies.
            if (pin && !PinManager::confirm_small_pin(region.size(), nullptr)) {
                if (!copy) return;
                pin = false;
            }
            // No canvas involved: with "add the last watermark" on it is drawn straight onto the image.
            const auto image = WatermarkTool::apply_to_image(screen_image, config);
            const bool watermarked = image.cacheKey() != screen_image.cacheKey();
            // The full-screen choices other than "copy" say themselves whether to save; the switches do not apply.
            const QString trigger = action == "copy_save"                           ? "copy_save"
                                    : action == "copy_only" || (pin && full_screen) ? "none"
                                    : pin                                           ? "pin"
                                                                                    : "capture";
            deliver_screenshot(as_pixels(image), config, copy, trigger, {}, watermarked ? captured_image : QImage());
            if (pin) PinManager::instance()->create_pin(image, region.topLeft(), config);
            if (full_screen && copy && config->get_fullscreen_capture_toast()) capture_toast_ = show_full_screen_toast(region, config, trigger);
        }
        set_last_region(region);
    } catch (const std::exception &e) {
        on_failure(QString::fromUtf8(e.what()), full_screen);
    }
}

void QuickCaptureController::open_normal_capture(const QImage &image, const QRectF &bounds, std::shared_ptr<SystemCursor> cursor, const QRect &region,
                                                 const QString &action_after_selection) {
    main_app->on_capture_ready(image, bounds, std::move(cursor));
    auto *window = main_app->screenshot_window.data();
    if (!window || !window->session_active()) return;
    window->set_action_after_selection(action_after_selection);
    window->scene->preset_selection(QRectF(region));
}

void QuickCaptureController::quick_save(const QImage &image, const QImage &original, bool full_screen, const QRect &region) {
    auto *config = main_app->config_manager;
    // Nothing stays open to save from again, so it saves in the background as "copy and save" does. A failure is
    // reported in the same corner, replacing the message if one is up.
    deliver_screenshot(image, config, false, "copy_save", {}, original);
    if (full_screen && config->get_fullscreen_capture_toast()) capture_toast_ = show_corner_toast(action_tr("Screenshot saved"), screen_area(region));
}

void QuickCaptureController::worker_finished(QuickCaptureWorker *worker) {
    if (worker == worker_) worker_ = nullptr;
    worker->deleteLater();
    schedule_working_set_trim();
}

void QuickCaptureController::on_failure(const QString &message, bool full_screen) {
    log_error("Quick capture failed: " + message, "QuickCapture");
    cancel();
    if (closed_) return;
    const char *title = full_screen ? "Full-Screen Capture" : "Global Mouse Shortcuts";
    main_app->show_tray_message(QApplication::translate("SettingsDialog", title), QApplication::translate("SettingsDialog", "Capture failed. Please try again."),
                                QSystemTrayIcon::Warning);
}

void QuickCaptureController::close() {
    if (closed_) return;
    closed_ = true;
    cancel();
    input->close();
    if (capture_toast_) capture_toast_->close();
    if (worker_) worker_->wait();
    if (overlay) {
        overlay->close();
        overlay->deleteLater();
        overlay = nullptr;
    }
}
}

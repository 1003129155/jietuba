#include "app/tray_menu.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/save_locations.h"
#include "core/theme.h"
#include "core/ui_theme.h"
#include "main_app.h"
#include "pin/pin_manager.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/key_chip.h"
#include "ui/tray_layout.h"
#include <QAction>
#include <QDateTime>
#include <QDir>
#include <QMouseEvent>

namespace jietuba {
namespace {
QString tr_text(const char *text) { return i18n_tr(text, "SystemTray"); }

QString menu_style() {
    const auto tc = get_theme().theme_color_hex();
    const auto &t = get_ui_theme()->tokens();
    return QString(R"(
        QMenu {
            background-color: %1;
            border: 1px solid %2;
            border-radius: 4px;
            padding: 3px;
            font-family: %3;
            font-size: 9pt;
            color: %4;
        }
        QMenu::item {
            padding: 4px 16px 4px 12px;
            border-radius: 3px;
            color: %4;
            background-color: transparent;
        }
        QMenu::item:selected {
            background-color: %5;
            color: #ffffff;
        }
        QMenu::item:disabled {
            color: %6;
        }
        QMenu::separator {
            height: 1px;
            background: %7;
            margin: 3px 6px;
        }
    )")
        .arg(t.popup_background, t.control_border_bottom, CSS_FONT_FAMILY_UI, t.fg, tc, t.fg_disabled, t.divider);
}

void save_all_pins_as(PinManager *pin_manager) {
    auto &config = *get_tool_settings_manager();
    const auto directory = get_existing_directory(nullptr, tr_text("Choose folder to save pinned images"), save_locations::dialog_folder(config, save_locations::Pin));
    if (directory.isEmpty()) return;
    save_locations::remember_folder(config, save_locations::Pin, directory);
    const auto prefix = QDateTime::currentDateTime().toString("'pins_'yyyyMMdd_HHmmss");
    std::pair<int, int> result;
    try {
        result = pin_manager->save_all_to_directory(directory, prefix);
    } catch (const std::exception &e) {
        log_exception(e, "Save all pins");
        show_warning_dialog(nullptr, tr_text("Save Failed"), QString::fromUtf8(e.what()));
        return;
    }
    const auto [saved, failed] = result;
    if (failed)
        show_warning_dialog(nullptr, tr_text("Save Failed"),
                            tr_text("Saved {saved} pinned images, failed {failed}.").replace("{saved}", QString::number(saved)).replace("{failed}", QString::number(failed)));
}

// The function's first hotkey, in the column right of the entry's text.
QString with_hotkey(MainApp *app, const QString &text, const QString &function) {
    for (const auto &hotkey : app->config_manager->get_global_hotkeys(function)) {
        const auto parts = shortcut_display_parts(hotkey).first;
        if (!parts.isEmpty()) return text + '\t' + parts.join('+');
    }
    return text;
}

// One line for the pins: a submenu, greyed out while there are none. The actions belong to the menu, which
// the tray replaces whenever its content changes.
void add_pin_actions(QMenu *menu) {
    auto *pin_manager = PinManager::instance();
    const int pin_count = pin_manager->count();
    auto *pins_menu = new QMenu(tr_text("Current pinned windows: {count}").replace("{count}", QString::number(pin_count)), menu);
    pins_menu->setStyleSheet(menu_style());
    pins_menu->setEnabled(pin_count > 0);

    auto *move_center_action = new QAction(tr_text("Move all pins to center"), pins_menu);
    QObject::connect(move_center_action, &QAction::triggered, pin_manager, &PinManager::move_all_to_screen_center);
    pins_menu->addAction(move_center_action);

    auto *thumbnail_all_action = new QAction(tr_text("Thumbnail all pins"), pins_menu);
    QObject::connect(thumbnail_all_action, &QAction::triggered, pin_manager, [pin_manager] { pin_manager->set_all_thumbnail_mode(true); });
    pins_menu->addAction(thumbnail_all_action);

    auto *restore_all_action = new QAction(tr_text("Restore all pin thumbnails"), pins_menu);
    QObject::connect(restore_all_action, &QAction::triggered, pin_manager, [pin_manager] { pin_manager->set_all_thumbnail_mode(false); });
    pins_menu->addAction(restore_all_action);

    auto *hide_all_action = new QAction(tr_text("Hide all pins"), pins_menu);
    hide_all_action->setCheckable(true);
    hide_all_action->setChecked(pin_manager->all_hidden());
    QObject::connect(hide_all_action, &QAction::triggered, pin_manager, [pin_manager](bool hidden) { pin_manager->set_all_hidden(hidden); });
    pins_menu->addAction(hide_all_action);

    pins_menu->addSeparator();

    auto *close_all_action = new QAction(tr_text("Close all pins"), pins_menu);
    QObject::connect(close_all_action, &QAction::triggered, pin_manager, &PinManager::close_all);
    pins_menu->addAction(close_all_action);

    auto *save_all_action = new QAction(tr_text("Save all pins as..."), pins_menu);
    QObject::connect(save_all_action, &QAction::triggered, pin_manager, [pin_manager] { save_all_pins_as(pin_manager); });
    pins_menu->addAction(save_all_action);

    menu->addMenu(pins_menu);
}
}

void CustomTrayMenu::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::RightButton) return;
    QMenu::mouseReleaseEvent(event);
}

QAction *CustomTrayMenu::add_switch(const QString &key, const QString &mode, std::function<bool()> state, std::function<void(bool)> set) {
    auto *action = addAction(tray_layout::item_text(key));
    action->setCheckable(true);
    const bool when_on = mode == tray_layout::WHEN_ON;
    const auto refresh = [action, when_on](bool on) {
        action->setChecked(on);
        if (when_on) action->setVisible(on);
    };
    refresh(state());
    connect(this, &QMenu::aboutToShow, action, [refresh, state] { refresh(state()); });
    connect(action, &QAction::triggered, action, [refresh, set](bool on) {
        set(on);
        refresh(on);
    });
    return action;
}

QAction *CustomTrayMenu::add_direct_copy_switch(ToolSettingsManager *config, const QString &key, const QString &mode) {
    const bool ocr = key == "ocr_copy_directly";
    auto *action = add_switch(
        key, mode, [config, ocr] { return ocr ? config->get_ocr_copy_directly_enabled() : config->get_barcode_copy_single_enabled(); },
        [config, ocr](bool on) { ocr ? config->set_ocr_copy_directly_enabled(on) : config->set_barcode_copy_single_enabled(on); });
    const bool when_on = mode == tray_layout::WHEN_ON;
    const auto follow = [action, when_on](bool on) {
        action->setChecked(on);
        if (when_on) action->setVisible(on);
    };
    if (ocr) connect(config, &ToolSettingsManager::ocr_copy_directly_enabled_changed, action, follow);
    else connect(config, &ToolSettingsManager::barcode_copy_single_enabled_changed, action, follow);
    return action;
}

bool is_tray_action(const QString &key) { return !tray_layout::is_switch(key) && key != "pins" && tray_layout::item_keys().contains(key); }

void run_tray_action(MainApp *app, const QString &key) {
    static const QMap<QString, QString> captures{{"capture_ocr", "ocr"}, {"capture_translate", "translate"}, {"capture_scan_code", "scan_code"},
                                                 {"capture_long_screenshot", "long_screenshot"}, {"capture_pin", "pin"}};
    if (key == "screenshot") app->start_screenshot();
    else if (key == "delayed_screenshot") app->start_delayed_screenshot();
    else if (key == "screen_recording") app->start_screen_recording();
    else if (key == "clipboard") app->open_clipboard_window();
    else if (key == "translation") app->open_translator();
    else if (key == "screen_annotation") app->toggle_screen_annotation();
    else if (key == "pin_clipboard") app->pin_clipboard_image();
    else if (key == "collage") app->open_collage_window();
    else if (captures.contains(key)) app->start_capture({.action = captures.value(key)});
}

void run_tray_click(MainApp *app, const QString &action, const QString &fallback) {
    const auto &known = tray_layout::click_actions();
    const QString chosen = known.contains(action) ? action : fallback;
    if (chosen == tray_layout::TOGGLE_PINS) {
        auto *pins = PinManager::instance();
        pins->set_all_hidden(!pins->all_hidden());
    } else if (chosen == tray_layout::OPEN_SETTINGS) {
        app->open_settings();
    } else if (is_tray_action(chosen)) {
        run_tray_action(app, chosen);
    }
}

QMenu *create_tray_menu(MainApp *app) {
    auto *menu = new CustomTrayMenu();
    menu->setStyleSheet(menu_style());
    // Lines left over by hidden entries, and by switches shown only while on, are not drawn.
    menu->setSeparatorsCollapsible(true);
    auto *config = app->config_manager;
    // These actions share their key with the global hotkey function.
    static const QSet<QString> with_hotkeys{"screenshot", "clipboard", "translation", "screen_annotation", "pin_clipboard", "collage"};

    bool line_wanted = false;
    for (const auto &value : tray_layout::load(*config)) {
        const auto entry = value.toArray();
        const auto key = entry[0].toString();
        if (key == tray_layout::SEPARATOR) {
            line_wanted = !menu->actions().isEmpty();
            continue;
        }
        const auto mode = entry[1].toString();
        if (mode == tray_layout::HIDE) continue;
        if (std::exchange(line_wanted, false)) menu->addSeparator();
        if (key == "pins") {
            add_pin_actions(menu);
        } else if (key == "global_hotkeys_disabled") {
            menu->add_switch(key, mode, [config] { return config->get_global_hotkeys_disabled(); }, [app](bool on) { app->set_global_hotkeys_disabled(on); });
        } else if (key == "pause_hotkeys_in_games") {
            menu->add_switch(key, mode, [config] { return config->get_pause_hotkeys_in_games(); }, [app](bool on) { app->set_pause_hotkeys_in_games(on); });
        } else if (key == "clipboard_monitor") {
            menu->add_switch(key, mode, [config] { return config->get_clipboard_enabled(); }, [app](bool on) { app->set_clipboard_enabled(on); });
        } else if (key == "ocr_copy_directly" || key == "barcode_copy_directly") {
            menu->add_direct_copy_switch(config, key, mode);
        } else {
            const auto text = tray_layout::item_text(key);
            auto *action = new QAction(with_hotkeys.contains(key) ? with_hotkey(app, text, key) : text, menu);
            // Checked while a session runs; choosing it again ends the session.
            if (key == "screen_annotation") {
                action->setCheckable(true);
                action->setChecked(app->screen_annotation_running_);
            }
            QObject::connect(action, &QAction::triggered, app, [app, key] { run_tray_action(app, key); });
            menu->addAction(action);
        }
    }
    if (!menu->actions().isEmpty()) menu->addSeparator();

    auto *action_settings = new QAction(tr_text("Settings"), menu);
    QObject::connect(action_settings, &QAction::triggered, app, &MainApp::open_settings);
    menu->addAction(action_settings);

    menu->addSeparator();

    auto *action_quit = new QAction(tr_text("Exit"), menu);
    QObject::connect(action_quit, &QAction::triggered, app, [app] { app->quit_app(); });
    menu->addAction(action_quit);
    return menu;
}
}

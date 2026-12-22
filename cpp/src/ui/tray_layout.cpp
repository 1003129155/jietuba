#include "ui/tray_layout.h"
#include "core/i18n.h"
#include "settings/tool_settings.h"
#include <QJsonDocument>
#include <QSet>

namespace jietuba::tray_layout {
namespace {
struct Item {
    QString key;
    const char *text;
    const char *context;
    QString mode;
    bool is_switch = false;
    // Turned on and off nowhere but the tray.
    bool only_in_tray = false;
};

// The default menu up to the pins matches the menu from before it could be arranged; the capture
// actions after the annotation are new and start hidden.
const QVector<Item> &items() {
    static const QVector<Item> list{
        {"screenshot", "Screenshot", "SystemTray", SHOW},
        {"delayed_screenshot", "Delayed Screenshot", "SystemTray", SHOW},
        {"screen_recording", "Screen Recording", "SystemTray", SHOW},
        {"clipboard", "Clipboard", "SystemTray", SHOW},
        {"translation", "Translation", "SystemTray", SHOW},
        {"screen_annotation", "Screen Annotation", "SystemTray", SHOW},
        {"pin_clipboard", "Pin Clipboard Image", "SystemTray", HIDE},
        {"capture_ocr", "Region Text Recognition", "SystemTray", HIDE},
        {"capture_translate", "Region Translation", "SystemTray", HIDE},
        {"capture_scan_code", "Scan Code", "SystemTray", HIDE},
        {"capture_long_screenshot", "Long Screenshot", "SystemTray", HIDE},
        {"capture_pin", "Capture and Pin", "SystemTray", HIDE},
        {"collage", "Collage", "CollageWindow", HIDE},
        {"global_hotkeys_disabled", "Disable Global Hotkeys", "SystemTray", SHOW, true, true},
        {"pause_hotkeys_in_games", "Pause Hotkeys While Gaming", "SystemTray", SHOW, true, true},
        {"clipboard_monitor", "Record Clipboard", "SystemTray", SHOW, true},
        // Direct copy skips the result window and with it the switch that turns it off.
        {"ocr_copy_directly", "Copy Text or Formula Results Directly", "SettingsDialog", WHEN_ON, true},
        {"barcode_copy_directly", "Copy Scanned Code Directly", "SystemTray", WHEN_ON, true},
        {"pins", "Pin Submenu", "SystemTray", SHOW},
    };
    return list;
}

const Item *find(const QString &key) {
    for (const auto &item : items())
        if (item.key == key) return &item;
    return nullptr;
}

// Where the default layout draws a line: before these items.
const QSet<QString> &separated() {
    static const QSet<QString> keys{"global_hotkeys_disabled", "pins"};
    return keys;
}

QJsonArray separator() { return QJsonArray{SEPARATOR}; }

bool is_separator(const QJsonArray &entry) { return !entry.isEmpty() && entry[0].toString() == SEPARATOR; }
}

const QStringList &item_keys() {
    static const QStringList keys = [] {
        QStringList result;
        for (const auto &item : items()) result.append(item.key);
        return result;
    }();
    return keys;
}

bool is_switch(const QString &key) {
    const auto *item = find(key);
    return item && item->is_switch;
}

bool can_hide(const QString &key) {
    const auto *item = find(key);
    return item && !item->only_in_tray;
}

QString default_mode(const QString &key) {
    const auto *item = find(key);
    return item ? item->mode : HIDE;
}

QJsonArray default_layout() {
    QJsonArray result;
    for (const auto &item : items()) {
        if (separated().contains(item.key)) result.append(separator());
        result.append(QJsonArray{item.key, item.mode});
    }
    return result;
}

QJsonArray normalize(const QJsonValue &entries) {
    QJsonArray result;
    QSet<QString> seen;
    for (const auto &value : entries.toArray()) {
        const auto entry = value.toArray();
        if (is_separator(entry)) {
            result.append(separator());
            continue;
        }
        if (entry.size() != 2 || !entry[0].isString()) continue;
        const auto key = entry[0].toString();
        if (!find(key) || seen.contains(key)) continue;
        seen.insert(key);
        auto mode = entry[1].toString();
        // Hidden while off is what "when on" also does.
        if (mode == HIDE && !can_hide(key)) mode = WHEN_ON;
        const bool valid = mode == SHOW || mode == HIDE || (mode == WHEN_ON && is_switch(key));
        if (!valid) mode = default_mode(key);
        result.append(QJsonArray{key, mode});
    }
    const auto &keys = item_keys();
    for (int index = 0; index < keys.size(); ++index) {
        const auto &key = keys[index];
        if (seen.contains(key)) continue;
        int position = 0;
        if (index) {
            for (int i = 0; i < result.size(); ++i) {
                if (result[i].toArray()[0].toString() == keys[index - 1]) {
                    position = i + 1;
                    break;
                }
            }
        }
        result.insert(position, QJsonArray{key, default_mode(key)});
        seen.insert(key);
    }
    return result;
}

QJsonArray parse(const QString &stored) {
    const auto document = QJsonDocument::fromJson(stored.toUtf8());
    return document.isArray() ? normalize(document.array()) : default_layout();
}

QString serialize(const QJsonValue &entries) {
    const auto layout = normalize(entries);
    if (layout == default_layout()) return {};
    return QString::fromUtf8(QJsonDocument(layout).toJson(QJsonDocument::Compact));
}

QJsonArray load(const ToolSettingsManager &config) { return parse(config.get_tray_menu_layout()); }

void save(ToolSettingsManager &config, const QJsonValue &entries) { config.set_tray_menu_layout(serialize(entries)); }

QString item_text(const QString &key) {
    const auto *item = find(key);
    return item ? i18n_tr(item->text, item->context) : key;
}

const QStringList &click_actions() {
    static const QStringList actions = [] {
        QStringList result{NO_ACTION};
        for (const auto &item : items())
            if (!item.is_switch && item.key != "pins") result.append(item.key);
        result << TOGGLE_PINS << OPEN_SETTINGS;
        return result;
    }();
    return actions;
}

QString click_action_text(const QString &action) {
    if (action == NO_ACTION) return i18n_tr("No Action", "SettingsDialog");
    if (action == TOGGLE_PINS) return i18n_tr("Show or Hide All Pins", "SystemTray");
    if (action == OPEN_SETTINGS) return i18n_tr("Open Settings", "SettingsDialog");
    // The dropdown is narrower than the menu, so some languages word this item shorter there.
    if (action == "pin_clipboard") return i18n_tr("Pin Clipboard Image", "TrayClickAction");
    return item_text(action);
}
}

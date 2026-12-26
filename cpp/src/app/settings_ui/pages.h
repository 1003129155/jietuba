#pragma once
#include "translation/provider.h"
#include "translation/service.h"
#include "translation/speech_service.h"
#include "app/settings_ui/page_build.h"
#include "ui/fluent_lite/theme.h"
#include <QColor>
#include <QMap>
#include <QPointer>
#include <QString>
#include <QVariantMap>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

class QComboBox;
class QThread;
class QVBoxLayout;

// Settings page builders, by content stack index (see SettingsDialog).
namespace jietuba {
class HotkeyEdit;
class ProviderRegistry;
class SettingsCardGroup;
class SettingsDialog;
class ToolSettingsManager;

PageBuild create_hotkey_page(SettingsDialog *dialog);
PageBuild create_capture_page(SettingsDialog *dialog);
PageBuild create_saving_page(SettingsDialog *dialog);
PageBuild create_clipboard_page(SettingsDialog *dialog);
PageBuild create_appearance_page(SettingsDialog *dialog);
PageBuild create_translation_page(SettingsDialog *dialog);
PageBuild create_log_page(SettingsDialog *dialog);
PageBuild create_misc_page(SettingsDialog *dialog);
PageBuild create_developer_page(SettingsDialog *dialog);
PageBuild create_about_page(SettingsDialog *dialog);
// The quick actions group, laid out on the screenshot page.
void add_quick_actions_group(SettingsDialog *dialog, QWidget *view, QVBoxLayout *layout);
// The upload group (page_upload), laid out on the saving page: the default target, the targets and the link format.
void add_upload_group(SettingsDialog *dialog, QWidget *view, QVBoxLayout *layout);
// Builds the group again from the settings, after they were read from somewhere else (a refresh or an import).
void refresh_upload_group(SettingsDialog *dialog);
PageBuild create_mouse_page(SettingsDialog *dialog);
PageBuild create_pin_page(SettingsDialog *dialog);
PageBuild create_screen_annotation_page(SettingsDialog *dialog);
PageBuild create_tray_page(SettingsDialog *dialog);
extern const std::set<QString> TRAY_BEHAVIOR_KEYS;

// page_clipboard: asks for a folder and moves the clipboard data there, or opens the data already
// in it; on_changed gets the new database path once it is open. Also used by the welcome wizard.
// Returns the thread moving the files, if one started.
QThread *change_clipboard_data_location(QWidget *parent, std::function<void(const QString &)> on_changed);

// page_saving: shows the folders and file name rules held by the dialog on their cards.
void show_save_choices(SettingsDialog *dialog);
// page_capture: opens the model manager over the screenshot page, or raises the one already open.
// Does nothing until that page is built.
void open_ocr_model_manager(SettingsDialog *dialog);
// page_capture: refills the PP-OCR model combo from models/ and selects `selected`; a selected
// model that is not installed stays listed and marked instead of being swapped for another.
// An OCR combo item as (engine, PP-OCR model id); the model is nullopt unless the item is a PP-OCR model.
std::pair<QString, std::optional<QString>> ocr_choice(const QString &data);
// The OCR combo's chosen item; while "Download more models..." is current, the item chosen before it.
QString ocr_selection(const QComboBox *combo);
// Fills the OCR combo with what can be chosen: Auto, the Snipping Tool OCR when present, the installed
// PP-OCR models (catalog order, models added by hand last), then "Download more models..." opening the
// model manager. A chosen engine or model that is gone stays listed, marked as not installed and
// disabled, instead of quietly becoming another one.
void fill_ocr_engines(SettingsDialog *dialog, const QString &engine, const QString &model_id);
// The capture and pin pages share one installation query and its latest result.
void ensure_ocr_refresh(SettingsDialog *dialog);

// page_hotkey: the global hotkey editors form one conflict domain.
extern const QStringList GLOBAL_HOTKEY_EDIT_ATTRS;
// The editor attribute names of a function's slots in slot order; slot n adds _n, like the setting.
QStringList global_hotkey_edit_attrs(const QString &first_attr);
// (function, editor of each slot); the editors are null until the hotkey page is built.
std::vector<std::pair<QString, std::vector<HotkeyEdit *>>> global_hotkey_edit_rows(SettingsDialog *dialog);
bool validate_global_hotkey_edits(SettingsDialog *dialog, bool check_system = false);
QString inapp_label(SettingsDialog *dialog, const QString &cfg_key);
// (icon, title, default) of each in-app shortcut, as the hotkey page lists them.
struct InAppKey {
    QString cfg_key;
    const char *label;
    QString default_value;
};
const std::vector<InAppKey> &INAPP_KEYS();
// Row icons of in-app shortcuts: an svg/ file name or a FluentIcon.
IconSource inapp_icon(const QString &cfg_key);

// page_mouse: every duplicate mouse binding as (scope, binding, owners).
std::vector<std::tuple<QString, QString, QStringList>> mouse_binding_conflicts(SettingsDialog *dialog);
QString mouse_binding_conflict_message(SettingsDialog *dialog, const std::optional<std::vector<std::tuple<QString, QString, QStringList>>> &conflicts = std::nullopt);

// page_pin: settings the pin page saves through behavior_controls, restored by its reset.
extern const std::set<QString> PIN_BEHAVIOR_KEYS;
// page_screen_annotation: the same for the screen annotation page.
extern const std::set<QString> SCREEN_ANNOTATION_BEHAVIOR_KEYS;

// page_appearance: fills a swatch button with a colour.
void update_color_btn(QWidget *btn, const QColor &color);
// page_appearance: a card picking an opaque colour into one of the dialog's appearance colours, its swatch under attr.
void add_color_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *picker_title, std::optional<QColor> &color,
                    const QString &attr, const QColor &initial);
// page_clipboard: fills a swatch button with a clipboard theme's two colours.
void apply_clip_theme_btn_style(QWidget *btn, const QString &name);

// page_clipboard: the database and images size as text, empty when unavailable. Scans the disk.
QString clipboard_storage_size_text();
// page_clipboard: settings the clipboard page saves through behavior_controls, restored by its reset.
extern const std::set<QString> CLIPBOARD_BEHAVIOR_KEYS;
// page_clipboard: a separator as shown in a line edit, newline and tab written as \n and \t, and back.
QString escape_separator(const QString &text);
QString unescape_separator(const QString &text);
// page_clipboard: the multi-select paste separator the page shows, and showing one.
QString clipboard_separator_value(const SettingsDialog *dialog);
void select_clipboard_separator(SettingsDialog *dialog, const QString &separator);

// page_log
void refresh_latest_log_label(SettingsDialog *dialog);

// page_translation: this month's usage and the guard state of a provider declaring a free
// quota; empty for other providers.
QString quota_usage_text(SettingsDialog *dialog, const QString &provider_id, std::optional<qint64> usage = std::nullopt);
// Opens the translation page's API tab on a provider's card; nothing until the page is built.
void show_translation_provider(SettingsDialog *dialog, const QString &provider_id);
// The voice preferences ("lang=token"), including voices currently not installed.
QStringList speech_voice_choices(const SettingsDialog *dialog);
// Selects each language's saved voice; a language without one, or whose voice is gone, shows Auto.
void select_speech_voices(SettingsDialog *dialog, const QStringList &saved);
void reset_speech_voices(SettingsDialog *dialog);
// The settings window stays alive hidden between uses, so voices installed or removed meanwhile
// rebuild the read-aloud group. Returns the new group, or nullptr when nothing changed or the
// page is not built.
SettingsCardGroup *rebuild_speech_group(SettingsDialog *dialog, std::vector<VoiceInfo> voices);

// provider_fields: reading and writing provider settings declared by Field; no layout.
// The settings page and the welcome page lay them out differently, but which fields exist
// and how they are stored is the same, so neither UI can miss one.
namespace provider_fields {
// The field's value from the configuration; the type's empty value when unavailable.
QVariant read_config(ToolSettingsManager *config, const ProviderField &field);
// Writes a field back; skipped without a setter.
void write_config(ToolSettingsManager *config, const ProviderField &field, const QVariant &value);
QVariant widget_value(const ProviderField &field, QWidget *widget);
void apply_widget_value(const ProviderField &field, QWidget *widget, const QVariant &value);
void load_into(ToolSettingsManager *config, const std::vector<ProviderField> &fields, const QMap<QString, QPointer<QWidget>> &widgets);
void save_from(ToolSettingsManager *config, const std::vector<ProviderField> &fields, const QMap<QString, QPointer<QWidget>> &widgets);
// Restores defaults; keys missing from defaults are skipped rather than cleared, since
// clearing would erase credentials the user entered.
void reset_to_defaults(const QVariantMap &defaults, const std::vector<ProviderField> &fields, const QMap<QString, QPointer<QWidget>> &widgets);
// One provider's fields (credentials and its own options).
std::vector<ProviderField> provider_fields(const ProviderRegistry &registry, const QString &provider_id);
// Every registered provider's fields, in registration order.
std::vector<ProviderField> all_fields(const ProviderRegistry &registry);
// Unsaved form values over the real configuration, for "Test Connection" and "Fetch Models".
// Each field maps to the provider parameter its config key ends with, so the provider
// parameters come from the same get_translation_provider_config as real translations.
std::shared_ptr<TranslationConfig> pending_config(ToolSettingsManager *config, const std::vector<ProviderField> &fields, const QMap<QString, QPointer<QWidget>> &widgets);
}
}

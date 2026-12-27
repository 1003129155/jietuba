#pragma once
// The complete class: MSVC lays out a pointer to member differently for an incomplete one.
#include "settings/tool_settings.h"
#include "ui/settings_components.h"
#include <QScrollArea>
#include <optional>
#include <utility>
#include <vector>

// Controls of the settings window's pages that the window itself saves, resets or searches.
namespace jietuba {
class ComboBox;
class SettingsDialog;

// Build under the final viewport so Qt styles the page's widgets along their final parent chain.
// Once its layout is populated, install the returned content with QScrollArea::setWidget().
std::pair<QScrollArea *, QWidget *> page_scroll_area(SettingsDialog *dialog);

// A combo of (label, stored value) for the app setting key, saved, reset and reloaded with the
// other behaviour controls; a stored value outside the options shows the default.
ComboBox *choice_combo(SettingsDialog *dialog, SettingCard *card, const QString &key, const std::vector<std::pair<QString, QVariant>> &items,
                       const std::optional<QVariant> &current = std::nullopt);
// A switch card for the app setting key, saved, reset and reloaded with the other behaviour controls; desc may be null.
SwitchSettingCard *add_switch_card(SettingsDialog *dialog, SettingsCardGroup *grp, const IconSource &icon, const char *title, const char *desc, const QString &key);

// A switch card the dialog saves itself, under attr. changed is the settings' signal for a change made elsewhere, if there is one.
SwitchSettingCard *add_attr_switch_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *desc, bool checked,
                                        const QString &attr, void (ToolSettingsManager::*changed)(bool) = nullptr);

// A card whose combo the dialog saves itself, under attr; content may be null.
ComboBox *add_combo_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *content, const QString &attr,
                         const std::vector<std::pair<QString, QVariant>> &items, const QVariant &current);

// A settings row title; parent is the row, found by settings search through it.
QLabel *row_label(QWidget *parent, const QString &text);
}

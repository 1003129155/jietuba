#pragma once
#include <QJsonArray>
#include <QJsonValue>
#include <QString>
#include <QStringList>

namespace jietuba {
class ToolSettingsManager;
// The tray menu in the user's order: [item, mode] per item and ["separator"] where a line goes.
// Settings and Exit always end the menu and are not part of the layout, so neither can be hidden.
namespace tray_layout {
inline const QString SHOW = "show";
inline const QString HIDE = "hide";
// Switches only: shown while the switch is on, so it can be turned off from the tray.
inline const QString WHEN_ON = "when_on";
inline const QString SEPARATOR = "separator";

// Every item, in the default order.
const QStringList &item_keys();
// Items that turn a setting on and off; only these may be shown just while on.
bool is_switch(const QString &key);
// False for switches turned on and off only in the tray: hidden while on, one could not be turned off.
// A stored "hide" for one reads as "when on", which hides it the same while it is off.
bool can_hide(const QString &key);
QString default_mode(const QString &key);
QJsonArray default_layout();
// Unknown and repeated items are dropped and an invalid mode becomes the item's default. Items missing
// (added in a later version) go after the item before them in the default order. Separators stay as
// they are; the menu collapses leading, trailing and repeated ones.
QJsonArray normalize(const QJsonValue &entries);
// Text that is not a JSON array reads as the default layout.
QJsonArray parse(const QString &stored);
// Empty for the default layout, so a later default also reaches those who never changed it.
QString serialize(const QJsonValue &entries);
QJsonArray load(const ToolSettingsManager &config);
void save(ToolSettingsManager &config, const QJsonValue &entries);
// The item's text in the tray menu, without a hotkey or count.
QString item_text(const QString &key);

inline const QString NO_ACTION = "none";
inline const QString TOGGLE_PINS = "toggle_pins";
inline const QString OPEN_SETTINGS = "settings";
// What a click on the tray icon can run: nothing, an item that runs something, showing or hiding all
// pins, or the settings. Switches are left out: a click on the icon would change one unseen.
const QStringList &click_actions();
QString click_action_text(const QString &action);
}
}

#pragma once
#include <QMenu>
#include <functional>

// The system tray context menu.
namespace jietuba {
class MainApp;
class ToolSettingsManager;

// Right releases do not trigger items.
class CustomTrayMenu : public QMenu {
    Q_OBJECT
public:
    using QMenu::QMenu;
    // A checkable entry for a tray_layout switch item, checked while on and, in WHEN_ON mode, shown only
    // while on. It reads the setting again whenever the menu opens, since other windows change it too.
    QAction *add_switch(const QString &key, const QString &mode, std::function<bool()> state, std::function<void(bool)> set);
    // The direct copy switches, which also follow their setting while the menu is open.
    QAction *add_direct_copy_switch(ToolSettingsManager *config, const QString &key, const QString &mode);
protected:
    void mouseReleaseEvent(QMouseEvent *event) override;
};

// The tray_layout items that run something rather than switch it or open a submenu.
bool is_tray_action(const QString &key);
// Runs a tray_layout action item.
void run_tray_action(MainApp *app, const QString &key);
// Runs one of tray_layout::click_actions(); anything else runs fallback.
void run_tray_click(MainApp *app, const QString &action, const QString &fallback);
// The menu as the stored layout arranges it, with Settings and Exit at the end.
QMenu *create_tray_menu(MainApp *app);
}

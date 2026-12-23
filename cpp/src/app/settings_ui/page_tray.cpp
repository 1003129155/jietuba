#include "core/resource_manager.h"
#include "core/constants.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/tray_menu_editor.h"
#include "ui/tray_layout.h"
#include <QVBoxLayout>

namespace jietuba {
namespace {
void add_click_card(SettingsDialog *dialog, SettingsCardGroup *group, const char *title, const QString &key) {
    auto *card = new SettingCard(ResourceManager::get_icon_path(QString::fromUtf8("鼠标线框.svg")), dialog->tr_text(title), QString(), group);
    std::vector<std::pair<QString, QVariant>> items;
    for (const auto &action : tray_layout::click_actions()) items.emplace_back(tray_layout::click_action_text(action), action);
    choice_combo(dialog, card, key, items);
    group->addSettingCard(card);
}
}

const std::set<QString> TRAY_BEHAVIOR_KEYS = {"tray_click_action", "tray_middle_click_action"};

// The tray: what clicking its icon does, what its menu shows and in which order.
PageBuild create_tray_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

    // A click on a menu bar icon opens its menu; there is nothing to choose.
    if (!ON_MAC) {
        auto *general = new SettingsCardGroup(dialog->tr_text("General"), view);
        add_click_card(dialog, general, "Click the Tray Icon", "tray_click_action");
        add_click_card(dialog, general, "Middle-Click the Tray Icon", "tray_middle_click_action");
        layout->addWidget(general);
        co_await next_piece;
    }

    auto *menu_group = new SettingsCardGroup(dialog->tr_text("Menu"), view);
    auto *editor = new TrayMenuEditor(menu_group);
    editor->set_entries(tray_layout::load(*dialog->config_manager));
    QObject::connect(editor, &TrayMenuEditor::edited, dialog, &SettingsDialog::schedule_save);
    QObject::connect(editor, &TrayMenuEditor::height_changed, menu_group, &SettingsCardGroup::refreshHeight);
    menu_group->addSettingCard(editor);
    dialog->set_attr("tray_menu_editor", editor);
    layout->addWidget(menu_group);
    co_await next_piece;

    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}

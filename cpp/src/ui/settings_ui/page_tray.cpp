#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/settings_ui/components.h"
#include "ui/settings_ui/dialog.h"
#include "ui/settings_ui/pages.h"
#include "ui/settings_ui/tray_menu_editor.h"
#include "ui/tray_layout.h"
#include <QVBoxLayout>

namespace jietuba {
// The tray: what its menu shows and in which order.
PageBuild create_tray_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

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

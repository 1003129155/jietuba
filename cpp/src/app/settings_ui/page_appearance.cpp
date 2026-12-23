#include "core/i18n.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/tool_settings.h"
#include "ui/color_picker_dialog.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/pages.h"

namespace jietuba {
namespace {
void build_general_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    std::vector<std::pair<QString, QVariant>> languages;
    for (const auto &[code, name] : I18nManager::language_items()) languages.emplace_back(name, code);
    add_combo_card(dialog, grp, FluentIcon::Language, "Display Language", "Select display language. Restart required after change.", "language_combo", languages,
                   dialog->config_manager->get_language("ja"));
    // Follow the system, or force light or dark.
    add_combo_card(dialog, grp, FluentIcon::Application, "Interface Theme", "Choose a display mode.", "_ui_theme_combo",
                   {{dialog->tr_text("System"), "system"}, {dialog->tr_text("Light"), "light"}, {dialog->tr_text("Dark"), "dark"}},
                   ui_theme_mode_value(get_ui_theme()->mode()));
    add_color_card(dialog, grp, FluentIcon::Brush, "Theme Color", "Select Theme Color", dialog->appearance_theme_color, "_theme_color_btn", get_theme().theme_color());
    // Toolbar and panel scale: the operation UI only, never capture pixels or drawn content.
    std::vector<std::pair<QString, QVariant>> percents;
    for (int percent : UIScaleManager::PERCENT_OPTIONS) percents.emplace_back(QString("%1%").arg(percent), percent);
    add_combo_card(dialog, grp, FluentIcon::Layout, "Toolbar & Panel Scale", "Size of toolbars, tool panels, popups and the clipboard window.", "_ui_scale_combo",
                   percents, get_ui_scale().percent());
    // Window scale: font and size of standalone windows.
    add_combo_card(dialog, grp, FluentIcon::FontSize, "Window Scale", "Font and size of application windows.", "_dialog_scale_combo", percents,
                   get_dialog_scale().percent());
    // Read by choose_color, the one entry every colour control opens the picker through.
    add_combo_card(dialog, grp, FluentIcon::Palette, "Color Picker", "Used when choosing a custom color.", "_color_picker_style_combo",
                   {{dialog->tr_text("Modern"), "modern"}, {dialog->tr_text(ON_MAC ? "Classic (macOS dialog)" : "Classic (system dialog)"), "system"}},
                   dialog->config_manager->get_color_picker_style());
}
}

void update_color_btn(QWidget *btn, const QColor &color) {
    if (auto *swatch = qobject_cast<ColorSwatchButton *>(btn)) swatch->setFill(QString("rgb(%1, %2, %3)").arg(color.red()).arg(color.green()).arg(color.blue()));
}

void add_color_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *picker_title, std::optional<QColor> &color,
                    const QString &attr, const QColor &initial) {
    auto *card = new SettingCard(icon, dialog->tr_text(title), {}, grp);
    auto *button = new ColorSwatchButton(card);
    dialog->set_attr(attr, button);
    color = initial;
    update_color_btn(button, initial);
    QObject::connect(button, &QPushButton::clicked, dialog, [dialog, button, picker_title, &color] {
        if (const auto selected = choose_color(*color, button, dialog->tr_text(picker_title), ColorPickerDialog::NoOption)) {
            color = *selected;
            update_color_btn(button, *selected);
        }
    });
    card->addControl(button);
    grp->addSettingCard(card);
}

PageBuild create_appearance_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

    auto *grp_general = new SettingsCardGroup(dialog->tr_text("General"), view);
    build_general_section(dialog, grp_general);
    layout->addWidget(grp_general);
    co_await next_piece;

    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}

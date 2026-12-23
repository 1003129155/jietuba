#include "core/package_identity.h"
#include "core/constants.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ocr/ocr_manager.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/pages.h"
#include <cmath>
#include <tuple>

namespace jietuba {
namespace {
// Combo steps (percent).
const int DEFAULT_OPACITY_STEPS[] = {100, 90, 80, 70, 60, 50, 40, 30};
const int CLICK_THROUGH_OPACITY_STEPS[] = {90, 80, 70, 60, 50, 40, 30, 20};
const int ZOOM_STEPS[] = {5, 10, 15, 20, 25};
const int FINE_ZOOM_STEPS[] = {1, 2, 3, 5};
const int OPACITY_STEPS[] = {1, 2, 5, 10};
const std::pair<const char *, const char *> ZOOM_ANCHOR_LABELS[] = {
    {"top_left", "Top-left"}, {"top_right", "Top-right"}, {"bottom_left", "Bottom-left"},
    {"bottom_right", "Bottom-right"}, {"center", "Center"}, {"mouse", "Mouse Position"},
};

double round2(double value) { return std::round(value * 100) / 100; }

template <size_t N>
void opacity_combo(SettingsDialog *dialog, SettingCard *card, const QString &key, const int (&steps)[N]) {
    std::vector<std::pair<QString, QVariant>> items;
    for (int percent : steps) items.emplace_back(QString("%1%").arg(percent), round2(percent / 100.0));
    choice_combo(dialog, card, key, items, QVariant(round2(dialog->config_manager->get_app_setting(key).toDouble())));
}

template <size_t N>
void percent_card(SettingsDialog *dialog, SettingsCardGroup *grp, FluentIcon icon, const char *title, const char *desc, const QString &key, const int (&steps)[N]) {
    auto *card = new SettingCard(icon, dialog->tr_text(title), dialog->tr_text(desc), grp);
    std::vector<std::pair<QString, QVariant>> items;
    for (int percent : steps) items.emplace_back(QString("%1%").arg(percent), percent);
    choice_combo(dialog, card, key, items);
    grp->addSettingCard(card);
}

void build_behavior_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *toolbar_card = new SwitchSettingCard(FluentIcon::Pin, dialog->tr_text("Auto-show Drawing Tools on Pin"),
                                               dialog->tr_text("On: Shows toolbar when mouse enters pinned window.") + "\n" +
                                                   dialog->tr_text("Off: Show via right-click toolbar button."),
                                               grp);
    toolbar_card->setChecked(dialog->config_manager->get_pin_auto_toolbar());
    dialog->set_attr("pin_auto_toolbar_toggle", toolbar_card);
    grp->addSettingCard(toolbar_card);

    auto *ocr_card = new SwitchSettingCard(FluentIcon::Font, dialog->tr_text("Automatically recognize text after pinning"),
                                           dialog->tr_text("On very low-end computers, OCR after pinning may cause a brief stutter. Turn off automatic recognition if needed."),
                                           grp);
    ocr_card->setChecked(dialog->config_manager->get_ocr_enabled());
    ocr_card->setEnabled(false);
    dialog->set_attr("ocr_enable_toggle", ocr_card);
    grp->addSettingCard(ocr_card);
    ensure_ocr_refresh(dialog);

    auto *opacity_card = new SettingCard(FluentIcon::Transparent, dialog->tr_text("Default Opacity"),
                                         dialog->tr_text("Opacity of newly pinned images. Each image can still be adjusted with the mouse."), grp);
    opacity_combo(dialog, opacity_card, "pin_default_opacity", DEFAULT_OPACITY_STEPS);
    grp->addSettingCard(opacity_card);

    // Text pinned from the clipboard window follows it too, whatever the hotkey takes.
    auto *formatting_card = add_switch_card(dialog, grp, FluentIcon::Paste, "Keep Text Formatting",
                                            "Text copied from web pages and documents keeps its bold, lists, tables and code style; colors that would not read on the "
                                            "white page are dropped. Off: pinned as plain text, and each pin can still switch it from the right-click menu. Also "
                                            "applies to pinning text from the clipboard window.",
                                            "pin_text_formatting");
    dialog->set_attr("pin_text_formatting_toggle", formatting_card);

    auto *repeats_card = add_switch_card(dialog, grp, FluentIcon::Pin, "Point Out Repeats",
                                         "Pinning what an open pin already shows makes that pin shake instead of opening another one. Screenshots "
                                         "are always pinned anew.",
                                         "pin_point_out_repeats");
    dialog->set_attr("pin_point_out_repeats_toggle", repeats_card);

    auto *restore_card = add_switch_card(dialog, grp, FluentIcon::History, "Restore Pins on Start",
                                         "Pins still open when the program ends come back in the same place at its next start, at most the 10 "
                                         "used last, with their annotations still editable. While open they are also kept on this computer, "
                                         "and removed once closed.",
                                         "pin_restore_on_start");
    dialog->set_attr("pin_restore_on_start_toggle", restore_card);
}

// Each wheel notch adds or removes a fixed percentage of the original size; step, anchor and edge dragging are here.
void build_zoom_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    percent_card(dialog, grp, FluentIcon::Search, "Zoom Step", "How much one wheel notch zooms, relative to the original size.", "pin_zoom_step", ZOOM_STEPS);
    percent_card(dialog, grp, FluentIcon::Search, "Fine Zoom Step", "Zoom step for the fine zoom mouse shortcut (Alt + wheel by default).", "pin_fine_zoom_step",
                 FINE_ZOOM_STEPS);
    percent_card(dialog, grp, FluentIcon::Transparent, "Opacity Step", "Opacity change per notch of the opacity mouse shortcut (Ctrl + wheel by default).",
                 "pin_opacity_step", OPACITY_STEPS);
    auto *anchor_card = new SettingCard(FluentIcon::Alignment, dialog->tr_text("Zoom Anchor"),
                                        dialog->tr_text("The point of the image that stays in place while zooming with the wheel."), grp);
    std::vector<std::pair<QString, QVariant>> anchors;
    for (const auto &[value, label] : ZOOM_ANCHOR_LABELS) anchors.emplace_back(dialog->tr_text(label), QString(value));
    choice_combo(dialog, anchor_card, "pin_zoom_anchor", anchors);
    grp->addSettingCard(anchor_card);
    add_switch_card(dialog, grp, FluentIcon::Layout, "Resize by Dragging Edges",
                    "Drag near the edge or corner of a pin to resize it. Images keep their aspect ratio.", "pin_border_resize");
    add_switch_card(dialog, grp, FluentIcon::FontSize, "Shrink Oversized Images", "Images larger than the screen are scaled down to fit and centered when pinned.",
                    "pin_auto_shrink");
}

// System rounded corners and shadow, new pins' border, hover buttons. Corners and buttons
// apply to open pins after saving; the border only decides new pins, existing ones toggle
// it from their context menu.
void build_appearance_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *config = get_tool_settings_manager();
    // Rounded corners and the shadow came with Windows 11; earlier systems get no switch.
    if (supports_window_corner_preference()) {
        auto *corners_card = new SwitchSettingCard(FluentIcon::Layout, dialog->tr_text("Rounded Corners and Shadow"),
                                                   dialog->tr_text("Windows 11 rounds the corners of pinned images and adds a shadow. "
                                                                   "Turn off to show the whole image with square corners and no shadow."),
                                                   grp);
        corners_card->setChecked(config->get_pin_rounded_corners());
        dialog->behavior_controls.emplace_back("pin_rounded_corners", corners_card);
        grp->addSettingCard(corners_card);
    }
    auto *border_card = new SwitchSettingCard(FluentIcon::Palette, dialog->tr_text("Auto Border"),
                                              dialog->tr_text("New pinned images get a theme-colored border. Each image can still toggle it from the right-click menu."),
                                              grp);
    border_card->setChecked(config->get_pin_auto_border());
    dialog->behavior_controls.emplace_back("pin_auto_border", border_card);
    grp->addSettingCard(border_card);
    auto *buttons_card = new SwitchSettingCard(FluentIcon::Close, dialog->tr_text("Hover Buttons"),
                                               dialog->tr_text("Show the close and toolbar buttons in the top-right corner when the mouse "
                                                               "is over a pinned image. When off, use the right-click menu or shortcuts."),
                                               grp);
    buttons_card->setChecked(config->get_pin_hover_buttons());
    dialog->behavior_controls.emplace_back("pin_hover_buttons", buttons_card);
    grp->addSettingCard(buttons_card);
}

void build_click_through_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *card = new SettingCard(FluentIcon::Transparent, dialog->tr_text("Click-Through Opacity"),
                                 dialog->tr_text("Opacity of a pinned image when click-through starts from its right-click menu. "
                                                 "The slider on the bar above it still adjusts each image."),
                                 grp);
    opacity_combo(dialog, card, "pin_click_through_opacity", CLICK_THROUGH_OPACITY_STEPS);
    grp->addSettingCard(card);
}

// What a lock blocks. The context menu is never blocked: it unlocks and runs explicit actions.
void build_lock_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_switch_card(dialog, grp, ResourceManager::get_icon_path(QString::fromUtf8("移动窗口.svg")), "Block Moving and Resizing",
                    "Locked images cannot be dragged, zoomed or resized.", "pin_lock_block_move");
    add_switch_card(dialog, grp, FluentIcon::Close, "Block Closing by Mouse", "The close button and the close mouse shortcut do nothing on locked images.",
                    "pin_lock_block_click_close");
    add_switch_card(dialog, grp, FluentIcon::CommandPrompt, "Block Closing by Keyboard", "Esc does nothing on locked images.", "pin_lock_block_key_close");
    add_switch_card(dialog, grp, FluentIcon::Info, "Show Lock Hints",
                    "Show a short hint when locking, unlocking or trying a blocked action. The right-click menu always works on locked images.", "pin_lock_hint");
}

// Recording and conflict checks live on the shortcut pages; this has only entries, so there is one editor of each.
// The global pin hotkey: one switch per kind of clipboard content under a title card. With every
// switch off the hotkey pins nothing.
void build_hotkey_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    grp->addSettingCard(new SettingCard(FluentIcon::Pin, dialog->tr_text("Types to Pin"),
                                        dialog->tr_text("What this hotkey takes from the clipboard. When it holds both a picture and text, "
                                                        "such as copied spreadsheet cells, the picture is pinned."),
                                        grp));
    const std::tuple<const char *, const char *, const char *> kinds[] = {
        {"Image", "Screenshots, copied pictures and picture files. Animated GIF and WebP files play.", "pin_clipboard_image"},
        {"Text", "Copied text, formatted when Keep Text Formatting is on.", "pin_clipboard_text"},
        {"File", "Copied files and folders, shown with their icons, names and sizes.", "pin_clipboard_file"},
    };
    for (const auto &[title, content, key] : kinds) {
        auto *card = new SubSwitchSettingCard(dialog->tr_text(title), dialog->tr_text(content), grp);
        card->setChecked(dialog->config_manager->get_app_setting(key).toBool());
        dialog->behavior_controls.emplace_back(key, card);
        dialog->set_attr(QString(key) + "_toggle", card);
        grp->addSettingCard(card);
    }
}

// Explorer's right-click entry; the application makes it match once the choice is saved. The packaged
// build's entry is on Windows 11's first level, so its text leaves out "Show more options".
void build_explorer_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    const char *description = is_packaged() ? "Right-click files in File Explorer and choose \"Pin to Screen with jietuba\"."
                                            : "Right-click files in File Explorer and choose \"Pin to Screen with jietuba\". Windows 11 lists it under Show more options.";
    auto *card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Right-Click Menu"), dialog->tr_text(description), grp);
    choice_combo(dialog, card, "explorer_context_menu",
                 {{dialog->tr_text("Off"), QString("off")}, {dialog->tr_text("Images"), QString("images")}, {dialog->tr_text("Images and Text Files"), QString("images_text")}});
    grp->addSettingCard(card);
}

void build_shortcuts_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    const std::tuple<IconSource, const char *, const char *, bool> entries[] = {
        {FluentIcon::CommandPrompt, "Keyboard Shortcuts", "Copy, lock, thumbnail, toolbar and other keys for pinned images.", false},
        {ResourceManager::get_icon_path(QString::fromUtf8("鼠标线框.svg")), "Mouse Shortcuts", "Zoom, opacity, close and other mouse actions for pinned images.", true},
    };
    for (const auto &[icon, title, desc, mouse] : entries) {
        auto *card = new SettingCard(icon, dialog->tr_text(title), dialog->tr_text(desc), grp);
        auto *button = new PushButton(dialog->tr_text("Edit"), card->controlContainer);
        const bool is_mouse = mouse;
        QObject::connect(button, &QPushButton::clicked, dialog, [dialog, is_mouse] { dialog->show_pin_shortcuts(is_mouse); });
        card->addControl(button);
        grp->addSettingCard(card);
    }
}
}

const std::set<QString> PIN_BEHAVIOR_KEYS = {
    "pin_default_opacity", "pin_rounded_corners", "pin_auto_border", "pin_hover_buttons", "pin_click_through_opacity",
    "pin_zoom_step", "pin_fine_zoom_step", "pin_opacity_step", "pin_zoom_anchor", "pin_border_resize", "pin_auto_shrink",
    "pin_lock_block_move", "pin_lock_block_click_close", "pin_lock_block_key_close", "pin_lock_hint",
    "pin_clipboard_image", "pin_clipboard_text", "pin_clipboard_file", "pin_text_formatting", "pin_point_out_repeats", "pin_restore_on_start",
    "explorer_context_menu",
};

// Pin settings: behaviour, zoom and size, appearance, click-through, lock, the pin hotkey; shortcuts jump to the shortcut pages' pin tab.
PageBuild create_pin_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));
    const std::pair<const char *, void (*)(SettingsDialog *, SettingsCardGroup *)> sections[] = {
        {"General", build_behavior_section},
        {"Zoom and Size", build_zoom_section},
        {"Appearance", build_appearance_section},
        {"Mouse Click-Through", build_click_through_section},
        {"Lock", build_lock_section},
        {"Pin from Clipboard", build_hotkey_section},
        {"File Explorer", build_explorer_section},
        {"Shortcuts", build_shortcuts_section},
    };
    for (const auto &[title, build] : sections) {
        // Finder takes no entry from this program.
        if (ON_MAC && build == &build_explorer_section) continue;
        auto *group = new SettingsCardGroup(dialog->tr_text(title), view, "pin");
        build(dialog, group);
        layout->addWidget(group);
        co_await next_piece;
    }
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}

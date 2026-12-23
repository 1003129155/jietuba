#include "core/data_location.h"
#include "core/constants.h"
#include "app/permission_guide.h"
#include "core/elevation.h"
#include "core/package_identity.h"
#include "core/platform_utils.h"
#include "core/startup_task.h"
#include "core/updater_process.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "settings/data_folder.h"
#include "settings/settings_transfer.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/pages.h"
#include <QDesktopServices>
#include <QDir>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <functional>

namespace jietuba {
namespace {
QString documents_dir() { return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation); }

// Run as administrator, a child of autostart; hidden for accounts that cannot elevate. It can be
// changed without elevation too: applying goes through UAC (SettingsDialog::apply_startup).
void add_run_as_admin_card(SettingsDialog *dialog, SettingsCardGroup *group, SwitchSettingCard *autostart_card) {
    const QString state = elevation::elevation_state();
    if (state == elevation::STANDARD) return;
    QString description = dialog->tr_text("Lets screenshots capture administrator windows such as Task Manager. "
                                          "Launching it by hand also runs as administrator, without a UAC prompt.");
    if (state == elevation::CAN_ELEVATE)
        description += "\n" + dialog->tr_text("Changing it asks for administrator permission. Turning it on restarts the program as administrator.");
    auto *card = new SubSwitchSettingCard(dialog->tr_text("Run as Administrator"), description, group);
    card->setChecked(dialog->config_manager->get_run_as_admin());
    dialog->set_attr("run_as_admin_toggle", card);
    group->addSettingCard(card);
    QObject::connect(autostart_card, &SwitchSettingCard::checkedChanged, group, [group, card](bool checked) { group->setCardVisible(card, checked); });
    group->setCardVisible(card, autostart_card->isChecked());
}

// The Store build starts at sign-in through its startup task, whose state Windows keeps: the switch
// shows it, read again whenever the window is shown, and is off until Windows answers.
void attach_startup_task(SettingsDialog *dialog, SettingsCardGroup *group, SwitchSettingCard *card) {
    auto *task = new StartupTaskSwitch(card);
    dialog->startup_task = task;
    const char *description = ON_MAC ? "Start automatically when you log in to your Mac." : "Start automatically when you sign in to Windows.";
    card->setContent(dialog->tr_text(description));
    QObject::connect(task, &StartupTaskSwitch::state_changed, card, [dialog, group, card, description](startup_task::State state) {
        const bool on = startup_task::is_on(state);
        {
            const QSignalBlocker block(card);
            card->setChecked(on);
        }
        // Shown, not a change to save.
        dialog->update_snapshot("autostart_toggle", on);
        card->setEnabled(!startup_task::is_locked(state));
        const QString reason = startup_task::locked_reason(state);
        card->setContent(reason.isEmpty() ? dialog->tr_text(description) : reason);
        // The answer comes after the window is shown, and the group's height is fixed to its cards.
        group->refreshHeight();
    });
    const QPointer<StartupTaskSwitch> guard(task);
    dialog->add_external_refresh([guard] {
        if (guard) guard->refresh();
    });
}

void open_settings_folder(SettingsDialog *dialog) {
    // Opened from the event loop rather than inside the button's mouse release.
    const QString folder = QDir::toNativeSeparators(data_location().dir);
    QTimer::singleShot(0, dialog, [folder] { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); });
}

// Green mode moves the settings file at once; a failed move leaves the switch where it was.
SwitchSettingCard *add_green_mode_card(SettingsDialog *dialog, SettingsCardGroup *group, std::function<void()> moved) {
    const bool on = data_location().beside_program;
    const bool writable = on || data_folder::folder_writable(data_folder::green_mode_dir());
    QString description = dialog->tr_text("Keep the settings in the program's folder; copy the whole folder to take them along.");
    if (!writable) description += "\n" + dialog->tr_text("The program's folder cannot be written to.");
    auto *card = new SwitchSettingCard(FluentIcon::Application, dialog->tr_text("Green Mode"), description, group);
    card->setChecked(on);
    card->setEnabled(writable);
    QObject::connect(card, &SwitchSettingCard::checkedChanged, dialog, [dialog, card, moved](bool checked) {
        const QString error = data_folder::set_green_mode(*dialog->config_manager, checked);
        if (!error.isEmpty()) {
            const QSignalBlocker block(card);
            card->setChecked(!checked);
            show_warning_dialog(dialog, dialog->tr_text("Error"), dialog->tr_text("Could not move the settings file: %1").replace("%1", error));
            return;
        }
        moved();
    });
    group->addSettingCard(card);
    return card;
}

// Each permission the system asks for and where it stands, read again whenever the window comes forward.
SettingsCardGroup *build_permissions_group(SettingsDialog *dialog, QWidget *view) {
    using permissions::Kind;
    auto *group = new SettingsCardGroup(dialog->tr_text("Permissions"), view);
    const std::pair<Kind, FluentIcon> rows[] = {{Kind::ScreenRecording, FluentIcon::Camera}, {Kind::Accessibility, FluentIcon::Application}};
    for (const auto &[kind, icon] : rows) {
        const auto state = [dialog](bool allowed) { return allowed ? dialog->tr_text("Allowed") : dialog->tr_text("Not allowed"); };
        auto *card = new SettingCard(icon, permission_name(kind), state(permissions::allowed(kind)), group);
        auto *button = new PushButton(dialog->tr_text("Open Settings"), card->controlContainer);
        QObject::connect(button, &QPushButton::clicked, dialog, [kind] { request_permission(kind); });
        card->addControl(button);
        group->addSettingCard(card);
        dialog->add_external_refresh([kind] { return permissions::allowed(kind); }, [card, state](bool allowed) { card->setContent(state(allowed)); });
    }
    return group;
}

void import_settings_from_file(SettingsDialog *dialog) {
    const QString title = dialog->tr_text("Import Settings");
    const QString path = get_open_file_name(dialog, title, documents_dir(), dialog->tr_text("Settings File (*.ini *.json)")).first;
    if (path.isEmpty()) return;
    QVariantMap values;
    try {
        values = settings_transfer::read_settings_file(path);
    } catch (const settings_transfer::SettingsFileError &) {
        show_error_dialog(dialog, title, dialog->tr_text("This file is not a Jietuba settings file, or it is damaged."));
        return;
    }
    dialog->load_imported_settings(values);
    show_info_dialog(dialog, title, dialog->tr_text("Settings imported."));
}
}

PageBuild create_misc_page(SettingsDialog *dialog) {
    auto *config = dialog->config_manager;
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

    // ════ Startup ════
    auto *grp_startup = new SettingsCardGroup(dialog->tr_text("Startup"), view);
    auto *autostart_card = new SwitchSettingCard(FluentIcon::PowerButton, dialog->tr_text(ON_MAC ? "Open at Login" : "Launch on Startup"), dialog->tr_text("Register in Windows startup via registry."), grp_startup);
    dialog->set_attr("autostart_toggle", autostart_card);
    grp_startup->addSettingCard(autostart_card);
    if (startup_task::in_use()) {
        attach_startup_task(dialog, grp_startup, autostart_card);
    } else {
        autostart_card->setChecked(config->get_autostart_enabled());
        // Task Manager's switch is the user's choice in Windows; the card tells about it rather than undoing it.
        dialog->add_external_refresh([] { return autostart_disabled_by_system(); }, [dialog, grp_startup, autostart_card](bool disabled) {
            autostart_card->setContent(disabled
                                           ? dialog->tr_text("Turned off in Task Manager's Startup apps, so Windows will not start it at sign-in. Turn it back on there.")
                                           : dialog->tr_text("Register in Windows startup via registry."));
            // Answered after the window is shown, like the Store build's state.
            grp_startup->refreshHeight();
        });
    }
    if (!ON_MAC) add_run_as_admin_card(dialog, grp_startup, autostart_card);
    auto *show_card = new SwitchSettingCard(FluentIcon::Application, dialog->tr_text("Show Main Window on Startup"), dialog->tr_text("If off, starts in background."), grp_startup);
    show_card->setChecked(config->get_show_main_window());
    dialog->set_attr("show_main_window_toggle", show_card);
    grp_startup->addSettingCard(show_card);
    layout->addWidget(grp_startup);
    co_await next_piece;

    if (ON_MAC) {
        layout->addWidget(build_permissions_group(dialog, view));
        co_await next_piece;
    }

    // ════ Updates ════ Builds that cannot replace their own program (the Store's, those without the
    // helper) have none.
    if (updater_bundled()) {
        auto *grp_update = new SettingsCardGroup(dialog->tr_text("Updates"), view);
#ifdef Q_OS_MACOS
        const QString what = dialog->tr_text("Checks for new versions in the background and tells you when one is available.");
#else
        const QString what = dialog->tr_text("Downloads new versions in the background and installs them the next time the program starts.");
#endif
        auto *update_card = new SwitchSettingCard(FluentIcon::Sync, dialog->tr_text("Automatic Updates"), what, grp_update);
        update_card->setChecked(config->get_auto_update());
        dialog->set_attr("auto_update_toggle", update_card);
        grp_update->addSettingCard(update_card);
        layout->addWidget(grp_update);
        co_await next_piece;
    }

    // ════ Settings backup ════
    auto *grp_backup = new SettingsCardGroup(dialog->tr_text("Backup"), view);
    // The settings file itself is the backup, so there is no export.
    const auto file_text = [dialog] {
        return QDir::toNativeSeparators(data_location().settings_file()) + "\n" +
               dialog->tr_text("Copy this file to back up your settings or use them on another computer.");
    };
    auto *file_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Settings File"), file_text(), grp_backup);
    // Beside the program would be inside the application bundle.
    if (!ON_MAC)
        dialog->set_attr("green_mode_toggle", add_green_mode_card(dialog, grp_backup, [file_card, file_text] { file_card->setContent(file_text()); }));
    auto *open_button = new PushButton(dialog->tr_text("Open"), file_card->controlContainer);
    QObject::connect(open_button, &QPushButton::clicked, dialog, [dialog] { open_settings_folder(dialog); });
    dialog->set_attr("open_settings_folder_button", open_button);
    file_card->addControl(open_button);
    grp_backup->addSettingCard(file_card);
    auto *import_card = new SettingCard(FluentIcon::Download, dialog->tr_text("Import Settings"),
                                        dialog->tr_text("Load settings from another settings.ini or a file exported by an earlier version. Folder locations stay unchanged."),
                                        grp_backup);
    auto *import_button = new PushButton(dialog->tr_text("Import"), import_card->controlContainer);
    QObject::connect(import_button, &QPushButton::clicked, dialog, [dialog] { import_settings_from_file(dialog); });
    dialog->set_attr("import_settings_button", import_button);
    import_card->addControl(import_button);
    grp_backup->addSettingCard(import_card);
    layout->addWidget(grp_backup);
    co_await next_piece;

    // ════ Confirmations ════
    auto *grp_confirm = new SettingsCardGroup(dialog->tr_text("Confirmations"), view);
    auto *ask_card = new SettingCard(FluentIcon::Message, dialog->tr_text("Restore Confirmations"),
                                     dialog->tr_text("Ask again wherever \"Don't ask again\" was ticked."), grp_confirm);
    auto *ask_button = new PushButton(dialog->tr_text("Restore"), ask_card->controlContainer);
    const auto show_state = [ask_button] { ask_button->setEnabled(has_remembered_answers()); };
    QObject::connect(ask_button, &QPushButton::clicked, dialog, [show_state] {
        forget_remembered_answers();
        show_state();
    });
    dialog->set_attr("restore_confirmations_button", ask_button);
    ask_card->addControl(ask_button);
    grp_confirm->addSettingCard(ask_card);
    layout->addWidget(grp_confirm);
    // Answers are given in other windows while this one is hidden.
    dialog->add_external_refresh(show_state);
    co_await next_piece;

    layout->addWidget(page_hint(view, dialog->tr_text(ON_MAC ? "💡 Hint: Even with background startup, you can operate from the menu bar."
                                                            : "💡 Hint: Even with background startup, you can operate from system tray.")));
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}

#include "core/constants.h"
#include "core/data_location.h"
#include "core/file_names.h"
#include "core/save.h"
#include "app/settings_ui/file_name_card.h"
#include "settings/data_folder.h"
#include "core/elevation.h"
#include "core/i18n.h"
#include "core/package_identity.h"
#include "core/platform_utils.h"
#include "core/resource_manager.h"
#include "core/startup_task.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "settings/settings_transfer.h"
#include "settings/tool_settings.h"
#include "translation/speech_service.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/updater_process.h"
#include "ui/color_picker_dialog.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/fold_box.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/navigation.h"
#include "ui/fluent_lite/segmented.h"
#include "ui/fluent_lite/titlebar.h"
#include "ui/fluent_lite/fluent_lite.h"
#include "ui/hotkey_edit.h"
#include "ui/inapp_key_edit.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/global_hotkeys.h"
#include "app/settings_ui/mouse_binding_editor.h"
#include "app/settings_ui/page_outline.h"
#include "ui/settings_components.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/search.h"
#include "app/settings_ui/color_format_dialog.h"
#include "app/settings_ui/excluded_programs_dialog.h"
#include "app/settings_ui/ppocr_model_dialog.h"
#include "app/settings_ui/special_paste_dialog.h"
#include "app/settings_ui/upload_target_dialog.h"
#include "ui/toolbar_layout_dialog.h"
#include "app/settings_ui/tray_menu_editor.h"
#include "ui/tray_layout.h"
#include "app/tray_menu.h"
#include "upload/s3_target.h"
#include "ui/toolbar_layout.h"
#include "app/welcome/demo_paint.h"
#include "app/welcome/pages.h"
#include "app/welcome/wizard.h"
#include "stepped_animation_clock.h"
#include <QApplication>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QFileDialog>
#include <QMenu>
#include <QSignalSpy>
#include <QTimer>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QStandardItemModel>
#include <QElapsedTimer>
#include <QFile>
#include <QGridLayout>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QPaintEvent>
#include <QSet>
#include <QSettings>
#include <QSemaphore>
#include <QStackedWidget>
#include <QStyleOptionButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QToolButton>
#include <QToolTip>
#include <QTest>
#include <algorithm>
#include <array>
#include <atomic>
#include <optional>

using namespace jietuba;

namespace {
// Answers the next modal question: yes clicks its Yes / OK button, no rejects it. Gives up
// after two seconds, so a question that never comes cannot catch a later one.
// asked_over, if given, gets the window the question was asked over.
void answer_next(bool yes, QWidget **asked_over = nullptr) {
    auto *timer = new QTimer;
    QElapsedTimer waited;
    waited.start();
    QObject::connect(timer, &QTimer::timeout, [timer, yes, waited, asked_over] {
        auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!modal && waited.elapsed() < 2000) return;
        timer->stop();
        timer->deleteLater();
        if (!modal) return;
        if (asked_over) *asked_over = modal->parentWidget();
        if (!yes) {
            modal->reject();
            return;
        }
        for (auto *box : modal->findChildren<jietuba::DialogButtonRow *>())
            for (auto *button : box->buttons())
                if (box->buttonRole(button) == QDialogButtonBox::YesRole || box->buttonRole(button) == QDialogButtonBox::AcceptRole) {
                    button->click();
                    return;
                }
        modal->accept();
    });
    timer->start(20);
}

// Runs act on the upload target dialog once it opens; the dialog is closed afterwards if act left it open.
void drive_upload_dialog(std::function<void(UploadTargetDialog *)> act) {
    auto *timer = new QTimer;
    QElapsedTimer waited;
    waited.start();
    QObject::connect(timer, &QTimer::timeout, [timer, act, waited] {
        auto *dialog = qobject_cast<UploadTargetDialog *>(QApplication::activeModalWidget());
        if (!dialog && waited.elapsed() < 3000) return;
        timer->stop();
        timer->deleteLater();
        if (!dialog) return;
        act(dialog);
        if (dialog->isVisible()) dialog->reject();
    });
    timer->start(20);
}

void fill_upload_target(UploadTargetDialog *dialog, const QString &name, const QString &bucket) {
    dialog->name_edit->setText(name);
    dialog->bucket_edit->setText(bucket);
    dialog->access_key_edit->setText("AKID");
    dialog->secret_edit->setText("secret");
}

// Clicks "Reset This Page" and confirms its question.
void reset_page(QWidget &dialog) {
    for (auto *button : dialog.findChildren<QPushButton *>())
        if (button->text() == settings_tr("Reset This Page")) {
            answer_next(true);
            button->click();
            return;
        }
    QFAIL("no reset button");
}

// Answers the next folder dialog: with folder, or by cancelling it when folder is empty. Never left waiting for a
// person, and nothing of it outlives the dialog, which would answer one opened later.
void answer_folder_dialog(QObject *owner, const QString &folder) {
    auto *timer = new QTimer(owner);
    QObject::connect(timer, &QTimer::timeout, timer, [timer, folder] {
        auto *picker = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!picker || !picker->isVisible()) return;
        timer->stop();
        QObject::connect(picker, &QDialog::finished, timer, &QObject::deleteLater);
        QTimer::singleShot(10000, timer, [picker = QPointer<QFileDialog>(picker)] { if (picker) picker->reject(); });
        if (folder.isEmpty()) {
            picker->reject();
            return;
        }
        picker->setDirectory(folder);
        if (auto *name = picker->findChild<QLineEdit *>("fileNameEdit")) name->clear();
        static_cast<QDialog *>(picker)->accept();
    });
    timer->start(50);
}

// The search outline laid over target, if any.
QWidget *flash_over(QWidget *target) {
    for (auto *flash : target->parentWidget()->findChildren<QWidget *>("SettingsSearchFlash", Qt::FindDirectChildrenOnly))
        if (flash->geometry().contains(target->geometry())) return flash;
    return nullptr;
}

std::vector<HotkeyEdit *> slots_of(SettingsDialog &dialog, const QString &first_attr) {
    std::vector<HotkeyEdit *> edits;
    for (const auto &attr : global_hotkey_edit_attrs(first_attr)) edits.push_back(dialog.attr<HotkeyEdit>(attr));
    return edits;
}

QStringList texts_of(const std::vector<HotkeyEdit *> &edits) {
    QStringList texts;
    for (auto *edit : edits) texts.append(edit ? edit->text() : QString("<missing>"));
    return texts;
}

// A key pressed while the hotkey editor records.
void press_key(HotkeyEdit *edit, int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers);
    QApplication::sendEvent(edit->edit, &event);
}

constexpr Qt::KeyboardModifiers CTRL_ALT_SHIFT = Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier;

// The function's hotkey dialog, opened from its row's edit button; activate makes it the active window.
GlobalHotkeysDialog *open_hotkeys_dialog(SettingsDialog &dialog, const QString &function, bool activate = true) {
    dialog.attr<QToolButton>(function + "_hotkey_button")->click();
    auto *window = dialog.findChild<GlobalHotkeysDialog *>();
    if (!window || !activate) return window;
    window->activateWindow();
    return QTest::qWaitForWindowActive(window) ? window : nullptr;
}
}

// Records the URLs the dialog asks the desktop to open.
// The groups a page lists in its outline: visible card groups and section cards, top to bottom.
void collect_page_groups(QWidget *root, std::vector<QWidget *> &out) {
    for (auto *child : root->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
        if (child->isHidden() && child->testAttribute(Qt::WA_WState_ExplicitShowHide)) continue;
        if (qobject_cast<SettingCardGroup *>(child) || qobject_cast<SectionCard *>(child)) out.push_back(child);
        else collect_page_groups(child, out);
    }
}

std::vector<QWidget *> page_groups(QScrollArea *scroll) {
    std::vector<QWidget *> groups;
    collect_page_groups(scroll->widget(), groups);
    std::stable_sort(groups.begin(), groups.end(), [scroll](QWidget *a, QWidget *b) {
        return a->mapTo(scroll->widget(), QPoint()).y() < b->mapTo(scroll->widget(), QPoint()).y();
    });
    return groups;
}

QString group_title_of(QWidget *group) {
    if (auto *card_group = qobject_cast<SettingCardGroup *>(group)) return card_group->titleLabel->text();
    return qobject_cast<SectionCard *>(group)->titleLabel->text();
}

int group_top_of(QScrollArea *scroll, QWidget *group) { return group->mapTo(scroll->widget(), QPoint()).y(); }

// The card group of the dialog's pages with this title, or null.
SettingCardGroup *group_titled(QWidget &dialog, const QString &title) {
    for (auto *group : dialog.findChildren<SettingCardGroup *>())
        if (group->titleLabel->text() == title) return group;
    return nullptr;
}

// A startup task as Windows keeps it: the program turns Disabled and Enabled into each other, and
// the user's and a policy's states stay. The Store build is assumed while it lives.
struct FakeStartupTask {
    using State = startup_task::State;
    std::atomic<State> state;
    std::atomic<int> enables{0}, disables{0};
    explicit FakeStartupTask(State initial) : state(initial) {
        set_packaged_for_test(true);
        startup_task::set_backend_for_test(startup_task::Backend{[this] { return state.load(); },
                                                                 [this] {
                                                                     ++enables;
                                                                     State from = State::Disabled;
                                                                     state.compare_exchange_strong(from, State::Enabled);
                                                                     return state.load();
                                                                 },
                                                                 [this] {
                                                                     ++disables;
                                                                     State from = State::Enabled;
                                                                     state.compare_exchange_strong(from, State::Disabled);
                                                                     return state.load();
                                                                 }});
    }
    ~FakeStartupTask() {
        startup_task::set_backend_for_test(std::nullopt);
        set_packaged_for_test(std::nullopt);
    }
    int changes() const { return enables + disables; }
};

// The Store build's autostart switch on the finish page: the first one.
WelcomeToggleSwitch *finish_autostart_switch(FinishPage &page) { return page.findChildren<WelcomeToggleSwitch *>().value(0); }

class UrlCatcher : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void open(const QUrl &url) { urls << url; }
};

// Values that differ by platform: a shortcut the system keeps, a free function key and the screenshot default.
#ifdef Q_OS_MACOS
constexpr const char *RESERVED_HOTKEY = "ctrl+shift+3";
constexpr const char *FUNCTION_HOTKEY = "f5";
constexpr const char *SCREENSHOT_DEFAULT = "alt+win+1";
#else
constexpr const char *RESERVED_HOTKEY = "win+l";
constexpr const char *FUNCTION_HOTKEY = "f11";
constexpr const char *SCREENSHOT_DEFAULT = "ctrl+1";
#endif

class SettingsWindowTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        // The settings singleton reads a throwaway file, never the registry. It binds once per
        // process, so a repeated run (check.ps1 -Mode Leak) keeps the first file.
        if (!settings_) settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        QCOMPARE(&config_->settings(), settings_);
        // Applying checks global hotkeys against the system, where another program may hold
        // the defaults (Ctrl+1, Ctrl+2); a rarely used one keeps these tests independent of it.
        config_->set_hotkey("ctrl+alt+shift+f10");
        config_->set_clipboard_hotkey("");
    }

    void externalRefreshOutlivesAClosedWindowWithoutDeliveringToIt() {
        struct QueryState {
            QSemaphore started, release;
            std::atomic_bool finished{false};
        };
        auto state = std::make_shared<QueryState>();
        const auto unblock = qScopeGuard([state] { state->release.release(); });
        bool applied = false;
        auto dialog = std::make_unique<SettingsDialog>(config_, config_->get_hotkey());
        dialog->add_external_refresh([state] {
            state->started.release();
            state->release.acquire();
            state->finished = true;
            return true;
        }, [&](bool) { applied = true; });
        QTRY_VERIFY(state->started.available() > 0);
        dialog.reset();
        state->release.release();
        QTRY_VERIFY(state->finished.load());
        QCoreApplication::processEvents();
        QVERIFY(!applied);
    }

    void externalRefreshCanRetryAfterAQueryFailure() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        auto calls = std::make_shared<std::atomic_int>(0);
        int result = 0;
        const auto refresh = dialog.add_external_refresh([calls] {
            if (++*calls == 1) throw std::runtime_error("query unavailable");
            return 42;
        }, [&](int value) { result = value; });
        QTRY_COMPARE(calls->load(), 1);
        QTest::qWait(30);
        QCOMPARE(result, 0);
        refresh();
        QTRY_COMPARE(result, 42);
    }

    // Whether the cards fit at this width is settings_window_desktop's check.
    void minimumWidthFollowsTheWindowScale() {
        auto &scale = get_dialog_scale();
        const int before = scale.percent(), panel_before = get_ui_scale().percent();
        const auto restore = qScopeGuard([&] {
            scale.set_percent(before);
            get_ui_scale().set_percent(panel_before);
        });
        // 561 outside the card and for its title, 348 for the rest of the widest row; at 150% each part is
        // rounded half to even.
        for (const auto &[percent, expected] : {std::pair{100, 909}, std::pair{150, 1364}, std::pair{200, 1818}}) {
            scale.set_percent(percent);
            get_ui_scale().set_percent(100);
            SettingsDialog dialog(config_, config_->get_hotkey());
            dialog.fit_to_available({2560, 1392});
            QCOMPARE(dialog.minimumWidth(), expected);
            dialog.resize(400, dialog.height());
            QCOMPARE(dialog.width(), expected);
            get_ui_scale().set_percent(150);
            dialog.fit_to_available({2560, 1392});
            QCOMPARE(dialog.minimumWidth(), expected);
        }

        // A narrower screen gets its whole width; a wider one brings the minimum back.
        scale.set_percent(150);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.fit_to_available({1280, 672});
        QCOMPARE(dialog.minimumWidth(), 1280);
        QCOMPARE(dialog.width(), 1280);
        dialog.fit_to_available({2560, 1392});
        QCOMPARE(dialog.minimumWidth(), 1364);
        QCOMPARE(dialog.width(), 1575);
    }

    // Only a dialog with no part on any screen is moved back; its corner alone does not decide.
    void aDialogOffEveryScreenIsCentredAgain() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.fit_to_screen();
        const QPoint partly(-200, -100);
        dialog.move(partly);
        dialog.fit_to_screen();
        QCOMPARE(dialog.pos(), partly);
        dialog.move(-20000, -20000);
        dialog.fit_to_screen();
        const auto *screen = QGuiApplication::screenAt(QCursor::pos());
        if (!screen) screen = QGuiApplication::primaryScreen();
        QVERIFY(screen->availableGeometry().contains(dialog.frameGeometry().center()));
    }

    // There is no Apply: an edit is saved once edits pause, and only what changed is written.
    void editsAreSavedOnceTheyPause() {
        config_->set_screenshot_save_enabled(false);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(1, "capture");
        dialog.on_nav_changed(14, "saving");
        for (auto *button : dialog.findChildren<QPushButton *>()) QVERIFY(button->text() != QLatin1String("Apply"));
        auto *toggle = dialog.attr<SwitchSettingCard>("save_toggle");
        auto *grid = dialog.attr<SwitchSettingCard>("magnifier_grid_toggle");
        QVERIFY(toggle && grid);
        QVERIFY(!toggle->isChecked());
        QSignalSpy saved(&dialog, &SettingsDialog::settings_applied);
        toggle->setChecked(true);
        QVERIFY(dialog.has_unsaved_changes());
        QVERIFY(!config_->get_screenshot_save_enabled());
        QTRY_VERIFY(config_->get_screenshot_save_enabled());
        QCOMPARE(saved.size(), 1);
        QCOMPARE(dialog.saved_keys(), QSet<QString>{"save_toggle"});
        QVERIFY(!dialog.hotkeys_saved());
        QVERIFY(!dialog.has_unsaved_changes());

        // A run of edits is one save.
        toggle->setChecked(false);
        toggle->setChecked(true);
        toggle->setChecked(false);
        QTRY_COMPARE(saved.size(), 2);
        QVERIFY(!config_->get_screenshot_save_enabled());

        // A setting changed elsewhere while the window is open survives saves of other controls.
        const bool grid_shown = grid->isChecked();
        config_->set_app_setting("magnifier_grid", !grid_shown);
        toggle->setChecked(true);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_app_setting("magnifier_grid").toBool(), !grid_shown);
        config_->set_app_setting("magnifier_grid", grid_shown);

        // Hiding saves what is still waiting.
        toggle->setChecked(false);
        dialog.hide();
        QVERIFY(!config_->get_screenshot_save_enabled());
        QCOMPARE(saved.size(), 4);
    }

    // Run as administrator sits under autostart and hides with it. Without elevation it is the same
    // plain switch: applying goes through UAC, and turning it on hands off to the elevated instance.
    void runAsAdminCardFollowsElevation() {
        if (ON_MAC) QSKIP("no elevated start");
        const auto restore = qScopeGuard([this] {
            elevation::set_environment_for_test(std::nullopt, std::nullopt, std::nullopt);
            elevation::set_schtasks_runner_for_test({});
            config_->set_app_setting("run_as_admin", false);
            config_->set_app_setting("autostart_enabled", true);
        });
        elevation::set_environment_for_test(std::nullopt, elevation::STANDARD, std::nullopt);
        {
            SettingsDialog dialog(config_, config_->get_hotkey());
            dialog.build_all_pages();
            QVERIFY(!dialog.has_attr("run_as_admin_toggle"));
        }
        QStringList calls;
        elevation::set_schtasks_runner_for_test([&calls](const QStringList &args) {
            calls << args.value(0);
            return std::pair<int, QByteArray>{0, {}};
        });
        elevation::set_environment_for_test(std::nullopt, elevation::ELEVATED, std::nullopt);
        config_->set_app_setting("autostart_enabled", false);
        {
            SettingsDialog dialog(config_, config_->get_hotkey());
            dialog.build_all_pages();
            auto *card = dialog.attr<SwitchSettingCard>("run_as_admin_toggle");
            QVERIFY(card);
            QVERIFY(card->isHidden());
            dialog.attr<SwitchSettingCard>("autostart_toggle")->setChecked(true);
            QVERIFY(!card->isHidden());
            QVERIFY(card->switchButton->isVisibleTo(card));
            card->setChecked(true);
            QVERIFY(dialog.apply_settings());
            QCOMPARE(calls, QStringList{"/Create"});
            QVERIFY(config_->get_app_setting("run_as_admin").toBool());
        }
        elevation::set_environment_for_test(std::nullopt, elevation::CAN_ELEVATE, std::nullopt);
        config_->set_app_setting("run_as_admin", false);
        calls.clear();
        QStringList elevated_calls;
        elevation::set_elevated_schtasks_runner_for_test([&elevated_calls](const QStringList &args) {
            elevated_calls << args.value(0);
            return std::pair<int, QByteArray>{0, {}};
        });
        const auto restore_elevated = qScopeGuard([] { elevation::set_elevated_schtasks_runner_for_test({}); });
        {
            SettingsDialog dialog(config_, config_->get_hotkey());
            dialog.build_all_pages();
            auto *card = dialog.attr<SwitchSettingCard>("run_as_admin_toggle");
            QVERIFY(card);
            QVERIFY(card->switchButton->isEnabled());
            QVERIFY(dialog.attr_widget("autostart_toggle")->isEnabled());
            QVERIFY(card->contentLabel->text().contains("administrator permission"));
            QSignalSpy handed_off(&dialog, &SettingsDialog::admin_mode_enabled);
            card->setChecked(true);
            QVERIFY(dialog.apply_settings());
            QCOMPARE(elevated_calls, QStringList{"/Create"});
            QVERIFY(config_->get_app_setting("run_as_admin").toBool());
            // Emitted after the save has finished.
            QCOMPARE(handed_off.count(), 0);
            QTRY_COMPARE(handed_off.count(), 1);
        }
    }

    // Turning the Store build's switch on and off changes the startup task, not the settings file;
    // Reset This Page turns the task on like the other defaults.
    void storeAutostartCardChangesTheStartupTask() {
        using State = startup_task::State;
        const bool show_main = config_->get_show_main_window();
        const auto restore = qScopeGuard([this, show_main] {
            config_->set_autostart_enabled(true);
            config_->set_show_main_window(show_main);
        });
        config_->set_autostart_enabled(false);
        FakeStartupTask fake(State::Disabled);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.on_nav_changed(6, "other");
        auto *card = dialog.attr<SwitchSettingCard>("autostart_toggle");
        QTRY_VERIFY(dialog.startup_task->state());
        card->setChecked(true);
        QVERIFY(dialog.apply_settings());
        QTRY_COMPARE(dialog.startup_task->state(), std::optional(State::Enabled));
        QCOMPARE(fake.enables.load(), 1);
        QVERIFY(card->isChecked());
        card->setChecked(false);
        QVERIFY(dialog.apply_settings());
        QTRY_COMPARE(dialog.startup_task->state(), std::optional(State::Disabled));
        QCOMPARE(fake.disables.load(), 1);
        QVERIFY(!card->isChecked());
        QVERIFY(!config_->get_autostart_enabled());
        reset_page(dialog);
        QTRY_COMPARE(dialog.startup_task->state(), std::optional(State::Enabled));
        QVERIFY(card->isChecked());
        QVERIFY(dialog.apply_settings());
        QCOMPARE(fake.changes(), 3);
    }

    // Turned off in Windows while the window was away: shown off and locked with where to turn it
    // back on, which Reset This Page leaves to the user; turned back on there, it can be used again.
    void storeAutostartCardFollowsWhatTheUserChoseInWindows() {
        using State = startup_task::State;
        const bool show_main = config_->get_show_main_window();
        const auto restore = qScopeGuard([this, show_main] { config_->set_show_main_window(show_main); });
        FakeStartupTask fake(State::Enabled);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.on_nav_changed(6, "other");
        auto *card = dialog.attr<SwitchSettingCard>("autostart_toggle");
        QTRY_VERIFY(card->isChecked());
        fake.state = State::DisabledByUser;
        dialog.refresh_external_state();
        QTRY_VERIFY(!card->isChecked());
        QVERIFY(!card->isEnabled());
        QCOMPARE(card->contentLabel->text(), startup_task::locked_reason(State::DisabledByUser));
        reset_page(dialog);
        QVERIFY(!card->isChecked());
        QVERIFY(dialog.apply_settings());
        QTest::qWait(50);
        QCOMPARE(fake.changes(), 0);
        fake.state = State::Enabled;
        dialog.refresh_external_state();
        QTRY_VERIFY(card->isChecked());
        QVERIFY(card->isEnabled());
        QVERIFY(card->contentLabel->text().isEmpty());
        QCOMPARE(fake.changes(), 0);
    }

    // Task Manager's switch shows on the other builds' card, read again when the window comes back.
    void portableAutostartCardTellsWhenTaskManagerTurnedItOff() {
        if (ON_MAC) QSKIP("the system keeps the startup state there");
        set_packaged_for_test(false);
        set_autostart_disabled_by_system_for_test(true);
        const auto restore = qScopeGuard([] {
            set_autostart_disabled_by_system_for_test(std::nullopt);
            set_packaged_for_test(std::nullopt);
        });
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        auto *card = dialog.attr<SwitchSettingCard>("autostart_toggle");
        QVERIFY(card);
        const QString off = dialog.tr_text("Turned off in Task Manager's Startup apps, so Windows will not start it at sign-in. Turn it back on there.");
        QTRY_COMPARE(card->contentLabel->text(), off);
        QVERIFY(card->isEnabled());
        set_autostart_disabled_by_system_for_test(false);
        dialog.refresh_external_state();
        QTRY_VERIFY(card->contentLabel->text().isEmpty());
    }

    // The OCR list holds what can be chosen: Auto, the installed models in catalog order with ones
    // added by hand last, then the download entry. A chosen model that is gone stays listed,
    // disabled; engine and model are saved together.
    void ocrListOffersInstalledModelsAndKeepsAMissingChoice() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        const QDir root(models.path());
        const auto write = [&root](const QString &name, const QByteArray &data = "x") {
            QDir().mkpath(QFileInfo(root.filePath(name)).path());
            QFile file(root.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        const auto manifest = [](const QString &name, const QString &catalog_id) {
            QJsonObject object{{"name", name}, {"det", "det.onnx"}, {"rec", "rec.onnx"}};
            if (!catalog_id.isEmpty()) object["catalog_id"] = catalog_id;
            return QJsonDocument(object).toJson();
        };
        QVERIFY(write("PP-OCRv6_det_small.onnx") && write("PP-OCRv6_rec_small.onnx"));
        for (const auto &[id, name, catalog_id] : {std::tuple<QString, QString, QString>{"local", "local", ""}, {"ppocr-v5-korean", "PP-OCRv5 Korean", "ppocr-v5-korean"}})
            QVERIFY(write(id + "/det.onnx") && write(id + "/rec.onnx") && write(id + "/model.json", manifest(name, catalog_id)));
        const QString runtime = QDir(QCoreApplication::applicationDirPath()).filePath("models/onnxruntime.dll");
        const bool runtime_ready = QFile::copy(runtime, root.filePath("onnxruntime.dll")) && ppocr_runtime_supported(root.filePath("onnxruntime.dll"));
        ppocr_models::set_models_root_for_test(root.path());
        set_oneocr_available_for_test(false);
        config_->set_ocr_engine("ppocr_rust");
        config_->set_ppocr_model("ppocr-v5-korean");
        const auto restore = qScopeGuard([this] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
            config_->set_ocr_engine("auto");
            config_->set_ppocr_model("");
            set_ppocr_model("");
            set_ocr_engine("auto");
        });

        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(1, "capture");
        auto *combo = dialog.attr<QComboBox>("ocr_engine_combo");
        QVERIFY(combo);
        QTRY_VERIFY(combo->property("queried").toBool());
        auto *items = qobject_cast<QStandardItemModel *>(combo->model());
        QStringList catalog_order;
        for (const auto &value : ppocr_models::catalog().value("models").toArray()) catalog_order << value.toObject().value("id").toString();
        QStringList expected_models{"ppocr_rust:", "ppocr_rust:ppocr-v5-korean"};
        if (catalog_order.indexOf("ppocr-v5-korean") < catalog_order.indexOf("ppocr-v6-small")) expected_models.swapItemsAt(0, 1);
        QStringList data;
        for (int i = 0; i < combo->count(); ++i) data << combo->itemData(i).toString();
        QCOMPARE(data, (QStringList{"auto"} + expected_models + QStringList{"ppocr_rust:local", "", "manage_models"}));
        QCOMPARE(combo->itemText(combo->findData("ppocr_rust:")), QString("PP-OCRv6 small"));
        QCOMPARE(combo->itemText(combo->count() - 1), settings_tr("Download more models..."));
        for (const auto &model : expected_models) QCOMPARE(items->item(combo->findData(model))->isEnabled(), runtime_ready);
        QCOMPARE(items->item(0)->isEnabled(), runtime_ready);
        QCOMPARE(combo->currentData().toString(), QString("ppocr_rust:ppocr-v5-korean"));

        QVERIFY(write("new/det.onnx") && write("new/rec.onnx") && write("new/model.json", manifest("new", "")));
        emit model_downloads()->models_changed();
        QTRY_VERIFY(combo->findData("ppocr_rust:new") >= 0);
        QCOMPARE(combo->currentData().toString(), QString("ppocr_rust:ppocr-v5-korean"));

        combo->setCurrentIndex(combo->findData("ppocr_rust:local"));
        emit combo->activated(combo->currentIndex());
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_ocr_engine(), QString("ppocr_rust"));
        QCOMPARE(config_->get_ppocr_model(), QString("local"));
        // "Download more models..." is current while the model manager is open; a save then keeps the chosen model.
        combo->setCurrentIndex(combo->findData("manage_models"));
        dialog.apply_settings();
        QCOMPARE(config_->get_ocr_engine(), QString("ppocr_rust"));
        QCOMPARE(config_->get_ppocr_model(), QString("local"));
        combo->setCurrentIndex(combo->findData("ppocr_rust:local"));

        QVERIFY(QDir(root.filePath("local")).removeRecursively());
        emit model_downloads()->models_changed();
        QTRY_COMPARE(combo->currentText(), settings_tr("%1 (not installed)").replace("%1", "local"));
        QCOMPARE(combo->currentData().toString(), QString("ppocr_rust:local"));
        QCOMPARE(combo->currentText(), settings_tr("%1 (not installed)").replace("%1", "local"));
        QVERIFY(!items->item(combo->currentIndex())->isEnabled());
        QCOMPARE(ocr_choice("ppocr_rust:local"), (std::pair<QString, std::optional<QString>>{"ppocr_rust", QString("local")}));
        QCOMPARE(ocr_choice("oneocr"), (std::pair<QString, std::optional<QString>>{"oneocr", std::nullopt}));

        reset_page(dialog);
        QCOMPARE(combo->currentData().toString(), QString("auto"));
    }

    // Each page resets its own settings only.
    void resettingTheScreenshotPageKeepsWhereFilesGo() {
        const QString folder = config_->get_screenshot_save_path();
        const auto restore = qScopeGuard([this, folder] {
            config_->set_screenshot_save_path(folder);
            config_->set_screenshot_format("PNG");
        });
        config_->set_screenshot_save_path(dir_.filePath("kept"));
        config_->set_screenshot_format("JPG");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.on_nav_changed(1, "capture");
        reset_page(dialog);
        QCOMPARE(QDir::fromNativeSeparators(config_->get_screenshot_save_path()), dir_.filePath("kept"));
        QCOMPARE(config_->get_screenshot_format(), QString("JPG"));
        dialog.on_nav_changed(14, "saving");
        reset_page(dialog);
        QCOMPARE(config_->get_screenshot_save_path(), config_->app_defaults().value("screenshot_save_path").toString());
        QCOMPARE(config_->get_screenshot_format(), QString("PNG"));
    }

    void trayDirectCopyActionsFollowTheOpenSettingsPage() {
        const auto restore = qScopeGuard([this, ocr = config_->get_ocr_copy_directly_enabled(), code = config_->get_barcode_copy_single_enabled()] {
            config_->set_ocr_copy_directly_enabled(ocr);
            config_->set_barcode_copy_single_enabled(code);
        });
        config_->set_ocr_copy_directly_enabled(false);
        config_->set_barcode_copy_single_enabled(true);
        CustomTrayMenu menu;
        menu.add_direct_copy_switch(config_, "ocr_copy_directly", tray_layout::WHEN_ON);
        menu.add_direct_copy_switch(config_, "barcode_copy_directly", tray_layout::WHEN_ON);
        QCOMPARE(menu.actions().size(), 2);
        auto *ocr = menu.actions().first();
        auto *code = menu.actions().last();
        QCOMPARE(ocr->text(), settings_tr("Copy Text or Formula Results Directly"));
        QCOMPARE(code->text(), QString("Copy Scanned Code Directly"));
        {
            // Out of the settings page the code switch has a text of its own that names scanning.
            XmlTranslator translator;
            QVERIFY(translator.load_from_xml(":/translations/app_ja.xml"));
            QCoreApplication::installTranslator(&translator);
            const auto uninstall = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });
            CustomTrayMenu translated;
            translated.add_direct_copy_switch(config_, "barcode_copy_directly", tray_layout::WHEN_ON);
            QCOMPARE(translated.actions().last()->text(), QString::fromUtf8("スキャンしたコードを直接コピー"));
        }
        QVERIFY(!ocr->isVisible() && code->isVisible() && code->isChecked());
        code->trigger();
        QVERIFY(!ocr->isVisible() && !code->isVisible());

        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(1, "capture");
        auto *ocr_card = dialog.attr<SwitchSettingCard>("ocr_copy_directly_toggle");
        auto *code_card = dialog.attr<SwitchSettingCard>("barcode_copy_single_toggle");
        QVERIFY(ocr_card && code_card);
        config_->set_ocr_copy_directly_enabled(true);
        config_->set_barcode_copy_single_enabled(true);
        QVERIFY(ocr->isVisible() && ocr->isChecked() && ocr_card->isChecked());
        QVERIFY(code->isVisible() && code->isChecked() && code_card->isChecked());
        menu.setAttribute(Qt::WA_DontShowOnScreen);
        menu.popup(QPoint(10, 10));
        QVERIFY(menu.actionGeometry(ocr).isValid());
        QTest::mouseClick(&menu, Qt::LeftButton, Qt::NoModifier, menu.actionGeometry(ocr).center());
        QVERIFY(!ocr->isVisible() && !ocr->isChecked() && !ocr_card->isChecked());
        QVERIFY(code->isVisible() && code->isChecked() && code_card->isChecked());
        QVERIFY(dialog.apply_settings());
        QVERIFY(!config_->get_ocr_copy_directly_enabled());
        QVERIFY(config_->get_barcode_copy_single_enabled());

        // Turning the code switch off in the tray keeps the page's unsaved change to the text switch.
        ocr_card->setChecked(true);
        code->trigger();
        QVERIFY(!code->isVisible() && !code->isChecked() && !code_card->isChecked());
        QVERIFY(dialog.apply_settings());
        QVERIFY(config_->get_ocr_copy_directly_enabled());
        QVERIFY(ocr->isVisible() && ocr->isChecked());
        QVERIFY(!config_->get_barcode_copy_single_enabled());

        // Turned off elsewhere and on again on the page: the saved state moved too, so this still counts as a change.
        ocr->trigger();
        ocr_card->setChecked(true);
        QVERIFY(dialog.apply_settings());
        QVERIFY(config_->get_ocr_copy_directly_enabled());
        QVERIFY(ocr->isVisible() && ocr->isChecked());
    }

    // The stored tray layout: anything unreadable is the default, unknown and repeated items go, an invalid
    // mode becomes the item's default, items missing from it join after the item before them in the default
    // order, and separators stay where they are.
    void trayLayoutReadsWhatIsStored() {
        using namespace tray_layout;
        const auto entry = [](const char *key, const QString &mode) { return QJsonValue(QJsonArray{key, mode}); };
        const QJsonValue line = QJsonArray{SEPARATOR};
        const QJsonArray defaults{entry("screenshot", SHOW), entry("delayed_screenshot", SHOW), entry("screen_recording", SHOW), entry("clipboard", SHOW),
                                  entry("translation", SHOW), entry("screen_annotation", SHOW), entry("pin_clipboard", HIDE), entry("capture_ocr", HIDE),
                                  entry("capture_translate", HIDE), entry("capture_scan_code", HIDE), entry("capture_long_screenshot", HIDE),
                                  entry("capture_pin", HIDE), entry("collage", HIDE), line, entry("global_hotkeys_disabled", SHOW), entry("pause_hotkeys_in_games", SHOW),
                                  entry("clipboard_monitor", SHOW), entry("ocr_copy_directly", WHEN_ON), entry("barcode_copy_directly", WHEN_ON), line,
                                  entry("pins", SHOW)};
        QCOMPARE(default_layout(), defaults);
        for (const QString stored : {"", "not json", R"({"screenshot": "hide"})"}) QCOMPARE(parse(stored), defaults);
        QCOMPARE(serialize(defaults), QString());
        QVERIFY(is_switch("ocr_copy_directly") && is_switch("global_hotkeys_disabled") && !is_switch("screenshot") && !is_switch("pins"));
        // Switches with no place but the tray cannot be hidden.
        QVERIFY(!can_hide("global_hotkeys_disabled") && !can_hide("pause_hotkeys_in_games") && can_hide("clipboard_monitor") && can_hide("screenshot"));
        QCOMPARE(item_text("ocr_copy_directly"), settings_tr("Copy Text or Formula Results Directly"));

        const QJsonArray stored{line, entry("pins", SHOW), entry("unknown", SHOW), line, line, entry("translation", WHEN_ON),
                                entry("clipboard_monitor", WHEN_ON), entry("global_hotkeys_disabled", HIDE), entry("pins", HIDE),
                                entry("screenshot", "sometimes"), QJsonValue(SEPARATOR), QJsonArray{"screenshot"}};
        const QJsonArray expected{line, entry("pins", SHOW), line, line, entry("translation", SHOW), entry("screen_annotation", SHOW),
                                  entry("pin_clipboard", HIDE), entry("capture_ocr", HIDE), entry("capture_translate", HIDE), entry("capture_scan_code", HIDE),
                                  entry("capture_long_screenshot", HIDE), entry("capture_pin", HIDE), entry("collage", HIDE), entry("clipboard_monitor", WHEN_ON),
                                  entry("ocr_copy_directly", WHEN_ON), entry("barcode_copy_directly", WHEN_ON), entry("global_hotkeys_disabled", WHEN_ON),
                                  entry("pause_hotkeys_in_games", SHOW), entry("screenshot", SHOW), entry("delayed_screenshot", SHOW),
                                  entry("screen_recording", SHOW), entry("clipboard", SHOW)};
        QCOMPARE(normalize(stored), expected);
        QVERIFY(!serialize(stored).isEmpty());
        QCOMPARE(parse(serialize(stored)), expected);
    }

    // The tray page arranges the menu in place: a mode picked, a row dragged, a separator added or removed
    // is saved, and Reset This Page brings the default back.
    void trayPageArrangesTheMenu() {
        const auto restore = qScopeGuard([this] { config_->set_tray_menu_layout(QString()); });
        config_->set_tray_menu_layout(QString());
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        dialog.on_nav_changed(13, "tray");
        auto *editor = dialog.attr<TrayMenuEditor>("tray_menu_editor");
        QVERIFY(editor);
        QCOMPARE(editor->entries(), tray_layout::default_layout());
        // Only switches can be shown just while on, and those turned on and off only here cannot be hidden.
        QCOMPARE(editor->item_row("screenshot")->combo->count(), 2);
        QCOMPARE(editor->item_row("ocr_copy_directly")->combo->count(), 3);
        auto *hotkeys = editor->item_row("global_hotkeys_disabled")->combo;
        QCOMPARE(hotkeys->count(), 2);
        QCOMPARE(hotkeys->findData(tray_layout::HIDE), -1);
        QCOMPARE(editor->item_row("pause_hotkeys_in_games")->combo->count(), 2);
        // The page scrolls, not the list: it is as tall as its rows.
        QCOMPARE(editor->list->height(), editor->list->content_height());

        editor->item_row("capture_ocr")->combo->setCurrentIndex(editor->item_row("capture_ocr")->combo->findData(tray_layout::SHOW));
        QVERIFY(dialog.apply_settings());
        QVERIFY(dialog.saved_keys().contains("tray_menu_editor"));
        QVERIFY(tray_layout::load(*config_).contains(QJsonArray{"capture_ocr", tray_layout::SHOW}));

        const int rows_before = editor->list->rows().size();
        const int height_before = editor->list->height();
        editor->add_separator_button->click();
        QCOMPARE(editor->list->rows().size(), rows_before + 1);
        QVERIFY(editor->list->height() > height_before);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(tray_layout::load(*config_).last().toArray(), QJsonArray{tray_layout::SEPARATOR});
        auto *added = qobject_cast<TraySeparatorRow *>(editor->list->rows().last());
        QVERIFY(added);
        added->remove_button->click();
        QVERIFY(dialog.apply_settings());
        QCOMPARE(tray_layout::load(*config_).size(), tray_layout::default_layout().size());

        // Dragging the first row's grip past the middle of the second row puts it second.
        QApplication::processEvents();
        const auto rows = editor->list->rows();
        auto *grip = rows[0]->grip;
        const QPointF start = grip->mapToGlobal(QPointF(grip->rect().center()));
        const QPointF target = rows[1]->mapToGlobal(QPointF(10, rows[1]->height() / 2 + 2));
        QMouseEvent press(QEvent::MouseButtonPress, grip->mapFromGlobal(start), start, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(grip, &press);
        QMouseEvent move(QEvent::MouseMove, grip->mapFromGlobal(target), target, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(grip, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, grip->mapFromGlobal(target), target, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(grip, &release);
        QCOMPARE(static_cast<TrayItemRow *>(editor->list->rows()[1])->key, QString("screenshot"));
        QVERIFY(dialog.apply_settings());
        QCOMPARE(tray_layout::load(*config_)[1].toArray()[0].toString(), QString("screenshot"));

        reset_page(dialog);
        QCOMPARE(editor->entries(), tray_layout::default_layout());
        QCOMPARE(config_->get_tray_menu_layout(), QString());
        dialog.hide();
    }

    // The full-screen capture hotkey is the last global row and starts empty. Its editors, the dialog's
    // too, are hook first, so a function key alone works there; the slots round-trip.
    void fullScreenCaptureHotkeysAreHookFirstAndRoundTrip() {
        QSettings settings(dir_.filePath("fullscreen-keys.ini"), QSettings::IniFormat);
        settings.clear();
        ToolSettingsManager config(settings);
        SettingsDialog dialog(&config, config.get_hotkey());
        const auto edits = slots_of(dialog, "fullscreen_capture_hotkey_edit");
        QCOMPARE(texts_of(edits), QStringList({"", "", "", ""}));
        for (auto *edit : edits) QVERIFY(edit->hook_first());
        QVERIFY(settings_transfer::IMPORTED_KEYS().contains("app/fullscreen_capture_hotkey_4"));
        QPointer<GlobalHotkeysDialog> window = open_hotkeys_dialog(dialog, "fullscreen_capture", false);
        QVERIFY(window);
        QCOMPARE(window->windowTitle(), dialog.tr_text("%1 Hotkeys").arg(dialog.tr_text("Full-Screen Capture")));
        window->add_row();
        QVERIFY(window->rows().front()->hook_first());
        window->rows().front()->setText("ctrl+alt+shift+f5");
        window->close();
        QTRY_VERIFY(!window);
        edits[3]->setText("f12");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config.get_global_hotkeys("fullscreen_capture"), QStringList({"ctrl+alt+shift+f5", "", "", "f12"}));
        settings.sync();
        QSettings reopened(settings.fileName(), QSettings::IniFormat);
        QCOMPARE(ToolSettingsManager(reopened).get_global_hotkeys("fullscreen_capture").last(), QString("f12"));
    }

    // Each page holds the appearance of its own feature and resets only that; what spans features stays on the appearance page.
    void appearanceSettingsBelongToTheirPages() {
        auto &theme = get_theme();
        const auto &defaults = config_->app_defaults();
        const QColor default_mask(defaults.value("mask_color_r").toInt(), defaults.value("mask_color_g").toInt(), defaults.value("mask_color_b").toInt());
        const auto restore = qScopeGuard([this, &theme, color = theme.theme_color(), mask = theme.mask_color(), width = theme.selection_border_width(),
                                          style = theme.selection_handle_style(), size = theme.selection_handle_size(), clip_theme = config_->get_clipboard_theme(),
                                          font = config_->get_clipboard_font_size(), opacity = config_->get_clipboard_window_opacity(),
                                          language = config_->get_language()] {
            config_->set_language(language);
            theme.set_theme_color(color);
            theme.set_mask_color(mask);
            theme.set_selection_border_width(width);
            theme.set_selection_handle_style(style);
            theme.set_selection_handle_size(size);
            config_->set_clipboard_theme(clip_theme);
            config_->set_clipboard_font_size(font);
            config_->set_clipboard_window_opacity(opacity);
        });
        theme.set_theme_color(QColor("#102030"));
        theme.set_mask_color(QColor(1, 2, 3));
        theme.set_selection_border_width(3);
        theme.set_selection_handle_style(ThemeManager::HANDLES_NONE);
        theme.set_selection_handle_size(ThemeManager::HANDLE_SIZE_LARGE);
        config_->set_language("ko");
        config_->set_clipboard_theme("dark");
        config_->set_clipboard_font_size(24);
        config_->set_clipboard_window_opacity(60);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        const auto on_page = [&dialog](const QString &attr, int page) {
            const auto *widget = dialog.attr_widget(attr);
            return widget && dialog.content_stack->widget(page)->isAncestorOf(widget);
        };

        dialog.on_nav_changed(1, "capture");
        for (const char *name : {"_mask_color_btn", "_selection_border_combo", "_selection_handle_combo", "_selection_handle_size_combo"})
            QVERIFY2(on_page(name, 1), name);
        // Showing the window again reads the settings and leaves what an unbuilt page holds alone.
        theme.set_mask_color(QColor(4, 5, 6));
        dialog.hide();
        dialog.show();
        QCOMPARE(*dialog.appearance_mask_color, QColor(4, 5, 6));
        QVERIFY(!dialog.appearance_theme_color);
        QVERIFY(!dialog.has_unsaved_changes());

        dialog.on_nav_changed(2, "clipboard");
        for (const char *name : {"_clip_theme_btn", "_clip_font_combo", "_clip_opacity_combo"}) QVERIFY2(on_page(name, 2), name);
        dialog.on_nav_changed(3, "appearance");
        for (const char *name : {"language_combo", "_ui_theme_combo", "_theme_color_btn", "_ui_scale_combo", "_dialog_scale_combo", "_color_picker_style_combo"})
            QVERIFY2(on_page(name, 3), name);

        reset_page(dialog);
        QCOMPARE(dialog.attr<QComboBox>("language_combo")->currentData().toString(), QString("ko"));
        QCOMPARE(config_->get_language(), QString("ko"));
        QCOMPARE(theme.theme_color(), QColor(defaults.value("theme_color").toString()));
        QCOMPARE(theme.selection_border_width(), 3);
        QCOMPARE(config_->get_clipboard_theme(), QString("dark"));

        theme.set_theme_color(QColor("#102030"));
        dialog.hide();
        dialog.show();
        dialog.on_nav_changed(1, "capture");
        reset_page(dialog);
        const QColor mask = theme.mask_color();
        QCOMPARE(QColor(mask.red(), mask.green(), mask.blue()), default_mask);
        QCOMPARE(theme.selection_border_width(), defaults.value("selection_border_width").toInt());
        QCOMPARE(theme.selection_handle_style(), defaults.value("selection_handle_style").toString());
        QCOMPARE(theme.selection_handle_size(), defaults.value("selection_handle_size").toString());
        QCOMPARE(theme.theme_color(), QColor("#102030"));
        QCOMPARE(config_->get_clipboard_font_size(), qint64(24));

        dialog.on_nav_changed(2, "clipboard");
        reset_page(dialog);
        QCOMPARE(config_->get_clipboard_theme(), defaults.value("clipboard_theme").toString());
        QCOMPARE(config_->get_clipboard_font_size(), defaults.value("clipboard_font_size").toLongLong());
        QCOMPARE(config_->get_clipboard_window_opacity(), defaults.value("clipboard_window_opacity").toLongLong());
        dialog.hide();
    }

    // The edit button opens the hotkeys in a dialog without recording yet. A change saves at once,
    // an emptied row goes once focus leaves it, a fourth row hides the add button and the window
    // keeps its size; Esc ends recording first and closes the dialog next.
    void hotkeyDialogEditsTheSlots() {
        const auto restore = qScopeGuard([this] { config_->set_global_hotkeys("translation", {"", "", "", ""}); });
        config_->set_global_hotkeys("translation", {"ctrl+alt+shift+f6", "", "", ""});
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(0, "shortcuts");
        dialog.show();
        QPointer<GlobalHotkeysDialog> window = open_hotkeys_dialog(dialog, "translation");
        QVERIFY(window);
        QCOMPARE(window->windowTitle(), settings_tr("%1 Hotkeys").arg(settings_tr("Translation")));
        QCOMPARE(window->focusWidget(), window->close_button());
        QCOMPARE(texts_of(window->rows()), QStringList({"ctrl+alt+shift+f6"}));
        const QSize size = window->size();

        window->add_button()->click();
        QCOMPARE(window->rows().size(), size_t(2));
        QCOMPARE(window->focusWidget(), window->rows()[1]->edit);
        press_key(window->rows()[1], Qt::Key_F7, CTRL_ALT_SHIFT);
        QCOMPARE(dialog.attr<HotkeyEdit>("translation_hotkey_edit_2")->text(), QString("ctrl+shift+alt+f7"));
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation"), QStringList({"ctrl+alt+shift+f6", "ctrl+shift+alt+f7", "", ""}));

        auto *first = window->rows()[0];
        first->edit->setFocus();
        press_key(first, Qt::Key_Backspace);
        QCOMPARE(dialog.attr<HotkeyEdit>("translation_hotkey_edit")->text(), QString());
        QCOMPARE(window->rows().size(), size_t(2));
        window->close_button()->setFocus();
        QTRY_COMPARE(texts_of(window->rows()), QStringList({"ctrl+shift+alt+f7"}));
        auto *strip = dialog.attr<HotkeyChipStrip>("translation_hotkey_strip");
        QCOMPARE(strip->shown_values(), QStringList({"ctrl+shift+alt+f7"}));

        for (const int key : {Qt::Key_F8, Qt::Key_F9, Qt::Key_F11}) {
            window->add_button()->click();
            press_key(window->rows().back(), key, CTRL_ALT_SHIFT);
        }
        QCOMPARE(texts_of(window->rows()), QStringList({"ctrl+shift+alt+f7", "ctrl+shift+alt+f8", "ctrl+shift+alt+f9", "ctrl+shift+alt+f11"}));
        QVERIFY(!window->add_button()->isVisible());
        QCOMPARE(window->size(), size);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation"), QStringList({"ctrl+shift+alt+f8", "ctrl+shift+alt+f7", "ctrl+shift+alt+f9", "ctrl+shift+alt+f11"}));

        auto *last = window->rows().back();
        last->edit->setFocus();
        press_key(last, Qt::Key_Escape);
        QVERIFY(window->focusWidget() != last->edit);
        QVERIFY(window->isVisible());
        QTest::keyClick(window.data(), Qt::Key_Escape);
        QTRY_VERIFY(!window);
        QCOMPARE(config_->get_global_hotkeys("translation")[3], QString("ctrl+shift+alt+f11"));
        dialog.hide();
    }

    // Another function's key asks over the dialog before moving; within one function it moves silently.
    void hotkeyDialogMovesKeysBetweenFunctions() {
        const auto restore = qScopeGuard([this] {
            config_->set_global_hotkeys("translation", {"", "", "", ""});
            config_->set_global_hotkeys("pin_clipboard", {"", "", "", ""});
        });
        config_->set_global_hotkeys("translation", {"ctrl+alt+shift+f6", "", "", ""});
        config_->set_global_hotkeys("pin_clipboard", {"ctrl+alt+shift+f8", "", "", ""});
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(0, "shortcuts");
        dialog.show();
        QPointer<GlobalHotkeysDialog> window = open_hotkeys_dialog(dialog, "pin_clipboard");
        QVERIFY(window);
        window->add_button()->click();
        auto *row = window->rows().back();
        QWidget *asked_over = nullptr;
        answer_next(false, &asked_over);
        press_key(row, Qt::Key_F6, CTRL_ALT_SHIFT);
        QCOMPARE(asked_over, window.data());
        QCOMPARE(row->text(), QString());
        QCOMPARE(dialog.attr<HotkeyEdit>("translation_hotkey_edit")->text(), QString("ctrl+alt+shift+f6"));
        answer_next(true);
        press_key(row, Qt::Key_F6, CTRL_ALT_SHIFT);
        QCOMPARE(dialog.attr<HotkeyEdit>("translation_hotkey_edit")->text(), QString());
        QCOMPARE(texts_of(slots_of(dialog, "pin_clipboard_hotkey_edit")), QStringList({"ctrl+alt+shift+f8", "ctrl+shift+alt+f6", "", ""}));

        window->add_button()->click();
        press_key(window->rows().back(), Qt::Key_F8, CTRL_ALT_SHIFT);
        QCOMPARE(texts_of(slots_of(dialog, "pin_clipboard_hotkey_edit")), QStringList({"", "ctrl+shift+alt+f6", "ctrl+shift+alt+f8", ""}));
        QCOMPARE(texts_of(window->rows()), QStringList({"ctrl+shift+alt+f6", "ctrl+shift+alt+f8"}));
        window->close();
        dialog.hide();
    }

    // The dialog follows the window scale, not the panel scale.
    void hotkeyDialogFollowsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        HotkeyEdit first, second, third, fourth;
        const std::vector<HotkeyEdit *> editors{&first, &second, &third, &fourth};
        get_dialog_scale().set_percent(100);
        GlobalHotkeysDialog normal("Hotkeys", editors);
        QCOMPARE(normal.width(), 400);
        QCOMPARE(normal.add_button()->height(), CHIP_HEIGHT);
        get_dialog_scale().set_percent(150);
        GlobalHotkeysDialog large("Hotkeys", editors);
        QCOMPARE(large.width(), 600);
        QCOMPARE(large.add_button()->height(), 42);
        QVERIFY(large.height() >= normal.height() * 14 / 10);
        get_dialog_scale().set_percent(100);
        get_ui_scale().set_percent(200);
        GlobalHotkeysDialog panels_scaled("Hotkeys", editors);
        QCOMPARE(panels_scaled.size(), normal.size());
    }

    void applySavesEverySlotAndKeepsTheOldSwitchInStep() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        QVERIFY(!dialog.has_unsaved_changes());
        dialog.attr<HotkeyEdit>("translation_hotkey_edit_4")->setText("ctrl+alt+shift+f7");
        QVERIFY(dialog.has_unsaved_changes());
        dialog.attr<HotkeyEdit>("clipboard_hotkey_edit_3")->setText("");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation"), QStringList({"", "", "", "ctrl+alt+shift+f7"}));
        QCOMPARE(config_->get_global_hotkeys("clipboard")[2], QString());
        QVERIFY(!config_->get_app_setting("clipboard_take_over_win_v").toBool());
        // Reset puts Win+V back in the third clipboard slot.
        reset_page(dialog);
#ifdef Q_OS_MACOS
        // No Win+V there.
        QCOMPARE(dialog.attr<HotkeyEdit>("clipboard_hotkey_edit_3")->text(), QString());
#else
        QCOMPARE(dialog.attr<HotkeyEdit>("clipboard_hotkey_edit_3")->text(), QString("win+v"));
#endif
        config_->set_global_hotkeys("translation", {"", "", "", ""});
        config_->set_hotkey("ctrl+alt+shift+f10");
        config_->set_global_hotkeys("clipboard", {"", "", "", ""});
    }

    // An unfinished combination is never saved, and letting go of a lone modifier puts back the
    // value from before it; a duplicate that slipped in stays unsaved until the other side changes.
    void unfinishedAndDuplicateHotkeysStayUnsaved() {
        const auto restore = qScopeGuard([this] { config_->set_global_hotkeys("translation", {"", "", "", ""}); });
        config_->set_global_hotkeys("translation", {"ctrl+alt+shift+f8", "", "", ""});
        SettingsDialog dialog(config_, config_->get_hotkey());
        auto *edit = dialog.attr<HotkeyEdit>("translation_hotkey_edit");
        const auto send = [edit](QEvent::Type type, int key, Qt::KeyboardModifiers modifiers) {
            QKeyEvent event(type, key, modifiers);
            QApplication::sendEvent(edit->edit, &event);
        };
        QSignalSpy saved(&dialog, &SettingsDialog::settings_applied);
        send(QEvent::KeyPress, Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(edit->text(), QString("ctrl+"));
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation")[0], QString("ctrl+alt+shift+f8"));
        send(QEvent::KeyRelease, Qt::Key_Control, Qt::ControlModifier);
        QCOMPARE(edit->text(), QString("ctrl+alt+shift+f8"));
        // Nothing was written, so nothing is reported: the hotkeys are not registered again.
        QVERIFY(dialog.apply_settings());
        QCOMPARE(saved.size(), 0);
        QVERIFY(!dialog.hotkeys_saved());
        // An unfinished in-app shortcut writes nothing either.
        auto *inapp = dialog.inapp_edits.front().second;
        const QString inapp_saved = inapp->text();
        inapp->setText("ctrl+");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(saved.size(), 0);
        inapp->setText(inapp_saved);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(saved.size(), 0);

        auto *second = dialog.attr<HotkeyEdit>("translation_hotkey_edit_2");
        config_->set_global_hotkeys("translation", {"ctrl+alt+shift+f8", "ctrl+alt+shift+f8", "", ""});
        dialog.refresh_settings();
        config_->set_global_hotkeys("translation", {"ctrl+alt+shift+f8", "", "", ""});
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation"), QStringList({"ctrl+alt+shift+f8", "", "", ""}));
        edit->setText("");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_global_hotkeys("translation"), QStringList({"", "ctrl+alt+shift+f8", "", ""}));
        QCOMPARE(saved.size(), 1);
        QVERIFY(dialog.hotkeys_saved());
        QCOMPARE(second->text(), QString("ctrl+alt+shift+f8"));
    }

    // The status icon tells how a value registers; single keys are recorded only when they bind alone.
    void hotkeyEditorShowsHowAValueRegisters() {
        const auto tip = [](const char *text) { return i18n_tr(text, "HotkeyEdit"); };
        HotkeyEdit edit;
        edit.setText(RESERVED_HOTKEY);
        QCOMPARE(edit.status_state(), QString("error"));
#ifdef Q_OS_MACOS
        QCOMPARE(edit.status_icon->toolTip(), tip("macOS uses this shortcut. Turn it off in System Settings > Keyboard > Keyboard Shortcuts to use it here."));
#else
        QCOMPARE(edit.status_icon->toolTip(), tip("Reserved by Windows. No app can use it."));
#endif
        QVERIFY(!edit.validate_now());
        edit.setText("ctrl+!");
        QCOMPARE(edit.status_icon->toolTip(), tip("This key can't be used as a global hotkey."));
#ifndef Q_OS_MACOS
        // macOS shortcuts are never taken over.
        edit.setText("print");
        QCOMPARE(edit.status_state(), QString("ok"));
        QVERIFY(edit.taken_over());
        QCOMPARE(edit.edit->toolTip(), tip("Windows uses this shortcut too. This app takes it over while running; clear it to give it back."));
#endif
        edit.setText("ctrl+alt+shift+home");
        QVERIFY(!edit.taken_over());
        QKeyEvent unknown(QEvent::KeyPress, Qt::Key_unknown, Qt::MetaModifier);
        QApplication::sendEvent(edit.edit, &unknown);
        QCOMPARE(edit.text(), QString("ctrl+alt+shift+home"));
        QKeyEvent home(QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier);
        QApplication::sendEvent(edit.edit, &home);
        QCOMPARE(edit.text(), QString("home"));
        for (int key : {Qt::Key_A, Qt::Key_Space, Qt::Key_Escape}) {
            QKeyEvent typing(QEvent::KeyPress, key, Qt::NoModifier);
            QApplication::sendEvent(edit.edit, &typing);
            QCOMPARE(edit.text(), QString("home"));
        }
    }

    void theClickOutsideSwitchStartsFromTheOldPasteSwitch() {
        const auto split = [&](const std::function<void(QSettings &)> &before) {
            QFile::remove(dir_.filePath("split.ini"));
            QSettings settings(dir_.filePath("split.ini"), QSettings::IniFormat);
            before(settings);
            ToolSettingsManager config(settings);
            config.split_clipboard_close_switch();
            return std::pair{config.get_clipboard_close_on_click_outside(), settings.contains("clipboard/close_on_click_outside")};
        };
        QCOMPARE(split([](QSettings &s) { s.setValue("clipboard/close_after_paste", false); }), std::pair(false, true));
        QCOMPARE(split([](QSettings &s) { s.setValue("clipboard/close_after_paste", true); }), std::pair(true, true));
        QCOMPARE(split([](QSettings &) {}), std::pair(true, false));
        QCOMPARE(split([](QSettings &s) {
                     s.setValue("clipboard/close_after_paste", false);
                     s.setValue("clipboard/close_on_click_outside", true);
                 }),
                 std::pair(true, true));
    }

    // New settings take Ctrl+1 to Ctrl+5; settings from earlier versions keep the hotkeys they had.
    void olderSettingsKeepTheirHotkeyDefaults() {
        const auto open = [&](const QString &name, const std::function<void(QSettings &)> &before) {
            QFile::remove(dir_.filePath(name));
            auto settings = std::make_unique<QSettings>(dir_.filePath(name), QSettings::IniFormat);
            before(*settings);
            return settings;
        };
        const auto hotkeys = [](ToolSettingsManager &config) {
            return QStringList{config.get_hotkey(), config.get_pin_clipboard_hotkey(), config.get_clipboard_hotkey(),
                               config.get_translation_hotkey(), config.get_screen_annotation_hotkey()};
        };
        {
            auto fresh = open("fresh.ini", [](QSettings &) {});
            ToolSettingsManager config(*fresh);
            config.keep_older_hotkey_defaults();
#ifdef Q_OS_MACOS
            QCOMPARE(hotkeys(config), QStringList({"alt+win+1", "alt+win+2", "alt+win+3", "alt+win+4", "alt+win+5"}));
#else
            QCOMPARE(hotkeys(config), QStringList({"ctrl+1", "ctrl+2", "ctrl+3", "ctrl+4", "ctrl+5"}));
#endif
            QVERIFY(!fresh->contains("clipboard/hotkey"));
        }
        // Run before, or any setting stored: an earlier version. What the user set stays.
        for (const auto &before : std::vector<std::function<void(QSettings &)>>{
                 [](QSettings &s) { s.setValue("app/has_run_before", true); }, [](QSettings &s) { s.setValue("app/translation_hotkey", "f3"); }}) {
            auto older = open("older.ini", before);
            ToolSettingsManager config(*older);
#ifdef Q_OS_MACOS
            // No earlier macOS version: nothing is pinned to older defaults.
            const QString translation = config.get_translation_hotkey() == "f3" ? "f3" : "alt+win+4";
            config.keep_older_hotkey_defaults();
            QCOMPARE(hotkeys(config), QStringList({"alt+win+1", "alt+win+2", "alt+win+3", translation, "alt+win+5"}));
#else
            const QString translation = config.get_translation_hotkey() == "f3" ? "f3" : "";
            config.keep_older_hotkey_defaults();
            QCOMPARE(hotkeys(config), QStringList({"ctrl+1", "", "ctrl+2", translation, ""}));
            // Once only: a hotkey removed later takes the new default.
            older->remove("clipboard/hotkey");
            config.keep_older_hotkey_defaults();
            QCOMPARE(config.get_clipboard_hotkey(), QString("ctrl+3"));
#endif
        }
    }

    // Until the third clipboard slot is saved it follows the old switch, without writing.
    void winVMigrationFollowsTheOldSwitch() {
#ifndef Q_OS_WIN
        QSKIP("Win+V is a Windows shortcut");
#else
        // A repeated run (check.ps1 -Mode Leak) would find the slots the first run saved.
        QFile::remove(dir_.filePath("migration.ini"));
        QSettings settings(dir_.filePath("migration.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        QCOMPARE(config.get_global_hotkeys("clipboard"), QStringList({"ctrl+3", "", "win+v", ""}));
        QVERIFY(!settings.contains("clipboard/hotkey_3"));
        config.set_app_setting("clipboard_take_over_win_v", false);
        QCOMPARE(config.get_global_hotkeys("clipboard")[2], QString());
        // Win+V already in another slot is not doubled.
        config.set_app_setting("clipboard_take_over_win_v", true);
        settings.setValue("app/hotkey_2", "Win + V");
        QCOMPARE(config.get_global_hotkeys("clipboard")[2], QString());
        settings.remove("app/hotkey_2");
        // Once saved, the slot wins over the switch.
        config.set_global_hotkeys("clipboard", {"ctrl+2", "", "", ""});
        QVERIFY(!config.get_app_setting("clipboard_take_over_win_v").toBool());
        config.set_app_setting("clipboard_take_over_win_v", true);
        QCOMPARE(config.get_global_hotkeys("clipboard")[2], QString());
        config.set_global_hotkeys("clipboard", {"win+v", "", "", ""});
        QVERIFY(config.get_app_setting("clipboard_take_over_win_v").toBool());
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, config.set_global_hotkeys("clipboard", {"ctrl+2"}));
#endif
    }

    // Off by default; saved, reloaded, imported and conflict-checked like the other actions.
    void globalMouseRecognitionBindingPersistsAndRejectsConflicts_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("icon");
        QTest::newRow("scan") << QString("scan_code") << QString::fromUtf8("扫码.svg");
        QTest::newRow("formula") << QString("formula_recognize") << QString("formula.svg");
    }

    void globalMouseRecognitionBindingPersistsAndRejectsConflicts() {
        QFETCH(QString, action);
        QFETCH(QString, icon);
        const QString key = "quick_capture_" + action;
        const auto saved = get_quick_capture_binding(config_, action);
        const auto restore = qScopeGuard([&] { config_->set_app_setting(key, saved); });
        settings_->remove("app/" + key);
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(10, "mouse");
        auto *binding_editor = qobject_cast<MouseBindingEditor *>(dialog.behavior_control(key));
        QVERIFY(binding_editor);
        QVERIFY(binding_editor->currentData().isEmpty());
        QVERIFY(settings_transfer::IMPORTED_KEYS().contains("app/" + key));
        QVERIFY(!ResourceManager::get_icon_by_name(icon).isNull());
        binding_editor->setBinding("ctrl+alt+dragright");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(get_quick_capture_binding(config_, action), QString("ctrl+alt+dragright"));
        settings_->sync();
        QSettings reloaded(settings_->fileName(), QSettings::IniFormat);
        ToolSettingsManager fresh(reloaded);
        QCOMPARE(get_quick_capture_binding(&fresh, action), QString("ctrl+alt+dragright"));
        const auto bindings = get_quick_capture_bindings(&fresh);
        const auto found = std::find_if(bindings.begin(), bindings.end(), [&](const auto &entry) { return entry.second == action; });
        QVERIFY(found != bindings.end());
        QCOMPARE(found->first.first, (QStringList{"alt", "ctrl"}));
        QCOMPARE(found->first.second, QString("right"));

        auto *pin = qobject_cast<MouseBindingEditor *>(dialog.behavior_control("quick_capture_pin"));
        QVERIFY(pin && !pin->currentData().isEmpty());
        answer_next(true);
        binding_editor->setBinding(pin->currentData());
        QVERIFY(dialog.apply_settings());
        QCOMPARE(binding_editor->currentData(), QString("ctrl+alt+dragright"));
        QCOMPARE(get_quick_capture_binding(config_, action), QString("ctrl+alt+dragright"));
        binding_editor->setBinding("");
        QVERIFY(dialog.apply_settings());
        for (const auto &binding : get_quick_capture_bindings(config_)) QVERIFY(binding.second != action);
    }

    void globalLongScreenshotDefaultsPreserveOlderMouseBindings() {
        QSettings settings(dir_.filePath("long-shortcut-defaults.ini"), QSettings::IniFormat);
        settings.clear();
        ToolSettingsManager config(settings);
        QVERIFY(config.get_quick_capture_long_screenshot().isEmpty());
        config.set_quick_capture_copy("WIN+dragmiddle");
        QVERIFY(config.get_quick_capture_long_screenshot().isEmpty());
        QCOMPARE(config.get_quick_capture_copy(), QString("WIN+dragmiddle"));
        const auto bindings = get_quick_capture_bindings(&config);
        QVERIFY(std::any_of(bindings.begin(), bindings.end(), [](const auto &b) { return b.second == "copy"; }));
        QVERIFY(std::none_of(bindings.begin(), bindings.end(), [](const auto &b) { return b.second == "long_screenshot"; }));
        SettingsDialog dialog(&config, config.get_hotkey());
        dialog.on_nav_changed(10, "mouse");
        QVERIFY(mouse_binding_conflicts(&dialog).empty());
        QVERIFY(qobject_cast<MouseBindingEditor *>(dialog.behavior_control("quick_capture_long_screenshot"))->currentData().isEmpty());
        dialog.refresh_settings();
        QVERIFY(qobject_cast<MouseBindingEditor *>(dialog.behavior_control("quick_capture_long_screenshot"))->currentData().isEmpty());
        QCOMPARE(qobject_cast<MouseBindingEditor *>(dialog.behavior_control("quick_capture_copy"))->currentData(), QString("win+dragmiddle"));
    }

    void longScreenshotMousePageFitsEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs desktop fonts");
        const auto language = I18nManager::get_current_language();
        const int scale = get_dialog_scale().percent();
        const auto restore = qScopeGuard([&] { get_dialog_scale().set_percent(scale); I18nManager::load_language(language); });
        for (int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const auto *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                SettingsDialog dialog(config_, config_->get_hotkey());
                dialog.fit_to_available({4000, dialog.height()});
                dialog.on_nav_changed(10, "mouse");
                dialog.resize(0, dialog.height());
                dialog.show();
                QApplication::processEvents();
                const auto shots = qEnvironmentVariable("JIETUBA_SETTINGS_SHOTS");
                if (!shots.isEmpty() && percent == 100)
                    QVERIFY(dialog.grab().save(QDir(shots).filePath(QString("long_mouse_%1.png").arg(code))));
                for (const int page : {10, 0}) {
                    dialog.on_nav_changed(page, page == 10 ? "mouse" : "shortcuts");
                    QApplication::processEvents();
                    if (page == 0 && !shots.isEmpty() && percent == 100)
                        QVERIFY(dialog.grab().save(QDir(shots).filePath(QString("keyboard_%1.png").arg(code))));
                    auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
                    QVERIFY(scroll);
                    const auto where = QString("%1 at %2%%, page %3: width %4, overflow %5").arg(code).arg(percent).arg(page).arg(scroll->widget()->width()).arg(scroll->horizontalScrollBar()->maximum());
                    QVERIFY2(scroll->horizontalScrollBar()->maximum() == 0, qPrintable(where));
                    for (auto *group : page_groups(scroll)) {
                        for (auto *label : group->findChildren<QLabel *>()) {
                            if (!label->isVisible() || label->wordWrap()) continue;
                            QVERIFY2(label->width() >= label->sizeHint().width(), qPrintable(where + ": " + label->text()));
                        }
                        // A wrapped caption or row title gets the height of its lines.
                        for (auto *label : group->findChildren<QLabel *>()) {
                            if (!label->isVisible() || !label->wordWrap()) continue;
                            QVERIFY2(label->height() >= label->heightForWidth(label->width()), qPrintable(where + ": " + label->text()));
                        }
                    }
                }
                QVERIFY(group_titled(dialog, i18n_tr("Long Screenshot Window", "ShortcutTabs")));
                dialog.on_nav_changed(10, "mouse");
                QApplication::processEvents();
                for (const auto &action : LONG_SCREENSHOT_MOUSE_ACTIONS()) {
                    auto *edit = dialog.behavior_control(QString("mouse_long_") + action.key);
                    QVERIFY(edit && edit->isVisible());
                    QVERIFY2(edit->width() >= edit->minimumSizeHint().width(), qPrintable(QString("%1 at %2%%").arg(code).arg(percent)));
                }
            }
        }
    }

    // Import takes the settings the pages show from another settings.ini, fills the controls and saves them.
    void importFromAnotherSettingsIni() {
        config_->set_log_level("ERROR");
        config_->set_screenshot_save_path(dir_.path());
        const QString save_path = config_->get_screenshot_save_path();
        SettingsDialog dialog(config_, config_->get_hotkey());
        const auto &keys = settings_transfer::IMPORTED_KEYS();
        QVERIFY(keys.contains("app/hotkey"));
        QVERIFY(keys.contains("app/screenshot_toolbar_layout"));
        QVERIFY(keys.contains("pin/toolbar_layout"));
        // Settings no page shows stay out: the window could never show what was imported.
        for (const char *key : {"app/clipboard_window_width", "clipboard/starter_groups_seeded", "gif/fps", "app/save_dialog_quality"})
            QVERIFY2(!keys.contains(key), key);
        for (const char *key : {"app/screenshot_quality", "app/png_compression", "app/pdf_page_size"}) QVERIFY2(keys.contains(key), key);
        for (const auto &key : LOCAL_SETTING_PATHS()) QVERIFY2(!keys.contains(key), qPrintable(key));
        // A control a page edits by name has its setting imported.
        dialog.build_all_pages();
        QVERIFY(!dialog.behavior_controls.empty());
        for (const auto &entry : dialog.behavior_controls)
            QVERIFY2(keys.contains(ToolSettingsManager::app_setting_path(entry.first)), qPrintable(entry.first));

        const QString other_dir = dir_.filePath("other");
        QVERIFY(QDir().mkpath(other_dir));
        const QString path = QDir(other_dir).filePath("settings.ini");
        {
            QSettings other(path, QSettings::IniFormat);
            other.setValue("app/log_level", "DEBUG");
            other.setValue("app/screenshot_save_path", other_dir);
            other.setValue("app/program_path", QDir(other_dir).filePath("jietuba.exe"));
            other.setValue("app/clipboard_window_width", 999);
        }
        const auto values = settings_transfer::read_settings_file(path);
        QCOMPARE(values.value("app/log_level").toString(), QString("DEBUG"));
        for (const char *key : {"app/screenshot_save_path", "app/program_path", "app/clipboard_window_width"}) QVERIFY2(!values.contains(key), key);
        dialog.load_imported_settings(values);
        QCOMPARE(dialog.attr<QComboBox>("log_level_combo")->currentText(), QString("DEBUG"));
        QVERIFY(!dialog.has_unsaved_changes());
        QCOMPARE(config_->get_log_level(), QString("DEBUG"));
        QCOMPARE(config_->get_screenshot_save_path(), save_path);
        config_->set_log_level("ERROR");
    }

    // Files exported by earlier versions still import; machine-local keys in them are skipped.
    void importReadsEarlierJsonExports() {
        const QString path = dir_.filePath("export.json");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"format": "jietuba-settings", "version": 1, "app_version": "2.1.7",
                      "settings": {"app/log_level": "WARNING", "app/screenshot_save_path": "D:\\captures"}})");
        file.close();
        const auto values = settings_transfer::read_settings_file(path);
        QCOMPARE(values.value("app/log_level").toString(), QString("WARNING"));
        QVERIFY(!values.contains("app/screenshot_save_path"));

        QFile broken(dir_.filePath("broken.json"));
        QVERIFY(broken.open(QIODevice::WriteOnly));
        broken.write("{\"format\": \"other\"}");
        broken.close();
        QVERIFY_THROWS_EXCEPTION(settings_transfer::SettingsFileError, settings_transfer::read_settings_file(broken.fileName()));
        // Text without any setting the window shows is not a settings file either.
        QFile unrelated(dir_.filePath("notes.ini"));
        QVERIFY(unrelated.open(QIODevice::WriteOnly));
        unrelated.write("[general]\nname=value\n");
        unrelated.close();
        QVERIFY_THROWS_EXCEPTION(settings_transfer::SettingsFileError, settings_transfer::read_settings_file(unrelated.fileName()));
    }

    void anEarlierExportKeepsTheClipboardWindowOpenAsItDid() {
        const auto restore = qScopeGuard([this] {
            config_->set_clipboard_close_after_paste(true);
            config_->set_clipboard_close_on_click_outside(true);
        });
        config_->set_clipboard_close_after_paste(true);
        config_->set_clipboard_close_on_click_outside(true);
        const QString path = dir_.filePath("before_split.ini");
        {
            QSettings earlier(path, QSettings::IniFormat);
            earlier.setValue("clipboard/close_after_paste", false);
        }
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.load_imported_settings(settings_transfer::read_settings_file(path));
        QVERIFY(!config_->get_clipboard_close_after_paste());
        QVERIFY(!config_->get_clipboard_close_on_click_outside());
    }

    // Middle click pins text too, so quick edit is left without a gesture, as in a new installation.
    void theMousePageResetsToTheGesturesOfANewInstallation() {
        config_->set_app_setting("mouse_pin_close", "middle");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(10, "mouse");
        reset_page(dialog);
        QCOMPARE(get_pin_mouse_binding(config_, "close"), QString());
        QCOMPARE(get_clipboard_mouse_binding(config_, "pin"), QString("middle"));
        QCOMPARE(get_clipboard_mouse_binding(config_, "quick_edit"), QString());
    }

    // No page has a control for these; imported ones are written each to its own key.
    void importedSettingsWithoutAControlAreSaved() {
        const auto restore = qScopeGuard([this] {
            config_->set_clipboard_no_activate(false);
            config_->set_clipboard_preview_size("small");
        });
        SettingsDialog dialog(config_, config_->get_hotkey());
        const QString screenshot_layout = R"([["pin", "show"], ["text", "hide"]])";
        const QString pin_layout = R"([["text", "show"], ["pen", "more"]])";
        // Keys missing from a file fall back to defaults, and another program may hold the default hotkeys.
        dialog.load_imported_settings({{"app/screenshot_toolbar_layout", screenshot_layout},
                                       {"pin/toolbar_layout", pin_layout},
                                       {"clipboard/no_activate", "true"},
                                       {"clipboard/preview_size", "large"},
                                       {"app/hotkey", config_->get_hotkey()},
                                       {"clipboard/hotkey", QString()}});
        QCOMPARE(config_->get_app_setting("screenshot_toolbar_layout").toString(), screenshot_layout);
        QCOMPARE(config_->get_app_setting("pin_toolbar_layout").toString(), pin_layout);
        QVERIFY(config_->settings().contains("pin/toolbar_layout"));
        QVERIFY(config_->get_clipboard_no_activate());
        QCOMPARE(config_->get_clipboard_preview_size(), QString("large"));
    }

    // An imported tray layout fills the tray page and is saved.
    void importedTrayLayoutFillsThePage() {
        const auto restore = qScopeGuard([this] { config_->set_tray_menu_layout(QString()); });
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(13, "tray");
        auto *editor = dialog.attr<TrayMenuEditor>("tray_menu_editor");
        QVERIFY(editor);
        const QString imported = R"([["pins", "show"], ["screenshot", "hide"]])";
        // Keys missing from a file fall back to defaults, and another program may hold the default hotkeys.
        dialog.load_imported_settings({{"tray/menu_layout", imported}, {"app/hotkey", config_->get_hotkey()}, {"clipboard/hotkey", QString()}});
        QCOMPARE(editor->entries(), tray_layout::parse(imported));
        QCOMPARE(tray_layout::load(*config_), tray_layout::parse(imported));
    }

    // What the clipboard window's menu sets is on the clipboard page too, saved and reset with it.
    void theClipboardPageCarriesTheWindowMenuSettings() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(2, "clipboard");
        for (const auto &key : CLIPBOARD_BEHAVIOR_KEYS) QVERIFY2(dialog.behavior_control(key), qPrintable(key));
        auto *lines = qobject_cast<QComboBox *>(dialog.behavior_control("clipboard_display_lines"));
        auto *bar = qobject_cast<QComboBox *>(dialog.behavior_control("clipboard_group_bar_position"));
        auto *hide = qobject_cast<SwitchSettingCard *>(dialog.behavior_control("clipboard_hide_grouped_in_history"));
        auto *group_add = qobject_cast<QComboBox *>(dialog.behavior_control("clipboard_group_add_position"));
        auto *auto_paste = qobject_cast<SwitchSettingCard *>(dialog.behavior_control("clipboard_auto_paste"));
        auto *record_private = qobject_cast<SwitchSettingCard *>(dialog.behavior_control("clipboard_record_private"));
        auto *separator = dialog.attr<QComboBox>("clipboard_separator_combo");
        auto *custom = dialog.attr<QLineEdit>("clipboard_separator_edit");
        QVERIFY(lines && bar && hide && group_add && auto_paste && record_private && separator && custom);
        QCOMPARE(lines->count(), 5);
        // Beside the other group setting in List Display.
        QVERIFY(hide->parentWidget()->isAncestorOf(group_add));
        QCOMPARE(group_add->currentData().toString(), QString("bottom"));
        // In the first group beside the monitoring switch, where it is seen without scrolling.
        QCOMPARE(record_private->parentWidget(), dialog.attr_widget("clipboard_enabled_toggle")->parentWidget());
        // The history limit sits with the other data settings.
        auto *limit_spin = dialog.attr<QSpinBox>("clipboard_history_limit_spin");
        QVERIFY(limit_spin && dialog.attr_widget("_clipboard_single_file_toggle")->parentWidget()->isAncestorOf(limit_spin));
        QVERIFY(!record_private->isChecked());
        lines->setCurrentIndex(lines->findData(3));
        bar->setCurrentIndex(bar->findData(QString("left")));
        hide->setChecked(true);
        group_add->setCurrentIndex(group_add->findData(QString("top")));
        auto_paste->setChecked(false);
        record_private->setChecked(true);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_clipboard_group_add_position(), QString("top"));
        QCOMPARE(config_->get_clipboard_display_lines(), 3);
        QCOMPARE(config_->get_clipboard_group_bar_position(), QString("left"));
        QVERIFY(config_->get_clipboard_hide_grouped_in_history());
        QVERIFY(!config_->get_clipboard_auto_paste());
        QVERIFY(config_->get_clipboard_record_private());
        QVERIFY(dialog.saved_keys().contains("clipboard_display_lines"));

        // A separator outside the presets is typed beside Custom, \n for a line break.
        QVERIFY(custom->isHidden());
        separator->setCurrentIndex(separator->count() - 1);
        QVERIFY(!custom->isHidden());
        custom->setText("\\n--\\n");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_clipboard_multi_paste_separator(), QString("\n--\n"));
        QVERIFY(dialog.saved_keys().contains("clipboard_separator"));
        // Changed in the window's menu meanwhile, the page shows it when it opens again.
        config_->set_clipboard_multi_paste_separator(", ");
        config_->set_clipboard_image_size("large");
        dialog.hide();
        dialog.show();
        QCOMPARE(separator->currentData().toString(), QString(", "));
        QVERIFY(custom->isHidden());
        QCOMPARE(qobject_cast<QComboBox *>(dialog.behavior_control("clipboard_image_size"))->currentData().toString(), QString("large"));
        config_->set_clipboard_multi_paste_separator("; ");
        dialog.hide();
        dialog.show();
        QVERIFY(!custom->isHidden());
        QCOMPARE(custom->text(), QString("; "));

        reset_page(dialog);
        QCOMPARE(lines->currentData().toInt(), 1);
        QCOMPARE(bar->currentData().toString(), QString("top"));
        QVERIFY(!hide->isChecked());
        QCOMPARE(group_add->currentData().toString(), QString("bottom"));
        QVERIFY(auto_paste->isChecked());
        QVERIFY(!record_private->isChecked());
        QCOMPARE(separator->currentData().toString(), QString("\n"));
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_clipboard_display_lines(), 1);
        QCOMPARE(config_->get_clipboard_image_size(), QString("small"));
        QCOMPARE(config_->get_clipboard_multi_paste_separator(), QString("\n"));
        QVERIFY(!config_->get_clipboard_hide_grouped_in_history());
        QCOMPARE(config_->get_clipboard_group_add_position(), QString("bottom"));
        QVERIFY(!config_->get_clipboard_record_private());
        dialog.hide();
    }

    // The monthly quota of a pending test is the saved one: checked against it and counted into it.
    void pendingConfigUsesTheSavedQuota() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(4, "translation");
        auto *limit = qobject_cast<QLineEdit *>(dialog.provider_field_widgets->value("volcengine_translate_quota_limit").data());
        QVERIFY(limit);
        limit->setText("5");
        const auto fields = provider_fields::provider_fields(*dialog.translation_registry, "volcengine");
        const auto pending = provider_fields::pending_config(config_, fields, *dialog.provider_field_widgets);
        QCOMPARE(pending->get_translation_quota_limit("volcengine"), config_->get_translation_quota_limit("volcengine"));
        QCOMPARE(pending->get_translation_quota_enabled("volcengine"), config_->get_translation_quota_enabled("volcengine"));
        const auto before = config_->get_translation_usage_chars("volcengine");
        pending->add_translation_usage_chars("volcengine", 3);
        QCOMPARE(pending->get_translation_usage_chars("volcengine"), before + 3);
        QCOMPARE(config_->get_translation_usage_chars("volcengine"), before + 3);
        config_->settings().remove("translation/usage");
    }

    // One main hotkey per function, in the settings window's order. A conflicting hotkey keeps
    // its stored value; an empty screenshot hotkey keeps the old one, the others clear.
    void wizardHotkeyPageSkipsConflicts() {
        config_->set_hotkey("ctrl+1");
        config_->set_hotkey_2("f1");
        config_->set_translation_hotkey("");
        config_->set_pin_clipboard_hotkey("ctrl+2");
        HotkeyPage page(config_);
        auto edits = page.findChildren<HotkeyEdit *>();
        QCOMPARE(edits.size(), 5);
        QCOMPARE(edits[0]->text(), QString("ctrl+1"));
        QCOMPARE(edits[1]->text(), QString("ctrl+2"));
        // Translation taking the screenshot's key is not written.
        edits[3]->setText("ctrl+1");
        page.save();
        QCOMPARE(config_->get_hotkey(), QString("ctrl+1"));
        QCOMPARE(config_->get_translation_hotkey(), QString(""));
        edits[3]->setText("ctrl+7");
        edits[0]->setText("");
        edits[1]->setText("");
        page.save();
        QCOMPARE(config_->get_hotkey(), QString("ctrl+1"));
        QCOMPARE(config_->get_translation_hotkey(), QString("ctrl+7"));
        QCOMPARE(config_->get_pin_clipboard_hotkey(), QString(""));
        // The settings window's further slots stay as they are.
        QCOMPARE(config_->get_hotkey_2(), QString("f1"));
        config_->set_hotkey_2("");
    }

    void wizardReservesHiddenHotkeys() {
        QSettings settings(dir_.filePath("wizard-hidden.ini"), QSettings::IniFormat);
        settings.clear();
        ToolSettingsManager config(settings);
        const QStringList fullscreen{"ctrl+alt+f9", "", "", "ctrl+f10"};
        config.set_global_hotkeys("fullscreen_capture", fullscreen);
        config.set_hotkey_2("f1");
        HotkeyPage page(&config);
        auto *capture = page.findChild<HotkeyEdit *>();
        QVERIFY(capture);
        for (const auto &key : {"Alt+Ctrl+F9", "Ctrl+F10", "F1"}) {
            capture->setText(key);
            QVERIFY(!capture->validation_error().isEmpty());
            page.save();
            QCOMPARE(config.get_hotkey(), QString(SCREENSHOT_DEFAULT));
        }
        capture->setText("ctrl+f11");
        QVERIFY(capture->validation_error().isEmpty());
        page.save();
        QCOMPARE(config.get_hotkey(), QString("ctrl+f11"));
        QCOMPARE(config.get_global_hotkeys("fullscreen_capture"), fullscreen);
        QCOMPARE(config.get_hotkey_2(), QString("f1"));
    }

    // Saving off greys out the folder; the folder is written with the page.
    void wizardStoragePageSavesTheScreenshotFolder() {
        const QString folder = dir_.filePath("shots");
        StoragePage page(config_);
        auto *autosave = page.findChildren<WelcomeToggleSwitch *>().first();
        QLineEdit *path = nullptr;
        for (auto *edit : page.findChildren<QLineEdit *>())
            if (!edit->isReadOnly()) path = edit;
        QVERIFY(path);
        autosave->setChecked(false);
        QVERIFY(!path->isEnabled());
        autosave->setChecked(true);
        QVERIFY(path->isEnabled());
        path->setText(QDir::toNativeSeparators(folder));
        page.save();
        QCOMPARE(QDir::fromNativeSeparators(config_->get_screenshot_save_path()), folder);
        QVERIFY(QFileInfo(folder).isDir());
        QVERIFY(config_->get_screenshot_save_enabled());
        // The settings file it shows is where the settings are.
        bool shown = false;
        for (auto *edit : page.findChildren<QLineEdit *>())
            shown = shown || edit->text() == QDir::toNativeSeparators(data_location().settings_file());
        QVERIFY(shown);
        page.retranslate();
    }

    // Green mode moves the settings file between the program's folder and %APPDATA%, the
    // running program going on with the moved file.
    void greenModeMovesTheSettingsFile() {
        const DataLocation original = data_location();
        const auto restore = qScopeGuard([original] { set_data_location(original); });
        QTemporaryDir root;
        const QString program = root.filePath("program"), roaming = root.filePath("roaming");
        QDir().mkpath(program);
        QDir().mkpath(roaming + "/Jietuba");
        const QString appdata_file = roaming + "/Jietuba/settings.ini", beside_file = program + "/settings.ini";
        QSettings start(appdata_file, QSettings::IniFormat);
        ToolSettingsManager config(start);
        config.set_hotkey("ctrl+9");
        QVERIFY(data_folder::move_settings_file(config, true, program, roaming).isEmpty());
        QVERIFY(QFileInfo(beside_file).isFile());
        QVERIFY(!QFileInfo::exists(appdata_file));
        QVERIFY(data_location().beside_program);
        QCOMPARE(QDir::cleanPath(data_location().settings_file()), QDir::cleanPath(beside_file));
        QCOMPARE(QSettings(beside_file, QSettings::IniFormat).value("app/hotkey").toString(), QString("ctrl+9"));
        // Later writes go to the moved file, which the next start finds first.
        config.set_hotkey("ctrl+8");
        config.qsettings.sync();
        QCOMPARE(QSettings(beside_file, QSettings::IniFormat).value("app/hotkey").toString(), QString("ctrl+8"));
        QVERIFY(resolve_data_location(program, roaming).beside_program);
        // Again is nothing to do.
        QVERIFY(data_folder::move_settings_file(config, true, program, roaming).isEmpty());
        // Off, nothing is left beside the program.
        QVERIFY(data_folder::move_settings_file(config, false, program, roaming).isEmpty());
        QVERIFY(!QFileInfo::exists(beside_file));
        QCOMPARE(QSettings(appdata_file, QSettings::IniFormat).value("app/hotkey").toString(), QString("ctrl+8"));
        QVERIFY(!data_location().beside_program);
        QVERIFY(!resolve_data_location(program, roaming).beside_program);
        // A folder that cannot be made changes nothing.
        QFile blocker(root.filePath("blocked"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        QVERIFY(!data_folder::folder_writable(root.filePath("blocked")));
        QVERIFY(!data_folder::move_settings_file(config, true, root.filePath("blocked"), roaming).isEmpty());
        QVERIFY(QFileInfo(appdata_file).isFile());
        QVERIFY(!data_location().beside_program);
    }

    // All global mouse shortcuts save; conflicting actions keep their stored bindings.
    void wizardMousePageSavesBindingsAndSkipsConflicts() {
        const auto restore = qScopeGuard([this] {
            for (const auto &action : QUICK_CAPTURE_ACTIONS()) config_->set_app_setting(QString("quick_capture_") + action.key, action.binding);
        });
        config_->set_app_setting("quick_capture_scan_code", "ctrl+alt+dragright");
        MouseShortcutPage page(config_);
        const auto editors = page.findChildren<MouseBindingEditor *>();
        QCOMPARE(editors.size(), qsizetype(QUICK_CAPTURE_ACTIONS().size()));
        const auto copy = editors[0], pin = editors[1], ocr = editors[3];
        const QString gesture = ON_MAC ? "alt+win+dragleft" : "win+dragleft";
        QCOMPARE(pin->currentData(), gesture);
        QLabel *conflict = nullptr;
        for (auto *label : page.findChildren<QLabel *>())
            if (label->styleSheet().contains("#D9534F")) conflict = label;
        QVERIFY(conflict && conflict->isHidden());
        // Taking the scan action's gesture is a conflict too.
        ocr->setBinding("ctrl+alt+dragright");
        QVERIFY(!conflict->isHidden());
        QVERIFY(conflict->text().contains(settings_tr("Scan QR code / barcode")));
        page.save();
        QCOMPARE(get_quick_capture_binding(config_, "ocr"), QString(""));
        QCOMPARE(get_quick_capture_binding(config_, "scan_code"), QString("ctrl+alt+dragright"));
        ocr->setBinding("ctrl+win+dragleft");
        copy->setBinding(gesture);
        QVERIFY(conflict->text().contains(settings_tr("Pin to Screen")));
        page.save();
        QCOMPARE(get_quick_capture_binding(config_, "ocr"), QString("ctrl+win+dragleft"));
        QCOMPARE(get_quick_capture_binding(config_, "copy"), QString(""));
        QCOMPARE(get_quick_capture_binding(config_, "pin"), gesture);
        pin->setBinding("");
        QVERIFY(conflict->isHidden());
        page.save();
        QCOMPARE(get_quick_capture_binding(config_, "copy"), gesture);
        QCOMPARE(get_quick_capture_binding(config_, "pin"), QString(""));
        editors[2]->setBinding("shift+win+dragmiddle");
        editors[5]->setBinding("alt+win+dragx1");
        editors[6]->setBinding("ctrl+win+dragx2");
        editors[7]->setBinding("ctrl+alt+dragmiddle");
        auto *formula = page.findChild<MouseBindingEditor *>("WizardMouse_formula_recognize");
        QVERIFY(formula && formula->currentData().isEmpty());
        formula->setBinding("ctrl+shift+dragleft");
        page.save();
        QCOMPARE(get_quick_capture_binding(config_, "formula_recognize"), QString("ctrl+shift+dragleft"));
        QCOMPARE(get_quick_capture_binding(config_, "copy_pin"), QString("shift+win+dragmiddle"));
        QCOMPARE(get_quick_capture_binding(config_, "scan_code"), QString("alt+win+dragx1"));
        QCOMPARE(get_quick_capture_binding(config_, "edit"), QString("ctrl+win+dragx2"));
        QCOMPARE(get_quick_capture_binding(config_, "long_screenshot"), QString("ctrl+alt+dragmiddle"));
    }

    // Automatic updates share the autostart card on the finish page, on unless turned off, and only
    // in builds that can replace their own program.
    void wizardFinishPageStoresTheAutoUpdate() {
        const auto restore = qScopeGuard([this] {
            set_helper_source_for_test({});
            config_->set_app_setting("auto_update", true);
        });
        {
            FinishPage page(config_);
            QCOMPARE(page.findChild<WelcomeToggleSwitch *>("autoUpdateSwitch") != nullptr, updater_bundled());
        }
        set_helper_source_for_test(QCoreApplication::applicationFilePath());
        FinishPage page(config_);
        auto *toggle = page.findChild<WelcomeToggleSwitch *>("autoUpdateSwitch");
        QVERIFY(toggle);
        QVERIFY(toggle->isChecked());
        // Still four cards: the autostart card holds both switches.
        QCOMPARE(page.findChildren<WelcomeToggleSwitch *>().size(), 5);
        QCOMPARE(toggle->parentWidget()->objectName(), QString("SettingRow"));
        toggle->setChecked(false);
        page.save_preferences();
        QVERIFY(!config_->get_auto_update());
        FinishPage again(config_);
        QVERIFY(!again.findChild<WelcomeToggleSwitch *>("autoUpdateSwitch")->isChecked());
    }

    // Finishing passes on only a change made on the page, through the startup task: never the stored
    // switch, a locked task or a desktop shortcut to the package's program.
    void wizardFinishPageChangesOnlyWhatWasChanged() {
        using State = startup_task::State;
        const QString wizard_done = config_->get_welcome_wizard_done();
        const auto restore = qScopeGuard([this, wizard_done] { config_->set_welcome_wizard_done(wizard_done); });
        const bool stored = config_->get_autostart_enabled();
        FakeStartupTask fake(State::Enabled);
        const auto finish = [this](std::optional<bool> on) {
            FinishPage page(config_);
            QTRY_VERIFY(page.findChild<StartupTaskSwitch *>()->state());
            if (on) finish_autostart_switch(page)->setChecked(*on);
            page.save();
        };
        finish(std::nullopt);
        QTest::qWait(50);
        QCOMPARE(fake.changes(), 0);
        // The change finishes after the page has gone.
        finish(false);
        QTRY_COMPARE(fake.state.load(), State::Disabled);
        QCOMPARE(fake.disables.load(), 1);
        finish(true);
        QTRY_COMPARE(fake.state.load(), State::Enabled);
        QCOMPARE(fake.enables.load(), 1);
        fake.state = State::DisabledByUser;
        finish(true);
        QTest::qWait(50);
        QCOMPARE(fake.changes(), 2);
        QCOMPARE(fake.state.load(), State::DisabledByUser);
        QCOMPARE(config_->get_autostart_enabled(), stored);
        QVERIFY(QDir(QDir(test_sandbox_dir()).filePath("Desktop")).entryList(QDir::Files).isEmpty());
    }

    // The finish page with the update switch, and the Store build's with the longest startup task
    // text: every card fits its panel and every text keeps its full size in every language.
    void wizardFinishPageFitsEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("Needs desktop fonts.");
        const QString language = I18nManager::get_current_language();
        const int scale = get_dialog_scale().percent();
        const QString saved_language = config_->get_language();
        set_helper_source_for_test(QCoreApplication::applicationFilePath());
        const auto restore = qScopeGuard([&] {
            set_helper_source_for_test({});
            get_dialog_scale().set_percent(scale);
            config_->set_language(saved_language);
            I18nManager::load_language(language);
        });
        QStringList problems;
        for (const bool store : {false, true})
        for (int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const QString &lang : {QString("zh"), QString("zh_TW"), QString("en"), QString("ja"), QString("ko"), QString("ru")}) {
                config_->set_language(lang);
                std::optional<FakeStartupTask> fake;
                if (store) fake.emplace(startup_task::State::DisabledByUser);
                WelcomeWizard wizard(config_);
                wizard.setAttribute(Qt::WA_DontShowOnScreen);
                wizard.show();
                wizard.go_to_page(WelcomeWizard::PAGE_COUNT - 1);
                QTest::qWait(80);
                auto *page = wizard.findChild<FinishPage *>();
                QVERIFY(page);
                if (store) {
                    QTRY_VERIFY(page->findChild<StartupTaskSwitch *>()->state());
                    QApplication::processEvents();
                } else {
                    QVERIFY(page->findChild<WelcomeToggleSwitch *>("autoUpdateSwitch")->isVisible());
                }
                const QString where = QString("%1 %2%%3").arg(lang).arg(percent).arg(store ? ", Store" : "");
                auto *panel = page->findChild<QFrame *>("ContentPanel");
                QVERIFY(panel);
                // A layout given less than it needs squeezes its cards and cuts their texts.
                const auto find_problems = [&] {
                    QStringList found;
                    const int needed = panel->layout()->totalHeightForWidth(panel->width());
                    if (needed > panel->height()) found << QString("%1: cards need %2, panel has %3").arg(where).arg(needed).arg(panel->height());
                    for (auto *label : page->findChildren<QLabel *>()) {
                        if (!label->isVisible()) continue;
                        if (!page->rect().contains(QRect(label->mapTo(page, QPoint()), label->size()))) found << QString("%1: %2 leaves the page").arg(where, label->text());
                        const int height = label->wordWrap() ? label->heightForWidth(label->width()) : label->sizeHint().height();
                        if (label->height() < height)
                            found << QString("%1: %2 needs height %3, has %4 at width %5").arg(where, label->text()).arg(height).arg(label->height()).arg(label->width());
                        if (!label->wordWrap() && label->width() < label->sizeHint().width())
                            found << QString("%1: %2 needs width %3, has %4").arg(where, label->text()).arg(label->sizeHint().width()).arg(label->width());
                    }
                    return found;
                };
                // The Store page's text comes from a thread and a wrapped text takes a second layout
                // pass for its height, so the layout settles a few event loops after the state shows.
                QStringList found = find_problems();
                for (int waited = 0; !found.isEmpty() && waited < 2000; waited += 20) {
                    QTest::qWait(20);
                    found = find_problems();
                }
                problems << found;
                const QString out = qEnvironmentVariable("JIETUBA_SETTINGS_SHOTS");
                if (!out.isEmpty() && percent == 100) QVERIFY(wizard.grab().save(QDir(out).filePath(QString("finish_%1%2.png").arg(lang, store ? "_store" : ""))));
                wizard.hide();
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // The wizard's steps, buttons and pages respond and paint; nothing here closes or finishes
    // it, since the finish page writes the Run key and the desktop shortcut.
    void wizardStepsButtonsAndPagesWork() {
        WelcomeWizard wizard(config_);
        wizard.show();
        QVERIFY(QTest::qWaitForWindowExposed(&wizard));
        auto steps = wizard.findChildren<StepItem *>();
        QCOMPARE(steps.size(), ON_MAC ? 6 : 5);
        QTest::mouseClick(steps[2], Qt::LeftButton);
        QCOMPARE(wizard.current_page(), 2);
        steps[1]->setFocus();
        QTest::keyClick(steps[1], Qt::Key_Space);
        QCOMPARE(wizard.current_page(), 1);
        QTest::keyClick(steps[3], Qt::Key_Return);
        QCOMPARE(wizard.current_page(), 3);
        QTest::keyClick(steps[3], Qt::Key_A);
        QCOMPARE(wizard.current_page(), 3);
        QEnterEvent enter(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
        QApplication::sendEvent(steps[0], &enter);
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(steps[0], &leave);
        const auto button = [&wizard](const char *text) -> QPushButton * {
            for (auto *candidate : wizard.findChildren<QPushButton *>())
                if (candidate->text() == welcome_tr(text) && candidate->isVisible()) return candidate;
            return nullptr;
        };
        button("上一步")->click();
        QCOMPARE(wizard.current_page(), 2);
        button("下一步")->click();
        QCOMPARE(wizard.current_page(), 3);
        // Every page paints, the finish page through its whole completion animation.
        for (int page = 0; page < wizard.page_count(); ++page) {
            wizard.go_to_page(page);
            QApplication::processEvents();
            QVERIFY(!wizard.grab().isNull());
        }
        QVERIFY(button("完成"));
        QVERIFY(!button("跳过"));
        QElapsedTimer animation;
        animation.start();
        while (animation.elapsed() < 1400) {
            QTest::qWait(60);
            QVERIFY(!wizard.grab().isNull());
        }
        wizard.hide();
    }

    // Neither window has a confirm button, so Enter in one of its inputs presses nothing.
    void enterInAnInputPressesNoButton() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.show();
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        auto *limit = dialog.attr<QSpinBox>("clipboard_history_limit_spin");
        QVERIFY(limit);
        dialog.content_stack->setCurrentIndex(2);
        QTRY_VERIFY(limit->isVisible());
        limit->setFocus();
        int clicks = 0;
        for (auto *button : dialog.findChildren<QPushButton *>()) connect(button, &QPushButton::clicked, &dialog, [&clicks] { ++clicks; });
        limit->selectAll();
        QTest::keyClicks(limit, "321");
        QTest::keyClick(limit, Qt::Key_Return);
        QCOMPARE(limit->value(), 321);
        QCOMPARE(clicks, 0);
        QCOMPARE(dialog.content_stack->currentIndex(), 2);
        // A text input, on the translation page.
        dialog.content_stack->setCurrentIndex(4);
        LineEdit *key = nullptr;
        for (auto *edit : dialog.content_stack->widget(4)->findChildren<LineEdit *>())
            if (edit->isVisible()) key = edit;
        QVERIFY(key);
        key->setFocus();
        QTest::keyClick(key, Qt::Key_Return);
        QCOMPARE(clicks, 0);
        QCOMPARE(dialog.content_stack->currentIndex(), 4);
        dialog.close();

        WelcomeWizard wizard(config_);
        wizard.show();
        wizard.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&wizard));
        wizard.go_to_page(3);
        QApplication::processEvents();
        for (auto *button : wizard.findChildren<QPushButton *>()) {
            // Skip would finish the wizard, which writes the Run key.
            button->disconnect(&wizard);
            connect(button, &QPushButton::clicked, &wizard, [&clicks] { ++clicks; });
        }
        LineEdit *path = nullptr;
        for (auto *edit : wizard.findChildren<LineEdit *>())
            if (edit->isVisible()) path = edit;
        QVERIFY(path);
        path->setFocus();
        QTest::keyClick(path, Qt::Key_Return);
        QCOMPARE(clicks, 0);
        wizard.hide();
    }

    // "Reset This Page" asks, then puts the shown page back to the defaults and saves them.
    void resettingAPageRestoresItsDefaults() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        QPushButton *reset = nullptr;
        for (auto *button : dialog.findChildren<QPushButton *>())
            if (button->text() == settings_tr("Reset This Page")) reset = button;
        QVERIFY(reset);
        // The information page has nothing to reset, so the button leaves the title row there.
        dialog.on_nav_changed(8, "about");
        QVERIFY(reset->isHidden());
        const auto &defaults = config_->app_defaults();
        dialog.on_nav_changed(0, "shortcuts");
        auto *hotkey = dialog.attr<HotkeyEdit>("hotkey_input");
        QVERIFY(hotkey);
        hotkey->setText("ctrl+alt+9");
        // Declining changes nothing.
        answer_next(false);
        reset->click();
        QCOMPARE(hotkey->text(), QString("ctrl+alt+9"));
        answer_next(true);
        reset->click();
        QCOMPARE(hotkey->text(), defaults.value("hotkey").toString());
        dialog.on_nav_changed(5, "log");
        auto *level = dialog.attr<QComboBox>("log_level_combo");
        QVERIFY(level);
        level->setCurrentIndex(level->findText(defaults.value("log_level").toString()) == 0 ? 1 : 0);
        answer_next(true);
        reset->click();
        QCOMPARE(level->currentText(), defaults.value("log_level").toString());
        QCOMPARE(config_->get_log_level(), defaults.value("log_level").toString());
        dialog.on_nav_changed(14, "saving");
        auto *format = dialog.attr<QComboBox>("screenshot_format_combo");
        QVERIFY(format);
        format->setCurrentIndex(format->count() - 1);
        answer_next(true);
        reset->click();
        QCOMPARE(format->currentText().toUpper(), defaults.value("screenshot_format").toString().toUpper());
        dialog.on_nav_changed(1, "capture");
        // The quick actions group sits on the screenshot page and resets with it.
        auto *text_on_top = dialog.attr<SwitchSettingCard>("text_always_on_top_toggle");
        QVERIFY(text_on_top);
        text_on_top->setChecked(!defaults.value("text_always_on_top").toBool());
        answer_next(true);
        reset->click();
        QCOMPARE(text_on_top->isChecked(), defaults.value("text_always_on_top").toBool());
        // Every other page resets too.
        const std::pair<int, const char *> pages[] = {{3, "appearance"}, {4, "translation"}, {6, "other"}, {10, "mouse"}, {11, "pin"},
                                                      {12, "screen_annotation"}};
        for (const auto &[index, route] : pages) {
            dialog.on_nav_changed(index, route);
            QCOMPARE(dialog.content_stack->currentIndex(), index);
            answer_next(true);
            reset->click();
        }
        // Unknown pages are ignored.
        dialog.on_nav_changed(42);
        QCOMPARE(dialog.content_stack->currentIndex(), 12);
    }

    void voiceRefreshPreservesPendingEditsAndUnavailablePreferences() {
#ifndef Q_OS_WIN
        QSKIP("the system lists the voices there, not the registry");
#endif
        const QString root = QString("HKEY_CURRENT_USER\\Software\\jietuba_tests\\refresh_speech_%1").arg(QCoreApplication::applicationPid());
        const QString category = root + "\\Voices";
        const QString token_a = category + "\\Tokens\\A", token_b = category + "\\Tokens\\B";
        const auto add_voice = [category](const QString &key, const QString &name) {
            QSettings registry(category, QSettings::NativeFormat);
            registry.setValue("Tokens/" + key + "/Default", name);
            registry.setValue("Tokens/" + key + "/Attributes/Language", "804");
        };
        add_voice("A", "Voice A");
        add_voice("B", "Voice B");
        SpeechService::set_voice_categories({category});
        config_->set_speech_voices({"zh=" + token_a});
        const auto restore = qScopeGuard([this, root] {
            SpeechService::reset_instance();
            SpeechService::set_voice_categories({});
            QSettings("HKEY_CURRENT_USER\\Software\\jietuba_tests", QSettings::NativeFormat).remove(root.section('\\', -1));
            config_->set_speech_voices({});
            config_->set_speech_rate(0);
            config_->set_speech_volume(100);
        });
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(4, "translation");
        QTRY_COMPARE(dialog.speech_voice_combos.size(), size_t(1));
        QPointer<QComboBox> chinese = dialog.speech_voice_combos.front().second;
        QCOMPARE(chinese->currentData().toString(), token_a);
        QVERIFY(!dialog.has_unsaved_changes());

        // A refresh uses the selections present when its result arrives, including unsaved edits.
        add_voice("C", "Voice C");
        dialog.refresh_external_state();
        chinese->setCurrentIndex(chinese->findData(token_b));
        auto *rate = qobject_cast<QComboBox *>(dialog.behavior_control("speech_rate"));
        auto *volume = qobject_cast<QComboBox *>(dialog.behavior_control("speech_volume"));
        rate->setCurrentIndex(rate->findData(4));
        volume->setCurrentIndex(volume->findData(60));
        QTRY_VERIFY(!chinese);
        chinese = dialog.speech_voice_combos.front().second;
        QCOMPARE(chinese->currentData().toString(), token_b);
        QCOMPARE(qobject_cast<QComboBox *>(dialog.behavior_control("speech_rate"))->currentData().toInt(), 4);
        QCOMPARE(qobject_cast<QComboBox *>(dialog.behavior_control("speech_volume"))->currentData().toInt(), 60);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_speech_voices(), QStringList{"zh=" + token_b});
        QSignalSpy saved(&dialog, &SettingsDialog::settings_applied);

        QSettings(category, QSettings::NativeFormat).remove("Tokens/B");
        dialog.refresh_external_state();
        QTRY_VERIFY(!chinese);
        chinese = dialog.speech_voice_combos.front().second;
        QCOMPARE(chinese->currentIndex(), 0);
        QVERIFY(!dialog.has_unsaved_changes());
        QTest::qWait(350);
        QCOMPARE(config_->get_speech_voices(), QStringList{"zh=" + token_b});
        QCOMPARE(saved.count(), 0);

        // Removing a whole language also keeps its preference, which returns with the voice.
        QSettings(category, QSettings::NativeFormat).remove("Tokens");
        dialog.refresh_external_state();
        QTRY_VERIFY(dialog.speech_voice_combos.empty());
        QVERIFY(!dialog.has_unsaved_changes());
        add_voice("B", "Voice B");
        dialog.refresh_external_state();
        QTRY_COMPARE(dialog.speech_voice_combos.size(), size_t(1));
        QCOMPARE(dialog.speech_voice_combos.front().second->currentData().toString(), token_b);
        QVERIFY(!dialog.has_unsaved_changes());
        QCOMPARE(saved.count(), 0);
        add_voice("A", "Voice A");
        QSettings(category, QSettings::NativeFormat).remove("Tokens/B");
        chinese = dialog.speech_voice_combos.front().second;
        dialog.refresh_external_state();
        QTRY_VERIFY(!chinese);
        chinese = dialog.speech_voice_combos.front().second;
        QCOMPARE(chinese->currentIndex(), 0);
        // Explicitly choosing the already displayed Auto clears the missing preference.
        QVERIFY(QMetaObject::invokeMethod(chinese, "activated", Q_ARG(int, 0)));
        QTRY_VERIFY(config_->get_speech_voices().isEmpty());
        QCOMPARE(saved.count(), 1);
    }

    // Every page in every language at the window's minimum width; the shortcut pages are tables that
    // scroll sideways below the default width.
    void everyPageFitsEveryLanguageAtTheMinimumWidth() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        auto &scale = get_dialog_scale();
        const int percent_before = scale.percent();
        const QString language = I18nManager::get_current_language();
        // With the updater helper, so the update switch is measured too.
        set_helper_source_for_test(QCoreApplication::applicationFilePath());
        const auto restore = qScopeGuard([&scale, percent_before, language] {
            set_helper_source_for_test({});
            scale.set_percent(percent_before);
            I18nManager::load_language(language);
        });
        // The developer page has no navigation item.
        const std::pair<int, const char *> pages[] = {{1, "capture"}, {14, "saving"}, {11, "pin"}, {12, "screen_annotation"}, {2, "clipboard"}, {4, "translation"},
                                                      {3, "appearance"}, {13, "tray"}, {5, "log"}, {6, "other"}, {8, "about"}, {7, nullptr}};
        QStringList problems;
        for (const int percent : {100, 150, 200}) {
            scale.set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                SettingsDialog dialog(config_, config_->get_hotkey());
                // Wider than any screen, so the minimum is not capped at this one's width.
                dialog.fit_to_available({4000, dialog.height()});
                dialog.build_all_pages();
                dialog.resize(0, dialog.height());
                dialog.show();
                QCOMPARE(dialog.width(), dialog.minimumWidth());
                for (const auto &[index, route] : pages) {
                    if (route) dialog.on_nav_changed(index, route);
                    else dialog.content_stack->setCurrentIndex(index);
                    QApplication::processEvents();
                    const QString where = QString("%1 at %2%, page %3").arg(code).arg(percent).arg(index);
                    // A layout given less than its minimum cuts a title short or pushes controls out of their card.
                    const auto check = [&problems, &where](QWidget *widget, const QString &name) {
                        const int needs = widget->layout()->totalMinimumSize().width();
                        if (needs > widget->width()) problems << QString("%1: %2 needs %3, has %4").arg(where, name).arg(needs).arg(widget->width());
                    };
                    check(&dialog, "the window");
                    auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
                    QVERIFY(scroll);
                    if (scroll->horizontalScrollBar()->maximum() > 0) problems << where + ": the page scrolls sideways";
                    if (index == 8) {
                        auto *feedback = scroll->widget()->findChild<QPushButton *>("aboutFeedbackButton");
                        auto *license = scroll->widget()->findChild<QPushButton *>("aboutLicenseButton");
                        auto *star = scroll->widget()->findChild<QPushButton *>("aboutRepositoryLink");
                        QVERIFY(feedback && license && star);
                        if (feedback->width() < feedback->sizeHint().width() || feedback->y() <= license->geometry().bottom() ||
                            feedback->x() != license->x() || feedback->width() != license->width() ||
                            feedback->mapTo(scroll->widget(), QPoint(feedback->width(), 0)).x() >= scroll->viewport()->width()) {
                            problems << where + ": the feedback button does not fit under the license button";
                        }
                        if (star->width() < star->sizeHint().width() || star->geometry().right() >= scroll->viewport()->width()) {
                            problems << where + ": the Star link does not fit";
                        }
                    }
                    for (auto *widget : scroll->widget()->findChildren<QWidget *>()) {
                        if (!widget->layout() || !widget->isVisible()) continue;
                        auto *card = qobject_cast<SettingCard *>(widget);
                        check(widget, card ? card->titleLabel->text() : QString(widget->metaObject()->className()));
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // Folder choices go through a folder dialog; "open" hands the folder to the desktop.
    void saveAndLogFoldersAreChosenAndOpened() {
        QTemporaryDir chosen;
        // Opening creates the folders, so they point into the test's own directory.
        config_->set_screenshot_save_path(dir_.filePath("captures"));
        config_->set_log_dir(dir_.filePath("logs"));
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        const auto answer = [&](bool accept) { answer_folder_dialog(&dialog, accept ? chosen.path() : QString()); };
        const auto label_text = [&dialog](const char *name) { return QDir::cleanPath(dialog.attr_widget(name)->property("text").toString()); };
        const QString save_before = label_text("save_path_lbl");
        answer(false);
        dialog.change_save_dir();
        QCOMPARE(label_text("save_path_lbl"), save_before);
        answer(true);
        dialog.change_save_dir();
        QCOMPARE(label_text("save_path_lbl"), QDir::cleanPath(chosen.path()));
        // Recordings go to the screenshots' folder, so their row shows the new one at once.
        QCOMPARE(QDir::cleanPath(dialog.attr<SettingCard>("recording_location_card")->contentLabel->text()), QDir::cleanPath(chosen.path()));
        answer(true);
        dialog.change_log_dir();
        QCOMPARE(label_text("path_lbl"), QDir::cleanPath(chosen.path()));
        UrlCatcher catcher;
        QDesktopServices::setUrlHandler("file", &catcher, "open");
        auto *path_card = qobject_cast<SettingCard *>(dialog.attr_widget("save_path_lbl")->parentWidget());
        QVERIFY(path_card);
        path_card->findChildren<QPushButton *>().last()->click();
        dialog.open_log_dir();
        QDesktopServices::unsetUrlHandler("file");
        QCOMPARE(catcher.urls.size(), 2);
        QCOMPARE(QDir::cleanPath(catcher.urls[0].toLocalFile()), QDir::cleanPath(chosen.path()));
        QCOMPARE(QDir::cleanPath(catcher.urls[1].toLocalFile()), QDir::cleanPath(config_->get_log_dir()));
    }

    void regularSavesAskOrGoToAFolder_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("normal");
        QTest::newRow("collages") << "collage" << "ask";
        QTest::newRow("recordings") << "recording" << "screenshot";
        QTest::newRow("recognition results") << "recognition" << "ask";
        QTest::newRow("clipboard") << "clipboard" << "ask";
    }

    // Whether a save opens the save window and, when it does not, where the file goes: Custom asks for a folder and shows
    // it under its title. Cancelling a switch to it goes back, cancelling a later pick keeps the folder, and Reset This
    // Page goes back to the default.
    void regularSavesAskOrGoToAFolder() {
        QFETCH(QString, kind);
        QFETCH(QString, normal);
        const QString location = kind + "_save_location";
        const QString path = kind + "_save_path";
        const auto restore = qScopeGuard([&] {
            config_->set_app_setting(location, normal);
            config_->set_app_setting(path, QString());
        });
        QCOMPARE(config_->get_app_setting(location).toString(), normal);
        // As 2.2.7 and later stored it for recordings.
        config_->set_app_setting(location, "ask");
        QTemporaryDir chosen;
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        dialog.on_nav_changed(14, "saving");
        auto *how = dialog.attr<QComboBox>(kind + "_location_how");
        auto *combo = dialog.attr<QComboBox>(kind + "_location_combo");
        auto *card = dialog.attr<SettingCard>(kind + "_location_card");
        auto *open = dialog.attr<QPushButton>(kind + "_location_open");
        QVERIFY(how && combo && card && open);
        QCOMPARE(how->currentData().toString(), QString("ask"));
        QVERIFY(!card->isVisible());
        const auto stored = [&] {
            dialog.apply_settings();
            return config_->get_app_setting(location).toString();
        };
        QTest::keyClick(how, Qt::Key_Down);
        QCOMPARE(how->currentData().toString(), QString("direct"));
        QTRY_VERIFY(card->isVisible() && open->isVisible());
        QCOMPARE(combo->currentData().toString(), QString("screenshot"));
        QCOMPARE(stored(), QString("screenshot"));
        const QString shots = config_->get_screenshot_save_path();
        QCOMPARE(card->contentLabel->text(), shots);
        const auto answer = [&](bool accept) { answer_folder_dialog(&dialog, accept ? chosen.path() : QString()); };
        answer(false);
        QTest::keyClick(combo, Qt::Key_Down);
        QCOMPARE(combo->currentData().toString(), QString("screenshot"));
        QCOMPARE(card->contentLabel->text(), shots);
        answer(true);
        QTest::keyClick(combo, Qt::Key_Down);
        QCOMPARE(combo->currentData().toString(), QString("custom"));
        const auto shown_folder = [card] { return QDir::cleanPath(QDir::fromNativeSeparators(card->contentLabel->text())); };
        QCOMPARE(shown_folder(), QDir::cleanPath(chosen.path()));
        UrlCatcher catcher;
        QDesktopServices::setUrlHandler("file", &catcher, "open");
        open->click();
        QDesktopServices::unsetUrlHandler("file");
        QCOMPARE(catcher.urls.size(), 1);
        QCOMPARE(QDir::cleanPath(catcher.urls[0].toLocalFile()), QDir::cleanPath(chosen.path()));
        QCOMPARE(stored(), QString("custom"));
        QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(config_->get_app_setting(path).toString())), QDir::cleanPath(chosen.path()));
        // Custom picked again from its list, as the popup does it.
        answer(false);
        emit combo->activated(combo->currentIndex());
        QCOMPARE(combo->currentData().toString(), QString("custom"));
        QCOMPARE(shown_folder(), QDir::cleanPath(chosen.path()));
        // Back to the save window and to the folder again.
        how->setCurrentIndex(how->findData("ask"));
        QCOMPARE(stored(), QString("ask"));
        QTRY_VERIFY(!card->isVisible());
        how->setCurrentIndex(how->findData("direct"));
        QCOMPARE(stored(), QString("custom"));
        QCOMPARE(shown_folder(), QDir::cleanPath(chosen.path()));
        // A change made elsewhere shows after a refresh.
        for (const char *value : {"ask", "screenshot", "custom"}) {
            config_->set_app_setting(location, value);
            dialog.refresh_settings();
            QCOMPARE(how->currentData().toString(), QString(qstrcmp(value, "ask") == 0 ? "ask" : "direct"));
            QCOMPARE(stored(), QString(value));
        }
        reset_page(dialog);
        QCOMPARE(how->currentData().toString(), normal == "ask" ? QString("ask") : QString("direct"));
        QCOMPARE(stored(), normal);
        QCOMPARE(card->contentLabel->text(), config_->get_screenshot_save_path());
    }

    // Quick Save saves as auto-save does or by settings of its own, which start as auto-save's and are then left alone.
    void quickSaveTakesSettingsOfItsOwn() {
        QSettings settings(dir_.filePath("quick-save.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        QTemporaryDir shots, chosen;
        config.set_screenshot_save_path(QDir::toNativeSeparators(shots.path()));
        config.set_screenshot_format("JPG");
        config.set_screenshot_quality(70);
        config.set_png_compression("high");
        config.set_pdf_page_size("a4_landscape");
        config.set_screenshot_save_original_enabled(true);
        SettingsDialog dialog(&config, config.get_hotkey());
        dialog.build_all_pages();
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        dialog.on_nav_changed(14, "saving");
        auto *mode = dialog.attr<QComboBox>("quick_save_mode_combo");
        auto *path = dialog.attr<SettingCard>("quick_save_path_card");
        QVERIFY(mode && path);
        QCOMPARE(mode->currentData().toString(), QString("auto"));
        const auto shown = [&dialog] {
            QStringList names;
            for (const char *name : {"quick_save_path_card", "quick_save_format_combo", "quick_save_png_compression_combo", "quick_save_quality_slider",
                                     "quick_save_pdf_page_size_combo", "quick_save_original_toggle"})
                if (dialog.attr_widget(name)->isVisible()) names << QString(name).mid(11).section('_', 0, 0);
            return names;
        };
        QCOMPARE(shown(), QStringList());
        QTest::keyClick(mode, Qt::Key_Down);
        QCOMPARE(mode->currentData().toString(), QString("custom"));
        QTRY_COMPARE(shown(), QStringList({"path", "format", "quality", "original"}));
        dialog.apply_settings();
        QCOMPARE(config.get_quick_save_mode(), QString("custom"));
        QCOMPARE(QDir(config.get_quick_save_path()), QDir(shots.path()));
        QCOMPARE(config.get_quick_save_format(), QString("JPG"));
        QCOMPARE(config.get_quick_save_quality(), 70);
        QCOMPARE(config.get_quick_save_png_compression(), QString("high"));
        QCOMPARE(config.get_quick_save_pdf_page_size(), QString("a4_landscape"));
        QVERIFY(config.get_quick_save_original_enabled());

        auto *format = dialog.attr<QComboBox>("quick_save_format_combo");
        format->setCurrentIndex(format->findData("PDF"));
        QTRY_COMPARE(shown(), QStringList({"path", "format", "pdf", "original"}));
        format->setCurrentIndex(format->findData("PNG"));
        QTRY_COMPARE(shown(), QStringList({"path", "format", "png", "original"}));
        auto *change = path->findChildren<QPushButton *>().first();
        answer_folder_dialog(&dialog, QString());
        change->click();
        QCOMPARE(QDir(path->contentLabel->text()), QDir(shots.path()));
        answer_folder_dialog(&dialog, chosen.path());
        change->click();
        QCOMPARE(QDir(path->contentLabel->text()), QDir(chosen.path()));
        // Auto-save's settings are not touched, and choosing Custom again does not copy them over.
        mode->setCurrentIndex(mode->findData("auto"));
        QTRY_COMPARE(shown(), QStringList());
        QTest::keyClick(mode, Qt::Key_Down);
        dialog.apply_settings();
        QCOMPARE(QDir(config.get_quick_save_path()), QDir(chosen.path()));
        QCOMPARE(config.get_quick_save_format(), QString("PNG"));
        QCOMPARE(config.get_screenshot_format(), QString("JPG"));
        QCOMPARE(QDir(config.get_screenshot_save_path()), QDir(shots.path()));

        // Another window shows what was stored.
        {
            SettingsDialog again(&config, config.get_hotkey());
            again.build_all_pages();
            QCOMPARE(again.attr<QComboBox>("quick_save_mode_combo")->currentData().toString(), QString("custom"));
            QCOMPARE(again.attr<QComboBox>("quick_save_format_combo")->currentData().toString(), QString("PNG"));
            QCOMPARE(again.attr<ValueSlider>("quick_save_quality_slider")->value(), 70);
            QCOMPARE(QDir(again.attr<SettingCard>("quick_save_path_card")->contentLabel->text()), QDir(chosen.path()));
        }
        reset_page(dialog);
        dialog.apply_settings();
        QCOMPARE(config.get_quick_save_mode(), QString("auto"));
        QCOMPARE(config.get_quick_save_path(), QString());
        QCOMPARE(config.get_quick_save_quality(), 85);
        QVERIFY(!config.get_quick_save_original_enabled());
    }

    // An in-app shortcut taken by another one in the same window asks before moving it over.
    void inAppShortcutConflictsAskBeforeReplacing() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        InAppKeyEdit *first = nullptr, *second = nullptr;
        for (const auto &[key, edit] : dialog.inapp_edits) {
            if (first || dialog.inapp_groups.value(key) == "clipboard") continue;
            for (const auto &[other_key, other] : dialog.inapp_edits) {
                if (other_key != key && dialog.inapp_groups.value(other_key) == dialog.inapp_groups.value(key)) {
                    first = edit;
                    second = other;
                    break;
                }
            }
        }
        QVERIFY(first && second);
        first->setText("ctrl+alt+k");
        // Declining keeps the other one and restores this one's saved value.
        const QString saved = second->text();
        answer_next(false);
        second->setText("ctrl+alt+k");
        QCOMPARE(first->text(), QString("ctrl+alt+k"));
        QCOMPARE(second->text(), saved);
        // Accepting moves the shortcut: the other one is cleared.
        answer_next(true);
        second->setText("ctrl+alt+k");
        QCOMPARE(second->text(), QString("ctrl+alt+k"));
        QCOMPARE(first->text(), QString());
        // Unfinished prefixes and empty values never ask.
        second->setText("ctrl+");
        second->setText("");
    }

    // Choice settings fall back to their defaults for unknown values; free-form ones are parsed defensively.
    void choiceSettingsRejectUnknownValues() {
        const auto &defaults = config_->app_defaults();
        config_->set_capture_engine("HDR");
        QCOMPARE(config_->get_capture_engine(), QString("hdr"));
        config_->set_capture_engine("telepathy");
        QCOMPARE(config_->get_capture_engine(), defaults.value("capture_engine").toString());
        settings_->setValue("app/capture_engine", "bogus");
        QCOMPARE(config_->get_capture_engine(), defaults.value("capture_engine").toString());
        config_->set_ocr_engine("nonsense");
        QCOMPARE(config_->get_ocr_engine(), defaults.value("ocr_engine").toString());
        config_->set_ocr_engine("PPOCR_RUST");
        QCOMPARE(config_->get_ocr_engine(), QString("ppocr_rust"));
        config_->set_ocr_layout_mode("diagonal");
        QCOMPARE(config_->get_ocr_layout_mode(), defaults.value("ocr_layout_mode").toString());
        config_->set_ocr_punctuation("fancy");
        QCOMPARE(config_->get_ocr_punctuation(), defaults.value("ocr_punctuation").toString());
        // The OCR window's last centre: "x,y" or nothing.
        settings_->setValue("app/ocr_result_last_center", "12, 34");
        QCOMPARE(config_->get_ocr_result_last_center(), std::optional<QPoint>(QPoint(12, 34)));
        settings_->setValue("app/ocr_result_last_center", "12,abc");
        QCOMPARE(config_->get_ocr_result_last_center(), std::nullopt);
        settings_->setValue("app/ocr_result_last_center", "nothing");
        QCOMPARE(config_->get_ocr_result_last_center(), std::nullopt);
        // A relative save folder is replaced by the default.
        settings_->setValue("app/screenshot_save_path", "relative/folder");
        QCOMPARE(config_->get_screenshot_save_path(), defaults.value("screenshot_save_path").toString());
        QCOMPARE(settings_->value("app/screenshot_save_path").toString(), defaults.value("screenshot_save_path").toString());
        // An unknown action has no default binding.
        bool threw = false;
        try {
            get_quick_capture_binding(config_, "no-such-action");
        } catch (const std::out_of_range &) {
            threw = true;
        }
        QVERIFY(threw);
        // A first run opens the settings window; afterwards the switch decides.
        settings_->clear();
        QVERIFY(config_->should_show_main_window_on_start());
        config_->mark_as_run();
        config_->set_show_main_window(true);
        QVERIFY(config_->should_show_main_window_on_start());
        config_->set_show_main_window(false);
        QVERIFY(!config_->should_show_main_window_on_start());
    }

    // Each provider's form tests the values it shows and fetches model lists in the background;
    // nothing here reaches the network: DeepL lacks a key and the model list goes to a closed local port.
    void translationFormsTestAndFetchTheShownValues() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.on_nav_changed(4, "translation");
        const auto button_in = [&dialog](const QString &provider, const char *text) -> QPushButton * {
            auto section = dialog.provider_sections.value(provider);
            if (!section) return nullptr;
            for (auto *button : section->findChildren<QPushButton *>())
                if (button->text() == settings_tr(text)) return button;
            return nullptr;
        };
        // Secrets are hidden until asked for.
        auto *show = button_in("deepl", "Show");
        QVERIFY(show);
        show->click();
        QCOMPARE(show->text(), settings_tr("Hide"));
        show->click();
        QCOMPARE(show->text(), settings_tr("Show"));
        auto status = dialog.provider_status_labels.value("deepl");
        QVERIFY(status);
        auto *test = button_in("deepl", "Test Connection");
        QVERIFY(test);
        test->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QString::fromUtf8("✗")), 10000);
        QVERIFY(test->isEnabled());
        // The custom service's model list, from an address nothing listens on.
        auto base_url = qobject_cast<QLineEdit *>(dialog.provider_field_widgets->value("custom_llm_base_url").data());
        QVERIFY(base_url);
        base_url->setText("http://127.0.0.1:9/v1");
        auto *fetch = button_in("custom_llm", "Fetch Models");
        QVERIFY(fetch);
        fetch->click();
        auto custom_status = dialog.provider_status_labels.value("custom_llm");
        QTRY_VERIFY_WITH_TIMEOUT(custom_status->text().startsWith(QString::fromUtf8("✗")), 15000);
        QVERIFY(fetch->isEnabled());
        // Like any edit, the address is saved once typing pauses.
        QTRY_COMPARE(config_->accessor_value("custom_llm_base_url")->toString(), QString("http://127.0.0.1:9/v1"));
    }
    // "Test Connection" sends the extra headers the form shows, saved or not.
    void testConnectionSendsTheExtraHeadersTheFormShows() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray received;
        connect(&server, &QTcpServer::newConnection, &server, [&server, &received] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [socket, &received] {
                received += socket->readAll();
                if (!received.contains("\r\n\r\n")) return;
                const QByteArray body = R"({"choices":[{"message":{"role":"assistant","content":"Bonjour"}}]})";
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.build_all_pages();
        dialog.on_nav_changed(4, "translation");
        const auto type_into = [&dialog](const QString &key, const QString &text) {
            auto *edit = qobject_cast<QLineEdit *>(dialog.provider_field_widgets->value(key).data());
            if (edit) edit->setText(text);
            return edit != nullptr;
        };
        const QString headers = R"({"User-Agent": "Mozilla/5.0", "api-key": "secret"})";
        QVERIFY(type_into("custom_llm_base_url", QString("http://127.0.0.1:%1/v1").arg(server.serverPort())));
        QVERIFY(type_into("custom_llm_model", "m"));
        QVERIFY(type_into("custom_llm_extra_headers", headers));
        QPushButton *test = nullptr;
        for (auto *button : dialog.provider_sections.value("custom_llm")->findChildren<QPushButton *>())
            if (button->text() == settings_tr("Test Connection")) test = button;
        QVERIFY(test);
        test->click();
        auto status = dialog.provider_status_labels.value("custom_llm");
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QString::fromUtf8("✓")), 15000);
        const QByteArray sent = received.left(received.indexOf("\r\n\r\n") + 2).toLower();
        QVERIFY2(sent.contains("\r\nuser-agent: mozilla/5.0\r\n"), sent.constData());
        QVERIFY2(!sent.contains("jietuba/"), sent.constData());
        QVERIFY2(sent.contains("\r\napi-key: secret\r\n"), sent.constData());
        // Like any edit, the headers are saved once typing pauses.
        QTRY_COMPARE(config_->accessor_value("custom_llm_extra_headers")->toString(), headers);
    }

    // Pages are built on first visit; searching builds the others and finds their rows.
    void searchFindsRowsOfPagesNotOpenedYet() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.resize(dialog.width(), 600);
        dialog.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&dialog));
        // Opening the window builds only the first page; the search builds the rest when used.
        QTest::qWait(100);
        QVERIFY(!dialog.has_attr("pin_auto_toolbar_toggle"));
        auto *box = dialog.search_box();
        QVERIFY(box);
        const QString title = settings_tr("Show Lock Hints");
        box->edit()->setText(title);
        QTRY_VERIFY(box->results_visible() && !box->results().empty() && box->results().front().title == title);
        const auto result = box->results().front();
        QCOMPARE(result.route_key, QString("pin"));
        QCOMPARE(result.path, settings_tr("Pin") + " / " + settings_tr("Lock"));
        QPointer<QWidget> target = result.target;
        QVERIFY(target);

        QTest::keyClick(box->edit(), Qt::Key_Return);
        QVERIFY(!box->results_visible());
        QVERIFY(dialog.isVisible());
        QCOMPARE(box->edit()->text(), title);
        QCOMPARE(dialog.content_stack->currentIndex(), 11);
        QVERIFY(dialog.findChild<NavigationInterface *>("SettingsNavigation")->widget("pin")->isChecked());
        // Near the end of a page taller than the window: scrolled into view, then outlined for a moment.
        auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
        QVERIFY(scroll);
        QTRY_VERIFY(flash_over(target));
        QVERIFY(scroll->verticalScrollBar()->value() > 0);
        const QRect in_view(target->mapTo(scroll->viewport(), QPoint()), target->size());
        QVERIFY2(scroll->viewport()->rect().contains(in_view), qPrintable(QString("row at %1,%2 in a %3 px view").arg(in_view.top()).arg(in_view.bottom()).arg(scroll->viewport()->height())));
        QTRY_VERIFY_WITH_TIMEOUT(!flash_over(target), 4000);
    }

    // Saves each page as PNG for visual review when JIETUBA_SETTINGS_SHOTS names a folder;
    // needs -platform windows for real fonts.
    void renderPagesForReview() {
        const QString out = qEnvironmentVariable("JIETUBA_SETTINGS_SHOTS");
        if (out.isEmpty()) QSKIP("JIETUBA_SETTINGS_SHOTS is not set.");
        // JIETUBA_SETTINGS_SHOTS_LANGUAGE renders another interface language.
        const QString language = I18nManager::get_current_language();
        const auto restore_language = qScopeGuard([language] { I18nManager::load_language(language); });
        if (const QString shown = qEnvironmentVariable("JIETUBA_SETTINGS_SHOTS_LANGUAGE"); !shown.isEmpty()) QVERIFY(I18nManager::load_language(shown));
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.setAttribute(Qt::WA_DontShowOnScreen);
        dialog.show();
        const std::pair<int, const char *> pages[] = {{0, "shortcuts"}, {10, "mouse"}, {1, "capture"}, {14, "saving"}, {11, "pin"}, {12, "screen_annotation"},
                                                      {4, "translation"}, {3, "appearance"}, {5, "log"}, {6, "other"}, {8, "about"}};
        for (const auto &[index, route] : pages) {
            dialog.on_nav_changed(index, route);
            QTest::qWait(200);
            QVERIFY(dialog.grab().save(QDir(out).filePath(QString("%1_%2.png").arg(index, 2, 10, QChar('0')).arg(route))));
            // A page taller than the window is saved scrolled to the end as well.
            auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
            if (!scroll || scroll->verticalScrollBar()->maximum() == 0) continue;
            scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
            QTest::qWait(200);
            QVERIFY(dialog.grab().save(QDir(out).filePath(QString("%1_%2_end.png").arg(index, 2, 10, QChar('0')).arg(route))));
        }
        // The whole saving page, with the rows of each image format.
        dialog.on_nav_changed(14, "saving");
        for (const char *format : {"PNG", "JPG", "PDF"}) {
            auto *combo = dialog.attr<QComboBox>("screenshot_format_combo");
            combo->setCurrentIndex(combo->findData(format));
            const bool all_rows = QString(format) == "JPG";
            for (const char *kind : {"collage", "recording", "recognition", "clipboard"}) {
                auto *how = dialog.attr<QComboBox>(QString("%1_location_how").arg(kind));
                how->setCurrentIndex(how->findData(all_rows || kind == QLatin1String("recording") ? "direct" : "ask"));
            }
            auto *quick = dialog.attr<QComboBox>("quick_save_mode_combo");
            quick->setCurrentIndex(quick->findData(all_rows ? "custom" : "auto"));
            QTest::qWait(400);
            auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
            QVERIFY(scroll->widget()->grab().save(QDir(out).filePath(QString("14_saving_%1_full.png").arg(QString(format).toLower()))));
        }
        // Its dark look with a rule that cannot be used, and the variables a rule can take.
        {
            const auto mode = get_ui_theme()->mode();
            const auto restore_mode = qScopeGuard([mode] { get_ui_theme()->set_mode(ui_theme_mode_value(mode), false); });
            get_ui_theme()->set_mode("dark", false);
            auto *card = dialog.attr<FileNameCard>("filename_card_2");
            card->edit->setText("a?");
            qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget())->verticalScrollBar()->setValue(0);
            QTest::qWait(200);
            QVERIFY(dialog.content_stack->currentWidget()->grab().save(QDir(out).filePath("14_saving_dark.png")));
            card->insert_button->click();
            auto *menu = QApplication::activePopupWidget();
            QVERIFY(menu);
            QVERIFY(menu->grab().save(QDir(out).filePath("14_saving_variables.png")));
            menu->close();
            emit card->edit->editingFinished();
        }
        // The translation page's API services, on a provider of each kind.
        dialog.on_nav_changed(4, "translation");
        for (const char *provider : {"deepl", "deepseek", "volcengine", "custom_llm"}) {
            show_translation_provider(&dialog, provider);
            QTest::qWait(200);
            QVERIFY(dialog.grab().save(QDir(out).filePath(QString("04_translation_api_%1.png").arg(provider))));
            // The whole card, below the window's height as well.
            auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
            QVERIFY(scroll->widget()->grab().save(QDir(out).filePath(QString("04_translation_api_%1_full.png").arg(provider))));
        }
        WelcomeWizard wizard(config_);
        wizard.setAttribute(Qt::WA_DontShowOnScreen);
        wizard.show();
        for (int page = 0; page < wizard.page_count(); ++page) {
            wizard.go_to_page(page);
            QTest::qWait(300);
            QVERIFY(wizard.grab().save(QDir(out).filePath(QString("wizard_%1.png").arg(page))));
        }
        // Closing saves every page; the finish page would write the Run key and the desktop.
        wizard.hide();
    }
    // Saves the dialogs opened from the settings window, light and dark, when JIETUBA_SETTINGS_SHOTS names a folder.
    void renderDialogsForReview() {
        const QString out = qEnvironmentVariable("JIETUBA_SETTINGS_SHOTS");
        if (out.isEmpty()) QSKIP("JIETUBA_SETTINGS_SHOTS is not set.");
        const QString language = I18nManager::get_current_language();
        const auto mode = get_ui_theme()->mode();
        const auto restore = qScopeGuard([language, mode] {
            I18nManager::load_language(language);
            get_ui_theme()->set_mode(ui_theme_mode_value(mode), false);
        });
        const auto save = [&out](QWidget &widget, const QString &name) {
            widget.setAttribute(Qt::WA_DontShowOnScreen);
            widget.show();
            QTest::qWait(100);
            QVERIFY(widget.grab().save(QDir(out).filePath(name + ".png")));
            widget.hide();
        };
        for (const char *theme : {"light", "dark"}) {
            get_ui_theme()->set_mode(theme, false);
            for (const char *lang : {"zh", "en", "ja"}) {
                QVERIFY(I18nManager::load_language(lang));
                StandardDialog confirm(nullptr, settings_tr("Reset This Page"), settings_tr("Restore the default settings of this page?"));
                confirm.button_box->addButton(i18n_tr("Yes", "StandardDialog"), QDialogButtonBox::YesRole);
                confirm.button_box->addButton(i18n_tr("No", "StandardDialog"), QDialogButtonBox::NoRole);
                save(confirm, QString("dialog_confirm_%1_%2").arg(lang, theme));
            }
            QVERIFY(I18nManager::load_language("zh"));
            StandardDialog choice(nullptr, settings_tr("Existing Clipboard Data"),
                                  settings_tr("The selected folder already contains clipboard data.\n"
                                              "Use That Data: switch to it and leave the current data where it is.\n"
                                              "Replace: move the current data there; the data already in that folder will be deleted."));
            choice.button_box->addButton(settings_tr("Use That Data"), QDialogButtonBox::AcceptRole);
            choice.button_box->addButton(settings_tr("Replace"), QDialogButtonBox::DestructiveRole);
            choice.button_box->addButton(settings_tr("Cancel"), QDialogButtonBox::RejectRole);
            save(choice, QString("dialog_choice_%1").arg(theme));
            StandardDialog info(nullptr, settings_tr("Log"), settings_tr("No log files yet. Please start and use the app first."));
            info.button_box->addButton(i18n_tr("OK", "StandardDialog"), QDialogButtonBox::AcceptRole);
            save(info, QString("dialog_info_%1").arg(theme));
            ColorFormatDialog formats(color_formats::default_formats());
            save(formats, QString("dialog_color_formats_%1").arg(theme));
            SpecialPasteDialog paste(special_paste::default_entries());
            save(paste, QString("dialog_special_paste_%1").arg(theme));
            PpocrModelDialog models;
            save(models, QString("dialog_models_%1").arg(theme));
            PpocrImportForm import_form;
            save(import_form, QString("dialog_model_import_%1").arg(theme));
            upload::Target blank;
            blank.id = "new";
            UploadTargetDialog upload_dialog(blank, {}, true);
            save(upload_dialog, QString("dialog_upload_%1").arg(theme));
            QMap<QString, QIcon> icons;
            for (const auto &key : toolbar_layout::default_order()) icons[key] = QIcon();
            ToolbarLayoutDialog toolbar(toolbar_layout::default_layout(), icons);
            save(toolbar, QString("dialog_toolbar_%1").arg(theme));
            ColorPickerDialog picker(QColor(230, 153, 60));
            save(picker, QString("dialog_color_picker_%1").arg(theme));
        }
    }
    void fileNameRulesValidateAndSaveWithoutOverwriting() {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("names.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        QCOMPARE(file_names::load(config), file_names::defaults());
        const auto date = QDateTime(QDate(2026, 11, 15), QTime(12, 34, 56, 789));
        QCOMPARE(file_names::render("shot_{time}_{ms}", {}, date), QString("shot_20261115_123456_789"));
        QCOMPARE(file_names::render("{prefix}_{time}", "long_horizontal", date), QString("long_horizontal_20261115_123456"));
        QCOMPARE(file_names::render("article_{direction}_{time}", "long_horizontal", date), QString("article_horizontal_20261115_123456"));
        for (const QString bad : {"", "../escape", "a\\b", "bad:name", "tail.", "tail ", "CON", "lpt1.png", "{unknown}"})
            QVERIFY2(!file_names::problem(bad, file_names::Screenshot).isEmpty(), qPrintable(bad));
        QVERIFY(!file_names::problem(QString(121, 'a'), file_names::Screenshot).isEmpty());
        QVERIFY(!file_names::problem(QString("{time}").repeated(20), file_names::Screenshot).isEmpty());
        QCOMPARE(file_names::problem(QString(106, 'a') + "{time}", file_names::Screenshot), QString("Too long: 120 characters at most."));
        QCOMPARE(file_names::problem("capture.PNG", file_names::Screenshot), QString("The extension is added by itself."));
        QVERIFY(!file_names::problem("{prefix}", file_names::Screenshot).isEmpty());
        QVERIFY(!file_names::problem("{direction}", file_names::Screenshot).isEmpty());
        QVERIFY(!file_names::problem("{time}", file_names::OriginalSuffix).isEmpty());
        for (const auto &reserved : {QString::fromUtf8("COM¹"), QString::fromUtf8("lpt².txt"), QString::fromUtf8("CoM³")})
            QVERIFY(!file_names::problem(reserved, file_names::Screenshot).isEmpty());
        QVERIFY(file_names::problem("CON", file_names::OriginalSuffix).isEmpty());
        QVERIFY(file_names::problem("{prefix}_{time}", file_names::LongScreenshot).isEmpty());
        auto rules = QStringList{"shot", "pin", "article_{direction}", "animation", "video", "source"};
        config.set_save_filename_patterns(rules);
        // Rules saved before collages and exports had their own leave those at the default.
        QCOMPARE(file_names::load(config), rules + file_names::defaults().mid(6));
        for (const auto kind : {file_names::Recognition, file_names::ClipboardExport}) {
            QVERIFY(!file_names::problem("notes.csv", kind).isEmpty());
            QVERIFY(file_names::problem("notes_{time}", kind).isEmpty());
        }
        QVERIFY(file_names::problem("notes.csv", file_names::Screenshot).isEmpty());
        QCOMPARE(file_names::stem(config, file_names::Recognition), file_names::render(file_names::defaults()[file_names::Recognition]));
        config.set_screenshot_save_path(temp.path());
        SaveService service(config);
        QImage image(2, 2, QImage::Format_RGB32);
        image.fill(Qt::red);
        const auto first = service.save_qimage(image, {}, {}, {}, "PNG", {});
        QVERIFY(first.first);
        QCOMPARE(QFileInfo(*first.second).fileName(), QString("shot.png"));
        const auto second = service.save_qimage(image, {}, {}, {}, "PNG", {});
        QVERIFY(second.first);
        QCOMPARE(QFileInfo(*second.second).fileName(), QString("shot_1.png"));
        QCOMPARE(QImage(*first.second).pixelColor(0, 0), QColor(Qt::red));
        const auto pin = service.save_qimage(image, {}, "pinned", {}, "PNG", {});
        QVERIFY(pin.first);
        QCOMPARE(QFileInfo(*pin.second).fileName(), QString("pin.png"));
        const auto long_shot = service.save_qimage(image, {}, "horizontal", {}, "PNG", {});
        QVERIFY(long_shot.first);
        QCOMPARE(QFileInfo(*long_shot.second).fileName(), QString("article_horizontal.png"));
        QCOMPARE(file_names::stem(config, file_names::Gif), QString("animation"));
        QCOMPARE(file_names::stem(config, file_names::Video), QString("video"));
        const auto original = SaveService::save_beside(image, *first.second, file_names::load(config).at(file_names::OriginalSuffix), {});
        QVERIFY(original);
        QCOMPARE(QFileInfo(*original).fileName(), QString("shot_source.png"));
        rules[0] = "../bad";
        config.set_save_filename_patterns(rules);
        QCOMPARE(file_names::load(config)[0], file_names::defaults()[0]);
        rules[file_names::LongScreenshot] = "{prefix}_{time}";
        config.set_save_filename_patterns(rules);
        QCOMPARE(file_names::load(config)[file_names::LongScreenshot], file_names::defaults()[file_names::LongScreenshot]);
        QVERIFY(!file_names::load(config)[file_names::LongScreenshot].contains("{prefix}"));
        rules[file_names::Screenshot] = "report_{time}.PNG";
        config.set_save_filename_patterns(rules);
        QCOMPARE(file_names::load(config)[file_names::Screenshot], QString("report_{time}"));
    }

    // The defaults are the same in every interface language, and one stored in a language's own words counts
    // as never changed. A name that only starts with those words is the user's.
    void defaultFileNamesDoNotFollowTheLanguage() {
        const QStringList expected{"{time}", "pinned_{time}", "long_{direction}_{time}", "jietuba_gif_{time}", "recording_{time}_{ms}",
                                   "original", "collage_{time}", "recognition_{time}", "clipboard_export_{time}"};
        QSettings settings(dir_.filePath("name-language.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([&] { I18nManager::load_language(language); });
        const std::vector<std::array<const char *, 3>> stored{
            {"zh", "长截图", "识别结果"}, {"zh_TW", "長截圖", "辨識結果"}, {"ja", "スクロールキャプチャ", "認識結果"},
            {"en", "Long Screenshot", "Recognition result"}, {"ko", "스크롤 캡처", "인식 결과"}, {"ko", "긴 스크린샷", "인식 결과"},
            {"ru", "Снимок с прокруткой", "Результат распознавания"}};
        for (const auto &[code, long_screenshot, recognition] : stored) {
            QVERIFY(I18nManager::load_language(code));
            QCOMPARE(file_names::defaults(), expected);
            auto rules = expected;
            rules[file_names::LongScreenshot] = QString::fromUtf8(long_screenshot) + "_{direction}_{time}";
            rules[file_names::Recognition] = QString::fromUtf8(recognition) + "_{time}";
            config.set_save_filename_patterns(rules);
            QCOMPARE(file_names::load(config), expected);
            rules[file_names::LongScreenshot] = QString::fromUtf8(long_screenshot) + "_{time}";
            rules[file_names::Recognition] = QString::fromUtf8(recognition) + "_{time}_{ms}";
            config.set_save_filename_patterns(rules);
            QCOMPARE(file_names::load(config), rules);
        }
    }

    // A rule is stored as it is typed. One that cannot be used says why under the title and is not stored,
    // and leaving the field brings back the last one that can.
    void aFileNameThatCannotBeUsedIsNotStored() {
        QSettings settings(dir_.filePath("name-card.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        SettingsDialog dialog(&config, config.get_hotkey());
        dialog.show();
        dialog.on_nav_changed(14, "saving");
        dialog.build_all_pages();
        auto *card = dialog.attr<FileNameCard>("filename_card_0");
        auto *other = dialog.attr<FileNameCard>("filename_card_2");
        QVERIFY(card && other);
        const auto finish = [](FileNameCard *edited) { emit edited->edit->editingFinished(); };
        QApplication::processEvents();
        const int height = card->height();
        card->edit->setText("shot_{time}");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(file_names::load(config)[file_names::Screenshot], QString("shot_{time}"));
        QVERIFY(card->contentLabel->toolTip().startsWith("shot_2") && card->contentLabel->toolTip().endsWith(".png"));
        const QString normal_style = card->contentLabel->styleSheet();
        for (const QString bad : {"a?", "{nothing}", "a.png", "CON", "tail."}) {
            card->edit->setText(bad);
            QCOMPARE(card->contentLabel->toolTip(), settings_tr(file_names::problem(bad, file_names::Screenshot).toUtf8().constData()));
            QVERIFY(card->contentLabel->styleSheet() != normal_style);
            QCOMPARE(card->edit->accessibleDescription(), card->contentLabel->toolTip());
            QVERIFY(dialog.apply_settings());
            QCOMPARE(file_names::load(config)[file_names::Screenshot], QString("shot_{time}"));
        }
        finish(card);
        QCOMPARE(card->edit->text(), QString("shot_{time}"));
        QCOMPARE(card->contentLabel->styleSheet(), normal_style);
        // Left empty: the default, which the field offers while it is empty.
        card->edit->clear();
        QCOMPARE(card->edit->placeholderText(), file_names::defaults()[file_names::Screenshot]);
        QCOMPARE(card->rule(), file_names::defaults()[file_names::Screenshot]);
        finish(card);
        QCOMPARE(card->edit->text(), file_names::defaults()[file_names::Screenshot]);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(file_names::load(config), file_names::defaults());
        // The row keeps its height whatever is typed, and a long name is shortened in the middle.
        card->edit->setText(QString(110, 'W'));
        QApplication::processEvents();
        QCOMPARE(card->height(), height);
        QCOMPARE(card->contentLabel->toolTip(), QString(110, 'W') + ".png");
        QVERIFY(card->contentLabel->text() != card->contentLabel->toolTip());
        // Markup typed as a name is shown as typed.
        QCOMPARE(card->contentLabel->textFormat(), Qt::PlainText);
        other->edit->setText("article_{direction}");
        QVERIFY(other->contentLabel->toolTip().startsWith("article_") && !other->contentLabel->toolTip().contains("{"));
        reset_page(dialog);
        QCOMPARE(card->edit->text(), file_names::defaults()[file_names::Screenshot]);
        QCOMPARE(other->edit->text(), file_names::defaults()[file_names::LongScreenshot]);
        QVERIFY2(other->contentLabel->toolTip().startsWith("long_vertical_2"), qPrintable(other->contentLabel->toolTip()));
        QCOMPARE(file_names::load(config), file_names::defaults());
    }

    void destroyingTheOpenWindowLeavesItsFieldFirst() {
        QList<bool> whole;
        {
            SettingsDialog dialog(config_, config_->get_hotkey());
            dialog.show();
            dialog.activateWindow();
            QVERIFY(QTest::qWaitForWindowActive(&dialog));
            dialog.on_nav_changed(14, "saving");
            dialog.build_all_pages();
            auto *edit = dialog.attr<FileNameCard>("filename_card_0")->edit;
            edit->setFocus();
            QTRY_VERIFY(edit->hasFocus());
            connect(edit, &QLineEdit::editingFinished, edit, [edit, &whole] { whole << (qobject_cast<SettingsDialog *>(edit->window()) != nullptr); });
        }
        QCOMPARE(whole, QList<bool>{true});
    }

    void excludedProgramsShowWithControlDetectionAndSave() {
        QSettings settings(dir_.filePath("excluded-programs.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        config.set_smart_selection_mode("window");
        config.set_smart_selection_excluded_programs({"old.exe"});
        QVERIFY(!config.add_smart_selection_excluded_program("OLD.EXE"));
        SettingsDialog dialog(&config, config.get_hotkey());
        dialog.build_all_pages();
        auto *button = dialog.attr<QPushButton>("smart_excluded_button");
        auto *toggle = dialog.attr<SwitchSettingCard>("smart_auto_exclude_toggle");
        auto *combo = dialog.attr<QComboBox>("smart_mode_combo");
        QVERIFY(button && toggle && combo);
        SettingCard *card = nullptr;
        for (QWidget *w = button; w && !card; w = w->parentWidget()) card = qobject_cast<SettingCard *>(w);
        QVERIFY(card);
        QVERIFY(card->isHidden());
        QVERIFY(toggle->isHidden());
        combo->setCurrentIndex(SMART_SELECTION_MODES.indexOf("element"));
        QVERIFY(!card->isHidden());
        QCOMPARE(toggle->isHidden(), ON_MAC);
        QVERIFY(toggle->isChecked());
        const QString added = ON_MAC ? "new" : "new.exe";
        QTimer::singleShot(0, [] {
            auto *modal = QApplication::activeModalWidget();
            QVERIFY(modal);
            modal->findChild<QLineEdit *>("excluded_program_edit")->setText("new");
            modal->findChild<QPushButton *>("excluded_program_add")->click();
            modal->findChild<QPushButton *>("excluded_programs_ok")->click();
        });
        button->click();
        toggle->setChecked(false);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config.get_smart_selection_excluded_programs(), (QStringList{"old.exe", added}));
        QVERIFY(!config.get_smart_selection_auto_exclude());
        QTimer::singleShot(0, [] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(modal);
            modal->findChild<QPushButton *>("excluded_program_remove")->click();
            modal->reject();
        });
        button->click();
        // A program learned while the window is open stays when the list was not edited here.
        QVERIFY(config.add_smart_selection_excluded_program("learned.exe"));
        toggle->setChecked(true);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config.get_smart_selection_excluded_programs(), (QStringList{"old.exe", added, "learned.exe"}));
        // Resetting the page resets the switch and keeps the programs.
        toggle->setChecked(false);
        QVERIFY(dialog.apply_settings());
        dialog.on_nav_changed(1, "capture");
        reset_page(dialog);
        QVERIFY(dialog.apply_settings());
        QVERIFY(config.get_smart_selection_auto_exclude());
        QCOMPARE(config.get_smart_selection_excluded_programs(), (QStringList{"old.exe", added, "learned.exe"}));
    }

    // A new target starts from the first provider; a mistake shows beside its own field, and the link a screenshot
    // would get follows the fields.
    void uploadDialogChecksFieldsBesideThemAndPreviewsTheLink() {
        upload::Target existing;
        existing.id = "old";
        existing.name = "Main";
        upload::Target blank;
        blank.id = "new";
        UploadTargetDialog dialog(blank, {existing}, true);
        QCOMPARE(dialog.endpoint_edit->text(), QString("https://s3.us-east-1.amazonaws.com"));
        QCOMPARE(dialog.region_edit->text(), QString("us-east-1"));
        QCOMPARE(dialog.addressing_combo->currentData().toString(), QString("virtual"));
        const auto shown = [&dialog](const char *field) {
            auto *label = dialog.errors.value(field);
            return label && !label->isHidden() && !label->text().isEmpty();
        };
        QVERIFY(!dialog.validate_fields());
        QVERIFY(shown("name") && shown("bucket") && shown("access_key_id") && shown("secret_access_key"));
        QVERIFY(!shown("endpoint") && !shown("region") && !shown("public_url"));
        QCOMPARE(dialog.errors.value("name")->text(), i18n_tr("Enter a name.", "UploadTargetDialog"));
        // A name used by another target in any letter case, an endpoint that is no http address, a bucket with a slash.
        dialog.name_edit->setText("main");
        dialog.endpoint_edit->setText("ftp://x");
        dialog.bucket_edit->setText("a/b");
        QVERIFY(!dialog.validate_fields());
        QVERIFY(shown("name") && shown("endpoint") && shown("bucket"));
        QCOMPARE(dialog.errors.value("name")->text(), i18n_tr("This name is already used.", "UploadTargetDialog"));
        // Editing a field stops showing what was said about it.
        dialog.name_edit->setText("Other");
        QVERIFY(!shown("name") && shown("endpoint"));
        dialog.endpoint_edit->setText("  https://s3.us-east-1.amazonaws.com ");
        dialog.bucket_edit->setText(" my-bucket ");
        dialog.access_key_edit->setText("AKID");
        dialog.secret_edit->setText("secret");
        QVERIFY(dialog.validate_fields());
        const auto target = dialog.target();
        QCOMPARE(target.id, QString("new"));
        QCOMPARE(target.name, QString("Other"));
        QCOMPARE(target.endpoint, QString("https://s3.us-east-1.amazonaws.com"));
        QCOMPARE(target.bucket, QString("my-bucket"));
        QCOMPARE(target.access_key_id, QString("AKID"));
        QCOMPARE(target.addressing, upload::Addressing::Virtual);
        // The preview is the link of an example name, with the prefix, and follows the addressing and the public address.
        const int year = QDate::currentDate().year();
        QCOMPARE(dialog.preview_text(), QString("https://my-bucket.s3.us-east-1.amazonaws.com/Screenshot-1a2b3c4d.png"));
        dialog.prefix_edit->setText("shots/{yyyy}");
        QCOMPARE(dialog.preview_text(), QString("https://my-bucket.s3.us-east-1.amazonaws.com/shots/%1/Screenshot-1a2b3c4d.png").arg(year));
        dialog.addressing_combo->setCurrentIndex(0);
        QCOMPARE(dialog.preview_text(), QString("https://s3.us-east-1.amazonaws.com/my-bucket/shots/%1/Screenshot-1a2b3c4d.png").arg(year));
        dialog.addressing_combo->setCurrentIndex(1);
        dialog.bucket_edit->setText("my.bucket");
        QVERIFY2(dialog.preview_text().startsWith("https://s3.us-east-1.amazonaws.com/my.bucket/"), qPrintable(dialog.preview_text()));
        dialog.public_edit->setText("https://cdn.test/img/");
        QCOMPARE(dialog.preview_text(), QString("https://cdn.test/img/shots/%1/Screenshot-1a2b3c4d.png").arg(year));
        dialog.public_edit->setText("cdn.test");
        QVERIFY(!dialog.validate_fields());
        QVERIFY(shown("public_url"));
        QVERIFY(!dialog.preview_text().startsWith("http"));
    }

    void uploadDialogFollowsTheWindowScaleAndNotThePanelScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        upload::Target blank;
        blank.id = "new";
        get_dialog_scale().set_percent(100);
        get_ui_scale().set_percent(100);
        UploadTargetDialog normal(blank, {}, true);
        normal.show();
        QCOMPARE(normal.width(), 600);
        const int edit_height = normal.name_edit->height();
        const int button_width = normal.save_button->width();
        get_ui_scale().set_percent(200);
        UploadTargetDialog panels(blank, {}, true);
        panels.show();
        QCOMPARE(panels.width(), normal.width());
        QCOMPARE(panels.name_edit->height(), edit_height);
        get_ui_scale().set_percent(100);
        get_dialog_scale().set_percent(150);
        UploadTargetDialog large(blank, {}, true);
        large.show();
        // The offscreen screen is narrower than 900 plus its margins, so the width is the screen's.
        QVERIFY(large.width() > normal.width());
        QVERIFY(large.name_edit->height() > edit_height);
        QVERIFY(large.save_button->width() > button_width);
        QVERIFY(large.height() <= large.screen()->availableGeometry().height());
    }

    // The dialogs in the settings window's look grow with the window scale and ignore the panel scale.
    void settingsStyleDialogsFollowTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        QMap<QString, QIcon> icons;
        for (const auto &key : toolbar_layout::default_order()) icons[key] = QIcon();
        const std::vector<std::pair<const char *, std::function<std::unique_ptr<QDialog>()>>> dialogs = {
            {"colour formats", [] { return std::make_unique<ColorFormatDialog>(color_formats::default_formats()); }},
            {"special paste", [] { return std::make_unique<SpecialPasteDialog>(special_paste::default_entries()); }},
            {"excluded programs", [] { return std::make_unique<ExcludedProgramsDialog>(QStringList{"example.exe"}); }},
            {"model import", [] { return std::make_unique<PpocrImportForm>(); }},
            {"toolbar layout", [icons] { return std::make_unique<ToolbarLayoutDialog>(toolbar_layout::default_layout(), icons); }},
            {"message", [] { return std::make_unique<StandardDialog>(nullptr, "Title", "Message"); }},
        };
        // A dialog that does not size itself takes its size hint when shown.
        const auto width_of = [](const std::unique_ptr<QDialog> &dialog) { return dialog->testAttribute(Qt::WA_Resized) ? dialog->width() : dialog->sizeHint().width(); };
        for (const auto &[name, make] : dialogs) {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
            const int width = width_of(make());
            get_ui_scale().set_percent(150);
            QVERIFY2(width_of(make()) == width, name);
            get_ui_scale().set_percent(100);
            get_dialog_scale().set_percent(150);
            QVERIFY2(width_of(make()) >= width * 1.49, name);
        }
    }

    // Needs real fonts: the dialogs in the settings window's look show every text whole in every language.
    void settingsStyleDialogsFitEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs desktop fonts");
        const auto language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        QMap<QString, QIcon> icons;
        for (const auto &key : toolbar_layout::default_order()) icons[key] = QIcon();
        QStringList problems;
        for (const QString lang : {"zh", "zh_TW", "en", "ja", "ko"}) {
            QVERIFY(I18nManager::load_language(lang));
            for (const int percent : {100, 150}) {
                get_dialog_scale().set_percent(percent);
                std::vector<std::unique_ptr<QDialog>> dialogs;
                dialogs.push_back(std::make_unique<ColorFormatDialog>(color_formats::default_formats()));
                dialogs.push_back(std::make_unique<SpecialPasteDialog>(special_paste::default_entries()));
                dialogs.push_back(std::make_unique<ExcludedProgramsDialog>(QStringList{"example.exe"}));
                dialogs.push_back(std::make_unique<ExcludedProgramsDialog>(QStringList{}));
                dialogs.push_back(std::make_unique<PpocrImportForm>());
                dialogs.push_back(std::make_unique<ToolbarLayoutDialog>(toolbar_layout::default_layout(), icons));
                auto choice = std::make_unique<StandardDialog>(nullptr, settings_tr("Existing Clipboard Data"), settings_tr("Clipboard module not available"));
                choice->button_box->addButton(settings_tr("Use That Data"), QDialogButtonBox::AcceptRole);
                choice->button_box->addButton(settings_tr("Replace"), QDialogButtonBox::DestructiveRole);
                choice->button_box->addButton(settings_tr("Cancel"), QDialogButtonBox::RejectRole);
                dialogs.push_back(std::move(choice));
                const auto overlay = [](const char *text) { return i18n_tr(text, "OverlayTranslation"); };
                auto setup = std::make_unique<StandardDialog>(nullptr, overlay("Translation"),
                                                              overlay("The translation engine is not set up yet. Set it up in Settings, then translate again."));
                setup->button_box->addButton(overlay("Open Settings"), QDialogButtonBox::AcceptRole);
                setup->button_box->addButton(overlay("Cancel"), QDialogButtonBox::RejectRole);
                dialogs.push_back(std::move(setup));
                for (auto &dialog : dialogs) {
                    dialog->setAttribute(Qt::WA_DontShowOnScreen);
                    dialog->show();
                    QApplication::processEvents();
                    const auto where = QString("%1 %2%% %3").arg(lang).arg(percent).arg(dialog->windowTitle());
                    for (auto *button : dialog->findChildren<QPushButton *>())
                        if (button->isVisible() && button->width() < button->sizeHint().width()) problems << where + ": " + button->text();
                    for (auto *combo : dialog->findChildren<QComboBox *>())
                        if (combo->isVisible() && combo->width() < combo->minimumSizeHint().width()) problems << where + ": " + combo->currentText();
                    for (auto *label : dialog->findChildren<QLabel *>()) {
                        if (!label->isVisible() || label->wordWrap() || label->text().isEmpty()) continue;
                        if (label->width() < label->sizeHint().width()) problems << where + ": " + label->text();
                    }
                    if (dialog->width() > dialog->screen()->availableGeometry().width()) problems << where + ": wider than the screen";
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // With four long hotkeys a global row keeps its title whole and folds chips instead, and the hotkey
    // dialog shows its title and buttons whole, in every language at the narrowest window and every scale.
    void globalHotkeyRowsAndDialogFitEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs desktop fonts");
        const auto language = I18nManager::get_current_language();
        const int scale = get_dialog_scale().percent();
        const auto restore = qScopeGuard([&] {
            get_dialog_scale().set_percent(scale);
            I18nManager::load_language(language);
            config_->set_global_hotkeys("screen_annotation", {"", "", "", ""});
        });
        const QStringList long_hotkeys{"ctrl+alt+shift+f12", "mouseforward", "ctrl+alt+shift+insert", "mouseback"};
        config_->set_global_hotkeys("screen_annotation", long_hotkeys);
        QStringList problems;
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const auto *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                SettingsDialog dialog(config_, config_->get_hotkey());
                dialog.fit_to_available({4000, dialog.height()});
                dialog.on_nav_changed(0, "shortcuts");
                dialog.resize(0, dialog.height());
                dialog.show();
                QApplication::processEvents();
                const auto where = QString("%1 at %2%%").arg(code).arg(percent);
                for (const char *function : {"screenshot", "pin_clipboard", "clipboard", "translation", "screen_annotation", "fullscreen_capture", "collage"}) {
                    auto *strip = dialog.attr<HotkeyChipStrip>(QString(function) + "_hotkey_strip");
                    auto *button = dialog.attr<QToolButton>(QString(function) + "_hotkey_button");
                    auto *row = strip->parentWidget();
                    for (auto *label : row->findChildren<QLabel *>())
                        if (label->isVisible() && label->width() < label->sizeHint().width()) problems << where + ": " + label->text();
                    if (strip->width() < strip->minimumSizeHint().width()) problems << where + ": " + function + " chips squeezed";
                    if (button->geometry().right() > row->contentsRect().right()) problems << where + ": " + function + " button outside its row";
                }
                QPointer<GlobalHotkeysDialog> window = open_hotkeys_dialog(dialog, "screen_annotation", false);
                QVERIFY(window);
                // A free slot, so the add button shows too.
                window->rows().back()->setText("");
                QTRY_VERIFY(window->add_button()->isVisible());
                for (auto *label : window->findChildren<QLabel *>())
                    if (label->isVisible() && !label->text().isEmpty() && label->width() < label->sizeHint().width()) problems << where + " dialog: " + label->text();
                for (auto *button : window->findChildren<QPushButton *>())
                    if (button->isVisible() && button->width() < button->sizeHint().width()) problems << where + " dialog: " + button->text();
                if (window->add_button()->width() < window->add_button()->sizeHint().width()) problems << where + " dialog: add button";
                if (window->width() > window->screen()->availableGeometry().width()) problems << where + " dialog: wider than the screen";
                window->close();
                QTRY_VERIFY(!window);
                config_->set_global_hotkeys("screen_annotation", long_hotkeys);
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // Targets are added, edited and deleted from the page; the default and the list follow at once.
    void uploadGroupAddsEditsAndDeletesTargets() {
        const auto reset = qScopeGuard([this] {
            config_->set_upload_targets("");
            config_->set_upload_default_target("");
            config_->set_upload_link_format("url");
        });
        config_->set_upload_targets("");
        config_->set_upload_default_target("");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(14, "saving");
        const auto combo = [&dialog] { return dialog.attr<QComboBox>("upload_default_combo"); };
        const auto stored = [this] { return upload::parse_targets(config_->get_upload_targets()); };
        QVERIFY(combo());
        QCOMPARE(combo()->count(), 1);
        QCOMPARE(combo()->currentData().toString(), QString());
        const auto add = [&](const QString &name, const QString &bucket, int items) {
            drive_upload_dialog([&](UploadTargetDialog *editor) {
                fill_upload_target(editor, name, bucket);
                editor->save_button->click();
            });
            dialog.findChild<QPushButton *>("upload_add_button")->click();
            QTRY_COMPARE(combo()->count(), items);
        };
        add("Main", "bucket-one", 2);
        QCOMPARE(stored().size(), size_t(1));
        const QString first = stored()[0].id;
        QVERIFY(!first.isEmpty());
        // The first target added is the default.
        QCOMPARE(config_->get_upload_default_target(), first);
        QCOMPARE(combo()->currentData().toString(), first);
        QCOMPARE(combo()->itemText(1), QString("Main"));
        auto *card = dialog.findChild<SettingCard *>("upload_target_" + first);
        QVERIFY(card);
        QCOMPARE(card->titleLabel->text(), QString("Main"));
        // The bucket and the host, which may break after its dots.
        QCOMPARE(card->contentLabel->text().remove(QChar(0x200B)), QString::fromUtf8("bucket-one · s3.us-east-1.amazonaws.com"));
        add("Second", "bucket-two", 3);
        QCOMPARE(stored().size(), size_t(2));
        const QString second = stored()[1].id;
        QCOMPARE(stored()[1].bucket, QString("bucket-two"));
        QCOMPARE(config_->get_upload_default_target(), first);
        QCOMPARE(combo()->currentData().toString(), first);
        // Editing shows what was saved; a name another target has stays refused.
        drive_upload_dialog([&](UploadTargetDialog *editor) {
            QCOMPARE(editor->name_edit->text(), QString("Second"));
            QCOMPARE(editor->bucket_edit->text(), QString("bucket-two"));
            QCOMPARE(editor->secret_edit->text(), QString("secret"));
            editor->name_edit->setText("MAIN");
            editor->save_button->click();
            QVERIFY(editor->isVisible());
            QVERIFY(!editor->errors.value("name")->isHidden());
        });
        dialog.findChild<QPushButton *>("upload_edit_" + second)->click();
        QCOMPARE(stored()[1].name, QString("Second"));
        drive_upload_dialog([&](UploadTargetDialog *editor) {
            editor->name_edit->setText("Renamed");
            editor->prefix_edit->setText("p/{dd}");
            editor->save_button->click();
        });
        dialog.findChild<QPushButton *>("upload_edit_" + second)->click();
        QTRY_COMPARE(combo()->itemText(2), QString("Renamed"));
        QCOMPARE(stored()[1].path_prefix, QString("p/{dd}"));
        QCOMPARE(stored()[1].id, second);
        QCOMPARE(dialog.findChild<SettingCard *>("upload_target_" + second)->titleLabel->text(), QString("Renamed"));
        // Cancelling changes nothing.
        drive_upload_dialog([](UploadTargetDialog *editor) {
            editor->name_edit->setText("Never saved");
            editor->cancel_button->click();
        });
        dialog.findChild<QPushButton *>("upload_edit_" + second)->click();
        QCOMPARE(stored()[1].name, QString("Renamed"));
        // A delete is asked about first.
        answer_next(false);
        dialog.findChild<QPushButton *>("upload_delete_" + second)->click();
        QCOMPARE(stored().size(), size_t(2));
        answer_next(true);
        dialog.findChild<QPushButton *>("upload_delete_" + second)->click();
        QTRY_COMPARE(combo()->count(), 2);
        QCOMPARE(stored().size(), size_t(1));
        QCOMPARE(config_->get_upload_default_target(), first);
        // Deleting the default clears it.
        answer_next(true);
        dialog.findChild<QPushButton *>("upload_delete_" + first)->click();
        QTRY_COMPARE(combo()->count(), 1);
        QVERIFY(stored().empty());
        QCOMPARE(config_->get_upload_default_target(), QString());
        QCOMPARE(combo()->currentData().toString(), QString());
        QVERIFY(!dialog.findChild<SettingCard *>("upload_target_" + first));
    }

    // The default and the link format are chosen in their combos and saved like any setting; the page's reset keeps
    // the targets, whose keys would be lost.
    void uploadGroupSavesTheDefaultAndTheLinkFormat() {
        const auto reset = qScopeGuard([this] {
            config_->set_upload_targets("");
            config_->set_upload_default_target("");
            config_->set_upload_link_format("url");
        });
        upload::Target a, b;
        a.id = "a";
        a.name = "A";
        a.endpoint = "http://localhost:9000";
        b = a;
        b.id = "b";
        b.name = "B";
        config_->set_upload_targets(upload::serialize_targets({a, b}));
        config_->set_upload_default_target("a");
        config_->set_upload_link_format("url");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(14, "saving");
        auto *targets = dialog.attr<QComboBox>("upload_default_combo");
        QCOMPARE(targets->count(), 3);
        QCOMPARE(targets->currentData().toString(), QString("a"));
        targets->setCurrentIndex(targets->findData("b"));
        auto *format = dialog.attr<QComboBox>("upload_format_combo");
        QCOMPARE(format->count(), 3);
        QCOMPARE(format->currentData().toString(), QString("url"));
        format->setCurrentIndex(format->findData("markdown"));
        dialog.apply_settings();
        QCOMPARE(config_->get_upload_default_target(), QString("b"));
        QCOMPARE(config_->get_upload_link_format(), QString("markdown"));
        reset_page(dialog);
        dialog.apply_settings();
        QCOMPARE(config_->get_upload_link_format(), QString("url"));
        QCOMPARE(upload::parse_targets(config_->get_upload_targets()).size(), size_t(2));
        QCOMPARE(config_->get_upload_default_target(), QString("b"));
    }

    // What changed in the settings from outside, or came from an imported file, shows in the list.
    void uploadGroupFollowsTheSettingsReadFromElsewhere() {
        const auto reset = qScopeGuard([this] {
            config_->set_upload_targets("");
            config_->set_upload_default_target("");
        });
        config_->set_upload_targets("");
        config_->set_upload_default_target("");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(14, "saving");
        upload::Target a, b;
        a.id = "a";
        a.name = "A";
        a.endpoint = "http://localhost:9000";
        b = a;
        b.id = "b";
        b.name = "B";
        config_->set_upload_targets(upload::serialize_targets({a, b}));
        config_->set_upload_default_target("b");
        dialog.refresh_settings();
        auto *combo = dialog.attr<QComboBox>("upload_default_combo");
        QCOMPARE(combo->count(), 3);
        QCOMPARE(combo->currentData().toString(), QString("b"));
        QVERIFY(dialog.findChild<SettingCard *>("upload_target_a"));
        QVERIFY(dialog.findChild<SettingCard *>("upload_target_b"));
        // An import writes the list and the default, and the window shows them.
        upload::Target c = a;
        c.id = "c";
        c.name = "C";
        dialog.load_imported_settings({{"upload/targets", upload::serialize_targets({c})}, {"upload/default_target", "c"}});
        QCOMPARE(config_->get_upload_default_target(), QString("c"));
        QCOMPARE(upload::parse_targets(config_->get_upload_targets()).size(), size_t(1));
        combo = dialog.attr<QComboBox>("upload_default_combo");
        QCOMPARE(combo->count(), 2);
        QCOMPARE(combo->currentData().toString(), QString("c"));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!dialog.findChild<SettingCard *>("upload_target_a"));
        QVERIFY(dialog.findChild<SettingCard *>("upload_target_c"));
    }

    // The upload group and its dialog in every language and scale: needs real fonts.
    void uploadGroupAndDialogFitEveryLanguage() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        auto &scale = get_dialog_scale();
        const int percent_before = scale.percent();
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([this, &scale, percent_before, language] {
            scale.set_percent(percent_before);
            I18nManager::load_language(language);
            config_->set_upload_targets("");
            config_->set_upload_default_target("");
        });
        upload::Target target;
        target.id = "a";
        target.name = "Cloudflare R2 team screenshots";
        target.endpoint = "https://0123456789abcdef.r2.cloudflarestorage.com";
        const auto targets = upload::serialize_targets({target});
        QStringList problems;
        for (const int percent : {100, 150, 200}) {
            scale.set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                const QString where = QString("%1 at %2%").arg(code).arg(percent);
                {
                    config_->set_upload_targets("");
                    config_->set_upload_default_target("");
                    SettingsDialog dialog(config_, config_->get_hotkey());
                    dialog.fit_to_available({4000, dialog.height()});
                    dialog.build_all_pages();
                    dialog.resize(0, dialog.height());
                    dialog.show();
                    dialog.on_nav_changed(14, "saving");
                    auto *default_combo = dialog.attr<QComboBox>("upload_default_combo");
                    QVERIFY(default_combo);
                    QCOMPARE(default_combo->count(), 1);
                    if (qstrcmp(code, "zh") == 0) QCOMPARE(default_combo->currentText(), QString::fromUtf8("未配置"));
                    QApplication::processEvents();
                    if (default_combo->width() < default_combo->sizeHint().width())
                        problems << where + ": combo " + default_combo->currentText() + " is cut";
                    config_->set_upload_targets(targets);
                    config_->set_upload_default_target(target.id);
                    dialog.refresh_settings();
                    QApplication::processEvents();
                    auto *group = dialog.attr<QWidget>("upload_group");
                    QVERIFY(group);
                    for (auto *widget : group->findChildren<QWidget *>()) {
                        if (!widget->isVisible()) continue;
                        if (auto *button = qobject_cast<QPushButton *>(widget); button && button->width() < button->sizeHint().width())
                            problems << where + ": button " + button->text() + " is cut";
                        if (!widget->layout()) continue;
                        const int needs = widget->layout()->totalMinimumSize().width();
                        if (needs > widget->width()) {
                            const auto *card = qobject_cast<SettingCard *>(widget->parentWidget());
                            const QString name = card ? card->titleLabel->text() : QString::fromLatin1(widget->metaObject()->className());
                            problems << QString("%1: %2 needs %3, has %4").arg(where, name).arg(needs).arg(widget->width());
                        }
                    }
                    auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
                    if (scroll->horizontalScrollBar()->maximum() > 0) problems << where + ": the page scrolls sideways";
                }
                UploadTargetDialog editor(target, {}, false);
                editor.show();
                QApplication::processEvents();
                for (auto *button : editor.findChildren<QPushButton *>())
                    if (button->width() < button->sizeHint().width()) problems << where + ": dialog button " + button->text() + " is cut";
                for (auto *label : editor.findChildren<QLabel *>()) {
                    if (!label->isVisible() || label->wordWrap()) continue;
                    if (label->width() < label->sizeHint().width() && label->objectName() != "upload_preview") problems << where + ": label " + label->text() + " is cut";
                }
                for (auto *box : editor.findChildren<QComboBox *>())
                    if (box->width() < box->sizeHint().width()) problems << where + ": combo " + box->currentText() + " is cut";
                editor.validate_fields();
                if (editor.scroll->horizontalScrollBar()->maximum() > 0) problems << where + ": the dialog scrolls sideways";
                if (editor.scroll->widget()->width() > editor.scroll->viewport()->width()) problems << where + ": the form is wider than its view";
                if (editor.height() > editor.screen()->availableGeometry().height()) problems << where + ": the dialog is taller than the screen";
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    // While a page is half built its controls are neither unsaved changes nor saved.
    void aHalfBuiltPageIsNotAnEdit() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.resize(1050, 900);
        dialog.show();
        auto *nav = dialog.findChild<NavigationInterface *>("SettingsNavigation");
        QTRY_VERIFY(nav->subItemCount("shortcuts") > 0);
        QTest::mousePress(nav->widget("translation"), Qt::LeftButton);
        QTRY_VERIFY(dialog.has_attr("translation_provider_combo") || dialog.content_stack->currentIndex() == 4);
        QVERIFY(!dialog.has_unsaved_changes());
        QVERIFY(dialog.apply_settings());
        QVERIFY(dialog.saved_keys().isEmpty());
        // A page wanted at once is completed there and then.
        dialog.build_all_pages();
        QVERIFY(dialog.has_attr("translation_provider_combo") && dialog.has_attr("log_toggle"));
        QTRY_COMPARE(dialog.content_stack->currentIndex(), 4);
        QVERIFY(!dialog.has_unsaved_changes());
    }

    // Another default engine is what the translation window opens with next; saving anything else leaves the one it last used.
    void aNewDefaultEngineReplacesTheOneTheWindowLastUsed() {
        const auto restore = qScopeGuard([this] {
            config_->set_translation_window_engine("");
            config_->set_translation_provider("deepl");
        });
        config_->set_translation_provider("deepl");
        config_->set_translation_window_engine("deepseek");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.on_nav_changed(4, "translation");
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_translation_window_engine(), QString("deepseek"));
        auto *combo = dialog.attr<QComboBox>("translation_provider_combo");
        combo->setCurrentIndex(combo->findData("azure"));
        QVERIFY(dialog.apply_settings());
        QCOMPARE(config_->get_translation_provider(), QString("azure"));
        QVERIFY(config_->get_translation_window_engine().isEmpty());
    }

    void clickingASubItemOfAnotherPageOpensItAndScrollsToTheGroup() {
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.resize(1050, 600);
        dialog.show();
        auto *nav = dialog.findChild<NavigationInterface *>("SettingsNavigation");
        QTRY_VERIFY(nav->subItemCount("shortcuts") > 0);
        emit nav->arrowClicked("pin");
        QTRY_VERIFY(nav->subItemCount("pin") > 3);
        // Only the page shown has a highlight.
        QCOMPARE(nav->currentSubRoute(), QString("shortcuts"));
        QTRY_VERIFY(!nav->animating());
        const int index = 3;
        const QString title = nav->subItemTitles("pin")[index];
        nav->subItem("pin", index)->click();
        QCOMPARE(dialog.content_stack->currentIndex(), 11);
        auto *scroll = qobject_cast<QScrollArea *>(dialog.content_stack->currentWidget());
        QVERIFY(scroll);
        QTRY_VERIFY(dialog.page_outline()->animating() || scroll->verticalScrollBar()->value() > 0);
        QCOMPARE(nav->currentSubRoute(), QString("pin"));
        QCOMPARE(nav->currentSubItem(), index);
        QTRY_VERIFY(!dialog.page_outline()->animating());
        const auto groups = page_groups(scroll);
        QCOMPARE(group_title_of(groups[index]), title);
        auto *bar = scroll->verticalScrollBar();
        QCOMPARE(bar->value(), std::clamp(group_top_of(scroll, groups[index]) - dialog_scaled(PageOutline::TOP_MARGIN), 0, bar->maximum()));
        QCOMPARE(nav->currentSubItem(), index);
        // The page left behind stays unfolded, without a highlight.
        QVERIFY(nav->isExpanded("shortcuts"));
        QVERIFY(nav->isExpanded("pin"));
    }

    // Every item and group title is shown whole in each language, with each page unfolded in turn:
    // long ones wrap, none is cut or pushes the window wider, and an item's text stops before its arrow.
    void navigationFitsEveryLanguageAtEveryScale() {
        if (QGuiApplication::platformName() != "windows") QSKIP("needs desktop fonts");
        const auto language = I18nManager::get_current_language();
        const int scale = get_dialog_scale().percent();
        const auto restore = qScopeGuard([&] { get_dialog_scale().set_percent(scale); I18nManager::load_language(language); });
        for (int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const auto *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                SettingsDialog dialog(config_, config_->get_hotkey());
                dialog.fit_to_available({4000, 2400});
                dialog.show();
                auto *nav = dialog.findChild<NavigationInterface *>("SettingsNavigation");
                const int beside_text = dialog_scaled(12 + 16 + 12) + dialog_scaled(12);
                const QStringList routes{"shortcuts", "mouse", "capture", "pin", "screen_annotation", "clipboard", "translation", "saving", "appearance", "tray", "log", "other"};
                for (const auto &route : routes) {
                    if (!nav->isExpanded(route)) emit nav->arrowClicked(route);
                    QTRY_VERIFY(!nav->animating());
                    QApplication::processEvents();
                    const auto where = [&](const QString &text) { return qPrintable(QString("%1 at %2%%, %3: %4").arg(code).arg(percent).arg(route, text)); };
                    auto *item = nav->widget(route);
                    // The item's size hint holds its text and the room for the arrow.
                    QVERIFY2(item->sizeHint().width() <= item->width(), where(item->text()));
                    for (int i = 0; i < nav->subItemCount(route); ++i) {
                        auto *sub = nav->subItem(route, i);
                        QVERIFY2(sub->height() >= sub->heightForWidth(sub->width()), where(sub->text()));
                        // The shortcut pages' groups are named to keep to one line.
                        if (route == "shortcuts" || route == "mouse") QVERIFY2(sub->heightForWidth(sub->width()) == dialog_scaled(36), where(sub->text()));
                        // Chinese and Japanese break between characters; words of other scripts must each fit a line.
                        static const QRegularExpression breaks_anywhere(QStringLiteral("[\\p{Han}\\p{Hiragana}\\p{Katakana}]"));
                        for (const auto &word : sub->text().split(' ', Qt::SkipEmptyParts))
                            if (!word.contains(breaks_anywhere))
                                QVERIFY2(sub->fontMetrics().horizontalAdvance(word) <= sub->width() - beside_text, where(word));
                    }
                }
                QVERIFY(nav->widget("about")->sizeHint().width() <= nav->widget("about")->width());
                QCOMPARE(nav->scrollArea()->horizontalScrollBar()->maximum(), 0);
            }
        }
    }
};

QTEST_MAIN(SettingsWindowTests)
#include "test_settings_window.moc"

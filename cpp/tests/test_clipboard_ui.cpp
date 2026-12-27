#include "ui/fluent_lite/fluent_dialog.h"
#include "clipboard/controllers/clipboard_controller.h"
#include "clipboard/core/manager.h"
#include "clipboard/services/manage_dialog_service.h"
#include "clipboard/ui/dialogs/manage_dialog.h"
#include "clipboard/ui/resources/emoji_data.h"
#include "clipboard/ui/theme/themes.h"
#include "clipboard/ui/widgets/emoji_images.h"
#include "clipboard/ui/widgets/emoji_page.h"
#include "clipboard/ui/widgets/group_bar.h"
#include "clipboard/ui/widgets/item_delegate.h"
#include "clipboard/ui/windows/clipboard_window.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/ui_scale.h"
#include "settings/special_paste.h"
#include "settings/tool_settings.h"
#include "clipboard/ui/widgets/reorder_list.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/cards.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/segmented.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/special_paste_dialog.h"
#include "app/welcome/pages.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QKeyEvent>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace jietuba;
using namespace jietuba::clipboard;

namespace {
// Clicks "Reset This Page" and answers Yes to its question.
void reset_page(QWidget &dialog) {
    QTimer::singleShot(0, [] {
        auto *modal = QApplication::activeModalWidget();
        for (auto *box : modal ? modal->findChildren<jietuba::DialogButtonRow *>() : QList<jietuba::DialogButtonRow *>())
            for (auto *button : box->buttons())
                if (box->buttonRole(button) == QDialogButtonBox::YesRole) button->click();
    });
    for (auto *button : dialog.findChildren<QPushButton *>())
        if (button->text() == settings_tr("Reset This Page")) button->click();
}
}

// The clipboard backend, its windows and its settings, on a database in a throwaway folder.
class ClipboardUiTests : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    ToolSettingsManager *config_ = nullptr;

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        config_ = get_tool_settings_manager(new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this));
        config_->set_log_dir(dir_.filePath("logs"));
        config_->set_clipboard_db_path(QDir::toNativeSeparators(dir_.filePath("clipboard/clipboard.db")));
        // Saving checks global hotkeys against the system; the default may be taken here.
        config_->set_hotkey("");
        config_->set_clipboard_hotkey("");
        // Kept open after pasting and after deactivation.
        config_->set_clipboard_close_after_paste(false);
        config_->set_clipboard_close_on_click_outside(false);
        QVERIFY(ClipboardManager::instance().is_available());
    }

    void cleanup() {
        ClipboardManager::instance().clear_history(false);
        for (const auto &group : ClipboardManager::instance().get_groups()) ClipboardManager::instance().delete_group(group.id);
        QApplication::processEvents();
    }

    // The settings window saves into the configuration; an open window then shows the keys it names.
    void anOpenWindowShowsWhatTheSettingsWindowSaved() {
        auto &manager = ClipboardManager::instance();
        const auto group = manager.create_group("Saved");
        const auto grouped = manager.add_item("grouped");
        QVERIFY(group && grouped && manager.move_to_group(*grouped, *group));
        QVERIFY(manager.add_item("loose"));
        const auto restore = qScopeGuard([this] {
            config_->set_clipboard_hide_grouped_in_history(false);
            config_->set_clipboard_group_bar_position("top");
            config_->set_clipboard_display_lines(1);
        });
        ClipboardWindow window;
        window.show();
        QTRY_COMPARE(window.list_widget->count(), 2);
        config_->set_clipboard_hide_grouped_in_history(true);
        config_->set_clipboard_group_bar_position("left");
        config_->set_clipboard_display_lines(3);
        // Keys the save did not touch change nothing yet.
        window.apply_saved_settings({"clipboard_history_limit_spin"});
        QCOMPARE(window.list_widget->count(), 2);
        QCOMPARE(window.item_delegate->display_lines(), 1);
        window.apply_saved_settings({"clipboard_hide_grouped_in_history", "clipboard_group_bar_position", "clipboard_display_lines"});
        QTRY_COMPARE(window.list_widget->count(), 1);
        QCOMPARE(window.group_bar->position, QString("left"));
        QCOMPARE(window.item_delegate->display_lines(), 3);
        window.close();
    }

    void theSettingsPageAppliesAndResetsTheClipboard() {
        config_->set_clipboard_enabled(true);
        config_->set_clipboard_history_limit(100);
        config_->set_clipboard_open_position("cursor");
        SettingsDialog dialog(config_, config_->get_hotkey());
        dialog.show();
        dialog.on_nav_changed(2, "clipboard");
        QVERIFY(!dialog.has_unsaved_changes());
        auto *enabled = dialog.attr<SwitchSettingCard>("clipboard_enabled_toggle");
        auto *limit = dialog.attr<QSpinBox>("clipboard_history_limit_spin");
        auto *position = qobject_cast<QComboBox *>(dialog.behavior_control("clipboard_open_position"));
        QVERIFY(enabled && limit && position);
        QCOMPARE(position->currentData().toString(), QString("cursor"));
        enabled->setChecked(false);
        limit->setValue(321);
        position->setCurrentIndex(position->findData("previous"));
        QVERIFY(dialog.has_unsaved_changes());
        // Special paste entries are edited elsewhere and saved like the controls.
        auto entries = special_paste::default_entries();
        entries.first().second = false;
        dialog.clipboard_special_paste_entries = entries;
        QVERIFY(dialog.apply_settings());
        QVERIFY(!config_->get_clipboard_enabled());
        QCOMPARE(config_->get_clipboard_history_limit(), qint64(321));
        QCOMPARE(config_->get_clipboard_open_position(), QString("previous"));
        QCOMPARE(special_paste::load(config_), entries);

        // The appearance group notifies the theme manager.
        auto *font_combo = dialog.attr<QComboBox>("_clip_font_combo");
        QVERIFY(font_combo && font_combo->count() > 1);
        QSignalSpy font_changed(get_theme_manager(), &ThemeManager::font_size_changed);
        font_combo->setCurrentIndex(font_combo->currentIndex() == 0 ? 1 : 0);
        QVERIFY(dialog.apply_settings());
        QCOMPARE(font_changed.size(), 1);
        QCOMPARE(config_->get_clipboard_font_size(), font_combo->currentData().toLongLong());

        // Reset restores and saves the clipboard page's defaults.
        reset_page(dialog);
        QCOMPARE(enabled->isChecked(), config_->app_defaults().value("clipboard_enabled").toBool());
        QCOMPARE(limit->value(), config_->app_defaults().value("clipboard_history_limit").toInt());
        QCOMPARE(position->currentData().toString(), QString("cursor"));
        QCOMPARE(config_->get_clipboard_open_position(), QString("cursor"));
        QCOMPARE(font_changed.size(), 2);
        QCOMPARE(config_->get_clipboard_font_size(), config_->app_defaults().value("clipboard_font_size").toLongLong());
        QCOMPARE(*dialog.clipboard_special_paste_entries, special_paste::default_entries());
        QCOMPARE(special_paste::load(config_), special_paste::default_entries());
        QCOMPARE(config_->get_clipboard_history_limit(), config_->app_defaults().value("clipboard_history_limit").toLongLong());
        dialog.hide();
    }

    // Every emoji of the groups has a name in each interface language; the expected names are CLDR 49's.
    void everyEmojiHasANameInEveryLanguage() {
        const auto [order, groups] = get_emoji_groups();
        qsizetype total = 0;
        for (const auto &group : order) total += groups.value(group).size();
        QCOMPARE(total, 1531);
        for (const char *language : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
            const auto &names = emoji_names(language);
            for (const auto &group : order)
                for (const auto &emoji : groups.value(group)) QVERIFY2(!emoji_name(names, emoji).isEmpty(), qPrintable(QString("%1 %2").arg(language, emoji)));
        }
        QCOMPARE(emoji_name(emoji_names("zh"), QString::fromUtf8("👍")), QString::fromUtf8("拇指向上"));
        QCOMPARE(emoji_name(emoji_names("zh_TW"), QString::fromUtf8("👍")), QString::fromUtf8("讚"));
        QCOMPARE(emoji_name(emoji_names("en"), QString::fromUtf8("🐱")), QString("cat face"));
        QCOMPARE(emoji_name(emoji_names("ja"), QString::fromUtf8("❤️")), QString::fromUtf8("赤いハート"));
        QCOMPARE(emoji_name(emoji_names("ko"), QString::fromUtf8("🐱")), QString::fromUtf8("고양이 얼굴"));
        QVERIFY(emoji_names("xx").isEmpty());
    }

    // Keywords match as well as names, case does not matter, and every word must match.
    void emojiSearchMatchesNamesAndKeywords() {
        const QStringList emojis{QString::fromUtf8("😀"), QString::fromUtf8("👍"), QString::fromUtf8("🐱"), QString::fromUtf8("❤️")};
        const QList<const QHash<QString, QString> *> zh{&emoji_names("zh")};
        const QList<const QHash<QString, QString> *> zh_en{&emoji_names("zh"), &emoji_names("en")};
        QCOMPARE(filter_emoji(emojis, QString::fromUtf8("赞"), zh), QStringList{QString::fromUtf8("👍")});
        QCOMPARE(filter_emoji(emojis, QString::fromUtf8("猫"), zh), QStringList{QString::fromUtf8("🐱")});
        QCOMPARE(filter_emoji(emojis, "THUMBS", zh), QStringList{});
        QCOMPARE(filter_emoji(emojis, "THUMBS", zh_en), QStringList{QString::fromUtf8("👍")});
        QCOMPARE(filter_emoji(emojis, "red heart", zh_en), QStringList{QString::fromUtf8("❤️")});
        QCOMPARE(filter_emoji(emojis, "red cat", zh_en), QStringList{});
        QCOMPARE(filter_emoji(emojis, QString::fromUtf8("🐱"), zh), QStringList{QString::fromUtf8("🐱")});
        QCOMPARE(filter_emoji(emojis, "   ", zh_en), QStringList{});
        // Words with spaces between them match from a word's start: "cat" is not in "communication", "고양" is in "고양이";
        // Japanese matches inside a word, as 猫 in 子猫.
        const QStringList more{QString::fromUtf8("🐱"), QString::fromUtf8("📱")};
        QCOMPARE(filter_emoji(more, "cat", {&emoji_names("en")}), QStringList{QString::fromUtf8("🐱")});
        QCOMPARE(filter_emoji(more, "mmunication", {&emoji_names("en")}), QStringList{});
        QCOMPARE(filter_emoji(more, QString::fromUtf8("고양"), {&emoji_names("ko")}), QStringList{QString::fromUtf8("🐱")});
        QCOMPARE(filter_emoji(more, QString::fromUtf8("양이"), {&emoji_names("ko")}), QStringList{});
        QCOMPARE(filter_emoji(more, QString::fromUtf8("猫"), {&emoji_names("ja")}), QStringList{QString::fromUtf8("🐱")});
    }

    // Before the grid is entered, left and right are the window's and Enter only enters it; Down enters, the arrows
    // move by cell and row, Up from the top row leaves unless held. Arrows in the search box carry on in the grid,
    // text typed in the grid goes to the box, and a search's Enter picks its first result.
    void theEmojiPageKeysAndClicks() {
        EmojiPage page(THEME_LIGHT());
        page.resize(450, 500);
        page.show();
        QVERIFY(QTest::qWaitForWindowExposed(&page));
        QSignalSpy activated(&page, &EmojiPage::emoji_activated);
        QSignalSpy switched(&page, &EmojiPage::switch_group_requested);
        QVERIFY(!page.handle_key(Qt::Key_Left));
        QVERIFY(!page.handle_key(Qt::Key_Right));
        QVERIFY(page.handle_key(Qt::Key_Return));
        QCOMPARE(page.grid->cursor(), std::optional<int>(0));
        QCOMPARE(activated.size(), 0);
        QVERIFY(page.leave_grid());
        QVERIFY(!page.leave_grid());

        const int columns = page.grid->columns();
        QVERIFY(page.handle_key(Qt::Key_Down));
        QCOMPARE(page.grid->cursor(), std::optional<int>(0));
        QVERIFY(page.handle_key(Qt::Key_Left));
        QCOMPARE(page.grid->cursor(), std::optional<int>(0));
        page.handle_key(Qt::Key_Down);
        QCOMPARE(page.grid->cursor(), std::optional<int>(columns));
        page.handle_key(Qt::Key_Right);
        QCOMPARE(page.grid->cursor(), std::optional<int>(columns + 1));
        page.handle_key(Qt::Key_Up);
        QCOMPARE(page.grid->cursor(), std::optional<int>(1));
        QVERIFY(page.handle_key(Qt::Key_Return));
        QCOMPARE(activated.takeFirst().at(0).toString(), page.grid->emoji_at(1));
        page.handle_key(Qt::Key_Up, true);
        QCOMPARE(page.grid->cursor(), std::optional<int>(1));
        page.handle_key(Qt::Key_Up);
        QCOMPARE(page.grid->cursor(), std::nullopt);
        QVERIFY(!page.handle_key(Qt::Key_A));

        QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QApplication::sendEvent(page.grid, &right);
        QCOMPARE(switched.size(), 1);
        QCOMPARE(switched.front().at(0).toInt(), 1);

        QLineEdit box;
        page.set_search_input(&box);
        QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
        QApplication::sendEvent(&box, &up);
        QCOMPARE(page.grid->cursor(), std::nullopt);
        QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
        QApplication::sendEvent(&box, &down);
        QCOMPARE(page.grid->cursor(), std::optional<int>(0));
        QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
        QApplication::sendEvent(&box, &left);
        QCOMPARE(page.grid->cursor(), std::optional<int>(0));
        QSignalSpy typed(&page, &EmojiPage::text_typed);
        QKeyEvent letter(QEvent::KeyPress, Qt::Key_C, Qt::NoModifier, "c");
        QApplication::sendEvent(page.grid, &letter);
        QCOMPARE(typed.size(), 1);
        QCOMPARE(typed.front().at(0).toString(), QString("c"));

        page.set_query("cat face");
        QVERIFY(page.handle_key(Qt::Key_Return));
        QCOMPARE(activated.takeFirst().at(0).toString(), page.grid->emoji_at(0));
        page.set_query(QString());

        QTest::mouseClick(page.grid, Qt::LeftButton, Qt::NoModifier, page.grid->cell_rect(3).center());
        QCOMPARE(activated.size(), 1);
        QCOMPARE(activated.front().at(0).toString(), page.grid->emoji_at(3));
    }
};

QTEST_MAIN(ClipboardUiTests)
#include "test_clipboard_ui.moc"

#include "clipboard_test_support.h"
#include "clipboard/core/line_icons.h"
#include "clipboard/services/file_payload_service.h"
#include "clipboard/services/group_service.h"
#include "clipboard/services/import_export_service.h"
#include "clipboard/ui/dialogs/manage_dialog.h"
#include "clipboard/ui/forms/file_content_form.h"
#include "clipboard/ui/forms/form_widgets.h"
#include "clipboard/ui/forms/group_icon_picker.h"
#include "clipboard/ui/forms/image_content_form.h"
#include "clipboard/ui/group_kind_style.h"
#include "clipboard/ui/widgets/manage_rows.h"
#include "clipboard/ui/widgets/reorder_list.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "pin/pin_file_card.h"
#include "pin/pin_manager.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/segmented.h"
#include "ui/fluent_lite/theme.h"
#include "caption_check.h"
#include <QComboBox>
#include <QDragEnterEvent>
#include <QFrame>
#include <QPushButton>
#include <QEvent>
#include <QFile>
#include <QMimeData>
#include <QKeyEvent>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <functional>

using namespace clipboard_test;

// Records the windows that get shown, to catch widgets made visible before they have a parent.
class WindowShowSpy : public QObject {
public:
    QStringList shown;
    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() != QEvent::Show) return false;
        if (auto *widget = qobject_cast<QWidget *>(object); widget && widget->isWindow()) shown << widget->metaObject()->className();
        return false;
    }
};

namespace {
// Picks the entry whose data is `value` (empty for "any").
void choose(ComboBox *combo, const QString &value) {
    const int index = combo->findData(value);
    QVERIFY2(index >= 0, qPrintable(value));
    combo->setCurrentIndex(index);
}
}

// The clipboard manage window on a real database, offscreen: groups and items created,
// edited, reordered, moved and deleted through its controls, and CSV import/export.
class ClipboardManageTests : public QObject {
    Q_OBJECT
    Environment env_;
    ClipboardManager &manager() { return ClipboardManager::instance(); }

    ManageDialog *open_dialog() {
        auto *dialog = get_manage_dialog(&manager());
        dialog->show_and_activate();
        QApplication::processEvents();
        return dialog;
    }

    static QStringList row_texts(QListWidget *list) {
        QStringList texts;
        for (int row = 0; row < list->count(); ++row) texts << list->item(row)->text();
        return texts;
    }

    static QPoint row_center(QListWidget *list, int row) { return list->visualItemRect(list->item(row)).center(); }

    // Deletes the group in this row through its menu and hands over the question that opens.
    static void with_delete_dialog(ManageDialog *dialog, int row, const std::function<void(QDialog *)> &answer) {
        bool asked = false;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &timer, [&] {
            auto *question = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!question) return;
            timer.stop();
            asked = true;
            answer(question);
            // A failed check returned before answering.
            if (question->isVisible()) question->reject();
        });
        timer.start(10);
        QVERIFY(menu_pick(dialog->group_list, row, QCoreApplication::translate("ManageDialog", "Delete Group")) && asked);
    }
    static bool menu_pick(QListWidget *list, int row, const QString &entry, QStringList *seen = nullptr) {
        MenuPicker picker(entry);
        emit list->customContextMenuRequested(row_center(list, row));
        if (seen) *seen = picker.seen;
        return picker.picked;
    }

private slots:
    void initTestCase() { QVERIFY(env_.init(this)); }

    void theManageWindowUsesTheStandardCaption() {
        use_test_app_icon();
        auto *dialog = open_dialog();
        VERIFY_STANDARD_CAPTION(*dialog);
    }

    void init() { QVERIFY(env_.fresh_database()); }

    void starterGroupsAreAddedOnceAndOnlyWithoutGroups() {
        auto &manager = ClipboardManager::instance();
        const auto translate = [](const char *text) { return QString::fromUtf8(text); };
        const auto names = [&manager] {
            QStringList list;
            for (const auto &group : manager.get_groups()) list << group.name;
            return list;
        };
        const auto restore = qScopeGuard([this] { env_.config->set_clipboard_starter_groups_seeded(false); });

        // Someone who already has groups gets nothing new, and is not asked again.
        env_.config->set_clipboard_starter_groups_seeded(false);
        QVERIFY(manager.create_group("Work"));
        seed_starter_groups(manager, env_.config, translate);
        QCOMPARE(names(), QStringList{"Work"});
        QVERIFY(env_.config->get_clipboard_starter_groups_seeded());

        // A history without groups gets a normal group to move items into, then an image filter group.
        QVERIFY(env_.fresh_database());
        env_.config->set_clipboard_starter_groups_seeded(false);
        seed_starter_groups(manager, env_.config, translate);
        const auto groups = manager.get_groups();
        QCOMPARE(groups.size(), 2);
        QCOMPARE(groups[0].name, QString("Favorites"));
        QCOMPARE(groups[0].group_type, static_cast<int>(GroupType::NORMAL));
        QCOMPARE(groups[1].name, QString("Image"));
        QVERIFY(groups[1].is_filter());
        QCOMPARE(groups[1].filter_rule, std::optional<FilterRule>(FilterRule::of_kind("image")));
        const auto note_id = manager.add_item("note");
        QVERIFY(note_id);
        QVERIFY(manager.move_to_group(*note_id, groups[0].id));

        // Deleting every group does not bring them back.
        for (const auto &group : groups) QVERIFY(manager.delete_group(group.id));
        seed_starter_groups(manager, env_.config, translate);
        QVERIFY(names().isEmpty());
    }

    void cleanup() {
        if (auto *dialog = get_existing_manage_dialog()) {
            dialog->hide();
            destroy_manage_dialog();
        }
        QApplication::processEvents();
    }

    void withoutGroupsItAsksForOne() {
        auto *dialog = open_dialog();
        QCOMPARE(dialog->group_list->count(), 0);
        QVERIFY(!dialog->add_item_btn->isEnabled());
        QVERIFY(!dialog->save_btn->isVisible());
        QVERIFY(!dialog->grab().isNull());
        // Saving content without a group is refused.
        ModalAnswerer ok(true);
        dialog->switch_page(1);
        QVERIFY(!dialog->save_btn->isVisible());
    }

    void groupIconsReflowWhenWindowResizes() {
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        dialog->emoji_tab_buttons[1]->click();
        dialog->resize(1000, 760);
        QTRY_VERIFY(dialog->emoji_scroll->widget());
        QApplication::processEvents();
        auto *scroll = dialog->emoji_scroll.data();
        auto *container = scroll->widget();
        QTRY_COMPARE(container->findChildren<QPushButton *>().size(), dialog->emoji_groups.value(dialog->emoji_group_order[1]).size());
        const auto buttons = container->findChildren<QPushButton *>();
        QVERIFY(!buttons.isEmpty());
        const auto columns = [&buttons] {
            int result = 0;
            for (auto *button : buttons)
                if (button->y() == buttons.first()->y()) ++result;
            return result;
        };
        const int narrow_columns = columns();
        const int narrow_height = container->height();
        dialog->resize(1500, 760);
        QTRY_VERIFY(columns() > narrow_columns);
        QCOMPARE(scroll->widget(), container);
        QCOMPARE(container->findChildren<QPushButton *>(), buttons);
        QVERIFY(container->height() < narrow_height);
        QCOMPARE(container->width(), scroll->viewport()->width());

        dialog->resize(1500, 1400);
        QTRY_COMPARE(scroll->verticalScrollBar()->maximum(), 0);
        QTRY_COMPARE(container->width(), scroll->viewport()->width());

        dialog->resize(1000, 760);
        QTRY_COMPARE(columns(), narrow_columns);
        for (auto *button : buttons) QVERIFY(container->rect().contains(button->geometry()));
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        scroll->ensureWidgetVisible(buttons.last());
        QTRY_VERIFY(scroll->verticalScrollBar()->value() > 0);
        buttons.last()->click();
        QCOMPARE(dialog->icon_input->text(), buttons.last()->text());
        QCOMPARE(dialog->icon_preview->text(), buttons.last()->text());
    }

    void groupIconsLoadInBatchesAndCancelOldGroups() {
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        dialog->emoji_tab_buttons[1]->click();
        auto *scroll = dialog->emoji_scroll.data();
        auto *container = scroll->widget();
        auto expected = dialog->emoji_groups.value(dialog->emoji_group_order[1]);
        QVERIFY(dialog->emoji_tab_buttons[1]->isChecked());
        QVERIFY(container->findChildren<QPushButton *>().isEmpty());
        // Each wait returns right after one batch, however slow the machine is.
        QSignalSpy batches(container->findChild<QTimer *>(), &QTimer::timeout);
        QVERIFY(batches.wait());
        const auto buttons = container->findChildren<QPushButton *>();
        QVERIFY(!buttons.isEmpty());
        QVERIFY(buttons.size() < expected.size());
        for (int i = 0; i < buttons.size(); ++i) {
            QCOMPARE(buttons[i]->text(), expected[i]);
            QVERIFY(!buttons[i]->autoDefault());
        }
        // The dialog may still be laying itself out, so both heights are taken for one width.
        const int width = container->width();
        const int reserved_height = container->layout()->heightForWidth(width);
        buttons.first()->click();
        QCOMPARE(dialog->icon_input->text(), expected.first());
        QVERIFY(batches.wait());
        QVERIFY(container->findChildren<QPushButton *>().size() > buttons.size());
        QCOMPARE(container->layout()->heightForWidth(width), reserved_height);

        dialog->emoji_tab_buttons[2]->click();
        container = scroll->widget();
        expected = dialog->emoji_groups.value(dialog->emoji_group_order[2]);
        QVERIFY(container->findChildren<QPushButton *>().isEmpty());
        QTRY_COMPARE(container->findChildren<QPushButton *>().size(), expected.size());
        const auto replacement_buttons = container->findChildren<QPushButton *>();
        for (int i = 0; i < expected.size(); ++i) QCOMPARE(replacement_buttons[i]->text(), expected[i]);
        QVERIFY(dialog->icon_input->text() != expected.first());

        dialog->emoji_tab_buttons[1]->click();
        dialog->new_group_btn->click();
        container = dialog->emoji_scroll->widget();
        expected = dialog->emoji_groups.value(dialog->emoji_group_order[0]);
        QTRY_COMPARE(container->findChildren<QPushButton *>().size(), expected.size());
        const auto rebuilt_buttons = container->findChildren<LineIconButton *>();
        QCOMPARE(rebuilt_buttons.size(), expected.size());
        for (int i = 0; i < expected.size(); ++i) QCOMPARE(rebuilt_buttons[i]->line_icon(), expected[i]);
        QCOMPARE(dialog->chosen_icon, GENERAL_GROUP_ICON());
    }

    void groupsAreCreatedEditedAndDeleted() {
        auto *dialog = open_dialog();
        QSignalSpy added(dialog, &ManageDialog::group_added);
        dialog->new_group_btn->click();
        QCOMPARE(dialog->current_mode, QString("group"));
        QVERIFY(dialog->group_name_input);
        {
            // A blank name is refused.
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(manager().get_groups().isEmpty());
        }
        dialog->group_name_input->setText("  Work  ");
        // The group type picks the default icon and the header.
        dialog->radio_file->click();
        QCOMPARE(dialog->chosen_icon, QUICK_LAUNCH_GROUP_ICON());
        QVERIFY(dialog->detail_title->text().contains("Quick Launch"));
        dialog->radio_hidden->click();
        QCOMPARE(dialog->chosen_icon, HIDDEN_GROUP_ICON());
        dialog->radio_normal->click();
        QCOMPARE(dialog->chosen_icon, GENERAL_GROUP_ICON());
        // A custom icon survives switching to hidden and back.
        dialog->icon_input->setText(QString::fromUtf8("⭐"));
        dialog->radio_hidden->click();
        QCOMPARE(dialog->icon_input->text(), QString::fromUtf8("⭐"));
        dialog->radio_normal->click();
        QCOMPARE(dialog->icon_input->text(), QString::fromUtf8("⭐"));
        // Emoji tabs and preset icons fill the field; typed text keeps its first character.
        QVERIFY(dialog->emoji_tab_buttons.size() > 1);
        dialog->emoji_tab_buttons[1]->click();
        QVERIFY(dialog->emoji_tab_buttons[1]->isChecked());
        QTRY_VERIFY(!dialog->emoji_scroll->widget()->findChildren<QPushButton *>().isEmpty());
        QPushButton *preset = nullptr;
        for (auto *button : dialog->emoji_scroll->widget()->findChildren<QPushButton *>())
            if (!button->text().isEmpty()) preset = button;
        QVERIFY(preset);
        preset->click();
        QCOMPARE(dialog->icon_input->text(), preset->text());
        // Presets made of several code points stay whole, also past four UTF-16 units (🧔‍♂️, 👩‍❤️‍💋‍👨).
        QPushButton *joined = nullptr;
        for (int tab = 0; tab < dialog->emoji_tab_buttons.size() && !joined; ++tab) {
            dialog->emoji_tab_buttons[tab]->click();
            QTRY_COMPARE(dialog->emoji_scroll->widget()->findChildren<QPushButton *>().size(), dialog->emoji_groups.value(dialog->emoji_group_order[tab]).size());
            for (auto *button : dialog->emoji_scroll->widget()->findChildren<QPushButton *>())
                if (!joined && button->text().size() > 4) joined = button;
        }
        QVERIFY(joined);
        joined->click();
        QCOMPARE(dialog->icon_input->text(), joined->text());
        QCOMPARE(dialog->icon_preview->text(), joined->text());
        dialog->icon_input->setText(QString::fromUtf8("🧔‍♂️ extra"));
        QCOMPARE(dialog->icon_input->text(), QString::fromUtf8("🧔‍♂️"));
        dialog->save_btn->click();
        QCOMPARE(added.size(), 1);
        auto groups = manager().get_groups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups.first().name, QString("Work"));
        QCOMPARE(groups.first().icon.value_or(QString()), QString::fromUtf8("🧔‍♂️"));
        // The new group is selected with its new item form.
        QCOMPARE(dialog->selected_group_id, std::optional<qint64>(groups.first().id));
        QCOMPARE(dialog->current_mode, QString("content"));

        // A second group with the same name is refused.
        dialog->new_group_btn->click();
        dialog->group_name_input->setText("Work");
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("already exists"));
        }
        dialog->group_name_input->setText("Apps");
        dialog->radio_file->click();
        dialog->save_btn->click();
        groups = manager().get_groups();
        QCOMPARE(groups.size(), 2);
        QCOMPARE(groups.last().group_type, static_cast<int>(GroupType::FILE));
        QCOMPARE(row_texts(dialog->group_list), (QStringList{"Work", "Apps"}));

        // Editing renames and changes the type.
        dialog->group_list->setCurrentRow(0);
        dialog->edit_group_btn->click();
        QCOMPARE(dialog->editing_group_id, std::optional<qint64>(groups.first().id));
        dialog->group_name_input->setText("Office");
        dialog->radio_hidden->click();
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().name, QString("Office"));
        QCOMPARE(manager().get_groups().first().group_type, static_cast<int>(GroupType::HIDDEN));

        // The group menu edits and moves.
        QVERIFY(menu_pick(dialog->group_list, 1, "Edit Group"));
        QCOMPARE(dialog->editing_group_id, std::optional<qint64>(groups.last().id));
        QVERIFY(menu_pick(dialog->group_list, 1, "Move to Top"));
        QCOMPARE(manager().get_groups().first().id, groups.last().id);
        QVERIFY(menu_pick(dialog->group_list, 0, "Move to Bottom"));
        QCOMPARE(manager().get_groups().last().id, groups.last().id);
        // Alt+Up moves the current group too.
        dialog->group_list->setCurrentRow(1);
        QTest::keyClick(dialog->group_list, Qt::Key_Up, Qt::AltModifier | Qt::KeypadModifier);
        QCOMPARE(manager().get_groups().first().id, groups.last().id);
        emit dialog->group_list->itemDoubleClicked(dialog->group_list->item(0));
        QCOMPARE(dialog->editing_group_id, std::optional<qint64>(groups.last().id));

        // Delete asks first.
        {
            ModalAnswerer no(false);
            dialog->delete_btn->click();
            QCOMPARE(manager().get_groups().size(), 2);
            QVERIFY(no.texts.join(" ").contains("delete \"Apps\""));
        }
        {
            ModalAnswerer yes(true);
            QVERIFY(menu_pick(dialog->group_list, 0, "Delete Group"));
            QCOMPARE(yes.answered(), 1);
        }
        QCOMPARE(manager().get_groups().size(), 1);
        QCOMPARE(dialog->group_list->count(), 1);
        QVERIFY(!dialog->grab().isNull());
    }

    void theFirstIconTabHoldsLineIcons() {
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        // A new group starts on its type's line icon, which the emoji field does not show.
        QVERIFY(dialog->emoji_tab_buttons.first()->isChecked());
        QCOMPARE(dialog->chosen_icon, QString("line:folder"));
        QCOMPARE(dialog->icon_preview->icon(), QString("line:folder"));
        QVERIFY(dialog->icon_input->text().isEmpty());
        const auto cells = [dialog] { return dialog->emoji_scroll->widget()->findChildren<LineIconButton *>(); };
        QTRY_COMPARE(cells().size(), line_icons().size());

        dialog->icon_input->setText(QString::fromUtf8("🐱"));
        QCOMPARE(dialog->chosen_icon, QString::fromUtf8("🐱"));
        cells().at(line_icons().indexOf("line:code"))->click();
        QCOMPARE(dialog->chosen_icon, QString("line:code"));
        QCOMPARE(dialog->icon_preview->icon(), QString("line:code"));
        QVERIFY(dialog->icon_preview->text().isEmpty());
        QVERIFY(dialog->icon_input->text().isEmpty());
        // Drawn in the text color, so dark on the light theme and light on the dark one.
        const auto restore = qScopeGuard([dark = get_ui_theme()->tokens().is_dark()] { get_ui_theme()->set_mode(QString(dark ? "dark" : "light"), false); });
        for (const auto &[mode, dark] : {std::pair{"light", false}, std::pair{"dark", true}}) {
            get_ui_theme()->set_mode(QString(mode), false);
            // Grabbed from the window: the tile's own background is translucent.
            const QImage image = dialog->grab(QRect(dialog->icon_preview->mapTo(dialog, QPoint(0, 0)), dialog->icon_preview->size())).toImage();
            const int background = image.pixelColor(image.width() / 2, image.height() / 6).lightness();
            int strokes = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const int lightness = image.pixelColor(x, y).lightness();
                    if (dark ? lightness > background + 120 : lightness < background - 120) ++strokes;
                }
            QVERIFY2(strokes > 20, qPrintable(QString("%1: %2 stroke pixels on %3").arg(mode).arg(strokes).arg(background)));
        }

        // Saved, listed and opened again as the same icon; the list and its heading paint it.
        dialog->group_name_input->setText("Snippets");
        dialog->save_btn->click();
        const auto group = manager().get_groups().first();
        QCOMPARE(group.icon, std::optional<QString>("line:code"));
        QCOMPARE(dialog->list_title_icon->icon(), QString("line:code"));
        QVERIFY(dialog->list_title_icon->isVisible());
        QCOMPARE(dialog->list_title->text(), QString("Snippets"));
        QVERIFY(!dialog->grab().isNull());
        dialog->open_group_editor(group.id);
        QCOMPARE(dialog->chosen_icon, QString("line:code"));
        // Emptying the emoji field goes back to the type's default.
        dialog->icon_input->setText(QString::fromUtf8("🐱"));
        dialog->icon_input->clear();
        QCOMPARE(dialog->chosen_icon, QString("line:folder"));
        dialog->new_group_btn->click();
        QVERIFY(!dialog->list_title_icon->isVisible());
    }

    void anEmojiChosenBeforeStaysThroughATypeChange() {
        const auto id = manager().create_group("Old", std::nullopt, QString::fromUtf8("📁"));
        QVERIFY(id);
        auto *dialog = open_dialog();
        dialog->open_group_editor(*id);
        QCOMPARE(dialog->icon_input->text(), QString::fromUtf8("📁"));
        dialog->radio_file->click();
        QCOMPARE(dialog->chosen_icon, QString::fromUtf8("📁"));
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().icon, std::optional<QString>(QString::fromUtf8("📁")));
        QCOMPARE(manager().get_groups().first().group_type, static_cast<int>(GroupType::FILE));
    }

    void filterGroupsAreCreatedAndTakeNoContent() {
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        dialog->group_name_input->setText("Images");
        QVERIFY(dialog->radio_filter->isEnabled());
        QVERIFY(dialog->filter_kind_box->isHidden());
        dialog->radio_filter->click();
        QVERIFY(!dialog->filter_kind_box->isHidden());
        QVERIFY(dialog->detail_title->text().contains("Filter"));
        const int filter_type = static_cast<int>(GroupType::FILTER);
        QCOMPARE(dialog->chosen_icon, get_default_group_icon(filter_type, FilterRule::of_kind("text")));
        // The filtered type picks the default icon; a custom icon stays.
        choose(dialog->filter_kind_combo, "image");
        QCOMPARE(dialog->chosen_icon, get_default_group_icon(filter_type, FilterRule::of_kind("image")));
        dialog->icon_input->setText(QString::fromUtf8("⭐"));
        choose(dialog->filter_kind_combo, "file");
        QCOMPARE(dialog->icon_input->text(), QString::fromUtf8("⭐"));
        choose(dialog->filter_kind_combo, "image");
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().size(), 1);
        QCOMPARE(manager().get_groups().first().group_type, filter_type);
        QCOMPARE(manager().get_groups().first().filter_rule, std::optional(FilterRule::of_kind("image")));
        // Its settings stay open after creation, with no content controls.
        QVERIFY(!dialog->add_item_btn->isEnabled());
        QVERIFY(!dialog->search_input->isEnabled());
        QVERIFY(dialog->add_item_btn->isHidden());
        QVERIFY(dialog->search_input->isHidden());
        QVERIFY(dialog->save_btn->isVisible());
        QCOMPARE(dialog->editing_group_id, dialog->selected_group_id);
        QVERIFY(dialog->filter_kind_box->isVisible());
        QCOMPARE(dialog->item_list->count(), 0);

        // A group with content cannot become a filter group; a filter group can be edited into any other.
        const auto full = manager().create_group("Full");
        QVERIFY(full);
        QVERIFY(manager().move_to_group(add_texts({"x"}).first(), *full));
        // A reopened window lists both groups.
        dialog->hide();
        destroy_manage_dialog();
        dialog = open_dialog();
        dialog->group_list->setCurrentRow(1);
        dialog->edit_group_btn->click();
        QCOMPARE(dialog->editing_group_id, full);
        // Not offered at all: the filter card is not shown, with no extra hint line.
        QVERIFY(!dialog->radio_filter->isEnabled());
        QVERIFY(dialog->radio_filter->isHidden());
        QVERIFY(!dialog->radio_normal->isHidden());
        dialog->group_list->setCurrentRow(0);
        dialog->edit_group_btn->click();
        QVERIFY(dialog->radio_filter->isChecked());
        QCOMPARE(dialog->filter_kind_combo->currentData().toString(), QString("image"));
        QCOMPARE(dialog->filter_app_combo->currentData().toString(), QString());
        dialog->radio_normal->click();
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().group_type, static_cast<int>(GroupType::NORMAL));
        QVERIFY(!dialog->grab().isNull());
    }

    void filterRulesPickAContentTypeAndASourceApp() {
        // The app has no items left in the history; the rule keeps it rather than becoming "any app".
        const FilterRule links_from_chrome{SUB_KIND_URL, QString("chrome.exe")};
        const auto group = manager().create_group("Links", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), links_from_chrome);
        QVERIFY(group);
        auto *dialog = open_dialog();
        dialog->group_list->setCurrentRow(0);
        QCOMPARE(dialog->current_mode, QString("group"));
        QCOMPARE(dialog->editing_group_id, group);
        QVERIFY(dialog->radio_filter->isChecked());
        QCOMPARE(dialog->filter_kind_combo->currentData().toString(), SUB_KIND_URL);
        QCOMPARE(dialog->filter_app_combo->currentData().toString(), QString("chrome.exe"));
        QCOMPARE(dialog->filter_app_combo->currentText(), QString("chrome"));
        QCOMPARE(dialog->chosen_icon, QString("line:link"));
        dialog->group_name_input->setText("Chrome links");
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().name, QString("Chrome links"));
        QCOMPARE(manager().get_groups().first().filter_rule, std::optional(links_from_chrome));

        // Each part changes on its own.
        dialog->edit_group_btn->click();
        choose(dialog->filter_kind_combo, "image");
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().filter_rule, std::optional(FilterRule{QString("image"), QString("chrome.exe")}));
        dialog->edit_group_btn->click();
        choose(dialog->filter_kind_combo, QString());
        QVERIFY(dialog->save_btn->isEnabled());
        // Neither part set would be the whole history: saving is off until one is chosen.
        choose(dialog->filter_app_combo, QString());
        QVERIFY(!dialog->save_btn->isEnabled());
        QVERIFY(!dialog->save_btn->toolTip().isEmpty());
        // Another group type does not need a rule.
        dialog->radio_normal->click();
        QVERIFY(dialog->save_btn->isEnabled());
        dialog->radio_filter->click();
        QVERIFY(!dialog->save_btn->isEnabled());
        choose(dialog->filter_app_combo, "chrome.exe");
        QVERIFY(dialog->save_btn->isEnabled());
        QCOMPARE(dialog->chosen_icon, QString("line:apps"));
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().first().filter_rule, std::optional(FilterRule{std::nullopt, QString("chrome.exe")}));
        QVERIFY(!dialog->grab().isNull());
    }

    void selectingFilterGroupsOpensSettingsAndRestoresContentControlsElsewhere() {
        const auto notes = manager().create_group("Notes");
        const auto filter = manager().create_group("Colors", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), FilterRule::of_kind(SUB_KIND_COLOR));
        QVERIFY(notes && filter);
        auto *dialog = open_dialog();
        QCOMPARE(dialog->current_mode, QString("content"));
        QVERIFY(dialog->add_item_btn->isVisible());
        dialog->group_list->setCurrentRow(1);
        QCOMPARE(dialog->current_mode, QString("group"));
        QCOMPARE(dialog->editing_group_id, filter);
        QCOMPARE(dialog->group_name_input->text(), QString("Colors"));
        QCOMPARE(dialog->filter_kind_combo->currentData().toString(), SUB_KIND_COLOR);
        QVERIFY(dialog->filter_kind_box->isVisible());
        QVERIFY(dialog->add_item_btn->isHidden());
        QVERIFY(dialog->search_input->isHidden());
        choose(dialog->filter_kind_combo, SUB_KIND_URL);
        dialog->save_btn->click();
        QCOMPARE(manager().get_groups().last().filter_rule, std::optional(FilterRule::of_kind(SUB_KIND_URL)));
        QCOMPARE(dialog->editing_group_id, filter);
        dialog->switch_mode("content");
        QCOMPARE(dialog->current_mode, QString("group"));
        QCOMPARE(dialog->editing_group_id, filter);

        dialog->group_list->setCurrentRow(0);
        QCOMPARE(dialog->current_mode, QString("content"));
        QVERIFY(dialog->content_edit);
        QVERIFY(dialog->add_item_btn->isVisible() && dialog->add_item_btn->isEnabled());
        QVERIFY(dialog->search_input->isVisible() && dialog->search_input->isEnabled());
        dialog->group_list->setCurrentRow(1);
        dialog->new_group_btn->click();
        QVERIFY(!dialog->editing_group_id);
        QVERIFY(dialog->add_item_btn->isVisible() && !dialog->add_item_btn->isEnabled());
        QVERIFY(dialog->search_input->isVisible() && !dialog->search_input->isEnabled());
        dialog->group_list->setCurrentRow(1);
        QCOMPARE(dialog->editing_group_id, filter);
        QVERIFY(dialog->filter_kind_box->isVisible());
        QVERIFY(!dialog->grab().isNull());
    }

    void buildingTheGroupFormNeverFlashesAStrayWindow() {
        QVERIFY(manager().create_group("Images", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), FilterRule::of_kind("image")));
        auto *dialog = open_dialog();
        WindowShowSpy spy;
        qApp->installEventFilter(&spy);
        // Selecting and editing a filter group, then a new group's type cards.
        dialog->group_list->setCurrentRow(0);
        dialog->edit_group_btn->click();
        dialog->new_group_btn->click();
        dialog->radio_filter->click();
        dialog->radio_file->click();
        QApplication::processEvents();
        qApp->removeEventFilter(&spy);
        QVERIFY2(spy.shown.isEmpty(), qPrintable(spy.shown.join(", ")));
    }

    void textItemsAreAddedEditedSearchedAndDeleted() {
        const auto notes = manager().create_group("Notes");
        const auto other = manager().create_group("Other");
        QVERIFY(notes && other);
        auto *dialog = open_dialog();
        QCOMPARE(dialog->selected_group_id, std::optional<qint64>(*notes));
        QSignalSpy content_added(dialog, &ManageDialog::content_added);
        QVERIFY(dialog->content_edit);
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
        }
        dialog->title_input->setText("greeting");
        dialog->content_edit->setPlainText("  hello world  ");
        dialog->save_btn->click();
        QVERIFY(!content_added.isEmpty());
        auto items = manager().get_by_group(*notes);
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().content, QString("hello world"));
        QCOMPARE(items.first().title.value_or(QString()), QString("greeting"));
        // The form stays for the next entry, emptied.
        QVERIFY(dialog->content_edit->toPlainText().isEmpty());
        dialog->content_edit->setPlainText("second entry");
        dialog->save_btn->click();
        QCOMPARE(dialog->item_list->count(), 2);
        QVERIFY(dialog->list_count->text().contains("2"));

        // A click opens the editor; saving updates in place.
        emit dialog->item_list->itemClicked(dialog->item_list->item(0));
        QCOMPARE(dialog->editing_item_id, std::optional<qint64>(items.first().id));
        QVERIFY(dialog->detail_meta->text().contains(QString::number(QDate::currentDate().year())));
        dialog->content_edit->setPlainText("hello edited");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(items.first().id)->content, QString("hello edited"));

        // Searching filters rows and stops reordering.
        dialog->search_input->setText("SECOND");
        QVERIFY(dialog->item_list->isRowHidden(0));
        QVERIFY(!dialog->item_list->isRowHidden(1));
        QVERIFY(!dialog->item_list->reorder_enabled());
        dialog->search_input->setText("nothing like it");
        QCOMPARE(dialog->list_stack->currentWidget(), static_cast<QWidget *>(dialog->empty_label));
        dialog->search_input->clear();
        QVERIFY(dialog->item_list->reorder_enabled());

        // Reordering by keys and by the item menu.
        const auto before = ids_of(manager().get_by_group(*notes));
        dialog->item_list->setCurrentRow(0);
        QTest::keyClick(dialog->item_list, Qt::Key_Down, Qt::AltModifier);
        QCOMPARE(ids_of(manager().get_by_group(*notes)), (QList<qint64>{before[1], before[0]}));
        QVERIFY(menu_pick(dialog->item_list, 1, "Move to Top"));
        QCOMPARE(ids_of(manager().get_by_group(*notes)), before);
        QVERIFY(menu_pick(dialog->item_list, 0, "Move to Bottom"));
        QCOMPARE(ids_of(manager().get_by_group(*notes)), (QList<qint64>{before[1], before[0]}));
        QStringList seen;
        QVERIFY(menu_pick(dialog->item_list, 0, "Other", &seen));
        QCOMPARE(manager().get_by_group(*other).size(), 1);
        QCOMPARE(dialog->item_list->count(), 1);

        // Deleting from the editor asks first.
        emit dialog->item_list->itemClicked(dialog->item_list->item(0));
        {
            ModalAnswerer no(false);
            dialog->delete_btn->click();
            QCOMPARE(dialog->item_list->count(), 1);
        }
        {
            ModalAnswerer yes(true);
            QVERIFY(menu_pick(dialog->item_list, 0, "Delete"));
            QCOMPARE(yes.answered(), 1);
        }
        QCOMPARE(dialog->item_list->count(), 0);
        QCOMPARE(dialog->list_stack->currentWidget(), static_cast<QWidget *>(dialog->empty_label));
    }

    // Saving a new title alone keeps the content as it was copied, which the editor shows with other line ends and
    // spaces. Once edited and saved, typing the old text back is an edit too.
    void savingATitleKeepsTheContent() {
        const auto notes = manager().create_group("Notes");
        const QString content = QString("one\r\ntwo") + QChar(0xA0) + "three ";
        const auto id = manager().add_item(content);
        QVERIFY(notes && id && manager().move_to_group(*id, *notes));
        QCOMPARE(manager().get_item(*id)->content, content);
        auto *dialog = open_dialog();
        emit dialog->item_list->itemClicked(dialog->item_list->item(0));
        const QString shown = dialog->content_edit->toPlainText();
        QVERIFY(shown != content);
        dialog->title_input->setText("named");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(*id)->title.value_or(QString()), QString("named"));
        QCOMPARE(manager().get_item(*id)->content, content);
        dialog->content_edit->setPlainText("changed");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(*id)->content, QString("changed"));
        dialog->content_edit->setPlainText(shown);
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(*id)->content, shown.trimmed());
    }

    // Deleting a group with more in it than the history keeps says that the rest goes.
    void deletingAGroupLargerThanTheHistorySaysWhatIsLost() {
        const auto group = manager().create_group("Favorites");
        QVERIFY(group);
        for (const char *text : {"one", "two", "three"}) {
            const auto id = manager().add_item(text);
            QVERIFY(id && manager().move_to_group(*id, *group));
        }
        const auto restore = qScopeGuard([limit = env_.config->get_clipboard_history_limit()] { get_tool_settings_manager()->set_clipboard_history_limit(limit); });
        auto *dialog = open_dialog();
        const auto asked = [&] {
            ModalAnswerer no(false);
            return menu_pick(dialog->group_list, 0, "Delete Group") ? no.texts.join(" ") : QString();
        };
        env_.config->set_clipboard_history_limit(3);
        QVERIFY(asked().contains("moved back to clipboard history"));
        QVERIFY(!asked().contains("at most"));
        env_.config->set_clipboard_history_limit(2);
        QVERIFY(asked().contains("keeps 2 items at most"));
        // Another group takes them all, so it only applies while the history is chosen; the dialog keeps its size.
        QVERIFY(manager().create_group("Archive"));
        dialog->refresh_after_external_change(std::nullopt);
        with_delete_dialog(dialog, 0, [&](QDialog *question) {
            auto *target = question->findChild<QComboBox *>("delete_group_target");
            auto *loss = question->findChild<QLabel *>("delete_group_loss");
            QVERIFY(target && loss && loss->isVisible());
            const QSize size = question->size();
            const QSize hint = question->sizeHint();
            target->setCurrentIndex(1);
            QVERIFY(!loss->isVisible());
            QCOMPARE(question->size(), size);
            QCOMPARE(question->sizeHint(), hint);
            target->setCurrentIndex(0);
            QVERIFY(loss->isVisible());
            auto *ui_theme = get_ui_theme();
            const auto theme = qScopeGuard([ui_theme, original = ui_theme_mode_value(ui_theme->mode())] { ui_theme->set_mode(original, false); });
            for (const char *mode : {"dark", "light"}) {
                ui_theme->set_mode(QString(mode), false);
                QVERIFY(loss->styleSheet().contains(ui_tokens(loss).fg_muted));
            }
            question->reject();
        });
        QCOMPARE(manager().get_groups().size(), 2);
        QCOMPARE(manager().get_by_group(*group).size(), 3);
    }

    // The items go where the box says, in their order. Only groups that take every item are offered.
    void deletingAGroupAsksWhereItsItemsGo() {
        const auto work = manager().create_group("<b>Work</b>");
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        FilterRule images;
        images.kind = "image";
        QVERIFY(manager().create_group("Images", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), images));
        const auto notes = manager().create_group("Notes");
        QVERIFY(work && apps && notes);
        QList<qint64> ids;
        for (const char *text : {"one", "two", "kept"}) ids.append(*manager().add_item(text));
        QVERIFY(manager().move_items_to_group({ids[1], ids[0]}, *work));
        QVERIFY(manager().move_to_group(ids[2], *notes));
        auto *dialog = open_dialog();
        with_delete_dialog(dialog, 0, [&](QDialog *question) {
            auto *target = question->findChild<QComboBox *>("delete_group_target");
            QVERIFY(target);
            QStringList offered;
            for (int i = 0; i < target->count(); ++i) offered.append(target->itemText(i));
            QCOMPARE(offered, (QStringList{"Clipboard History", "Notes"}));
            QCOMPARE(target->currentIndex(), 0);
            auto *label = static_cast<StandardDialog *>(question)->label;
            QVERIFY(label->text().contains("\"<b>Work</b>\"") && label->text().contains("(2)"));
            QCOMPARE(label->textFormat(), Qt::PlainText);
            target->setCurrentIndex(1);
            question->accept();
        });
        QCOMPARE(ids_of(manager().get_by_group(*notes)), (QList<qint64>{ids[2], ids[1], ids[0]}));
        QVERIFY(manager().get_by_group(std::nullopt).isEmpty());
        QCOMPARE(row_texts(dialog->group_list), (QStringList{"Apps", "Images", "Notes"}));

        // Nothing to move out of an empty group or a filter group.
        for (const int row : {0, 1})
            with_delete_dialog(dialog, row, [&](QDialog *question) {
                QVERIFY(!question->findChild<QComboBox *>("delete_group_target"));
                QVERIFY(!static_cast<StandardDialog *>(question)->label->text().contains("history", Qt::CaseInsensitive));
                question->reject();
            });
        // Left on the first entry they go back to the history.
        const auto last = manager().create_group("Last");
        dialog->refresh_after_external_change(std::nullopt);
        with_delete_dialog(dialog, 2, [](QDialog *question) { question->accept(); });
        QCOMPARE(manager().get_by_group(std::nullopt).size(), 3);
        QVERIFY(manager().get_by_group(*last).isEmpty());
    }

    void theDeleteGroupDialogFollowsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        const auto group = manager().create_group("Work");
        QVERIFY(group && manager().create_group("Notes") && manager().move_to_group(*manager().add_item("one"), *group));
        const auto sizes = [this] {
            QList<QSize> result;
            auto *dialog = open_dialog();
            with_delete_dialog(dialog, 0, [&](QDialog *question) {
                result = {question->size(), question->findChild<QComboBox *>("delete_group_target")->size()};
                question->reject();
            });
            dialog->hide();
            destroy_manage_dialog();
            return result;
        };
        const auto normal = sizes();
        get_dialog_scale().set_percent(150);
        const auto large = sizes();
        QVERIFY(large[0].width() > normal[0].width() && large[0].height() > normal[0].height() && large[1].height() > normal[1].height());
        get_dialog_scale().set_percent(100);
        get_ui_scale().set_percent(150);
        QCOMPARE(sizes(), normal);
    }

    void theDeleteGroupDialogFitsEveryLanguage() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto group = manager().create_group("Favorites");
        QVERIFY(group && manager().create_group(QString("A group with a rather long name ").repeated(4)));
        for (const char *text : {"one", "two", "three"}) QVERIFY(manager().move_to_group(*manager().add_item(text), *group));
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language, limit = env_.config->get_clipboard_history_limit()] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
            get_tool_settings_manager()->set_clipboard_history_limit(limit);
        });
        env_.config->set_clipboard_history_limit(2);
        for (const int percent : {100, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                if (auto *old = get_existing_manage_dialog()) {
                    old->hide();
                    destroy_manage_dialog();
                }
                with_delete_dialog(open_dialog(), 0, [&](QDialog *question) {
                    QTest::qWait(30);
                    auto *target = question->findChild<ComboBox *>("delete_group_target");
                    QVERIFY(target);
                    const QByteArray where = QByteArray(code) + " " + QByteArray::number(percent);
                    QVERIFY2(question->width() <= dialog_scaled(440), where);
                    QVERIFY2(target->text_rect().width() >= target->fontMetrics().horizontalAdvance(target->currentText()), where);
                    for (auto *button : question->findChildren<QPushButton *>())
                        if (button->isVisible() && !button->text().isEmpty()) QVERIFY2(button->width() >= button->sizeHint().width(), where);
                    for (auto *label : question->findChildren<QLabel *>())
                        if (label->isVisible() && !label->text().isEmpty()) QVERIFY2(label->height() >= label->heightForWidth(label->width()), where);
                    question->reject();
                });
            }
        }
    }

    void fileAndImageItemsUseTheirForms() {
        const auto notes = manager().create_group("Notes");
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        const QString path = QDir::toNativeSeparators(env_.dir.filePath("report.txt"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        auto *dialog = open_dialog();
        QCOMPARE(dialog->selected_group_id, std::optional<qint64>(*notes));
        // Switching the kind keeps the typed title.
        dialog->title_input->setText("kept title");
        dialog->content_kind_switch->setCurrentItem("file");
        QVERIFY(dialog->file_path_input);
        QCOMPARE(dialog->title_input->text(), QString("kept title"));
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
        }
        {
            FileDialogAnswerer pick(path);
            dialog->on_browse_file();
            QVERIFY(pick.answered);
        }
        QCOMPARE(dialog->file_path_input->text(), path);
        dialog->save_btn->click();
        const auto files = manager().get_by_group(*notes);
        QCOMPARE(files.size(), 1);
        QCOMPARE(files.first().content_type, QString("file"));
        QCOMPARE(extract_first_file_path_from_content(files.first().content), path);
        QVERIFY(dialog->file_path_input->text().isEmpty());
        {
            FileDialogAnswerer pick(env_.dir.path());
            dialog->on_browse_folder();
            QVERIFY(pick.answered);
        }
        QCOMPARE(QDir::cleanPath(dialog->file_path_input->text()), QDir::cleanPath(env_.dir.path()));
        // Editing a file item shows its path.
        emit dialog->item_list->itemClicked(dialog->item_list->item(0));
        QCOMPARE(dialog->file_path_input->text(), path);
        dialog->set_selected_file_path(QDir::toNativeSeparators(env_.dir.filePath("other.txt")));
        dialog->save_btn->click();
        QVERIFY(extract_first_file_path_from_content(manager().get_by_group(*notes).first().content).endsWith("other.txt"));

        // The image kind needs an image first.
        dialog->add_item_btn->click();
        dialog->content_kind_switch->setCurrentItem("image");
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("image"));
        }
        {
            ModalAnswerer ok(true);
            dialog->use_clipboard_image();
        }
        QImage image(20, 10, QImage::Format_RGB32);
        image.fill(Qt::red);
        dialog->set_pending_image(image);
        QVERIFY(!dialog->grab().isNull());
        {
            FileDialogAnswerer cancel({});
            dialog->browse_image_file();
            QVERIFY(cancel.answered);
        }
        dialog->set_pending_image(QImage());

        // A titled image record: only its title is editable.
        const auto picture = manager().add_item("[20x10]", "image", QString("old title"));
        QVERIFY(manager().move_to_group(*picture, *notes));
        dialog->refresh_after_external_change();
        dialog->open_item_editor(*picture, *notes);
        QVERIFY(dialog->title_input);
        dialog->title_input->setText("new title");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(*picture)->title.value_or(QString()), QString("new title"));
        // Without stored pixels the image actions do nothing.
        dialog->copy_image_item();
        dialog->pin_image_item();
        dialog->save_image_item_as();

        // Quick launch provides file and link forms; images cannot be moved into it.
        dialog->group_list->setCurrentRow(dialog->group_list->row_of_id(*apps));
        QVERIFY(dialog->file_path_input);
        QVERIFY(dialog->content_kind_switch);
        dialog->group_list->setCurrentRow(dialog->group_list->row_of_id(*notes));
        QStringList seen;
        const int text_row = dialog->item_list->row_of_id(*picture);
        MenuPicker picker("Apps");
        emit dialog->item_list->customContextMenuRequested(row_center(dialog->item_list, text_row));
        QVERIFY(!picker.picked);
        QCOMPARE(picker.with_icon, QStringList{"Apps"});
        QVERIFY(manager().get_by_group(*apps).isEmpty());
    }

    void quickLaunchCanCreateAndEditLinks() {
        const auto apps = manager().create_group("Launch", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        QVERIFY(apps);
        auto *dialog = open_dialog();
        QVERIFY(dialog->file_path_input);
        QVERIFY(dialog->content_kind_switch);
        dialog->title_input->setText("Website");
        dialog->content_kind_switch->setCurrentItem("link");
        QVERIFY(dialog->content_edit);
        QCOMPARE(dialog->title_input->text(), QString("Website"));
        dialog->content_edit->setPlainText("ordinary text");
        {
            ModalAnswerer ok(true);
            dialog->save_btn->click();
            QCOMPARE(ok.answered(), 1);
        }
        QVERIFY(manager().get_by_group(*apps).isEmpty());
        QVERIFY(manager().get_history().isEmpty());
        dialog->content_edit->setPlainText("https://example.com");
        dialog->save_btn->click();
        const auto items = manager().get_by_group(*apps);
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().sub_kind, SUB_KIND_URL);
        QCOMPARE(items.first().title, std::optional<QString>("Website"));
        dialog->open_item_editor(items.first().id, *apps);
        QVERIFY(dialog->content_edit);
        dialog->content_edit->setPlainText("www.example.com/updated");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(items.first().id)->content, QString("www.example.com/updated"));
        dialog->add_item_btn->click();
        dialog->content_kind_switch->setCurrentItem("file");
        QVERIFY(dialog->file_path_input);
    }

    // The encoding name is not elided, and the export button has a row of its own below it, so the row fits the narrow column.
    void exportFormGivesTheEncodingRoomAndTheButtonItsOwnRow() {
        auto *dialog = open_dialog();
        dialog->import_export_btn->click();
        QApplication::processEvents();
        const auto cards = dialog->findChildren<QFrame *>("ManageSectionCard");
        QCOMPARE(cards.size(), 2);
        QComboBox *combo = dialog->export_encoding_combo;
        QVERIFY(combo->width() >= combo->fontMetrics().horizontalAdvance("UTF-8 (BOM)") + 40);
        const auto buttons = cards[0]->findChildren<QPushButton *>();
        QCOMPARE(buttons.size(), 1);
        QVERIFY(buttons[0]->mapTo(cards[0], QPoint()).y() >= combo->mapTo(cards[0], QPoint()).y() + combo->height());
    }

    void csvRoundTripsThroughTheWindow() {
        const auto notes = manager().create_group("Notes");
        const auto ids = add_texts({"alpha", "beta, with comma", "gamma\nlines"});
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *notes));
        QVERIFY(manager().update_item(ids[0], "alpha", QString("A")));
        QVERIFY(manager().add_item(file_payload({"C:\\skip.txt"}), "file"));
        auto *dialog = open_dialog();
        dialog->import_export_btn->click();
        QCOMPARE(dialog->current_mode, QString("import_export"));
        QVERIFY(dialog->export_encoding_combo);
        QVERIFY(!dialog->grab().isNull());

        const QString csv = QDir::toNativeSeparators(env_.dir.filePath("export.csv"));
        // A repeated run (check.ps1 -Mode Leak) would be asked to replace the first run's file.
        QFile::remove(csv);
        {
            FileDialogAnswerer save(csv);
            ModalAnswerer ok(true);
            dialog->export_to_csv();
            QVERIFY(save.answered);
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("3"));
        }
        const auto rows = read_import_rows(csv);
        QCOMPARE(rows.size(), 3);
        // Cancelling writes nothing.
        {
            FileDialogAnswerer cancel({});
            dialog->export_to_csv();
            QVERIFY(cancel.answered);
        }
        // With a folder set for the clipboard it is written there without asking, and the message names the file.
        {
            const auto restore = qScopeGuard([this] {
                env_.config->set_clipboard_save_location("ask");
                env_.config->set_clipboard_save_path(QString());
            });
            const QString folder = env_.dir.filePath("documents");
            QDir(folder).removeRecursively();
            env_.config->set_clipboard_save_location("custom");
            env_.config->set_clipboard_save_path(folder);
            ModalAnswerer ok(true);
            dialog->export_to_csv();
            QCOMPARE(ok.answered(), 1);
            const auto files = QDir(folder).entryList(QDir::Files);
            QCOMPARE(files.size(), 1);
            QVERIFY(files.first().startsWith("clipboard_export_") && files.first().endsWith(".csv"));
            QVERIFY(ok.texts.first().contains(files.first()));
            QCOMPARE(read_import_rows(QDir(folder).filePath(files.first())).size(), 3);
        }

        // Importing into a fresh library recreates the group and its texts.
        QVERIFY(env_.fresh_database());
        dialog->refresh_after_external_change();
        QSignalSpy added(dialog, &ManageDialog::group_added);
        {
            FileDialogAnswerer open(csv);
            ModalAnswerer ok(true);
            dialog->import_from_csv();
            QCOMPARE(ok.answered(), 1);
        }
        QCOMPARE(added.size(), 1);
        const auto groups = manager().get_groups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups.first().name, QString("Notes"));
        // In the group's order, however new items are placed.
        QCOMPARE(contents_of(manager().get_by_group(groups.first().id)), (QStringList{"alpha", "beta, with comma", "gamma\nlines"}));

        // A file without rows is refused.
        const QString empty = QDir::toNativeSeparators(env_.dir.filePath("empty.csv"));
        QFile empty_file(empty);
        QVERIFY(empty_file.open(QIODevice::WriteOnly));
        empty_file.write("group,content,title\n");
        empty_file.close();
        {
            FileDialogAnswerer open(empty);
            ModalAnswerer ok(true);
            dialog->import_from_csv();
            QCOMPARE(ok.answered(), 1);
            QVERIFY(ok.texts.first().contains("No valid data"));
        }
    }

    // Rows of an existing group join it as one block in the file's order, placed by the setting.
    void importedRowsJoinAnExistingGroupWhereTheSettingSays() {
        const auto first = manager().create_group("First");
        const auto last = manager().create_group("Last");
        QVERIFY(first && last);
        QVERIFY(manager().move_to_group(add_texts({"old first"}).first(), *first));
        QVERIFY(manager().move_to_group(add_texts({"old last"}).first(), *last));
        env_.config->set_clipboard_group_add_position("top");
        QCOMPARE(import_text_rows(manager(), QList<ImportRow>{ImportRow{"First", "f1", ""}, ImportRow{"Other", "x", ""}, ImportRow{"First", "f2", ""}}), 3);
        QCOMPARE(contents_of(manager().get_by_group(*first)), (QStringList{"f1", "f2", "old first"}));
        env_.config->set_clipboard_group_add_position("bottom");
        QCOMPARE(import_text_rows(manager(), QList<ImportRow>{ImportRow{"Last", "l1", ""}, ImportRow{"Other", "y", ""}, ImportRow{"Last", "l2", "T"}}), 3);
        QCOMPARE(contents_of(manager().get_by_group(*last)), (QStringList{"old last", "l1", "l2"}));
    }

    void hidingReleasesTheListsAndShowingReloadsThem() {
        const auto notes = manager().create_group("Notes");
        const auto ids = add_texts({"one"});
        QVERIFY(manager().move_to_group(ids[0], *notes));
        auto *dialog = open_dialog();
        QCOMPARE(dialog->item_list->count(), 1);
        dialog->hide();
        // Changed while hidden: the next show reloads.
        const auto more = add_texts({"two"});
        QVERIFY(manager().move_to_group(more[0], *notes));
        dialog->show_and_activate();
        QTRY_COMPARE(dialog->item_list->count(), 2);
        // A group deleted elsewhere leaves the editor.
        dialog->open_group_editor(*notes);
        QVERIFY(manager().delete_group(*notes));
        dialog->refresh_after_external_change(*notes);
        QVERIFY(!dialog->editing_group_id);
        QCOMPARE(dialog->group_list->count(), 0);
        // The cached window is reused, and destroying reports whether it was visible.
        QCOMPARE(get_manage_dialog(), dialog);
        QVERIFY(destroy_manage_dialog());
        QVERIFY(!get_existing_manage_dialog());
        QVERIFY(!destroy_manage_dialog());
    }

    void editingAnItemWithSeveralFilesKeepsThemAll() {
        const auto notes = manager().create_group("Notes");
        const QString content = R"({"files":["C:\\a\\one.bas","C:\\a\\two.bas","C:\\a\\three.bas"]})";
        const auto id = manager().add_item(content, "file");
        QVERIFY(notes && id);
        QVERIFY(manager().move_to_group(*id, *notes));
        auto *dialog = open_dialog();
        const auto edit = [&] {
            // A click on the item already open keeps the form as it is.
            dialog->add_item_btn->click();
            emit dialog->item_list->itemClicked(dialog->item_list->item(0));
            QCOMPARE(dialog->editing_item_id, id);
            QApplication::processEvents();
        };
        edit();
        QVERIFY(dialog->file_list_view && dialog->file_list_view->isVisible());
        QVERIFY(dialog->file_path_input->isHidden());
        QCOMPARE(dialog->file_list_view->toPlainText(), QString(R"(C:\a\one.bas)" "\n" R"(C:\a\two.bas)" "\n" R"(C:\a\three.bas)"));

        dialog->title_input->setText("Modules");
        dialog->save_btn->click();
        QCOMPARE(manager().get_item(*id)->title, std::optional<QString>("Modules"));
        QCOMPARE(manager().get_item(*id)->content, content);

        // Choosing a file replaces the whole list, which the form shows before saving.
        edit();
        dialog->set_selected_file_path("C:/a/other.bas");
        QVERIFY(dialog->file_list_view->isHidden());
        QVERIFY(dialog->file_path_input->isVisible());
        dialog->save_btn->click();
        QCOMPARE(item_paths(*manager().get_item(*id)), QStringList{QDir::toNativeSeparators("C:/a/other.bas")});

        // One file needs no list.
        edit();
        QVERIFY(!dialog->file_list_view);
        QCOMPARE(dialog->file_path_input->text(), QDir::toNativeSeparators("C:/a/other.bas"));
    }

    void dropZonesTakeFilesAndImages() {
        const auto notes = manager().create_group("Notes");
        QVERIFY(notes);
        const QString text_file = QDir::toNativeSeparators(env_.dir.filePath("dropped.txt"));
        const QString png_file = QDir::toNativeSeparators(env_.dir.filePath("dropped.png"));
        QFile text(text_file);
        QVERIFY(text.open(QIODevice::WriteOnly));
        text.close();
        QImage picture(12, 9, QImage::Format_RGB32);
        picture.fill(Qt::blue);
        QVERIFY(picture.save(png_file));
        auto *dialog = open_dialog();
        // Qt hands a drop and a leave to the widget that accepted the enter; a leave ends the drag.
        auto send_drop = [](QWidget *zone, QMimeData *mime) {
            QDragEnterEvent passing(QPointF(5, 5), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(zone, &passing);
            QDragLeaveEvent leave;
            QApplication::sendEvent(zone, &leave);
            QDragEnterEvent enter(QPointF(5, 5), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(zone, &enter);
            const bool accepted = enter.isAccepted();
            QDragMoveEvent move(QPointF(6, 6), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(zone, &move);
            QDropEvent drop(QPointF(6, 6), Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(zone, &drop);
            QDragLeaveEvent done;
            QApplication::sendEvent(zone, &done);
            return accepted;
        };

        dialog->content_kind_switch->setCurrentItem("file");
        QVERIFY(dialog->file_drop_zone);
        QMimeData not_files;
        not_files.setText("plain text");
        QVERIFY(!send_drop(dialog->file_drop_zone, &not_files));
        QMimeData files;
        files.setUrls({QUrl("https://example.com/x"), QUrl::fromLocalFile(text_file)});
        QVERIFY(send_drop(dialog->file_drop_zone, &files));
        QCOMPARE(dialog->file_path_input->text(), text_file);

        // New images go through clipboard history, so the zone takes nothing while recording is off.
        dialog->content_kind_switch->setCurrentItem("image");
        QVERIFY(dialog->image_drop_zone);
        QMimeData image_file;
        image_file.setUrls({QUrl::fromLocalFile(png_file)});
        QVERIFY(!send_drop(dialog->image_drop_zone, &image_file));
        manager().start_monitoring({});
        dialog->content_kind_switch->setCurrentItem("text");
        dialog->content_kind_switch->setCurrentItem("image");
        QVERIFY(dialog->image_drop_zone->isEnabled());
        QMimeData no_image;
        no_image.setUrls({QUrl::fromLocalFile(text_file)});
        QVERIFY(!send_drop(dialog->image_drop_zone, &no_image));
        QVERIFY(send_drop(dialog->image_drop_zone, &image_file));
        QVERIFY(!dialog->grab().isNull());
        QMimeData image_data;
        image_data.setImageData(picture);
        QVERIFY(send_drop(dialog->image_drop_zone, &image_data));
        QVERIFY(dialog->image_drop_zone->findChild<ImagePreview *>());
        manager().stop_monitoring();
    }

    void theItemMenuPinsTextAndFilesToo() {
        const auto close_pins = qScopeGuard([] { PinManager::instance()->close_all(); });
        const auto notes = manager().create_group("Notes");
        QVERIFY(notes);
        QFile kept(env_.dir.filePath("kept.txt"));
        QVERIFY(kept.open(QIODevice::WriteOnly) && kept.write("x") == 1);
        kept.close();
        const QString kept_path = QDir::toNativeSeparators(kept.fileName());
        const auto words = manager().add_item("pinned words");
        const auto files = manager().add_item(file_payload({kept_path}), "file");
        const auto gone = manager().add_item(file_payload({QDir::toNativeSeparators(env_.dir.filePath("gone.txt"))}), "file");
        for (const auto &id : {words, files, gone}) QVERIFY(id && manager().move_to_group(*id, *notes));
        auto *dialog = open_dialog();
        dialog->group_list->setCurrentRow(dialog->group_list->row_of_id(*notes));
        QVERIFY(menu_pick(dialog->item_list, dialog->item_list->row_of_id(*words), "Pin to Screen"));
        QTRY_COMPARE(PinManager::instance()->count(), 1);
        QCOMPARE(PinManager::instance()->get_all_pins().last()->text_content()->text(), QString("pinned words"));
        QVERIFY(menu_pick(dialog->item_list, dialog->item_list->row_of_id(*files), "Pin to Screen"));
        QTRY_COMPARE(PinManager::instance()->count(), 2);
        QCOMPARE(PinManager::instance()->get_all_pins().last()->file_card()->files(), QStringList{kept_path});
        // Files no longer there leave the entry greyed out.
        QStringList seen;
        QVERIFY(!menu_pick(dialog->item_list, dialog->item_list->row_of_id(*gone), "Pin to Screen", &seen));
        QVERIFY(seen.contains("Pin to Screen"));
        QTest::qWait(100);
        QCOMPARE(PinManager::instance()->count(), 2);
    }

    void theFooterPinsTheItemBeingEdited() {
        const auto close_pins = qScopeGuard([] { PinManager::instance()->close_all(); });
        const auto notes = manager().create_group("Notes");
        QVERIFY(notes);
        QFile kept(env_.dir.filePath("footer.txt"));
        QVERIFY(kept.open(QIODevice::WriteOnly) && kept.write("x") == 1);
        kept.close();
        const QString kept_path = QDir::toNativeSeparators(kept.fileName());
        const auto words = manager().add_item("footer words");
        const auto files = manager().add_item(file_payload({kept_path}), "file");
        const auto picture = manager().add_item("[20x10]", "image");
        const auto gone = manager().add_item(file_payload({QDir::toNativeSeparators(env_.dir.filePath("gone.txt"))}), "file");
        for (const auto &id : {words, files, picture, gone}) QVERIFY(id && manager().move_to_group(*id, *notes));
        auto *dialog = open_dialog();
        dialog->group_list->setCurrentRow(dialog->group_list->row_of_id(*notes));
        // New content has nothing to pin yet.
        dialog->add_item_btn->click();
        QVERIFY(!dialog->pin_btn->isVisible());
        dialog->open_item_editor(*words, *notes);
        QVERIFY(dialog->pin_btn->isVisible());
        dialog->pin_btn->click();
        QTRY_COMPARE(PinManager::instance()->count(), 1);
        QCOMPARE(PinManager::instance()->get_all_pins().last()->text_content()->text(), QString("footer words"));
        dialog->open_item_editor(*files, *notes);
        QVERIFY(dialog->pin_btn->isVisible());
        dialog->pin_btn->click();
        QTRY_COMPARE(PinManager::instance()->count(), 2);
        QCOMPARE(PinManager::instance()->get_all_pins().last()->file_card()->files(), QStringList{kept_path});
        // Images keep the button in their own form as well; without stored pixels neither pins anything.
        dialog->open_item_editor(*picture, *notes);
        QVERIFY(dialog->pin_btn->isVisible());
        dialog->pin_btn->click();
        dialog->open_item_editor(*gone, *notes);
        QVERIFY(!dialog->pin_btn->isVisible());
        dialog->import_export_btn->click();
        QVERIFY(!dialog->pin_btn->isVisible());
        QTest::qWait(100);
        QCOMPARE(PinManager::instance()->count(), 2);
    }

    void thePinButtonFollowsTheWindowScale() {
        const auto restore = qScopeGuard([] {
            get_dialog_scale().set_percent(100);
            get_ui_scale().set_percent(100);
        });
        const auto words = manager().add_item("scaled words");
        QVERIFY(words);
        const auto pin_height = [this, &words] {
            auto *dialog = open_dialog();
            dialog->open_item_editor(*words, std::nullopt);
            const int height = dialog->pin_btn->sizeHint().height();
            dialog->hide();
            destroy_manage_dialog();
            return height;
        };
        get_dialog_scale().set_percent(100);
        const int normal = pin_height();
        get_dialog_scale().set_percent(150);
        QVERIFY(pin_height() > normal);
        get_dialog_scale().set_percent(100);
        get_ui_scale().set_percent(150);
        QCOMPARE(pin_height(), normal);
    }

    void theButtonsFitEveryLanguageInTheNarrowestWindow() {
        // Text widths need real fonts, which the offscreen platform does not have.
        if (QGuiApplication::platformName() != "windows") QSKIP("needs -platform windows");
        const auto notes = manager().create_group("Notes");
        QVERIFY(notes);
        const auto words = manager().add_item("some words");
        QVERIFY(words && manager().move_to_group(*words, *notes));
        const QString language = I18nManager::get_current_language();
        const auto restore = qScopeGuard([language] {
            get_dialog_scale().set_percent(100);
            I18nManager::load_language(language);
        });
        for (const int percent : {100, 150, 200}) {
            get_dialog_scale().set_percent(percent);
            for (const char *code : {"zh", "zh_TW", "en", "ja", "ko", "ru"}) {
                QVERIFY(I18nManager::load_language(code));
                // The footer's texts are set when the window is built.
                if (auto *old = get_existing_manage_dialog()) {
                    old->hide();
                    destroy_manage_dialog();
                }
                auto *dialog = open_dialog();
                dialog->open_item_editor(*words, *notes);
                const int narrowest = dialog->minimumWidth();
                dialog->resize(dialog->minimumSize());
                QApplication::processEvents();
                const QString where = QString("%1 at %2%").arg(code).arg(percent);
                QVERIFY2(dialog->width() == narrowest, qPrintable(QString("%1: the window is %2 wide, its minimum %3").arg(where).arg(dialog->width()).arg(narrowest)));
                // Each button gets its whole width and the creation time all the lines it needs, inside the detail column.
                const QRect column(dialog->detail_column->mapTo(dialog, QPoint(0, 0)), dialog->detail_column->size());
                for (QWidget *part : std::initializer_list<QWidget *>{dialog->pin_btn, dialog->delete_btn, dialog->save_btn})
                    QVERIFY2(part->width() >= part->sizeHint().width(),
                             qPrintable(QString("%1: %2 is %3 wide, needs %4").arg(where, part->property("text").toString()).arg(part->width()).arg(part->sizeHint().width())));
                QCOMPARE(dialog->pin_btn->height(), dialog->delete_btn->height());
                QCOMPARE(dialog->pin_btn->height(), dialog->save_btn->height());
                QCOMPARE(dialog->pin_btn->y(), dialog->save_btn->y());
                QCOMPARE(dialog->delete_btn->x() - dialog->pin_btn->geometry().right() - 1, dialog_scaled(10));
                QCOMPARE(dialog->save_btn->x() - dialog->delete_btn->geometry().right() - 1, dialog_scaled(10));
                QLabel *meta = dialog->detail_meta;
                QVERIFY2(!meta->text().isEmpty() && meta->height() >= meta->heightForWidth(meta->width()),
                         qPrintable(QString("%1: %2 is %3 high, needs %4").arg(where, meta->text()).arg(meta->height()).arg(meta->heightForWidth(meta->width()))));
                QVERIFY2(meta->width() >= meta->fontMetrics().horizontalAdvance("2026-10-29 18:48"), qPrintable(QString("%1: %2 splits the time").arg(where, meta->text())));
                for (QWidget *part : std::initializer_list<QWidget *>{meta, dialog->pin_btn, dialog->delete_btn, dialog->save_btn}) {
                    QVERIFY2(part->isVisible(), qPrintable(where));
                    QVERIFY2(column.contains(QRect(part->mapTo(dialog, QPoint(0, 0)), part->size())), qPrintable(QString("%1: %2 leaves the column").arg(where, part->property("text").toString())));
                }
                // The sidebar's buttons and the group's Edit button get their whole width as well.
                const QRect sidebar(dialog->sidebar->mapTo(dialog, QPoint(0, 0)), dialog->sidebar->size());
                const QRect list(dialog->list_column->mapTo(dialog, QPoint(0, 0)), dialog->list_column->size());
                for (const auto &[part, area] : std::initializer_list<std::pair<QWidget *, QRect>>{{dialog->new_group_btn, sidebar}, {dialog->import_export_btn, sidebar}, {dialog->edit_group_btn, list}}) {
                    const QString text = part->property("text").toString();
                    QVERIFY2(part->isVisible(), qPrintable(QString("%1: %2").arg(where, text)));
                    QVERIFY2(part->width() >= part->sizeHint().width(), qPrintable(QString("%1: %2 is %3 wide, needs %4").arg(where, text).arg(part->width()).arg(part->sizeHint().width())));
                    QVERIFY2(area.contains(QRect(part->mapTo(dialog, QPoint(0, 0)), part->size())), qPrintable(QString("%1: %2 leaves its column").arg(where, text)));
                }
                // The icon tabs and the emoji field share one row; the field is empty while a line icon is chosen.
                dialog->new_group_btn->click();
                QApplication::processEvents();
                const LineEdit *field = dialog->icon_input;
                const int needed = field->fontMetrics().horizontalAdvance(field->placeholderText());
                const int room = field->width() - field->textMargins().left() - field->textMargins().right() - dialog_scaled(8);
                QVERIFY2(field->text().isEmpty() && needed <= room, qPrintable(QString("%1: the emoji field has %2 for %3").arg(where).arg(room).arg(needed)));
                QVERIFY2(dialog->detail_content->width() <= dialog->detail_content->parentWidget()->width(), qPrintable(where + ": the group form is wider than its column"));
                QVERIFY2(dialog->emoji_tab_buttons.last()->mapTo(dialog, QPoint(dialog->emoji_tab_buttons.last()->width(), 0)).x() <= field->mapTo(dialog, QPoint(0, 0)).x(),
                         qPrintable(where + ": the icon tabs run into the emoji field"));
            }
        }
    }

    void itemsDroppedOnAGroupMoveThere() {
        const auto notes = manager().create_group("Notes");
        const auto other = manager().create_group("Other");
        const auto apps = manager().create_group("Apps", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE));
        const auto ids = add_texts({"to move", "stays"});
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *notes));
        auto *dialog = open_dialog();
        QCOMPARE(dialog->item_list->count(), 2);
        // While an item is dragged, the group list shows where it may go.
        dialog->item_list->setCurrentRow(0);
        emit dialog->item_list->drag_started();
        QVERIFY(dialog->group_list->is_row_droppable(dialog->group_list->row_of_id(*other)));
        QVERIFY(!dialog->group_list->is_row_droppable(dialog->group_list->row_of_id(*apps)));
        QVERIFY(!dialog->group_list->is_row_droppable(dialog->group_list->row_of_id(*notes)));
        QVERIFY(!dialog->grab().isNull());
        emit dialog->item_list->drag_finished();
        QVERIFY(dialog->group_list->is_row_droppable(0));
        // Text cannot go into a quick launch group; elsewhere it moves.
        emit dialog->group_list->item_dropped_on(ids[0], *apps);
        QTest::qWait(50);
        QVERIFY(manager().get_by_group(*apps).isEmpty());
        emit dialog->group_list->item_dropped_on(ids[0], *other);
        QTRY_COMPARE(ids_of(manager().get_by_group(*other)), QList<qint64>{ids[0]});
        QCOMPARE(dialog->item_list->count(), 1);
        QVERIFY(!dialog->group_list->item_id(dialog->group_list->count()));
        QVERIFY(!dialog->group_list->move_row(0, 0));
        QVERIFY(!dialog->group_list->move_row(5, 0));
    }

    void theDeleteGroupTextIsTranslated() {
        const char *moved = "Items in the group will be moved back to clipboard history.";
        QVERIFY(I18nManager::load_language("zh"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", moved), QString::fromUtf8("分组内的内容会移回剪贴板历史。"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", "Move its items ({n}) to:"), QString::fromUtf8("里面的 {n} 条内容移到："));
        QVERIFY(I18nManager::load_language("zh_TW"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", moved), QString::fromUtf8("分組內的內容會移回剪貼簿歷史。"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", "Move its items ({n}) to:"), QString::fromUtf8("裡面的 {n} 條內容移到："));
        QVERIFY(I18nManager::load_language("ja"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", moved), QString::fromUtf8("グループ内のアイテムはクリップボード履歴に戻ります。"));
        QVERIFY(I18nManager::load_language("en"));
        QCOMPARE(QCoreApplication::translate("DeleteGroupDialog", moved), QString::fromUtf8(moved));
    }

    void theInterfaceThemeRestylesTheWindow() {
        manager().create_group("Notes");
        auto *dialog = open_dialog();
        auto *ui_theme = get_ui_theme();
        const QVariant original = ui_theme_mode_value(ui_theme->mode());
        for (const char *mode : {"dark", "light"}) {
            ui_theme->set_mode(QString(mode), false);
            QVERIFY(!dialog->grab().isNull());
        }
        ui_theme->set_mode(original, false);
        dialog->switch_mode("group");
        dialog->switch_mode("import_export");
        dialog->switch_mode("content");
        QVERIFY(!dialog->grab().isNull());
    }

    void typeCardsShareOneRowOnlyWhenEveryDescriptionFits() {
        QList<OptionCard *> cards = {new OptionCard(QString::fromUtf8("通用"), QString::fromUtf8("粘贴文字或文件"), KIND_NORMAL()),
                                     new OptionCard(QString::fromUtf8("快速启动"), QString::fromUtf8("打开文件或文件夹"), KIND_FILE()),
                                     new OptionCard(QString::fromUtf8("隐藏"), QString::fromUtf8("不在面板上显示"), KIND_HIDDEN()),
                                     new OptionCard(QString::fromUtf8("筛选"), QString::fromUtf8("只显示一类"), KIND_FILTER())};
        CardGrid grid(cards);
        // A widget that is not shown gets no resize events.
        grid.show();
        const int spacing = dialog_scaled(10);
        int need = 0;
        for (auto *card : cards) need = std::max(need, card->required_width());
        const int wide = 4 * need + 3 * spacing;
        const int card_height = cards[0]->sizeHint().height();

        grid.resize(wide, 10);
        QCOMPARE(grid.columns(grid.width()), 4);
        for (auto *card : cards) QCOMPARE(card->y(), 0);
        QCOMPARE(grid.height(), card_height);

        grid.resize(wide - 1, 10);
        QCOMPARE(grid.columns(grid.width()), 2);
        QSet<int> rows;
        for (auto *card : cards) {
            rows.insert(card->y());
            QVERIFY(card->x() + card->width() <= grid.width());
        }
        QCOMPARE(rows, (QSet<int>{0, card_height + spacing}));
        QCOMPARE(grid.height(), 2 * card_height + spacing);

        grid.resize(wide, 10);
        QCOMPARE(grid.height(), card_height);

        for (auto *card : cards) {
            QVERIFY(!card->grab().isNull());
            card->setChecked(true);
            QVERIFY(!card->grab().isNull());
            card->setEnabled(false);
            QVERIFY(!card->grab().isNull());
        }
    }

    void emojiInputSharesTheCategoryRow() {
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        QApplication::processEvents();
        const auto *tab = dialog->emoji_tab_buttons.first();
        const int tab_center = tab->mapTo(dialog, tab->rect().center()).y();
        const int input_center = dialog->icon_input->mapTo(dialog, dialog->icon_input->rect().center()).y();
        QVERIFY(std::abs(tab_center - input_center) <= tab->height() / 2);
        QVERIFY(dialog->icon_input->mapTo(dialog, QPoint()).x() > dialog->emoji_tab_buttons.last()->mapTo(dialog, QPoint()).x());
    }

    void groupRowsOfEveryTypePaintAndTheNewGroupButtonIsAnAddRow() {
        QVERIFY(manager().create_group("Plain"));
        QVERIFY(manager().create_group("Launch", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILE)));
        QVERIFY(manager().create_group("Secret", std::nullopt, std::nullopt, static_cast<int>(GroupType::HIDDEN)));
        QVERIFY(manager().create_group("Pictures", std::nullopt, std::nullopt, static_cast<int>(GroupType::FILTER), FilterRule::of_kind("image")));
        auto *dialog = open_dialog();
        QCOMPARE(dialog->group_list->count(), 4);
        QVERIFY(!dialog->group_list->viewport()->grab().isNull());

        QCOMPARE(dialog->new_group_btn->objectName(), QString("ManageAddButton"));
        QCOMPARE(dialog->new_group_btn->objectName(), dialog->add_item_btn->objectName());
        QCOMPARE(dialog->new_group_btn->text(), "+  " + ManageDialog::tr_text("New Group"));
        QVERIFY(dialog->new_group_btn->width() > dialog->sidebar->width() / 2);
    }

    void newGroupFormHighlightsNoGroupUntilOneIsChosen() {
        const auto notes = manager().create_group("Notes");
        const auto other = manager().create_group("Other");
        QVERIFY(notes && other);
        auto *dialog = open_dialog();
        dialog->new_group_btn->click();
        QCOMPARE(dialog->group_list->currentRow(), -1);
        QVERIFY(dialog->group_list->selectedItems().isEmpty());
        QVERIFY(dialog->new_group_btn->isChecked());
        QCOMPARE(dialog->list_title->text(), ManageDialog::tr_text("New Group"));
        QCOMPARE(dialog->empty_label->text(), ManageDialog::tr_text("Save the new group first, then add content to it"));
        QVERIFY(!dialog->add_item_btn->isEnabled());
        QVERIFY(!dialog->search_input->isEnabled());
        QVERIFY(!dialog->edit_group_btn->isVisible());
        // A checkable button toggles itself on click first; clicking it again keeps it checked.
        dialog->new_group_btn->click();
        QVERIFY(dialog->new_group_btn->isChecked());

        dialog->group_list->setCurrentRow(1);
        QCOMPARE(dialog->selected_group_id, other);
        QCOMPARE(dialog->current_mode, QString("content"));
        QVERIFY(!dialog->new_group_btn->isChecked());
        QVERIFY(dialog->list_title->text() == "Other");

        // Switching forms from outside brings the previous group back.
        dialog->new_group_btn->click();
        dialog->switch_mode("content");
        QCOMPARE(dialog->group_list->currentRow(), 1);
        QVERIFY(dialog->list_title->text() == "Other");

        // Saving selects the new group.
        dialog->new_group_btn->click();
        dialog->group_name_input->setText("Fresh");
        dialog->save_btn->click();
        QVERIFY(dialog->selected_group_id);
        QCOMPARE(dialog->group_list->currentItem()->text(), QString("Fresh"));
        QVERIFY(!dialog->new_group_btn->isChecked());
        QVERIFY(dialog->list_title->text() == "Fresh");
    }

    void editFormOfAGroupWithContentIsAsWideAsTheNewForm() {
        // Wrapped text in the form must not make the scroll area lay it out at preferred heights and squeeze it.
        const auto full = manager().create_group("Full");
        QVERIFY(full);
        QVERIFY(manager().move_to_group(add_texts({"x"}).first(), *full));
        auto *dialog = open_dialog();
        dialog->resize(1208, 799);
        QApplication::processEvents();
        auto *scroll = qobject_cast<QScrollArea *>(dialog->detail_content->parentWidget()->parentWidget());
        QVERIFY(scroll);
        dialog->new_group_btn->click();
        QApplication::processEvents();
        const int new_width = dialog->detail_content->width();
        dialog->open_group_editor(*full);
        QApplication::processEvents();
        QCOMPARE(dialog->detail_content->width(), new_width);
        QVERIFY(!scroll->verticalScrollBar()->isVisible());
    }

    void hintLabelsDoNotReportHeightForWidth() {
        QWidget parent;
        auto *layout = new QVBoxLayout(&parent);
        QLabel *label = field_hint(QString::fromUtf8("一段会换行的说明文字").repeated(8));
        layout->addWidget(label);
        layout->addStretch();
        QVERIFY(!label->hasHeightForWidth());
        parent.resize(160, 600);
        parent.show();
        QTRY_COMPARE(label->height(), label->heightForWidth(label->width()));
        const int narrow = label->height();
        parent.resize(1200, 600);
        QTRY_VERIFY(label->width() > 1000 && label->height() == label->heightForWidth(label->width()));
        QVERIFY(label->height() < narrow);
        parent.resize(160, 600);
        QTRY_COMPARE(label->height(), narrow);
    }

    void aHiddenCardTakesNoCell() {
        QList<OptionCard *> cards = {new OptionCard(QString::fromUtf8("通用"), QString::fromUtf8("粘贴文字或文件"), KIND_NORMAL()),
                                     new OptionCard(QString::fromUtf8("快速启动"), QString::fromUtf8("打开文件或文件夹"), KIND_FILE()),
                                     new OptionCard(QString::fromUtf8("隐藏"), QString::fromUtf8("不在面板上显示"), KIND_HIDDEN()),
                                     new OptionCard(QString::fromUtf8("筛选"), QString::fromUtf8("只显示一类"), KIND_FILTER())};
        cards[3]->hide();
        CardGrid grid(cards);
        grid.show();
        const int spacing = dialog_scaled(10);
        int need = 0;
        for (int index = 0; index < 3; ++index) need = std::max(need, cards[index]->required_width());
        const int wide = 3 * need + 2 * spacing;
        grid.resize(wide, 10);
        QCOMPARE(grid.columns(grid.width()), 3);
        for (int index = 0; index < 3; ++index) QCOMPARE(cards[index]->y(), 0);
        QCOMPARE(cards[2]->x() + cards[2]->width(), grid.width());
        grid.resize(wide - 1, 10);
        QCOMPARE(grid.columns(grid.width()), 2);
        QCOMPARE(grid.height(), 2 * cards[0]->sizeHint().height() + spacing);
    }

    void defaultSizeFollowsTheScreenAndTheUsersSizeIsKept() {
        get_dialog_scale().set_percent(100);
        auto *dialog = get_manage_dialog(&manager());
        // Opened first on a screen too small for the minimum: raising the minimum on a larger screen is not a drag.
        dialog->fit_to_available(QSize(800, 500));
        QCOMPARE(dialog->size(), QSize(800, 500));
        dialog->fit_to_available(QSize(1920, 1032));
        QCOMPARE(dialog->size(), QSize(1200, 760));
        dialog->fit_to_available(QSize(2560, 1392));
        QCOMPARE(dialog->size(), QSize(1280, 900));
        dialog->fit_to_available(QSize(1366, 728));
        QCOMPARE(dialog->size(), QSize(1200, 641));

        // Neither the window nor its minimum may exceed a small screen; the columns scroll the rest.
        dialog->fit_to_available(QSize(1093, 574));
        QCOMPARE(dialog->size(), QSize(1093, 574));
        QCOMPARE(dialog->minimumSize(), QSize(1000, 420));
        dialog->fit_to_available(QSize(800, 500));
        QCOMPARE(dialog->size(), QSize(800, 500));
        QCOMPARE(dialog->minimumSize(), QSize(800, 420));

        dialog->fit_to_available(QSize(1920, 1032));
        dialog->resize(1300, 800);
        dialog->fit_to_available(QSize(2560, 1392));
        QCOMPARE(dialog->size(), QSize(1300, 800));
        dialog->fit_to_available(QSize(1280, 672));
        QCOMPARE(dialog->size(), QSize(1280, 672));
    }


};

QTEST_MAIN(ClipboardManageTests)
#include "test_clipboard_manage.moc"

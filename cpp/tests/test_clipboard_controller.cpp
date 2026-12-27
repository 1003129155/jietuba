#include "clipboard_test_support.h"
#include "clipboard/controllers/clipboard_controller.h"
#include "clipboard/controllers/paste_keystroke.h"
#include "clipboard/ui/dialogs/manage_dialog.h"
#include "core/mac_front_app.h"
#include "core/ui_scale.h"
#include <QComboBox>
#include <QSignalSpy>
#include <QTest>
#include <functional>

using namespace clipboard_test;

// The clipboard window's controller over a real database: paging, filters, groups,
// pasting and the list kept in step without reloads.
class ClipboardControllerTests : public QObject {
    Q_OBJECT
    Environment env_;
    ClipboardManager &manager() { return ClipboardManager::instance(); }

private slots:
    void initTestCase() { QVERIFY(env_.init(this)); }

    void init() {
        QVERIFY(env_.fresh_database());
        env_.config->set_clipboard_show_metadata(true);
        env_.config->set_clipboard_move_to_top_on_paste(true);
        env_.config->set_clipboard_hide_grouped_in_history(false);
        env_.config->set_clipboard_group_add_position("bottom");
        env_.config->set_clipboard_auto_paste(true);
        env_.config->set_clipboard_multi_paste_order("oldest_first");
        env_.config->set_clipboard_multi_paste_separator("\n");
        env_.config->set_clipboard_multi_paste_keep_merged(false);
    }

    void cleanup() {
        // Delayed pastes fire 50 ms after the action.
        QTest::qWait(80);
        if (auto *dialog = get_existing_manage_dialog()) {
            dialog->hide();
            destroy_manage_dialog();
        }
    }

    void thePasteKeyIsFoundInTheLayout() {
        // A Dvorak layout types v on the key that types a period on a US one.
        const auto dvorak = [](int code) { return code == 9 ? QStringLiteral("k") : code == 47 ? QStringLiteral("v") : QString(); };
        QCOMPARE(mac::key_code_typing(u'v', dvorak), 47);
        QCOMPARE(mac::key_code_typing(u'v', [](int) { return QStringLiteral("м"); }), -1);
    }

    void historyLoadsPageByPageWhileScrollingDown() {
        QStringList texts;
        for (int i = 0; i < 80; ++i) texts << QString("entry %1").arg(i);
        add_texts(texts);
        ClipboardController controller(manager());
        QSignalSpy loaded(&controller, &ClipboardController::data_loaded);
        controller.load_history();
        // Newest first, one page of 38.
        QCOMPARE(controller.current_items.size(), 38);
        QCOMPARE(controller.current_items.first().content, QString("entry 79"));
        QVERIFY(controller.has_more_items());
        QCOMPARE(loaded.size(), 1);
        QVERIFY(loaded.first().at(1).toBool());

        // No scroll bar, scrolling up, or far from the bottom loads nothing.
        controller.check_scroll_load(0, 0);
        controller.check_scroll_load(500, 1000);
        controller.check_scroll_load(400, 1000);
        QCOMPARE(controller.current_items.size(), 38);
        controller.check_scroll_load(980, 1000);
        QCOMPARE(controller.current_items.size(), 76);
        QVERIFY(!loaded.last().at(1).toBool());
        controller.load_more_if_needed();
        QCOMPARE(controller.current_items.size(), 80);
        QVERIFY(!controller.has_more_items());
        controller.load_more_if_needed();
        QCOMPARE(controller.current_items.size(), 80);
        // No duplicates across page boundaries.
        const auto loaded_ids = ids_of(controller.current_items);
        QCOMPARE(QSet<qint64>(loaded_ids.begin(), loaded_ids.end()).size(), 80);

        // The time shares the text's line, so hiding it fits no more rows into a page.
        env_.config->set_clipboard_show_metadata(false);
        controller.load_history();
        QCOMPARE(controller.current_items.size(), 38);
    }

    void searchAndFiltersNarrowTheHistory() {
        const auto ids = add_texts({"Apple pie", "banana", "APPLE juice"});
        QVERIFY(manager().add_item(file_payload({"C:\\docs\\apple.txt"}), "file"));
        QVERIFY(manager().add_item("[10x10]", "image"));
        ClipboardController controller(manager());
        controller.load_history();
        QCOMPARE(controller.current_items.size(), 5);

        controller.set_search_text("  apple  ");
        QVERIFY(contents_of(controller.current_items).contains("Apple pie"));
        QVERIFY(contents_of(controller.current_items).contains("APPLE juice"));
        QVERIFY(!contents_of(controller.current_items).contains("banana"));
        // Blank search shows everything again.
        controller.set_search_text("   ");
        QCOMPARE(controller.current_items.size(), 5);

        for (const QString type : {"text", "image", "file"}) {
            controller.set_content_type_filter(type);
            QVERIFY(!controller.current_items.isEmpty());
            for (const auto &item : controller.current_items) QCOMPARE(item.content_type, type);
        }
        controller.set_content_type_filter(std::nullopt);
        QCOMPARE(controller.current_items.size(), 5);

        const QDate today = QDate::currentDate();
        QVERIFY(controller.set_time_range_text(today.toString("yyyy/MM/dd") + "-" + today.toString("yyyy/MM/dd")));
        QCOMPARE(controller.current_items.size(), 5);
        QVERIFY(controller.set_time_range_text("2000/01/01-2000/01/02"));
        QVERIFY(controller.current_items.isEmpty());
        // Invalid text is refused and keeps the range; empty text clears it.
        QVERIFY(!controller.set_time_range_text("yesterday"));
        QVERIFY(controller.current_items.isEmpty());
        QVERIFY(controller.set_time_range_text(""));
        QCOMPARE(controller.current_items.size(), 5);
        controller.set_content_type_filter(QString("text"));
        QVERIFY(controller.set_time_range_text("2000/01/01-2000/01/02"));
        controller.clear_time_and_type_filters();
        QCOMPARE(controller.current_items.size(), 5);
        Q_UNUSED(ids);
    }

    void searchAndFiltersInsideAGroupApplyBeforePaging() {
        const auto group = manager().create_group("Notes");
        QVERIFY(group);
        QStringList texts;
        for (int i = 0; i < 50; ++i) texts << QString("plain %1").arg(i);
        texts << "needle at the end";
        for (qint64 id : add_texts(texts)) QVERIFY(manager().move_to_group(id, *group));
        const auto titled = manager().add_item("body", "text", QString("Needle title"));
        QVERIFY(manager().move_to_group(*titled, *group));
        const auto image = manager().add_item("[10x10]", "image");
        QVERIFY(image && manager().move_to_group(*image, *group));
        ClipboardController controller(manager());
        controller.switch_to_group(*group);
        QCOMPARE(controller.current_items.size(), 38);
        // Matches past the first page come on the first page, whatever the list's height.
        controller.set_search_text("NEEDLE");
        QCOMPARE(contents_of(controller.current_items), (QStringList{"needle at the end", "body"}));
        QVERIFY(!controller.has_more_items());
        controller.set_search_text("");
        // The type button and the time range narrow a group as they do the history.
        controller.set_content_type_filter(QString("image"));
        QCOMPARE(contents_of(controller.current_items), QStringList{"[10x10]"});
        controller.set_content_type_filter(std::nullopt);
        QVERIFY(controller.set_time_range_text("2000/01/01-2000/01/02"));
        QVERIFY(controller.current_items.isEmpty());
        QVERIFY(controller.set_time_range_text(""));
        QCOMPARE(controller.current_items.size(), 38);
    }

    void groupsSwitchMoveAndDelete() {
        const auto a = manager().create_group("A"), b = manager().create_group("B"), c = manager().create_group("C");
        QVERIFY(a && b && c);
        ClipboardController controller(manager());
        QCOMPARE(controller.get_group_move_state(*a), std::make_pair(false, true));
        QCOMPARE(controller.get_group_move_state(*b), std::make_pair(true, true));
        QCOMPARE(controller.get_group_move_state(*c), std::make_pair(true, false));
        QCOMPARE(controller.get_group_move_state(999), std::make_pair(false, false));
        QVERIFY(controller.move_group_order(*c, -1));
        QVERIFY(controller.move_group_order(*c, -1));
        QList<qint64> order;
        for (const auto &group : controller.get_groups()) order << group.id;
        QCOMPARE(order, (QList<qint64>{*c, *a, *b}));
        QVERIFY(!controller.move_group_order(*c, -1));
        QVERIFY(!controller.move_group_order(*b, 1));
        QVERIFY(!controller.move_group_order(999, 1));

        const auto item = add_texts({"in A"}).first();
        QVERIFY(manager().move_to_group(item, *a));
        controller.switch_to_group(*a);
        QCOMPARE(contents_of(controller.current_items), QStringList{"in A"});
        QSignalSpy reload(&controller, &ClipboardController::reload_required);
        QVERIFY(controller.delete_group(*a));
        QVERIFY(!controller.current_group_id);
        QCOMPARE(reload.size(), 1);
        // The group's items go back to the history rather than being deleted.
        QVERIFY(manager().get_item(item));
        QVERIFY(ids_of(manager().get_by_group(std::nullopt)).contains(item));

        // Asked first, they can go to another group instead.
        const auto more = add_texts({"in B"}).first();
        QVERIFY(manager().move_to_group(more, *b));
        QWidget parent;
        QTimer picker;
        connect(&picker, &QTimer::timeout, &picker, [&] {
            auto *question = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!question) return;
            picker.stop();
            if (auto *target = question->findChild<QComboBox *>("delete_group_target")) target->setCurrentIndex(target->findData(*c));
            question->accept();
        });
        picker.start(10);
        QVERIFY(controller.delete_group(*b, &parent));
        QCOMPARE(ids_of(manager().get_by_group(*c)), QList<qint64>{more});
        // Cancelled, nothing changes.
        ModalAnswerer no(false);
        QVERIFY(!controller.delete_group(*c, &parent));
        QCOMPARE(no.answered(), 1);
        QCOMPARE(controller.get_groups().size(), 1);
    }

    void pastingMovesTheRowToTheTopOfTheHistoryOnly() {
        const auto ids = add_texts({"first", "second", "third"});
        ClipboardController controller(manager());
        controller.load_history();
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[2], ids[1], ids[0]}));
        QSignalSpy moved(&controller, &ClipboardController::item_moved_to_top);
        int closed = 0;
        QVERIFY(controller.paste_item(ids[0], [&closed] { ++closed; }));
        QCOMPARE(closed, 1);
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[0], ids[2], ids[1]}));
        QCOMPARE(moved.size(), 1);
        QTRY_COMPARE(env_.pastes.size(), 1);
        // The database agrees with the list.
        QCOMPARE(ids_of(manager().get_history()), ids_of(controller.current_items));

        // Already at the top: nothing moves.
        QVERIFY(controller.paste_item(ids[0]));
        QCOMPARE(moved.size(), 1);
        QTRY_COMPARE(env_.pastes.size(), 2);

        // With auto-paste off only an explicit paste presses keys.
        controller.auto_paste_enabled = false;
        env_.pastes.clear();
        QVERIFY(controller.paste_item(ids[1]));
        QTest::qWait(80);
        QVERIFY(env_.pastes.isEmpty());
        QVERIFY(controller.paste_item(ids[1], {}, true));
        QTRY_COMPARE(env_.pastes.size(), 1);

        // Inside a group the order stays.
        const auto group = manager().create_group("G");
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *group));
        controller.switch_to_group(*group);
        const auto before = ids_of(controller.current_items);
        QVERIFY(controller.paste_item(before.last()));
        QCOMPARE(ids_of(controller.current_items), before);

        QVERIFY(!controller.paste_item(999999));
    }

    void multiPasteFollowsTheSettings() {
        const auto ids = add_texts({"one", "two", "three", "four"});
        ClipboardController controller(manager());
        controller.load_history();
        QCOMPARE(controller.multi_paste_order({ids[2], ids[0]}), (QList<qint64>{ids[2], ids[0]}));
        env_.config->set_clipboard_multi_paste_order("newest_first");
        QCOMPARE(controller.multi_paste_order({ids[2], ids[0]}), (QList<qint64>{ids[0], ids[2]}));
        env_.config->set_clipboard_multi_paste_order("oldest_first");

        int closed = 0;
        QVERIFY(controller.paste_items({ids[0], ids[2]}, [&closed] { ++closed; }));
        QCOMPARE(closed, 1);
        // Both move up together, keeping their relative order.
        QCOMPARE(ids_of(controller.current_items).mid(0, 2), (QList<qint64>{ids[2], ids[0]}));
        QTRY_COMPARE(env_.pastes.size(), 1);
        QCOMPARE(ids_of(manager().get_history()), ids_of(controller.current_items));

        // In a group nothing moves; plain text and a custom separator still paste.
        env_.config->set_clipboard_multi_paste_separator(" | ");
        const auto group = manager().create_group("G");
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *group));
        controller.switch_to_group(*group);
        const auto before = ids_of(controller.current_items);
        QVERIFY(controller.paste_items({ids[3], ids[1]}, {}, true, true));
        QCOMPARE(ids_of(controller.current_items), before);

        // Nothing usable: nothing written, the window stays.
        closed = 0;
        QVERIFY(!controller.paste_items({999998, 999999}, [&closed] { ++closed; }));
        QCOMPARE(closed, 0);
    }

    void imagesAreStitchedInTheBackground() {
        // Image records without stored pixels: the stitch runs and writes nothing. Titled, so
        // equal contents are not merged into one record.
        const auto a = manager().add_item("[4000x3000]", "image", QString("a")), b = manager().add_item("[4000x3000]", "image", QString("b"));
        QVERIFY(a && b);
        ClipboardController controller(manager());
        controller.load_history();
        int closed = 0;
        QVERIFY(controller.paste_items({*a, *b}, [&closed] { ++closed; }));
        // The window closes at once; the result arrives later.
        QCOMPARE(closed, 1);
        QTest::qWait(300);
        QVERIFY(env_.pastes.isEmpty());

        QVERIFY(controller.stitched_image_fits({*a, *b}));
        QVERIFY(controller.stitched_image_fits({*a, *b}, "horizontal"));
        QList<qint64> big;
        for (int i = 0; i < 6; ++i) big << manager().add_item("[4000x3000]", "image", QString("t%1").arg(i)).value_or(-1);
        controller.load_history();
        QVERIFY(!controller.stitched_image_fits(big));
        QVERIFY(!controller.stitched_image_fits(big, "horizontal"));
        QVERIFY(controller.stitched_image_fits(big.mid(0, 5)));
        // Unknown sizes and rows that are not loaded are left to the backend.
        const auto unknown = manager().add_item("[PNG 3.1 MB]", "image");
        controller.load_history();
        QVERIFY(controller.stitched_image_fits({*unknown, big[0]}));
        QVERIFY(controller.stitched_image_fits({999999}));
        QVERIFY(controller.stitched_image_fits({}));
    }

    void editsKeepTheLoadedListInStep() {
        const auto ids = add_texts({"a", "b", "c", "d"});
        const auto group = manager().create_group("G");
        ClipboardController controller(manager());
        controller.load_history();
        QSignalSpy removed(&controller, &ClipboardController::item_removed);
        QSignalSpy updated(&controller, &ClipboardController::item_updated);

        QVERIFY(controller.delete_item(ids[3]));
        QCOMPARE(removed.size(), 1);
        QCOMPARE(removed.first().first().toInt(), 0);

        // Moving to a group keeps the row in the history view.
        QVERIFY(controller.move_to_group(ids[2], *group));
        QCOMPARE(controller.current_items.size(), 3);

        // Editing keeps the title and refreshes the row in place.
        QVERIFY(manager().update_item(ids[1], "b", QString("kept")));
        QVERIFY(controller.update_item_content(ids[1], "b edited"));
        QCOMPARE(updated.size(), 1);
        const auto row = controller.loaded_item(ids[1]);
        QVERIFY(row);
        QCOMPARE(row->content, QString("b edited"));
        QCOMPARE(row->title.value_or(QString()), QString("kept"));
        QVERIFY(!controller.update_item_content(999999, "x"));

        QCOMPARE(controller.delete_items({ids[0]}), 1);
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[2], ids[1]}));

        // In a group view, moving out removes the row; moving into the same group keeps it.
        controller.switch_to_group(*group);
        QCOMPARE(ids_of(controller.current_items), QList<qint64>{ids[2]});
        QVERIFY(controller.move_to_group(ids[2], *group));
        QCOMPARE(controller.current_items.size(), 1);
        QVERIFY(controller.move_items_to_group({ids[2]}, std::nullopt));
        QVERIFY(controller.current_items.isEmpty());

        QVERIFY(controller.clear_history());
        QVERIFY(controller.current_items.isEmpty());
    }

    void clearingKeepsPinnedAndGroupedItems() {
        const auto group = manager().create_group("Kept");
        const auto ids = add_texts({"loose", "grouped", "pinned"});
        QVERIFY(manager().move_to_group(ids[1], *group));
        QVERIFY(manager().toggle_pin(ids[2]));
        ClipboardController controller(manager());
        controller.load_history();
        QCOMPARE(controller.current_items.size(), 3);

        QVERIFY(controller.clear_history());
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[2], ids[1]}));
        QVERIFY(!manager().get_item(ids[0]));
    }

    void reorderingInsideAGroupSwapsLoadedRows() {
        const auto group = manager().create_group("G");
        const auto ids = add_texts({"a", "b", "c"});
        for (qint64 id : ids) QVERIFY(manager().move_to_group(id, *group));
        ClipboardController controller(manager());
        controller.switch_to_group(*group);
        QCOMPARE(ids_of(controller.current_items), ids);
        QCOMPARE(controller.get_item_move_state(ids[0], *group), std::make_pair(false, true));
        QCOMPARE(controller.get_item_move_state(ids[1], *group), std::make_pair(true, true));
        QCOMPARE(controller.get_item_move_state(ids[2], *group), std::make_pair(true, false));
        QCOMPARE(controller.get_item_move_state(ids[0], std::nullopt), std::make_pair(false, false));
        QCOMPARE(controller.get_item_move_state(999999, *group), std::make_pair(false, false));

        QSignalSpy row_moved(&controller, &ClipboardController::item_row_moved);
        QVERIFY(controller.move_item_order(ids[0], *group, 1));
        QCOMPARE(row_moved.size(), 1);
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[1], ids[0], ids[2]}));
        QCOMPARE(ids_of(manager().get_by_group(*group)), ids_of(controller.current_items));
        QVERIFY(controller.move_item_order(ids[2], *group, -1));
        QCOMPARE(ids_of(controller.current_items), (QList<qint64>{ids[1], ids[2], ids[0]}));
        QVERIFY(!controller.move_item_order(ids[1], *group, -1));
        QVERIFY(!controller.move_item_order(ids[0], *group, 1));
        QVERIFY(!controller.move_item_order(ids[0], std::nullopt, 1));
        QVERIFY(!controller.move_item_order(999999, *group, 1));

        // While searching, neighbours in the list need not be neighbours: the list reloads.
        controller.set_search_text("a");
        QSignalSpy loaded(&controller, &ClipboardController::data_loaded);
        QVERIFY(controller.move_item_order(ids[0], *group, -1));
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(row_moved.size(), 2);

        // Crossing the pinned boundary changes the database order only.
        controller.set_search_text("");
        QVERIFY(manager().toggle_pin(ids[1]));
        controller.load_history();
        const auto shown = ids_of(controller.current_items);
        QVERIFY(controller.move_item_order(shown[1], *group, -1));
        QCOMPARE(ids_of(controller.current_items), shown);
    }
};

QTEST_MAIN(ClipboardControllerTests)
#include "test_clipboard_controller.moc"

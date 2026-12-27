#include "scenes.h"
#include "stage.h"
#include "clipboard/core/line_icons.h"
#include "clipboard/core/manager.h"
#include "clipboard/ui/widgets/filter_bar.h"
#include "clipboard/ui/widgets/group_bar.h"
#include "clipboard/ui/windows/clipboard_window.h"
#include "core/clipboard_utils.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QApplication>
#include <QFile>
#include <QListWidget>
#include <QTemporaryDir>
#include <QToolButton>

namespace jietuba::demo {
using namespace jietuba::clipboard;

bool clipboard_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    QTemporaryDir data;
    const QString path = QDir::toNativeSeparators(data.filePath("clipboard.db"));
    config->set_clipboard_db_path(path);
    config->set_clipboard_font_size(18);
    config->set_clipboard_show_metadata(false);
    config->set_clipboard_starter_groups_seeded(true);
    config->set_clipboard_close_on_click_outside(false);
    ClipboardWindow::set_geometry_file_for_test(data.filePath("window.ini"));
    auto &manager = ClipboardManager::instance();
    if (!manager.reset_storage(path)) return false;

    Stage stage(context.picture("clipboard"));
    // Pictures come in the way they do for the user: copied, and recorded by the monitor. This is the only program
    // on this clipboard (make.py).
    manager.start_monitoring();
    stage.wait(600);
    const auto copied = [&](const std::function<void()> &copy) {
        const auto before = manager.get_total_count();
        copy();
        stage.wait_until([&] { return manager.get_total_count() > before; });
        return manager.get_history(0, 1).first().id;
    };
    const auto text = [&](const QString &content) { return copied([&] { ClipboardManager::set_clipboard_text(content); }); };
    const auto photo = [&](const QString &name) { return copied([&] { copy_image_to_clipboard(context.picture(name)); }); };
    const auto address = text("12 Rua Augusta, Lisbon");
    text("https://example.com/tram-28");
    const auto packing = text("Passport, charger, camera, sunscreen");
    photo("photo_city");
    text("#FF7A59");
    const auto dinner = text("Dinner at 7 pm, table for four");
    text("https://example.com/lisbon-guide");
    text("#2F80ED");
    const auto flight = text("Flight lands at 18:40, gate B12");
    const auto beach = photo("photo_beach");
    const auto notes = text("Tickets are in the shared folder");
    const auto lake = photo("photo_lake");
    manager.stop_monitoring();
    const auto places = manager.create_group("Trip", std::nullopt, line_icon("star"));
    const auto work = manager.create_group("Work", std::nullopt, line_icon("folder"));
    if (!places || !work) return false;
    manager.move_items_to_group({address, dinner, flight}, *places);
    manager.move_items_to_group({packing}, *work);

    ClipboardWindow window;
    stage.add_frame(&window);
    stage.place({250, 92});
    stage.start(context.output);
    stage.wait(250);
    window.show();
    window.setGeometry(428, 30, 424, 600);
    window.activateWindow();
    auto *list = window.list_widget;
    stage.wait_until([&] { return list->count() > 8; });
    stage.wait(500);
    const auto row = [&](qint64 id) {
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(Qt::UserRole).toLongLong() == id) {
                const auto rect = list->visualItemRect(list->item(i));
                return QPointF(list->viewport()->mapToGlobal(QPoint(rect.left() + 150, rect.center().y())));
            }
        qFatal("demo: the row is not in the list");
        return QPointF();
    };

    // The picture at the row's size, then as large as it is.
    stage.move(row(lake));
    stage.wait(950);

    stage.move({412, 100});
    stage.wait(120);

    // One kind at a time.
    stage.pass_to(Stage::centre(window.time_filter_toggle_btn));
    stage.click(window.time_filter_toggle_btn);
    stage.wait(250);
    const auto kinds = window.filter_bar->type_buttons;
    for (const int kind : {5, 2, 3, 0}) {
        stage.click(kinds[kind]);
        stage.wait(kind ? 420 : 200);
    }

    // Groups, then back to the history.
    stage.pass_to(Stage::centre(window.group_bar->group_buttons.first()));
    for (auto *button : window.group_bar->group_buttons) {
        stage.click(button);
        stage.wait(420);
    }
    stage.click(window.group_bar->clipboard_btn);
    stage.wait(200);

    stage.pass_to(Stage::centre(window.search_input));
    stage.click(window.search_input);
    stage.type("lisbon", 60);
    stage.wait(700);
    stage.click(window.clear_search_btn);
    stage.wait(300);

    stage.click(window.emoji_toggle_btn);
    stage.wait(900);
    stage.click(window.emoji_toggle_btn);
    stage.wait(150);

    // Several at once, dragged into a folder.
    stage.hold(Qt::ControlModifier);
    for (const auto id : {lake, beach, notes}) {
        stage.pass_to(row(id));
        stage.click(row(id));
        stage.wait(60);
    }
    stage.hold(Qt::NoModifier);
    stage.wait(250);
    stage.drag_out(row(notes), {218, 400}, 600, [&] { stage.backdrop = context.picture("clipboard_dropped"); });
    stage.wait(1700);
    return stage.stop();
}
}

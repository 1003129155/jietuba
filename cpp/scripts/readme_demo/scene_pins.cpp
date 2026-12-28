#include "scenes.h"
#include "stage.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "ocr/ocr_manager.h"
#include "pin/pin_manager.h"
#include "pin/pin_toolbar.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include <QApplication>

namespace jietuba::demo {
bool pins_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    config->update_settings("arrow", {{"stroke_width", 6}});
    config->update_settings("highlighter", {{"stroke_width", 9}});
    config->update_settings("pen", {{"stroke_width", 4}});

    // The first recognition loads the model.
    OCRManager::instance().recognize(context.picture("pin_note"));

    Stage stage(context.picture("pins"));
    stage.place({330, 330});
    stage.start(context.output);
    stage.wait(250);
    const auto pin = [&](const QString &name, const QPoint &at) {
        auto *window = PinManager::instance()->create_pin(context.picture(name), at, config);
        window->show();
        window->activateWindow();
        stage.wait(230);
        return window;
    };
    auto *photo = pin("pin_photo", {540, 26});
    auto *note = pin("pin_note", {540, 230});
    auto *chart = pin("pin_chart", {540, 454});
    const auto middle = [](PinWindow *window) { return QPointF(window->geometry().center()); };

    // Moved over the text and zoomed with the wheel.
    stage.drag(middle(photo), middle(photo) + QPointF(-330, 60), 300);
    stage.wheel(7, 65);
    stage.wait(350);
    stage.wheel(-7, 45);
    stage.drag(stage.pointer(), stage.pointer() + QPointF(330, -60), 300);

    // Annotated in place.
    stage.click(middle(note) + QPointF(60, -70));
    stage.key(Qt::Key_Space, Qt::NoModifier, " ");
    stage.wait_until([&] { return note->toolbar && note->toolbar->isVisible(); });
    stage.wait(250);
    stage.click(note->toolbar->highlighter_btn);
    const QPointF corner(note->geometry().topLeft());
    stage.drag(corner + QPointF(56, 132), corner + QPointF(138, 132), 320);
    stage.click(note->toolbar->arrow_btn);
    stage.drag(corner + QPointF(232, 80), corner + QPointF(156, 122), 260);
    stage.wait(200);
    stage.key(Qt::Key_Space, Qt::NoModifier, " ");
    stage.wait(250);

    // Folded to a thumbnail from the menu, and opened again.
    stage.click_into(middle(chart), Qt::RightButton, [&] { stage.click_action(i18n_tr("Thumbnail mode", "PinWindow")); });
    stage.wait(600);
    stage.key(Qt::Key_R, Qt::NoModifier, "r");
    stage.wait(400);

    // Its text taken as text.
    stage.click(middle(note) + QPointF(60, -70));
    stage.wait_until([&] { return note->ocr_has_result(); });
    stage.drag(corner + QPointF(46, 164), corner + QPointF(168, 164), 340);
    stage.wait(250);
    stage.key(Qt::Key_C, Qt::ControlModifier);
    stage.wait(500);

    // Several picked with Ctrl go together.
    stage.hold(Qt::ControlModifier);
    for (auto *window : {chart, note, photo}) {
        stage.click(middle(window) + QPointF(90, 30));
        stage.wait(70);
    }
    stage.hold(Qt::NoModifier);
    stage.wait(200);
    stage.drag(middle(note) + QPointF(100, 70), middle(note) + QPointF(-240, 74), 480);
    stage.wait(1500);
    return stage.stop();
}
}

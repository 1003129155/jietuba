#include "scenes.h"
#include "stage.h"
#include "collage/collage_action_bar.h"
#include "collage/collage_document.h"
#include "collage/collage_mode_switch.h"
#include "collage/collage_preview.h"
#include "collage/collage_setting_button.h"
#include "collage/collage_settings_panel.h"
#include "collage/collage_window.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QApplication>
#include <cmath>
#include <numbers>

namespace jietuba::demo {
bool collage_scene(const SceneContext &context) {
    get_dialog_scale().set_percent(80);
    get_ui_scale().set_percent(90);
    context.config->update_settings("pen", {{"stroke_width", 7}});
    Stage stage(context.picture("collage"));
    stage.place({430, 610});
    stage.start(context.output);
    stage.wait(250);
    auto *window = new CollageWindow;
    window->setAttribute(Qt::WA_DeleteOnClose);
    stage.add_frame(window);
    window->show();
    window->setGeometry(20, 40, 840, 560);
    window->activateWindow();
    stage.wait(250);
    for (const char *name : {"small_lake", "small_beach", "small_forest", "small_desert"}) {
        window->add_images({{QString(name).mid(6) + ".png", context.picture(name)}});
        stage.wait(260);
    }
    stage.wait(250);
    auto *panel = window->panel();
    auto *preview = window->preview();
    const auto mode = [&](collage::Mode to) {
        auto *modes = panel->mode_switch;
        stage.click(QPointF(modes->mapToGlobal(modes->item_rect(to).center())));
        stage.wait(420);
    };
    // The middle of a picture; moved by whole pictures and the gaps between them.
    const auto layer = [&](int row, int right = 0, int down = 0) {
        const QRect rect = collage::layout_of(window->document()->state()).rects[row];
        return QPointF(preview->viewport()->mapToGlobal(preview->to_widget(rect.translated(right * (rect.width() + 24), down * (rect.height() + 24))).center().toPoint()));
    };
    const auto setting = [&](CollageSettingButton *button, const std::function<void()> &change) {
        stage.click(button);
        stage.wait_until([&] { return panel->popup_of(button)->isVisible(); });
        stage.wait(150);
        change();
        stage.wait(200);
        panel->close_popups();
        stage.wait(80);
    };
    mode(collage::Mode::Vertical);
    mode(collage::Mode::Horizontal);
    setting(panel->gap_button, [&] {
        const QPointF knob = panel->gap_slider->mapToGlobal(QPointF(8, panel->gap_slider->height() / 2.0));
        stage.drag(knob, knob + QPointF(13, 0), 300);
    });
    setting(panel->background_button, [&] { stage.click(panel->swatches()[2]); });
    mode(collage::Mode::Free);
    // Placed by hand, with the edges snapping.
    stage.drag(layer(2), layer(2, -2, 1), 420);
    stage.wait(200);
    stage.drag(layer(3), layer(3, -2, 1), 420);
    stage.wait(300);
    stage.click(window->actions()->annotate_button);
    stage.wait_until([&] { return window->annotating(); });
    stage.wait(250);
    stage.click(window->canvas_toolbar()->pen_btn);
    QList<QPointF> heart;
    const QPointF centre = layer(3) + QPointF(-86, -44);
    for (int i = 0; i <= 60; ++i) {
        const double turn = i / 60.0 * 2 * std::numbers::pi;
        heart.append(centre + 2.3 * QPointF(16 * std::pow(std::sin(turn), 3), -(13 * std::cos(turn) - 5 * std::cos(2 * turn) - 2 * std::cos(3 * turn) - std::cos(4 * turn))));
    }
    stage.draw(heart, 700);
    stage.wait(300);
    stage.click(window->actions()->pin_button);
    stage.wait(1800);
    return stage.stop();
}
}

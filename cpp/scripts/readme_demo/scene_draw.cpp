#include "scenes.h"
#include "stage.h"
#include "annotation/annotation_toolbar.h"
#include "annotation/annotation_view.h"
#include "annotation/cursor_highlight.h"
#include "annotation/screen_annotation.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "stub_input_hub.h"
#include <QApplication>
#include <cmath>
#include <numbers>

namespace jietuba::demo {
bool draw_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    config->update_settings("pen", {{"stroke_width", 6}});
    config->update_settings("arrow", {{"stroke_width", 10}});
    config->update_settings("text", {{"color", "#FF0000"}, {"font_size", 24}, {"font_bold", true}});
    // The highlight follows the pretend pointer in place of the system's.
    StubHub mouse("cursor_highlight");
    Stage stage(context.picture("draw"));
    ScreenAnnotation annotation;
    annotation.cursor_highlight()->set_hub(mouse.hub.get());
    stage.followed = [&](const QPoint &at, QEvent::Type type) {
        if (!annotation.cursor_highlight_enabled()) return;
        annotation.cursor_highlight()->on_pointer(at);
        if (type != QEvent::MouseMove) annotation.cursor_highlight()->on_button("left", type == QEvent::MouseButtonPress, at);
    };
    stage.passes_through = [&](QWidget *window) { return window == annotation.view() && annotation.mode() == ScreenAnnotation::Mode::PassThrough; };
    // The board goes below what floats over it, which the program asks the system for.
    stage.shown = [&](QWidget *widget) {
        if (!annotation.view() || widget != annotation.view()->board_window()) return;
        stage.raise(annotation.view());
        stage.raise(annotation.toolbar());
    };
    stage.place({440, 420});
    stage.start(context.output);
    stage.wait(250);
    annotation.start();
    auto *toolbar = annotation.toolbar();
    stage.wait_until([&] { return toolbar->isVisible(); });
    stage.wait(300);

    stage.click(toolbar->arrow_btn);
    stage.drag({250, 400}, {380, 200}, 320);
    stage.drag({540, 160}, {610, 160}, 220);
    stage.click(toolbar->pen_btn);
    QList<QPointF> ring;
    for (int i = 0; i <= 44; ++i) {
        const double angle = -2.2 + i / 40.0 * 2 * std::numbers::pi;
        ring.append(QPointF(690, 248) + QPointF(std::cos(angle) * 78, std::sin(angle) * 26));
    }
    stage.draw(ring, 480);
    stage.click(toolbar->text_btn);
    stage.click(QPointF(478, 222));
    stage.type("Rain");
    stage.wait(250);

    stage.click(toolbar->highlight_btn);
    stage.click(toolbar->pointer_btn);
    for (const QPointF &at : {QPointF(150, 180), QPointF(420, 150), QPointF(300, 440)}) {
        stage.click(at);
        stage.wait(260);
    }

    // On to a board, which opens with the pen.
    stage.click(toolbar->highlight_btn);
    stage.click(toolbar->board_btn);
    stage.wait(300);
    stage.click(toolbar->clear_btn);
    const auto line = [&](std::initializer_list<QPointF> points, int ms) { stage.draw(points, ms); };
    line({{240, 170}, {240, 360}}, 170);
    line({{340, 170}, {340, 360}}, 170);
    line({{240, 262}, {340, 262}}, 130);
    line({{374, 322}, {388, 304}, {410, 304}, {420, 320}, {412, 342}, {376, 384}, {426, 384}}, 330);
    QList<QPointF> letter;
    for (int i = 0; i <= 42; ++i) {
        const double angle = -1.8 + i / 40.0 * 2 * std::numbers::pi;
        letter.append(QPointF(536, 265) + QPointF(std::cos(angle) * 72, std::sin(angle) * 97));
    }
    stage.draw(letter, 420);
    stage.wait(1700);
    const bool written = stage.stop();
    annotation.stop();
    return written;
}
}

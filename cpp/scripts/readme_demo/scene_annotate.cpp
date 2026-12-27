#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "canvas/view.h"
#include "capture/msaa_element_finder.h"
#include "capture/window_finder.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/shape_settings_panel.h"
#include "tools/toolbar.h"
#include "ui/base_settings_panel.h"
#include "ui/toolbar_layout.h"
#include <QApplication>
#include <QJsonArray>
#include <cmath>
#include <numbers>

namespace jietuba::demo {
namespace {
// Where pages/annotate.html puts things.
const QRect WINDOW(224, 70, 620, 420), TIMER(36, 118, 164, 236);
const QRect SALES(240, 134, 348, 340), CUSTOMERS(600, 134, 228, 340);

std::array<int, 4> edges(const QRect &rect) { return {rect.left(), rect.top(), rect.left() + rect.width(), rect.top() + rect.height()}; }

QWidget *swatch(QWidget *panel, const QString &color) {
    for (const auto &[button, hex] : panel->findChild<ColorRow *>()->swatches)
        if (hex == color) return button;
    return nullptr;
}

// Round once and a little over, as a hand closes a ring.
QList<QPointF> ring(const QPointF &centre, double width, double height) {
    QList<QPointF> points;
    for (int i = 0; i <= 44; ++i) {
        const double turn = i / 40.0, angle = -2.2 + turn * 2 * std::numbers::pi, out = 1 + 0.07 * turn;
        points.append(centre + QPointF(std::cos(angle) * width * out, std::sin(angle) * height * out));
    }
    return points;
}

QList<QPointF> wave(const QPointF &from, const QPointF &to) {
    QList<QPointF> points;
    for (int i = 0; i <= 60; ++i) points.append(from + (to - from) * (i / 60.0) + QPointF(0, 2.6 * std::sin(i / 60.0 * 10 * std::numbers::pi)));
    return points;
}
}

bool annotate_scene(const SceneContext &context) {
    auto *config = context.config;
    QJsonArray layout;
    // The default toolbar with the spotlight in place of cancel; at 110% it takes the whole width.
    get_ui_scale().set_percent(110);
    const QStringList folded{"quick_save", "upload", "scan_code", "formula_recognize", "collage", "watermark", "cancel"};
    for (const auto &key : toolbar_layout::default_order())
        layout.append(QJsonArray{key, folded.contains(key) ? toolbar_layout::MORE : toolbar_layout::SHOW});
    toolbar_layout::save_layout(*config, layout);
    config->update_settings("highlighter", {{"stroke_width", 12}});
    config->update_settings("pen", {{"stroke_width", 4}});
    config->update_settings("rect", {{"stroke_width", 4}, {"corner_radius", 8}});
    config->update_settings("mosaic", {{"draw_mode", "rect"}, {"block_size", 10}});
    config->update_settings("arrow", {{"stroke_width", 7}});
    config->update_settings("number", {{"stroke_width", 12}});
    config->update_settings("text", {{"color", "#FF0000"}, {"font_size", 17}, {"font_bold", true}});
    config->update_settings("spotlight", {{"opacity", 0.55}});
    config->set_magnifier_enabled(false);
    config->set_smart_selection_mode("window");

    const QImage desktop = context.picture("annotate");
    Stage stage(desktop);
    stage.place({390, 216});
    stage.start(context.output);
    stage.wait(200);
    stage.move({112, 306});

    QPointer<ScreenshotWindow> window = new ScreenshotWindow(config, desktop, QRectF(desktop.rect()));
    auto *view = window->view;
    view->window_finder->windows = {{1, edges(TIMER), "Focus"}, {2, edges(WINDOW), "Sales overview"}};
    view->smart_selection_drills_to_elements = true;
    view->use_element_finder(std::make_unique<MSAAElementFinder>(view, [](quintptr, int x, int y, bool) {
        std::vector<MSAAElementSnapshot> found;
        for (const auto &card : {SALES, CUSTOMERS})
            if (card.contains(x, y)) found.push_back({edges(card), 0});
        return found;
    }));
    view->apply_smart_selection_rect(view->get_smart_selection_rect(stage.pointer()), false);
    stage.wait_until([&] { return window->isVisible(); });
    stage.wait(250);

    // Snapping: another window, controls, then the whole window.
    stage.move({420, 300});
    stage.wait(230);
    stage.move({716, 330});
    stage.wait(230);
    stage.move({560, 96});
    stage.wait(200);
    stage.click(stage.pointer());
    auto *toolbar = window->toolbar;
    stage.wait_until([&] { return toolbar->isVisible(); });
    stage.wait(120);

    stage.click(toolbar->highlighter_btn);
    stage.drag({266, 197}, {388, 197}, 360);
    stage.drag({624, 163}, {702, 163}, 320);
    stage.wait(150);

    stage.click(toolbar->pen_btn);
    stage.draw(wave({272, 109}, {402, 109}), 420);
    stage.draw(ring({541, 161}, 42, 19), 480);
    stage.wait(120);

    stage.click(toolbar->rect_btn);
    stage.click(swatch(toolbar->shape_panel, "#0000FF"));
    stage.drag({250, 334}, {394, 468});
    stage.wait(120);

    stage.click(toolbar->mosaic_btn);
    stage.drag({659, 196}, {818, 460});
    stage.wait(120);

    stage.click(toolbar->number_btn);
    stage.click(QPointF(440, 197));
    stage.click(QPointF(272, 302));
    stage.click(QPointF(796, 162));
    stage.wait(80);

    // Drawn straight, then bent by the handle in its middle.
    stage.click(toolbar->arrow_btn);
    stage.drag({392, 268}, {484, 296});
    stage.wait(80);
    stage.drag({438, 282}, {446, 262}, 240);
    stage.wait(120);

    stage.click(toolbar->text_btn);
    stage.click(QPointF(284, 238));
    stage.type("Best day!");
    stage.wait(100);

    stage.click(toolbar->spotlight_btn);
    stage.drag({244, 226}, {584, 470});
    stage.wait(1100);

    stage.click(toolbar->pin_btn);
    stage.wait_until([&] { return !window || !window->isVisible(); });
    stage.wait(200);
    // The pin floats over the window it was taken from.
    stage.drag({520, 98}, {390, 216}, 380);
    stage.wait(1900);
    return stage.stop();
}
}

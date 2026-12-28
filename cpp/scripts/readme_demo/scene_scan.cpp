#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "barcode/result_window.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include <QApplication>

namespace jietuba::demo {
bool scan_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    get_dialog_scale().set_percent(100);
    arrange_toolbar(config, {"scan_code"}, {"cancel"});
    const QImage desktop = context.picture("scan");
    Stage stage(desktop);
    stage.place({560, 400});
    stage.shown = [&](QWidget *widget) {
        if (qobject_cast<BarcodeResultWindow *>(widget)) stage.add_frame(widget);
    };
    stage.start(context.output);
    stage.wait(250);
    const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{QRect(110, 66, 620, 440), {}}});
    select_found(stage, window, {560, 92});
    stage.click(window->toolbar->scan_code_btn);
    auto *result = stage.window_of<BarcodeResultWindow>();
    stage.wait(700);
    for (auto *card : result->cards) {
        stage.move(Stage::centre(card) + QPointF(-60, 0));
        stage.wait(450);
    }
    stage.click(result->cards[1]->copy_button);
    stage.wait(500);
    // From the picture to its card.
    stage.move(result->image_view->mapToGlobal(QPointF(result->image_view->width() * 0.24, result->image_view->height() * 0.42)));
    stage.wait(500);
    stage.move(Stage::centre(result->cards[0]->open_button));
    stage.wait(1300);
    return stage.stop();
}
}

#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "text_recognition/result_window.h"
#include "tools/toolbar.h"
#include "ui/fluent_lite/inputs.h"
#include <QApplication>

namespace jietuba::demo {
bool formula_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    get_dialog_scale().set_percent(90);
    arrange_toolbar(config, {"formula_recognize"}, {"cancel"});
    const QImage desktop = context.picture("formula");
    const QList<QRect> formulas{{74, 156, 492, 124}, {74, 302, 492, 124}, {74, 448, 492, 124}};
    Stage stage(desktop);
    stage.shown = [&](QWidget *widget) {
        if (!qobject_cast<TextRecognitionWindow *>(widget)) return;
        widget->setGeometry(140, 330, 720, 300);
        stage.add_frame(widget);
    };
    stage.place({520, 560});
    stage.start(context.output);
    stage.wait(200);
    for (int i = 0; i < formulas.size(); ++i) {
        const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{QRect(40, 40, 560, 576), formulas}});
        stage.wait(80);
        select_found(stage, window, QPointF(formulas[i].center()) + QPointF(170, 30));
        stage.click(window->toolbar->formula_recognize_btn);
        auto *result = stage.window_of<TextRecognitionWindow>();
        stage.move(Stage::centre(result->formula_edit));
        stage.wait_until([&] { return !result->formula_edit->isReadOnly(); });
        stage.hold(Qt::ControlModifier);
        stage.wheel(4, 50);
        stage.hold(Qt::NoModifier);
        stage.wait(600);
        stage.click(result->copy_button);
        if (i + 1 == formulas.size()) break;
        stage.wait(300);
        result->close();
        stage.wait(150);
    }
    stage.wait(1500);
    return stage.stop();
}
}

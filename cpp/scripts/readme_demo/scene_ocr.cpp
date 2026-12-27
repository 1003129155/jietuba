#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "core/ui_scale.h"
#include "ocr/ocr_manager.h"
#include "settings/tool_settings.h"
#include "text_recognition/original_image_view.h"
#include "text_recognition/result_window.h"
#include "tools/toolbar.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/segmented.h"
#include <QApplication>
#include <QTemporaryDir>

namespace jietuba::demo {
bool ocr_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    get_dialog_scale().set_percent(90);
    arrange_toolbar(config, {}, {"cancel"});
    const QImage desktop = context.picture("ocr");
    // The first recognition loads the model.
    OCRManager::instance().recognize(desktop);

    QTemporaryDir exports;
    config->set_recognition_save_location("custom");
    config->set_recognition_save_path(exports.path());

    Stage stage(desktop);
    stage.shown = [&](QWidget *widget) {
        if (!qobject_cast<TextRecognitionWindow *>(widget)) return;
        widget->setGeometry(16, 118, 848, 508);
        stage.add_frame(widget);
    };
    stage.place({780, 420});
    stage.start(context.output);
    stage.wait(250);
    const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{QRect(60, 60, 640, 470), {QRect(76, 114, 608, 410)}}});
    select_found(stage, window, {520, 320});
    stage.click(window->toolbar->text_recognize_btn);
    auto *result = stage.window_of<TextRecognitionWindow>();
    stage.wait_until([&] { return !result->text_edit->isReadOnly(); });
    stage.wait(500);

    // Larger, then a sentence picked: it lights up in the picture too, and the other way round.
    stage.move(Stage::centre(result->text_edit));
    stage.hold(Qt::ControlModifier);
    stage.wheel(2, 80);
    stage.hold(Qt::NoModifier);
    stage.wait(250);
    stage.select_text(result->text_edit, "every day from March to June");
    stage.wait(600);
    // In the picture as well.
    const auto in_picture = [&](double right, double down) { return result->original_view->mapToGlobal(QPointF(result->original_view->width() * right, result->original_view->height() * down)); };
    stage.drag(in_picture(0.035, 0.305), in_picture(0.55, 0.305), 340);
    stage.wait(600);
    stage.click(result->copy_button);
    stage.wait(400);

    stage.click(Stage::button(result->view_switch, result->view_switch->itemText("table")));
    stage.wait(900);
    stage.click_into(Stage::centre(result->export_button), Qt::LeftButton, [&] { stage.click_action("Excel"); });
    stage.wait_until([&] { return !QDir(exports.path()).entryList({"*.xlsx"}).isEmpty(); });
    stage.backdrop = context.picture("ocr_exported");
    stage.wait(400);
    stage.move({640, 60});
    stage.wait(1700);
    return stage.stop();
}
}

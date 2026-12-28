#include "capture.h"
#include "scenes.h"
#include "stage.h"
#include "app/screenshot_window.h"
#include "core/ui_scale.h"
#include "ui/busy_ring.h"
#include "ui/segmented_toggle.h"
#include "translation/translation_panel.h"
#include "ocr/ocr_manager.h"
#include "pin/pin_manager.h"
#include "settings/tool_settings.h"
#include "tools/toolbar.h"
#include "translation/translation_dialog.h"
#include "translation/translation_manager.h"
#include "translation/translation_popup.h"
#include "translation/ui/controls.h"
#include <QApplication>
#include <QPainter>

namespace jietuba::demo {
namespace {
// Where pages/bakery.html puts things.
const QRect WINDOW(36, 40, 530, 500);
const QRectF FIRST_LINE(70, 260, 462, 32), SECOND_LINE(70, 296, 182, 32);
}

bool translate_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    get_dialog_scale().set_percent(110);
    arrange_toolbar(config, {}, {"cancel"});
    config->set_screenshot_translate_mode("overlay");
    config->set_translation_target_lang("EN");
    config->set_translation_provider("custom_llm");
    for (const auto &[slot, name, model] : {std::tuple("custom_llm", "Studio server", "first"), std::tuple("custom_llm_2", "Local model", "second")}) {
        config->set_app_setting(QString(slot) + "_name", name);
        config->set_app_setting(QString(slot) + "_model", model);
        config->set_app_setting(QString(slot) + "_base_url", context.translator);
    }
    const QImage desktop = context.picture("translate");
    OCRManager::instance().recognize(desktop);

    Stage stage(desktop);
    stage.shown = [&](QWidget *widget) {
        if (qobject_cast<TranslationDialog *>(widget)) {
            widget->setGeometry(290, 50, 560, 570);
            stage.add_frame(widget);
        }
    };
    stage.place({420, 600});
    stage.start(context.output);
    stage.wait(200);

    // Selected on the page, translated by the hotkey.
    double reached = 0;
    stage.foreground = [&](QPainter &painter) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Multiply);
        const QColor selected(168, 205, 255);
        if (reached > 0) painter.fillRect(QRectF(FIRST_LINE.topLeft(), QSizeF(std::min(reached, FIRST_LINE.width()), FIRST_LINE.height())), selected);
        if (reached > FIRST_LINE.width()) painter.fillRect(QRectF(SECOND_LINE.topLeft(), QSizeF(reached - FIRST_LINE.width(), SECOND_LINE.height())), selected);
        painter.restore();
    };
    stage.move({FIRST_LINE.left(), FIRST_LINE.center().y()});
    stage.follow({FIRST_LINE.right(), FIRST_LINE.center().y()}, 300, [&] { reached = stage.pointer().x() - FIRST_LINE.left(); });
    stage.follow({SECOND_LINE.right(), SECOND_LINE.center().y()}, 180, [&] { reached = FIRST_LINE.width() + SECOND_LINE.width(); });
    stage.wait(150);
    TranslationManager manager;
    manager.translate_compact(QString::fromUtf8("人気のくるみパンは午前中に売り切れることが多いので、早めにお越しください。"), stage.pointer().toPoint(),
                              config->get_translation_request_params());
    auto *popup = stage.window_of<TranslationPopup>();
    stage.wait_until([&] { return !popup->result_edit->toPlainText().isEmpty() && popup->result_edit->isVisible(); });
    stage.wait(1300);

    // The whole window, with every engine.
    stage.click(popup->full_button);
    auto *dialog = stage.window_of<TranslationDialog>();
    reached = 0;
    stage.wait(900);
    stage.click(dialog->sections().back()->header);
    stage.wait(1500);
    dialog->close();
    stage.wait(200);

    // Over the text of a capture.
    const QPointer<ScreenshotWindow> window = open_capture(stage, config, desktop, {{WINDOW, {}}});
    select_found(stage, window, {330, 66});
    stage.click(window->toolbar->screenshot_translate_btn);
    auto *panel = window->toolbar->ensure_translation_panel();
    stage.wait_until([&] { return panel->isVisible() && !window->toolbar->translation_busy_ring->isVisible(); });
    stage.wait(1700);
    // The original for a moment.
    const auto half = [&](double part) { return panel->view_toggle->mapToGlobal(QPointF(panel->view_toggle->width() * part, panel->view_toggle->height() / 2.0)); };
    stage.click(half(0.75));
    stage.wait(700);
    stage.click(half(0.25));
    stage.wait(900);
    // Pinned with its translation, beside the page it is of.
    stage.click(window->toolbar->pin_btn);
    stage.wait_until([&] { return !PinManager::instance()->get_all_pins().isEmpty() && (!window || !window->isVisible()); });
    stage.wait(300);
    stage.drag({300, 66}, {606, 126}, 420);
    stage.move({606, 590});
    stage.wait(2200);
    const bool written = stage.stop();
    manager.shutdown();
    return written;
}
}

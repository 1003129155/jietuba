#include "scenes.h"
#include "stage.h"
#include "app/quick_capture_overlay.h"
#include "barcode/result_window.h"
#include "core/ui_scale.h"
#include "ocr/ocr_manager.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "text_recognition/result_window.h"
#include "ui/fluent_lite/inputs.h"
#include <QApplication>
#include <QPainter>

namespace jietuba::demo {
bool shortcuts_scene(const SceneContext &context) {
    auto *config = context.config;
    get_ui_scale().set_percent(110);
    get_dialog_scale().set_percent(100);
    const QImage desktop = context.picture("shortcuts");
    OCRManager::instance().recognize(desktop);

    Stage stage(desktop);
    QStringList held;
    stage.foreground = [&](QPainter &painter) {
        // The keys held down, as a keyboard has them.
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        QFont font("Segoe UI", 17, QFont::DemiBold);
        painter.setFont(font);
        double x = 40;
        for (const auto &key : held) {
            const double width = QFontMetricsF(font).horizontalAdvance(key) + 34;
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(12, 18, 34, 235));
            painter.drawRoundedRect(QRectF(x, 598, width, 48), 10, 10);
            painter.setBrush(QColor(44, 54, 80));
            painter.drawRoundedRect(QRectF(x + 2, 600, width - 4, 40), 8, 8);
            painter.setPen(Qt::white);
            painter.drawText(QRectF(x, 599, width, 41), Qt::AlignCenter, key);
            x += width + 10;
        }
        painter.restore();
    };
    stage.shown = [&](QWidget *widget) {
        if (qobject_cast<TextRecognitionWindow *>(widget)) {
            widget->setGeometry(190, 330, 670, 300);
            stage.add_frame(widget);
        } else if (qobject_cast<BarcodeResultWindow *>(widget)) {
            stage.add_frame(widget);
        }
    };
    QuickCaptureOverlay overlay(config);
    // Held keys and a drag, in any program; the picture is what the release hands on.
    const auto drag = [&](const QStringList &keys, const QPoint &from, const QPoint &to) {
        stage.move(from);
        held = keys;
        stage.wait(260);
        stage.follow(to, 420, [&] { overlay.show_selection(from, stage.pointer().toPoint(), desktop.rect()); });
        stage.wait(120);
        const QRect region = selection_rect(from, to, desktop.rect());
        overlay.dismiss();
        held.clear();
        return region;
    };
    stage.place({640, 560});
    stage.start(context.output);
    stage.wait(200);

    const QRect photo = drag({"Win"}, {62, 104}, {345, 291});
    auto *pin = PinManager::instance()->create_pin(desktop.copy(photo), photo.topLeft(), config);
    pin->show();
    stage.wait(250);
    stage.drag({200, 200}, {708, 150}, 380);
    stage.wait(300);

    const QRect text = drag({"Win", "Shift"}, {54, 350}, {544, 460});
    auto *result = show_text_recognition(desktop.copy(text), text);
    stage.wait_until([&] { return !result->text_edit->isReadOnly(); });
    stage.wait(1200);
    result->close();
    stage.wait(150);

    const QRect code = drag({"Win", "Alt"}, {372, 100}, {528, 282});
    show_barcode_result(desktop.copy(code));
    stage.wait(1800);
    return stage.stop();
}
}

#include "test_fonts.h"
#include "save_dialog_answerer.h"
#include "scripted_translation.h"
#include "ocr/ocr_manager.h"
#include "canvas/items/background_item.h"
#include "canvas/items/arrow_item.h"
#include "canvas/items/drawing_items.h"
#include "canvas/items/mosaic_item.h"
#include "canvas/items/polyline_item.h"
#include "canvas/items/smart_erase_fill.h"
#include "pool_block.h"
#include "canvas/items/spotlight_item.h"
#include "canvas/items/text_item.h"
#include "canvas/items/watermark_item.h"
#include "canvas/scene.h"
#include "canvas/smart_edit_controller.h"
#include "tools/controller.h"
#include "tools/cursor_manager.h"
#include "tools/number.h"
#include "translation/overlay_translation.h"
#include "canvas/overlay_translation_session.h"
#include "translation/setup_prompt.h"
#include "translation/translation_dialog.h"
#include "translation/translation_manager.h"
#include "pin/pin_overlay_translation.h"
#include "translation/translation_panel.h"
#include "ui/translation_sweep.h"
#include "ocr/ocr_line_geometry.h"
#include "pin/ocr_text_layout.h"
#include "pin/pin_border_overlay.h"
#include "pin/pin_canvas.h"
#include "pin/pin_canvas_view.h"
#include "pin/pin_click_through_bar.h"
#include "pin/pin_image_transform.h"
#include "pin/pin_context_menu.h"
#include "pin/pin_hover.h"
#include "pin/pin_manager.h"
#include "pin/pin_ocr_manager.h"
#include "pin/pin_selection.h"
#include "pin/pin_shortcut.h"
#include "pin/pin_text_content.h"
#include "pin/pin_text_selection.h"
#include "pin/pin_toolbar.h"
#include "collage/collage_card.h"
#include "collage/collage_window.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "pin/pin_window.h"
#include "core/clipboard_utils.h"
#include "core/word_boundaries.h"
#include "settings/tool_settings.h"
#include "canvas/undo.h"
#include "ui/toast.h"
#include "ui/toolbar_layout.h"
#include "upload/s3_target.h"
#include "ui/toolbar_layout_dialog.h"
#include "tools/arrow_settings_panel.h"
#include "tools/mosaic_settings_panel.h"
#include "tools/number_settings_panel.h"
#include "tools/paint_settings_panel.h"
#include "tools/shape_settings_panel.h"
#include "tools/text_settings_panel.h"
#include "tools/watermark_input_dialog.h"
#include "tools/watermark_settings_panel.h"
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QThread>
#include <atomic>
#include <memory>
#include <QEnterEvent>
#include <QJsonArray>
#include <QFileDialog>
#include <QImageReader>
#include <QLineEdit>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextList>
#include <QTextTable>
#include <QTimer>
#include <QWheelEvent>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include "mac_test_pasteboard.h"
#endif

using namespace jietuba;
namespace tl = jietuba::toolbar_layout;

namespace {
PinImageTransform transform_state(int rotation, bool flip_h, bool flip_v) {
    PinImageTransform transform;
    for (int turned = 0; turned < rotation; turned += 90) transform.rotate_cw();
    if (flip_h) transform.flip_horizontal();
    if (flip_v) transform.flip_vertical();
    return transform;
}

bool close_to(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

QImage solid(const QSize &size) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(0xFF336699);
    return image;
}

template <typename T>
QList<T *> items_of(QGraphicsScene *scene) {
    QList<T *> found;
    for (auto *item : scene->items())
        if (auto *typed = dynamic_cast<T *>(item)) found << typed;
    return found;
}

// Black with a white top-left pixel, to follow where that corner goes.
QImage marked(int w = 8, int h = 4) {
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(0xFF000000);
    image.setPixel(0, 0, 0xFFFFFFFF);
    return image;
}

void flush_deletes() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }

// Mouse events go to the view's viewport, through the same event filter as real input. A pin
// closed by an earlier event (a double click bound to closing) gets no more.
void send_mouse(PinWindow *pin, QEvent::Type type, const QPoint &local, Qt::MouseButton button, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    if (!pin->view) return;
    auto *viewport = pin->view->viewport();
    QMouseEvent event(type, QPointF(local), QPointF(viewport->mapToGlobal(local)), button, buttons, modifiers);
    QApplication::sendEvent(viewport, &event);
}

void send_mouse_global(PinWindow *pin, QEvent::Type type, const QPoint &global, Qt::MouseButton button, Qt::MouseButtons buttons) {
    auto *viewport = pin->view->viewport();
    QMouseEvent event(type, QPointF(viewport->mapFromGlobal(global)), QPointF(global), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(viewport, &event);
}

// For a pin's child other than the view's viewport, such as the text page or the text's viewport.
void send_mouse_to(QWidget *widget, QEvent::Type type, const QPoint &local, Qt::MouseButton button, Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(local), QPointF(widget->mapToGlobal(local)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

void drag_on(QWidget *widget, const QPoint &start, const QPoint &end) {
    send_mouse_to(widget, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    send_mouse_to(widget, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    send_mouse_to(widget, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
}

void drag(PinWindow *pin, const QPoint &start, const QPoint &end, Qt::MouseButton button = Qt::LeftButton) {
    send_mouse(pin, QEvent::MouseButtonPress, start, button, button);
    send_mouse(pin, QEvent::MouseMove, end, Qt::NoButton, button);
    send_mouse(pin, QEvent::MouseButtonRelease, end, button, Qt::NoButton);
}

// A left press moved to end with the modifiers held.
void drag_with(PinWindow *pin, const QPoint &start, const QPoint &end, Qt::KeyboardModifiers modifiers) {
    send_mouse(pin, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton, modifiers);
    send_mouse(pin, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton, modifiers);
    send_mouse(pin, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton, modifiers);
}

void click(PinWindow *pin, const QPoint &local, Qt::MouseButton button, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    send_mouse(pin, QEvent::MouseButtonPress, local, button, button, modifiers);
    send_mouse(pin, QEvent::MouseButtonRelease, local, button, Qt::NoButton, modifiers);
}

// The order Windows delivers: press, release, double click, release.
void double_click(PinWindow *pin, const QPoint &local, Qt::MouseButton button, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    click(pin, local, button, modifiers);
    send_mouse(pin, QEvent::MouseButtonDblClick, local, button, button, modifiers);
    send_mouse(pin, QEvent::MouseButtonRelease, local, button, Qt::NoButton, modifiers);
}

// Through the window system like a real wheel: synthesized wheel events never reach parents.
void wheel(PinWindow *pin, int delta, Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool horizontal = false, int times = 1) {
    for (int i = 0; i < times; ++i)
        QTest::wheelEvent(pin->windowHandle(), QPointF(pin->rect().center()), horizontal ? QPoint(delta, 0) : QPoint(0, delta), QPoint(), modifiers);
}

// The top-left hint shared by zoom, opacity and lock messages; empty when hidden.
QString hint_text(PinWindow *pin) {
    for (auto *label : pin->findChildren<QLabel *>(Qt::FindDirectChildrenOnly))
        if (label->isVisible()) return label->text();
    return {};
}

void hide_hint(PinWindow *pin) {
    for (auto *label : pin->findChildren<QLabel *>(Qt::FindDirectChildrenOnly)) label->hide();
}

PinClickThroughBar *click_through_bar(PinWindow *pin) { return pin->findChild<PinClickThroughBar *>(); }

#ifdef Q_OS_WIN
LONG_PTR ex_style(QWidget *widget) { return GetWindowLongPtrW(reinterpret_cast<HWND>(widget->winId()), GWL_EXSTYLE); }

#endif

const QString LOCKED_HINT = "Locked, right-click to unlock";

QVector<QPointF> box(double x, double y, double w, double h) { return {QPointF(x, y), QPointF(x + w, y), QPointF(x + w, y + h), QPointF(x, y + h)}; }

OcrResult ocr_result(const QList<OcrLine> &lines, int code = 100) {
    OcrResult result;
    result.code = code;
    result.data = QVector<OcrLine>(lines.begin(), lines.end());
    return result;
}

// Gives a pin recognized text, as a finished recognition would: recognizing turns selection on.
PinTextSelection *give_text(PinWindow *pin, const QList<OcrLine> &lines) {
    pin->ocr_manager()->load_text(OcrTextLayout(ocr_result(lines)));
    pin->ocr_manager()->set_text_selection_enabled(true);
    return pin->text_selection();
}

// An OCR engine of the test's own, so recognition on demand runs where no real engine is installed.
// It answers on the recognition thread.
struct StandInEngine {
    explicit StandInEngine(std::function<OcrResult(const QImage &)> recognize) { set_recognizer_for_test(std::move(recognize)); }
    ~StandInEngine() { set_recognizer_for_test({}); }
};

QDialog *visible_dialog() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *dialog = qobject_cast<QDialog *>(widget); dialog && dialog->isVisible()) return dialog;
    return nullptr;
}

bool sweep_on_screen() {
    for (auto *widget : QApplication::topLevelWidgets())
        if (dynamic_cast<TranslationSweepWindow *>(widget) && widget->isVisible()) return true;
    return false;
}

struct RecordingTranslator : SelectionTranslator {
    QStringList texts;
    void translate_selection(const QString &text) override { texts << text; }
};

// Starts, centres and ends of character spans, flattened, for comparing with expected values.
QVector<double> span_points(const QVector<OcrCharSpan> &spans) {
    QVector<double> points;
    for (const auto &span : spans) points << span.start << span.center << span.end;
    return points;
}

bool all_close(const QVector<double> &got, const QVector<double> &want, double eps = 1e-6) {
    if (got.size() != want.size()) return false;
    for (qsizetype i = 0; i < got.size(); ++i)
        if (std::abs(got[i] - want[i]) > eps) return false;
    return true;
}

QString points_text(const QVector<double> &points) {
    QStringList parts;
    for (const double p : points) parts << QString::number(p, 'g', 6);
    return parts.join(", ");
}

// Ends a single-shot timer the way Qt does: stopped, then timeout.
void expire(QTimer *timer) {
    QVERIFY(timer && timer->isActive());
    timer->stop();
    QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection);
}

QTimer *pin_timer(PinWindow *pin, int interval) {
    for (auto *timer : pin->findChildren<QTimer *>(Qt::FindDirectChildrenOnly))
        if (timer->interval() == interval) return timer;
    return nullptr;
}

bool toolbar_shown(PinWindow *pin) { return pin->toolbar && pin->toolbar->isVisible(); }

// Opens the pin's real context menu with open(), lists it (submenu entries indented,
// separators as "-", switches led by "[x] " or "[ ] "), triggers the entry whose text starts
// with trigger, then closes it.
QStringList run_menu(const std::function<void()> &open, const QString &trigger = {}) {
    QStringList entries;
    // Local timers: a menu that never opens must not leave a callback behind.
    QTimer reader;
    reader.setSingleShot(true);
    QObject::connect(&reader, &QTimer::timeout, [&entries, trigger] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        QAction *chosen = nullptr;
        for (auto *action : menu->actions()) {
            if (action->isSeparator()) {
                entries << "-";
                continue;
            }
            entries << (action->isCheckable() ? (action->isChecked() ? "[x] " : "[ ] ") + action->text() : action->text());
            if (!trigger.isEmpty() && action->text().startsWith(trigger)) chosen = action;
            if (auto *sub = action->menu()) {
                for (auto *item : sub->actions()) {
                    const auto text = item->isSeparator() ? QString("  -") : "  " + item->text();
                    entries << text;
                    if (!trigger.isEmpty() && !item->isSeparator() && text.startsWith(trigger)) chosen = item;
                }
            }
        }
        menu->close();
        if (chosen) chosen->trigger();
    });
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, [] {
        if (auto *popup = QApplication::activePopupWidget()) popup->close();
    });
    reader.start(0);
    guard.start(3000);
    open();
    return entries;
}

QStringList pin_menu(PinWindow *pin, const QString &trigger = {}) {
    auto entries = run_menu([pin] { pin->show_context_menu(pin->mapToGlobal(QPoint(10, 10))); }, trigger);
#ifdef Q_OS_MACOS
    // The hints as this system writes them, spelled back the way the expectations are.
    for (auto &entry : entries) entry.replace("(⇧⌘", "(CTRL+SHIFT+").replace("(⌘", "(CTRL+").replace("(Space)", "(SPACE)").replace("(⎋)", "(ESC)");
#endif
    return entries;
}

void press_key(PinWindow *pin, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) { QTest::keyClick(pin, key, modifiers); }

QString clipboard_text() { return QApplication::clipboard()->text(); }

// The format of the first run of text holding part.
QTextCharFormat format_of(const QTextDocument *document, const QString &part) {
    for (auto block = document->begin(); block.isValid(); block = block.next())
        for (auto it = block.begin(); !it.atEnd(); ++it)
            if (it.fragment().text().contains(part)) return it.fragment().charFormat();
    return {};
}

QString mode_in(const QJsonArray &layout, const QString &key) {
    for (const auto &entry : layout)
        if (entry.toArray()[0].toString() == key) return entry.toArray()[1].toString();
    return {};
}
}

class PinTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    ToolSettingsManager *config_ = nullptr;
    QList<QPointer<PinWindow>> pins_;

    PinWindow *make_pin(const QSize &size = QSize(200, 120), const QPoint &pos = QPoint(100, 100), const QVariantMap &settings = {}) {
        for (auto it = settings.begin(); it != settings.end(); ++it) config_->set_app_setting(it.key(), it.value());
        auto *pin = new PinWindow(solid(size), pos, config_);
        pins_.append(pin);
        return pin;
    }

    // Every pixel says where it is, two of them per coordinate.
    static QImage dense(int width, int height) {
        QImage image(width, height, QImage::Format_RGB32);
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) image.setPixel(x, y, qRgb(x % 256, y % 256, 90));
        image.setDevicePixelRatio(2);
        return image;
    }

    PinWindow *make_pin(const QVariantMap &settings) { return make_pin(QSize(200, 120), QPoint(100, 100), settings); }

    PinWindow *make_text_pin(const QString &text, const QString &html = {}, bool formatted = true) {
        auto *pin = PinManager::instance()->create_text_pin(std::make_unique<PinTextContent>(text, html, formatted), QPoint(100, 100), config_);
        pins_.append(pin);
        return pin;
    }

    static bool same_pixels(const QImage &a, const QImage &b) {
        return a.convertToFormat(QImage::Format_ARGB32_Premultiplied) == b.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }

    bool desktop() const { return QGuiApplication::platformName() == "windows"; }

    // The offscreen platform has no font directory; the font file is loaded once per process,
    // so a repeated run (check.ps1 -Mode Leak) does not add it again. Empty when the system has none.
    static QString yahei_family() {
        static const int id = QFontDatabase::addApplicationFont(system_font_file("msyh.ttc"));
        return id < 0 ? QString() : QFontDatabase::applicationFontFamilies(id).value(0);
    }

    // Where a line's character is shown, for clicking it.
    static QPoint char_point(PinWindow *pin, const OcrLayoutLine &line, int index) {
        return pin->view->mapFromScene(QPointF(line.bounds.left() + line.centers[index], line.bounds.center().y()));
    }

    // The order Windows delivers: a double click, then a press soon after at the same place.
    static void triple_click(PinWindow *pin, const QPoint &local) {
        double_click(pin, local, Qt::LeftButton);
        click(pin, local, Qt::LeftButton);
    }
    static QString arial_family() {
        static const int id = QFontDatabase::addApplicationFont(system_font_file("arial.ttf"));
        return id < 0 ? QString() : QFontDatabase::applicationFontFamilies(id).value(0);
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        // The settings singleton reads a throwaway file, never the registry. It binds once per
        // process, so a repeated run (check.ps1 -Mode Leak) keeps the first file.
        if (!settings_) settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        config_ = get_tool_settings_manager(settings_);
        QCOMPARE(&config_->settings(), settings_);
        // Before any text pin starts a worker thread: adding a font empties only the adding thread's
        // font cache, so a worker that had looked the text's font up keeps the old one while a
        // worker started later finds the new one.
        arial_family();
        yahei_family();
    }

    void init() {
        settings_->clear();
        // Save dialogs create the save folder; keep it out of the user's real one.
        config_->set_screenshot_save_path(dir_.filePath("captures"));
        // Recognition would load an OCR engine 300 ms after every pin.
        config_->set_ocr_enabled(false);
    }

    void cleanup() {
        for (const auto &pin : pins_)
            if (pin) pin->close_window();
        pins_.clear();
        PinManager::instance()->close_all();
        flush_deletes();
    }

    // ---- PinImageTransform: rotation and flip state ----

    void transformImageMovesPixelsAndKeepsDpr() {
        const auto image = marked();
        QCOMPARE(transform_state(0, false, false).transform_image(image).cacheKey(), image.cacheKey());
        auto out = transform_state(90, false, false).transform_image(marked(8, 4));
        QCOMPARE(out.size(), QSize(4, 8));
        QCOMPARE(out.pixel(out.width() - 1, 0), 0xFFFFFFFFu);
        out = transform_state(180, false, false).transform_image(marked(8, 4));
        QCOMPARE(out.size(), QSize(8, 4));
        QCOMPARE(out.pixel(7, 3), 0xFFFFFFFFu);
        out = transform_state(0, true, false).transform_image(marked(8, 4));
        QCOMPARE(out.pixel(out.width() - 1, 0), 0xFFFFFFFFu);
        out = transform_state(0, false, true).transform_image(marked(8, 4));
        QCOMPARE(out.pixel(0, out.height() - 1), 0xFFFFFFFFu);
        // Losing the ratio would save a high-DPI pin at twice its size.
        auto hidpi = marked();
        hidpi.setDevicePixelRatio(2.0);
        QCOMPARE(transform_state(90, false, false).transform_image(hidpi).devicePixelRatio(), 2.0);
    }

    // ---- Window: wheel zoom ----

    void wheelZoomIsClampedBetweenMinSideAndFourTimes() {
        auto *pin = make_pin(QSize(400, 300), QPoint(10, 20));
        wheel(pin, 120, Qt::NoModifier, false, 40);
        QCOMPARE(pin->scale_factor, MAX_SCALE);
        QCOMPARE(pin->size(), QSize(1600, 1200));
        wheel(pin, -120, Qt::NoModifier, false, 60);
        // The shorter side stops at 30 pixels.
        QVERIFY(close_to(pin->scale_factor, 30.0 / 300));
        QCOMPARE(pin->height(), MIN_SIDE);
        QCOMPARE(pin->width(), 40);
        wheel(pin, 120, Qt::NoModifier, false, 9);
        QCOMPARE(pin->scale_factor, 1.0);
        QCOMPARE(pin->size(), QSize(400, 300));

        // The minimum follows the image shape.
        auto *wide = make_pin(QSize(1000, 120), QPoint(10, 20), {{"pin_auto_shrink", false}});
        wheel(wide, -120, Qt::NoModifier, false, 20);
        QCOMPARE(wide->scale_factor, 0.25);
        QCOMPARE(wide->size(), QSize(250, 30));
        // From the minimum, off the notches, the wheel steps onto them and back to 100%.
        wheel(wide, 120);
        QCOMPARE(wide->scale_factor, 0.3);
        wheel(wide, 120, Qt::NoModifier, false, 7);
        QCOMPARE(wide->scale_factor, 1.0);

        // A pin shorter than the minimum zooms back down to its own size, but not below it.
        auto *strip = make_pin(QSize(300, 20), QPoint(10, 20), {{"pin_auto_shrink", false}});
        wheel(strip, 120, Qt::NoModifier, false, 3);
        QVERIFY(strip->scale_factor > 1.0);
        wheel(strip, -120, Qt::NoModifier, false, 10);
        QCOMPARE(strip->scale_factor, 1.0);
        QCOMPARE(strip->size(), QSize(300, 20));
    }

    void fineZoomArrivesHorizontalAndSnapsBackToOneHundred() {
        // Windows delivers Alt+wheel as horizontal scrolling.
        auto *pin = make_pin(QSize(400, 300), QPoint(10, 20));
        wheel(pin, 120, Qt::AltModifier, true, 3);
        QCOMPARE(pin->scale_factor, 1.03);
        QCOMPARE(hint_text(pin), QString("103%"));
        wheel(pin, -120, Qt::AltModifier, true, 3);
        QCOMPARE(pin->scale_factor, 1.0);
        QCOMPARE(pin->size(), QSize(400, 300));

        auto *custom = make_pin(QSize(400, 300), QPoint(10, 20), {{"pin_fine_zoom_step", 5}});
        wheel(custom, -120, Qt::AltModifier, true);
        QCOMPARE(custom->scale_factor, 0.95);
    }

    // ---- Window: dragging and edge resizing ----

    void draggingAnEdgeKeepsTheRatioAndTheOppositeEdge() {
        auto *pin = make_pin();
        const auto start = pin->geometry();
        drag(pin, QPoint(199, 60), QPoint(299, 60));
        QCOMPARE(pin->geometry().topLeft(), start.topLeft());
        QCOMPARE(pin->size(), QSize(300, 180));
        QCOMPARE(pin->scale_factor, 1.5);

        auto *left = make_pin();
        const int right = left->geometry().right();
        drag(left, QPoint(0, 60), QPoint(100, 60));
        QCOMPARE(left->geometry().right(), right);
        QCOMPARE(left->size(), QSize(100, 60));

        // A corner follows the direction that changes more.
        auto *corner = make_pin();
        drag(corner, QPoint(199, 119), QPoint(299, 125));
        QCOMPARE(corner->size(), QSize(300, 180));

        auto *shrink = make_pin();
        const auto pos = shrink->pos();
        drag(shrink, QPoint(199, 60), QPoint(150, 60));
        QCOMPARE(shrink->pos(), pos);
        QVERIFY(shrink->width() < 200);
    }

    // ---- Several pins selected ----

    void draggingASelectedPinMovesTheOthersAlong() {
        auto *first = make_pin(QSize(200, 120), QPoint(100, 100)), *second = make_pin(QSize(80, 60), QPoint(400, 100));
        auto *third = make_pin(QSize(60, 60), QPoint(100, 400)), *other = make_pin(QSize(60, 60), QPoint(400, 400));
        for (auto *pin : {second, first, third}) click(pin, QPoint(30, 30), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(PinSelection::instance().pins(), (QList<PinWindow *>{second, first, third}));
        drag(first, QPoint(100, 60), QPoint(140, 45));
        QCOMPARE(first->pos(), QPoint(140, 85));
        QCOMPARE(second->pos(), QPoint(440, 85));
        QCOMPARE(third->pos(), QPoint(140, 385));
        QCOMPARE(other->pos(), QPoint(400, 400));
        // The selection holds for the next drag, whichever of its pins that takes.
        drag(third, QPoint(30, 30), QPoint(10, 40));
        QCOMPARE(first->pos(), QPoint(120, 95));
        QCOMPARE(second->pos(), QPoint(420, 95));
        // Ctrl+click again takes a pin out.
        click(second, QPoint(30, 30), Qt::LeftButton, Qt::ControlModifier);
        drag(first, QPoint(100, 60), QPoint(110, 60));
        QCOMPARE(first->pos(), QPoint(130, 95));
        QCOMPARE(second->pos(), QPoint(420, 95));
        // So do two quick clicks, the second of which is a double click.
        double_click(second, QPoint(30, 30), Qt::LeftButton, Qt::ControlModifier);
        QCOMPARE(PinSelection::instance().pins(), (QList<PinWindow *>{first, third}));
        QCOMPARE(third->pos(), QPoint(130, 395));
        // With Ctrl held as well, once that no longer drags the content out.
        config_->set_app_setting("mouse_pin_drag_out", "");
        drag_with(first, QPoint(100, 60), QPoint(120, 60), Qt::ControlModifier);
        QCOMPARE(first->pos(), QPoint(150, 95));
        QCOMPARE(third->pos(), QPoint(150, 395));
        QCOMPARE(PinSelection::instance().pins(), (QList<PinWindow *>{first, third}));
    }

    void theMenuOfSeveralSelectedPinsActsOnAllOfThem() {
        auto *first = make_pin(QSize(200, 120), QPoint(100, 100)), *second = make_pin(QSize(200, 120), QPoint(400, 100));
        auto *other = make_pin(QSize(200, 120), QPoint(100, 400));
        PinSelection::instance().toggle(first);
        // One alone keeps the whole menu, but Esc would end the selection now.
        QCOMPARE(pin_menu(first).value(0), QString("Copy (CTRL+C)"));
        QCOMPARE(pin_menu(first).last(), QString("Close"));
        PinSelection::instance().toggle(second);
        QCOMPARE(pin_menu(first), (QStringList{"Add selected to collage (2)", "Close selected pins (2)"}));
        // A right click on another pin is about that one, and the selection stays.
        const auto entries = run_menu([other] { click(other, QPoint(100, 60), Qt::RightButton); });
        QCOMPARE(entries.value(0), ON_MAC ? QString::fromUtf8("Copy (⌘C)") : QString("Copy (CTRL+C)"));
        QCOMPARE(PinSelection::instance().pins().size(), 2);
        // As the menu's Close does for one, it closes a locked pin too.
        second->set_locked(true);
        const QPointer<PinWindow> kept(other);
        pin_menu(first, "Close selected pins");
        QVERIFY(first->is_closed() && second->is_closed());
        QVERIFY(kept && !kept->is_closed());
        QVERIFY(PinSelection::instance().is_empty());
    }

    void escEndsTheSelectionBeforeItClosesAPin() {
        auto *first = make_pin(QSize(200, 120), QPoint(100, 100)), *second = make_pin(QSize(200, 120), QPoint(400, 100));
        PinShortcutController::instance()->reload_bindings();
        for (auto *pin : {second, first}) PinSelection::instance().toggle(pin);
        first->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(first));
        press_key(first, Qt::Key_Escape);
        QVERIFY(PinSelection::instance().is_empty());
        QVERIFY(!first->is_closed() && !second->is_closed());
        press_key(first, Qt::Key_Escape);
        QVERIFY(first->is_closed());
        QVERIFY(!second->is_closed());
    }

    void aPinClosedOnItsOwnLeavesTheSelection() {
        auto *first = make_pin(QSize(200, 120), QPoint(100, 100)), *second = make_pin(QSize(200, 120), QPoint(400, 100));
        for (auto *pin : {first, second}) PinSelection::instance().toggle(pin);
        // Even halfway through a drag.
        const QPoint grab = first->view->viewport()->mapToGlobal(QPoint(100, 60));
        send_mouse_global(first, QEvent::MouseButtonPress, grab, Qt::LeftButton, Qt::LeftButton);
        send_mouse_global(first, QEvent::MouseMove, grab + QPoint(20, 0), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(second->pos(), QPoint(420, 100));
        second->close_window();
        QCOMPARE(PinSelection::instance().pins(), QList<PinWindow *>{first});
        flush_deletes();
        send_mouse_global(first, QEvent::MouseMove, grab + QPoint(50, 0), Qt::NoButton, Qt::LeftButton);
        send_mouse_global(first, QEvent::MouseButtonRelease, grab + QPoint(50, 0), Qt::LeftButton, Qt::NoButton);
        QCOMPARE(first->pos(), QPoint(150, 100));
        QCOMPARE(pin_menu(first).value(0), QString("Copy (CTRL+C)"));
    }

    // ---- Window: lock ----

    void aLockedPinDoesNotMoveOrZoom() {
        auto *pin = make_pin();
        pin->set_locked(true);
        hide_hint(pin);
        const auto start = pin->pos();
        const auto grab = pin->view->viewport()->mapToGlobal(QPoint(100, 60));
        send_mouse_global(pin, QEvent::MouseButtonPress, grab, Qt::LeftButton, Qt::LeftButton);
        // A click (below the drag distance) stays quiet.
        send_mouse_global(pin, QEvent::MouseMove, grab + QPoint(1, 0), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(hint_text(pin), QString());
        QVERIFY(pin->is_dragging());
        // A real drag hints once: the drag ends with the hint.
        send_mouse_global(pin, QEvent::MouseMove, grab + QPoint(150, 130), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(hint_text(pin), LOCKED_HINT);
        QVERIFY(!pin->is_dragging());
        send_mouse_global(pin, QEvent::MouseButtonRelease, grab + QPoint(150, 130), Qt::LeftButton, Qt::NoButton);
        QCOMPARE(pin->pos(), start);

        wheel(pin, 120, Qt::NoModifier, false, 3);
        wheel(pin, 120, Qt::AltModifier, true);
        QCOMPARE(pin->scale_factor, 1.0);
        QCOMPARE(pin->size(), QSize(200, 120));
        // Opacity still works.
        wheel(pin, -120, Qt::ControlModifier);
        QVERIFY(close_to(pin->windowOpacity(), 0.95, 0.005));
    }

    void mouseGesturesRunAndAreBlockedWhenLocked_data() {
        QTest::addColumn<QString>("action");
        QTest::newRow("close") << "close";
        QTest::newRow("reset") << "reset";
        QTest::newRow("thumbnail") << "thumbnail";
    }

    void mouseGesturesRunAndAreBlockedWhenLocked() {
        QFETCH(QString, action);
        if (action != "thumbnail") config_->set_app_setting("mouse_pin_" + action, "middle");
        const auto gesture = [&](PinWindow *pin) {
            if (action == "thumbnail") double_click(pin, QPoint(100, 60), Qt::LeftButton, Qt::ShiftModifier);
            else click(pin, QPoint(100, 60), Qt::MiddleButton);
        };
        QCursor::setPos(0, 0);

        auto *locked = make_pin();
        wheel(locked, 120);
        locked->set_locked(true);
        const auto geometry = locked->geometry();
        gesture(locked);
        QVERIFY(!locked->is_closed());
        QVERIFY(!locked->thumbnail_mode());
        QCOMPARE(locked->geometry(), geometry);
        QCOMPARE(hint_text(locked), LOCKED_HINT);

        auto *pin = make_pin();
        wheel(pin, 120);
        gesture(pin);
        if (action == "close") {
            QVERIFY(pin->is_closed());
        } else if (action == "reset") {
            QCOMPARE(pin->size(), QSize(200, 120));
            QCOMPARE(pin->scale_factor, 1.0);
        } else {
            QVERIFY(pin->thumbnail_mode());
            // The release after the double click is swallowed, not a new click.
            QVERIFY(!pin->is_dragging());
        }
    }

    void closeButtonAndKeysRespectTheLockButTheMenuCloses() {
        auto *pin = make_pin();
        pin->set_locked(true);
        pin->close_button()->click();
        pin->close_unless_locked();
        QVERIFY(!pin->is_closed());
        // The context menu's Close calls this directly.
        pin->close_window();
        QVERIFY(pin->is_closed());

        auto *unlocked = make_pin();
        unlocked->close_button()->click();
        QVERIFY(unlocked->is_closed());

        auto *mouse_allowed = make_pin({{"pin_lock_block_click_close", false}});
        mouse_allowed->set_locked(true);
        mouse_allowed->close_unless_locked("key_close");
        QVERIFY(!mouse_allowed->is_closed());
        mouse_allowed->close_button()->click();
        QVERIFY(mouse_allowed->is_closed());

        config_->set_app_setting("pin_lock_block_click_close", true);
        auto *key_allowed = make_pin({{"pin_lock_block_key_close", false}});
        key_allowed->set_locked(true);
        key_allowed->close_button()->click();
        QVERIFY(!key_allowed->is_closed());
        key_allowed->close_unless_locked("key_close");
        QVERIFY(key_allowed->is_closed());
    }

    // ---- Window: click-through ----

    void closingAPinInClickThroughRemovesTheBar() {
        auto *pin = make_pin();
        pin->set_click_through(true);
        QPointer<PinClickThroughBar> bar = click_through_bar(pin);
        pin->close_window();
        flush_deletes();
        QVERIFY(!bar);
    }

    // The real window style; offscreen windows have no handle to inspect.
    void clickThroughStyleSurvivesStayOnTopToggles() {
#ifndef Q_OS_WIN
        QSKIP("reads Windows window styles and order");
#else
        if (!desktop()) QSKIP("needs -platform windows");
        auto *pin = make_pin();
        QVERIFY(!(ex_style(pin) & WS_EX_TRANSPARENT));
        pin->set_click_through(true);
        QVERIFY(ex_style(pin) & WS_EX_TRANSPARENT);
        // Changing window flags recreates the style; showing applies it again.
        pin->toggle_stay_on_top();
        QVERIFY(!(pin->windowFlags() & Qt::WindowStaysOnTopHint));
        QVERIFY(ex_style(pin) & WS_EX_TRANSPARENT);
        QVERIFY(click_through_bar(pin)->isVisible());
        pin->set_click_through(false);
        QVERIFY(!(ex_style(pin) & WS_EX_TRANSPARENT));
#endif
    }

    // ---- PinManager ----

    // A new pin takes the keys; under a capture that stays open they remain the capture's. Offscreen
    // activates every window it shows, while Windows shows a tool window without activating it.
    void aNewPinTakesKeyboardFocus() {
        if (!desktop()) QSKIP("needs -platform windows");
        auto *manager = PinManager::instance();
        auto *pin = manager->create_pin(solid(QSize(80, 60)), QPoint(10, 20), config_);
        QVERIFY(QTest::qWaitForWindowActive(pin));
        QTRY_COMPARE(pin->border_overlay->border_color, pin->border_color);
        QWidget capture;
        capture.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
        capture.setGeometry(300, 300, 300, 200);
        capture.show();
        capture.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&capture));
        manager->begin_capture(&capture);
        auto *under_capture = manager->create_pin(solid(QSize(80, 60)), QPoint(350, 350), config_);
        QTest::qWait(100);
        manager->end_capture();
        QVERIFY(capture.isActiveWindow());
        QCOMPARE(under_capture->border_overlay->border_color, UNFOCUSED_BORDER_COLOR);
    }

    void hiddenPinsComeBackInTheirOrderAndANewPinShowsThem() {
        auto *manager = PinManager::instance();
        QImage blue(80, 60, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        auto *lower = manager->create_pin(solid(QSize(80, 60)), QPoint(10, 20), config_);
        auto *upper = manager->create_pin(blue, QPoint(40, 40), config_);
        // Whether a stands above b on the real desktop; offscreen windows have no handles to order.
        const auto above = [](QWidget *a, QWidget *b) {
#ifdef Q_OS_WIN
            for (HWND hwnd = GetTopWindow(nullptr); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT)) {
                if (hwnd == reinterpret_cast<HWND>(a->winId())) return true;
                if (hwnd == reinterpret_cast<HWND>(b->winId())) return false;
            }
#else
            Q_UNUSED(a); Q_UNUSED(b);
#endif
            return false;
        };
        lower->raise();
        if (desktop()) QVERIFY(above(lower, upper));
        QSignalSpy changed(manager, &PinManager::all_hidden_changed);
        manager->set_all_hidden(true);
        QVERIFY(manager->all_hidden());
        QVERIFY(!lower->isVisible() && !upper->isVisible());
        manager->set_all_hidden(false);
        QVERIFY(!manager->all_hidden());
        QVERIFY(lower->isVisible() && upper->isVisible());
        if (desktop()) QVERIFY(above(lower, upper));
        // A new pin would stand alone; the others show with it.
        manager->set_all_hidden(true);
        manager->create_pin(solid(QSize(40, 40)), QPoint(300, 20), config_);
        QVERIFY(!manager->all_hidden() && lower->isVisible() && upper->isVisible());
        // So does a repeat of a hidden pin, which shakes.
        manager->set_all_hidden(true);
        QVERIFY(manager->point_out(manager->image_pin_of(blue)));
        QVERIFY(!manager->all_hidden() && lower->isVisible() && upper->shaking());
        QCOMPARE(changed.count(), 6);
        // Nothing left to show once all are closed.
        manager->set_all_hidden(true);
        manager->close_all();
        QVERIFY(!manager->all_hidden());
    }

    void closeAllClosesEveryPinAndAnnouncesOnce() {
        auto *manager = PinManager::instance();
        QSignalSpy all_closed(manager, &PinManager::all_pins_closed);
        manager->close_all();
        QCOMPARE(all_closed.count(), 0);
        QList<QPointer<PinWindow>> created;
        for (int i = 0; i < 3; ++i) created.append(manager->create_pin(solid(QSize(80, 60)), QPoint(10 + 90 * i, 20), config_));
        manager->close_all();
        QVERIFY(!manager->has_pins());
        QCOMPARE(all_closed.count(), 1);
        for (const auto &pin : created) QVERIFY(!pin || pin->is_closed());
        flush_deletes();
        for (const auto &pin : created) QVERIFY(!pin);
    }

    void saveAllNumbersFilesAndCountsFailures() {
        auto *manager = PinManager::instance();
        QCOMPARE(manager->save_all_to_directory(dir_.filePath("none")), std::make_pair(0, 0));
        auto *first = manager->create_pin(solid(QSize(80, 60)), QPoint(10, 20), config_);
        manager->create_pin(solid(QSize(40, 30)), QPoint(200, 20), config_);
        const auto target = dir_.filePath("nested/pins");
        QCOMPARE(manager->save_all_to_directory(target), std::make_pair(2, 0));
        QCOMPARE(QImage(QDir(target).filePath("pins_001.png")).size(), QSize(80, 60));
        QCOMPARE(QImage(QDir(target).filePath("pins_002.png")).size(), QSize(40, 30));

        // Editing pauses around the save and resumes with the same tool.
        QVERIFY(first->canvas->activate_tool("pen"));
        QVERIFY(first->canvas->is_editing());
        const auto custom = dir_.filePath("custom");
        QDir().mkpath(QDir(custom).filePath("shot_002.png"));
        QCOMPARE(manager->save_all_to_directory(custom, "shot"), std::make_pair(1, 1));
        QVERIFY(QFileInfo::exists(QDir(custom).filePath("shot_001.png")));
        QVERIFY(first->canvas->is_editing());
    }

    // The pins keep their band and their order under a capture; one pinned during it goes right below
    // the capture window, still topmost, so nothing has to be put back afterwards.
    void aPinMadeDuringACaptureGoesRightBelowIt() {
#ifndef Q_OS_WIN
        QSKIP("reads Windows window styles and order");
#else
        if (!desktop()) QSKIP("needs -platform windows");
        auto *manager = PinManager::instance();
        auto *lower = manager->create_pin(solid(QSize(80, 60)), QPoint(10, 20), config_);
        auto *upper = manager->create_pin(solid(QSize(80, 60)), QPoint(30, 40), config_);
        auto *plain = manager->create_pin(solid(QSize(80, 60)), QPoint(200, 20), config_);
        plain->toggle_stay_on_top();
        const auto hwnd = [](QWidget *window) { return reinterpret_cast<HWND>(window->winId()); };
        // Higher in the z-order: reached first walking down from the top.
        const auto above = [](HWND upper_window, HWND lower_window) {
            for (HWND window = GetWindow(upper_window, GW_HWNDNEXT); window; window = GetWindow(window, GW_HWNDNEXT))
                if (window == lower_window) return true;
            return false;
        };
        QVERIFY(above(hwnd(upper), hwnd(lower)));
        QWidget capture;
        capture.setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
        capture.setGeometry(300, 300, 300, 200);
        capture.show();
        capture.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&capture));
        manager->begin_capture(&capture);
        QVERIFY(ex_style(lower) & WS_EX_TOPMOST);
        QVERIFY(above(hwnd(&capture), hwnd(upper)));
        auto *late = manager->create_pin(solid(QSize(80, 60)), QPoint(400, 20), config_);
        QVERIFY(ex_style(late) & WS_EX_TOPMOST);
        QCOMPARE(GetWindow(hwnd(&capture), GW_HWNDNEXT), hwnd(late));
        manager->end_capture();
        QVERIFY(above(hwnd(upper), hwnd(lower)));
        QVERIFY(above(hwnd(late), hwnd(upper)));
        QVERIFY(!(ex_style(plain) & WS_EX_TOPMOST));
#endif
    }

    // ---- Hover controls ----

    void autoToolbarFollowsTheHoverSession() {
        auto *pin = make_pin({{"pin_auto_toolbar", true}});
        auto &hover = *pin->hover_controls;
        auto *session = pin_timer(pin, PinHoverControls::TOOLBAR_GRACE_MS);
        QVERIFY(session);
        hover.set_pin_hovered(true);
        QVERIFY(toolbar_shown(pin));
        // Leaving keeps it through the grace period, then hides it.
        hover.set_pin_hovered(false);
        QVERIFY(toolbar_shown(pin));
        expire(session);
        QVERIFY(!toolbar_shown(pin));
        // Moving onto the toolbar keeps it.
        hover.set_pin_hovered(true);
        hover.set_pin_hovered(false);
        hover.set_toolbar_hovered(true);
        QVERIFY(!session->isActive());
        QVERIFY(toolbar_shown(pin));
        hover.set_toolbar_hovered(false);
        expire(session);
        QVERIFY(!toolbar_shown(pin));
    }

    // ---- Context menu ----

    // The menu entry puts what the pin shows into the collage window; the pin stays where it is.
    void addingAPinToTheCollageKeepsThePinOnScreen() {
        if (auto *old = CollageWindow::existing()) delete old;
        auto *pin = make_pin(QSize(60, 40));
        QVERIFY(pin_menu(pin).contains("Add to Collage"));
        pin_menu(pin, "Add to Collage");
        QTRY_VERIFY(CollageWindow::existing());
        auto *collage = CollageWindow::existing();
        const auto &images = collage->document()->state().images;
        QCOMPARE(images.size(), 1);
        QCOMPARE(images[0].pixels.size(), QSize(60, 40));
        QVERIFY(images[0].name.startsWith(i18n_tr("Pin", "CollageEntry")));
        QVERIFY(pin->isVisible());
        // A second pin joins the same window.
        pin_menu(make_pin(QSize(30, 20), QPoint(300, 300)), "Add to Collage");
        QCOMPARE(CollageWindow::existing(), collage);
        QCOMPARE(collage->document()->state().images.size(), 2);
        collage->close();
        if (auto *card = collage->card()) card->trigger(1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void hiddenAnnotationsLeaveTheImageShownAndCopied() {
        auto *pin = make_pin(QSize(60, 40));
        PinShortcutController::instance()->reload_bindings();
        QCursor::setPos(pin->mapToGlobal(QPoint(30, 20)));
        auto *mark = pin->canvas->scene->addRect(QRectF(0, 0, 60, 40), Qt::NoPen, QBrush(Qt::red));
        mark->setZValue(10);
        const auto center_of = [pin] { return pin->get_current_image().pixelColor(30, 20); };
        const auto shown_center = [pin] { return pin->view->grab().toImage().pixelColor(30, 20); };
        QCOMPARE(center_of(), QColor(Qt::red));
        QCOMPARE(shown_center(), QColor(Qt::red));
        // H hides them on the pin and in what it copies; the annotation itself is untouched.
        press_key(pin, Qt::Key_H);
        QVERIFY(pin->annotations_hidden());
        QCOMPARE(hint_text(pin), QString("Annotations hidden"));
        QCOMPARE(center_of(), QColor(0x33, 0x66, 0x99));
        QCOMPARE(shown_center(), QColor(0x33, 0x66, 0x99));
        QVERIFY(mark->isVisible() && mark->scene());
        QVERIFY(pin_menu(pin).contains("[x] Hide annotations (H)"));
        press_key(pin, Qt::Key_H);
        QVERIFY(!pin->annotations_hidden());
        QCOMPARE(center_of(), QColor(Qt::red));
        // Drawing shows them again.
        pin->toggle_annotations_hidden();
        QVERIFY(pin->canvas->activate_tool("pen"));
        QVERIFY(!pin->annotations_hidden());
        QCOMPARE(shown_center(), QColor(Qt::red));
    }

    void exportsAreTheOriginalWhateverTheZoom() {
        QImage checker(120, 100, QImage::Format_RGB32);
        for (int y = 0; y < checker.height(); ++y)
            for (int x = 0; x < checker.width(); ++x) checker.setPixel(x, y, (x + y) % 2 ? 0xFF000000 : 0xFFFFFFFF);
        auto *pin = new PinWindow(checker, QPoint(100, 100), config_);
        pins_.append(pin);
        auto *background = pin->canvas->scene->background;
        const auto exported = [pin] { return pin->get_current_image().convertToFormat(QImage::Format_RGB32); };
        QCOMPARE(exported(), checker);
        // Shrunk, the screen shows a smaller copy; copying and saving still get the original.
        wheel(pin, -120, Qt::NoModifier, false, 5);
        QVERIFY(pin->scale_factor < 1.0);
        const int shown = qRound(pin->width() * pin->devicePixelRatioF());
        QTRY_COMPARE(background->pixmap().width(), shown);
        QCOMPARE(exported(), checker);
        pin->set_annotations_hidden(true);
        QCOMPARE(exported(), checker);
        // What the screen shows is left as it was.
        QCOMPARE(background->pixmap().width(), shown);
    }

    // ---- A picture with two pixels per coordinate ----

    // These also run with a screen of that kind, as pin_dense_screen.
    void aDensePinIsAsLargeAsItWasOnScreenAndKeepsItsPixels() {
        const auto picture = dense(240, 200);
        auto *pin = new PinWindow(picture, QPoint(100, 100), config_);
        pins_.append(pin);
        QCOMPARE(pin->size(), QSize(120, 100));
        QCOMPARE(pin->orig_size(), QSize(120, 100));
        const auto exported = [pin] { return pin->get_current_image().convertToFormat(QImage::Format_RGB32); };
        const auto is_the_picture = [&](const QImage &image) {
            return image.size() == QSize(240, 200) && image.pixel(0, 0) == qRgb(0, 0, 90) && image.pixel(1, 2) == qRgb(1, 2, 90) &&
                   image.pixel(239, 199) == qRgb(239, 199, 90);
        };
        QVERIFY(is_the_picture(exported()));
        QCOMPARE(pin->get_current_image().devicePixelRatio(), 1.0);
        // The screen shows as many pixels as it has there.
        auto *background = pin->canvas->scene->background;
        QTRY_COMPARE(background->pixmap().size(), QSize(120, 100) * pin->devicePixelRatioF());
        QCOMPARE(background->mapRectToScene(background->boundingRect()).toAlignedRect(), QRect(0, 0, 120, 100));
        // An annotation is drawn at the picture's resolution.
        auto *mark = pin->canvas->scene->addRect(QRectF(10, 10, 20, 20), Qt::NoPen, QBrush(Qt::red));
        mark->setZValue(10);
        const auto marked = exported();
        QCOMPARE(marked.size(), QSize(240, 200));
        QCOMPARE(marked.pixelColor(20, 20), QColor(Qt::red));
        QCOMPARE(marked.pixelColor(59, 59), QColor(Qt::red));
        QCOMPARE(marked.pixel(61, 61), qRgb(61, 61, 90));
        QCOMPARE(marked.pixel(18, 18), qRgb(18, 18, 90));
        delete mark;
        wheel(pin, 120, Qt::NoModifier, false, 3);
        QVERIFY(pin->width() > 120);
        QTRY_COMPARE(background->pixmap().size(), pin->size() * pin->devicePixelRatioF());
        QVERIFY(is_the_picture(exported()));
    }

    void recognizedPixelsOfADensePinLieInItsScene() {
        auto *pin = new PinWindow(dense(240, 200), QPoint(100, 100), config_);
        pins_.append(pin);
        const auto to_scene = pin->from_current_image(pin->get_current_image().size());
        QCOMPARE(to_scene.map(QPointF(240, 100)), QPointF(120, 50));

        OverlayPaintedBlock block;
        block.lines = {"translated"};
        block.line_rects = {QRectF(0, 0, 60, 20)};
        block.text_to_image = QTransform::fromTranslate(40, 20);
        block.background_region = QRect(40, 20, 60, 20);
        const OcrTextLayout recognized(OcrResult{});
        const auto lines = translated_text_lines(recognized, {block}, QPoint(10, 10), 2.0);
        QCOMPARE(lines.data.size(), 1);
        QCOMPARE(lines.data.first().box[0], QPointF(25, 15));
        QCOMPARE(lines.data.first().box[2], QPointF(55, 25));
    }

    void aTextPinIsDrawnAgainForExportAndMosaic() {
        arial_family();
        auto *pin = make_text_pin(QString("exported at its own size\n").repeated(4).trimmed());
        auto *content = pin->text_content();
        auto *background = pin->canvas->scene->background;
        // No page is kept: mosaic samples one drawn from the text when asked.
        QVERIFY(content->take_page().isNull());
        QVERIFY(same_pixels(background->image(), content->render(pin->orig_size())));
        wheel(pin, -120, Qt::NoModifier, false, 3);
        QVERIFY(pin->scale_factor < 1.0);
        // Redrawn on a low-priority worker, which a fully loaded runner starves for seconds.
        QTRY_COMPARE_WITH_TIMEOUT(background->pixmap().deviceIndependentSize(), QSizeF(pin->size()), 15000);
        QVERIFY(same_pixels(pin->get_current_image(), content->render(pin->orig_size(), pin->devicePixelRatioF())));
    }

    // Quick save writes into the save folder without asking and names the file beside the cursor; the pin stays. It is
    // Ctrl+Shift+S, a menu entry and a button folded into the toolbar's "..."; Ctrl+S opens the save window. The
    // thumbnail menu stays short, and a save folder that cannot be made is reported.
    void aPinQuickSavesFromItsKeyMenuAndToolbar() {
        const QDir folder(dir_.filePath("captures"));
        const auto saved = [&folder] { return folder.entryList(QDir::Files); };
        const auto close_toasts = [] {
            for (auto *widget : QApplication::topLevelWidgets())
                if (qobject_cast<Toast *>(widget)) widget->close();
        };
        auto *pin = make_pin(QSize(120, 80));
        const QPointer<PinWindow> alive(pin);
        PinShortcutController::instance()->reload_bindings();
        QCursor::setPos(pin->mapToGlobal(QPoint(30, 20)));
        close_toasts();
        press_key(pin, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(saved().size(), 1);
        QCOMPARE(QImageReader(folder.filePath(saved().first())).size(), QSize(120, 80));
        Toast *toast = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *shown = qobject_cast<Toast *>(widget); shown && shown->isVisible()) toast = shown;
        QVERIFY(toast);
        // Offscreen fonts measure wide, so the tail may be elided; what shows must still start naming the file.
        QString shown = toast->label->text();
        shown.remove(QChar(0x2026));
        QVERIFY2(QString("Saved: " + saved().first()).startsWith(shown) && shown.size() > QString("Saved: ").size(), qPrintable(shown));
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(alive && alive->isVisible());
        close_toasts();

        QVERIFY(pin_menu(pin).contains("Quick save (CTRL+SHIFT+S)"));
        pin_menu(pin, "Quick save");
        QCOMPARE(saved().size(), 2);
        close_toasts();

        pin->toggle_toolbar();
        QVERIFY(pin->toolbar && pin->toolbar->quick_save_btn);
        QCOMPARE(toolbar_layout::PIN.default_mode("quick_save"), toolbar_layout::MORE);
        QCOMPARE(toolbar_layout::PIN.order.indexOf("quick_save"), toolbar_layout::PIN.order.indexOf("save") + 1);
        QVERIFY(pin->toolbar->quick_save_btn->parentWidget() != pin->toolbar || pin->toolbar->quick_save_btn->isHidden());
        pin->toolbar->quick_save_btn->click();
        QCOMPARE(saved().size(), 3);
        pin->toggle_toolbar();
        close_toasts();

        QTemporaryDir out;
        {
            SaveDialogAnswerer answer(out.filePath("keyed.png"));
            press_key(pin, Qt::Key_S, Qt::ControlModifier);
            QTRY_VERIFY(answer.answered);
        }
        QTRY_VERIFY(QFileInfo::exists(out.filePath("keyed.png")));
        QCOMPARE(saved().size(), 3);
        QVERIFY(alive && alive->isVisible());

        pin->toggle_thumbnail_mode();
        QVERIFY(!pin_menu(pin).contains("Quick save (CTRL+SHIFT+S)"));
        pin->toggle_thumbnail_mode();

        // A file where the folder should be: nothing can be made below it.
        QFile blocker(dir_.filePath("not-a-folder"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        config_->set_screenshot_save_path(QDir(blocker.fileName()).filePath("sub"));
        QStringList warning;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&poll, &warning] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || !dialog->isVisible()) return;
            poll.stop();
            for (auto *label : dialog->findChildren<QLabel *>()) warning.append(label->text());
            dialog->accept();
        });
        poll.start(20);
        pin->quick_save_image();
        QVERIFY2(warning.contains("Save Failed") && warning.contains("Cannot create the save folder or reserve a file name."), qPrintable(warning.join(" | ")));
        QCOMPARE(saved().size(), 3);
        QVERIFY(alive && alive->isVisible());
    }

    // As the capture's quick save: the image without the annotations goes beside, and only while they show.
    void anAnnotatedPinQuickSaveKeepsTheOriginalBeside() {
        const QDir folder(dir_.filePath("annotated"));
        config_->set_screenshot_save_path(folder.path());
        config_->set_screenshot_save_original_enabled(true);
        const auto saved = [&folder] { return folder.entryList(QDir::Files, QDir::Name); };
        auto *pin = make_pin(QSize(120, 80));
        pin->canvas->scene->addItem(new RectItem(QRectF(10, 10, 60, 40), QPen(Qt::red, 6)));
        pin->quick_save_image();
        QTRY_COMPARE(saved().size(), 2);
        const QString original_name = saved().filter("_original").value(0);
        QVERIFY2(!original_name.isEmpty(), qPrintable(saved().join(", ")));
        const QImage original(folder.filePath(original_name));
        const QImage annotated(folder.filePath(saved().first() == original_name ? saved().last() : saved().first()));
        QCOMPARE(original.size(), QSize(120, 80));
        QCOMPARE(annotated.size(), QSize(120, 80));
        QCOMPARE(original.pixel(10, 30), 0xFF336699u);
        QVERIFY(annotated.pixel(10, 30) != 0xFF336699u);

        pin->set_annotations_hidden(true);
        pin->quick_save_image();
        QCOMPARE(saved().size(), 3);
        QTest::qWait(300);
        QCOMPARE(saved().size(), 3);
        for (auto *widget : QApplication::topLevelWidgets())
            if (qobject_cast<Toast *>(widget)) widget->close();
    }

    void menuEntriesReachTheirHandlers() {
        auto *pin = make_pin(QSize(200, 120), QPoint(100, 100), {{"pin_auto_toolbar", false}});
        pin_menu(pin, "Lock");
        QVERIFY(pin->locked());
        pin_menu(pin, "Lock");
        QVERIFY(!pin->locked());
        pin_menu(pin, "Border");
        QVERIFY(!pin->border_enabled);
        pin_menu(pin, "Always on top");
        QVERIFY(!(pin->windowFlags() & Qt::WindowStaysOnTopHint));
        pin_menu(pin, "Toolbar");
        QVERIFY(toolbar_shown(pin));
        pin_menu(pin, "  Rotate right");
        QCOMPARE(pin->size(), QSize(120, 200));
        pin_menu(pin, "  Rotate left");
        QCOMPARE(pin->size(), QSize(200, 120));
        pin_menu(pin, "  Flip horizontal");
        pin_menu(pin, "  Flip vertical");
        QImage flipped = pin->get_current_image();
        QCOMPARE(flipped.size(), QSize(200, 120));
        pin_menu(pin, "  Reset transform");
        wheel(pin, 120);
        pin_menu(pin, "Reset size");
        QCOMPARE(pin->size(), QSize(200, 120));
        pin_menu(pin, "Mouse click-through");
        QVERIFY(pin->click_through());
        pin->set_click_through(false);
        QCursor::setPos(0, 0);
        pin_menu(pin, "Thumbnail mode");
        QVERIFY(pin->thumbnail_mode());
        pin_menu(pin, "Thumbnail mode");
        QVERIFY(!pin->thumbnail_mode());
        // The menu's Close is explicit and works on a locked pin.
        pin->set_locked(true);
        pin_menu(pin, "Close");
        QVERIFY(pin->is_closed());
    }

    // ---- Keyboard shortcuts: the focused pin, else the pin under the pointer ----

    // The pointer lookup, used by the translation hotkey, finds the pin really under the pointer.
    void thePointerLookupSkipsPinsNotReallyUnderIt() {
        auto *lower = make_pin(QSize(200, 120), QPoint(100, 100));
        auto *upper = make_pin(QSize(200, 120), QPoint(150, 130));
        auto *controller = PinShortcutController::instance();
        QCursor::setPos(500, 500);
        QCOMPARE(controller->find_pin_under_cursor(), nullptr);
        // The newest pin is on top where they overlap.
        QCursor::setPos(200, 180);
        QCOMPARE(controller->find_pin_under_cursor(), upper);
        // Click-through pins take no shortcuts.
        upper->set_click_through(true);
        QCOMPARE(controller->find_pin_under_cursor(), lower);
        press_key(upper, Qt::Key_Escape);
        QVERIFY(!upper->is_closed());
        upper->set_click_through(false);
        // During a capture the pins are covered by it.
        QWidget capture;
        PinManager::instance()->begin_capture(&capture);
        QCOMPARE(controller->find_pin_under_cursor(), nullptr);
        PinManager::instance()->end_capture();
        // Closed pins are dropped.
        upper->close_window();
        QCOMPARE(controller->find_pin_under_cursor(), lower);
        controller->register_pin(lower);
        controller->unregister_pin(upper);
        QCOMPARE(controller->find_pin_under_cursor(), lower);
    }

    // Keys go to the pin they are typed into, as its border shows, wherever the pointer is.
    void keysGoToTheFocusedPinWhereverThePointerIs() {
        auto *focused = make_pin(QSize(200, 120), QPoint(100, 100));
        auto *other = make_pin(QSize(200, 120), QPoint(400, 100));
        auto *controller = PinShortcutController::instance();
        config_->set_inapp_shortcut("inapp_thumbnail", "mousemiddle");
        controller->reload_bindings();
        focused->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(focused));
        QCOMPARE(controller->focused_pin(), focused);
        QCursor::setPos(other->mapToGlobal(QPoint(100, 60)));
        press_key(focused, Qt::Key_L);
        QVERIFY(focused->locked() && !other->locked());
        QCursor::setPos(700, 500);
        press_key(focused, Qt::Key_L);
        QVERIFY(!focused->locked());
        // A mouse binding acts on the pin it is pressed on.
        QCursor::setPos(other->mapToGlobal(QPoint(100, 60)));
        click(other, QPoint(100, 60), Qt::MiddleButton);
        QVERIFY(other->thumbnail_mode() && !focused->thumbnail_mode());
        other->toggle_thumbnail_mode();
        // The pin's toolbar holds its focus; a click-through pin takes no keys.
        focused->toggle_toolbar();
        focused->toolbar->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(focused->toolbar));
        QCOMPARE(controller->focused_pin(), focused);
        focused->set_click_through(true);
        QCOMPARE(controller->focused_pin(), nullptr);
        focused->set_click_through(false);
        // Keys typed into another window leave the pins alone, the one under the pointer too.
        QWidget elsewhere;
        elsewhere.show();
        elsewhere.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&elsewhere));
        QCOMPARE(controller->focused_pin(), nullptr);
        QCursor::setPos(other->mapToGlobal(QPoint(100, 60)));
        QTest::keyClick(&elsewhere, Qt::Key_L);
        QTest::keyClick(&elsewhere, Qt::Key_Escape);
        QVERIFY(!other->locked() && !focused->locked());
        QVERIFY(!other->is_closed() && !focused->is_closed());
    }

    void editModeKeysLeaveTheToolBeforeClosing() {
        auto *pin = make_pin();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        PinShortcutController::instance()->reload_bindings();
        auto *selection = give_text(pin, {{box(10, 10, 100, 20), "hello", 0.9}});
        drag(pin, QPoint(12, 20), QPoint(108, 20));
        QCOMPARE(selection->selected_text(), QString("hello"));
        QVERIFY(pin->canvas->activate_tool("pen"));
        // The text selection is cleared first.
        press_key(pin, Qt::Key_Escape);
        QVERIFY(!selection->has_selection());
        QVERIFY(pin->canvas->is_editing());
        // Then Esc leaves editing, never closing the pin.
        press_key(pin, Qt::Key_Escape);
        QVERIFY(!pin->canvas->is_editing());
        QVERIFY(!pin->is_closed());
        // L while editing may be typed text: no lock.
        QVERIFY(pin->canvas->activate_tool("pen"));
        press_key(pin, Qt::Key_L);
        QVERIFY(!pin->locked());
        press_key(pin, Qt::Key_Escape);
        press_key(pin, Qt::Key_Escape);
        QVERIFY(pin->is_closed());
    }

    // A polyline being placed takes Esc and Enter itself: the first ends it, the next leaves editing,
    // and the pin stays open throughout.
    void escAndEnterEndAPolylineBeforeTheyReachThePin() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("arrow"); });
        config_->update_settings("arrow", {{"draw_mode", "polyline"}});
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        PinShortcutController::instance()->reload_bindings();
        pin->show_toolbar();
        auto *canvas = pin->canvas;
        pin->toolbar->select_tool("arrow");
        const auto place = [&](const QList<QPoint> &nodes) {
            for (const auto &node : nodes) click(pin, node, Qt::LeftButton);
        };
        place({QPoint(40, 40), QPoint(140, 40), QPoint(140, 110)});
        QVERIFY(canvas->tool_controller->is_placing());
        press_key(pin, Qt::Key_Escape);
        QVERIFY(!canvas->tool_controller->is_placing());
        QCOMPARE(items_of<PolylineItem>(canvas->scene).size(), 1);
        QCOMPARE(items_of<PolylineItem>(canvas->scene).first()->points().size(), qsizetype(3));
        QVERIFY(canvas->is_editing());
        QVERIFY(!pin->is_closed());

        place({QPoint(60, 150), QPoint(200, 160)});
        press_key(pin, Qt::Key_Return);
        QVERIFY(!canvas->tool_controller->is_placing());
        QCOMPARE(items_of<PolylineItem>(canvas->scene).size(), 2);
        QVERIFY(canvas->is_editing());
        QVERIFY(!pin->is_closed());
        // Nothing left to end: Esc leaves editing as before.
        press_key(pin, Qt::Key_Escape);
        QVERIFY(!canvas->is_editing());
        QVERIFY(!pin->is_closed());
    }

    // While drawing, undo, redo and the tool keys work as in the capture window. After leaving the tool
    // undo still reaches the annotations, and the tool letters are pin keys again.
    void drawingKeysWorkOnPins() {
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        PinShortcutController::instance()->reload_bindings();
        pin->show_toolbar();
        auto *canvas = pin->canvas;
        const auto rects = [canvas] { return items_of<RectItem>(canvas->scene).size(); };
        pin->toolbar->select_tool("rect");
        drag_on(pin->view->viewport(), QPoint(40, 40), QPoint(140, 110));
        QCOMPARE(rects(), 1);
        press_key(pin, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(rects(), 0);
        press_key(pin, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(rects(), 1);
        press_key(pin, Qt::Key_A);
        QCOMPARE(canvas->tool_controller->current_tool_id(), QString("arrow"));
        QCOMPARE(pin->toolbar->current_tool.value_or(QString()), QString("arrow"));
        // R is the rectangle here, not the thumbnail.
        press_key(pin, Qt::Key_R);
        QCOMPARE(canvas->tool_controller->current_tool_id(), QString("rect"));
        QVERIFY(!pin->thumbnail_mode());
        // S is the cursor tool, which leaves editing.
        press_key(pin, Qt::Key_S);
        QVERIFY(!canvas->is_editing());
        QVERIFY(!pin->toolbar->current_tool);

        press_key(pin, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(rects(), 0);
        press_key(pin, Qt::Key_Y, Qt::ControlModifier);
        QCOMPARE(rects(), 1);
        press_key(pin, Qt::Key_A);
        QVERIFY(!canvas->is_editing());
        // A thumbnail does not show the annotations, so nothing is undone there.
        press_key(pin, Qt::Key_R);
        QVERIFY(pin->thumbnail_mode());
        QCursor::setPos(pin->geometry().center());
        press_key(pin, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(rects(), 1);
    }

    // A modal dialog over the pin (watermark text, toolbar layout) owns the keyboard even with the pointer on the
    // pin: otherwise the first Esc leaves editing and the second closes the pin. The middle button still reaches it.
    void aModalDialogOwnsTheKeyboard() {
        auto *pin = make_pin();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        config_->set_inapp_shortcut("inapp_copy_pin", "mousemiddle");
        PinShortcutController::instance()->reload_bindings();
        QDialog dialog;
        const auto activate = [&dialog](Qt::WindowModality modality) {
            dialog.hide();
            dialog.setWindowModality(modality);
            dialog.show();
            dialog.activateWindow();
            return QTest::qWaitForWindowActive(&dialog);
        };
        QVERIFY(activate(Qt::WindowModal));
        QVERIFY(pin->canvas->activate_tool("pen"));
        press_key(pin, Qt::Key_Escape);
        QVERIFY(pin->canvas->is_editing());
        pin->canvas->deactivate_tool();
        press_key(pin, Qt::Key_Escape);
        QVERIFY(!pin->is_closed());
#ifdef Q_OS_WIN
        QVERIFY(OpenClipboard(nullptr));
        EmptyClipboard();
        CloseClipboard();
#else
        mac_test::clear_pasteboard();
#endif
        click(pin, QPoint(150, 100), Qt::MiddleButton);
        QVERIFY(wait_for_clipboard_writes(10.0));
#ifdef Q_OS_WIN
        QVERIFY(IsClipboardFormatAvailable(CF_DIB));
#else
        QVERIFY(!mac_test::pasteboard_image_size().isEmpty());
#endif
        // A non-modal active window leaves the keys to the pin.
        QVERIFY(activate(Qt::NonModal));
        press_key(pin, Qt::Key_Escape);
        QVERIFY(pin->is_closed());
    }

    // The context menu opens under the pointer, on the pin, without taking activation: Esc belongs to the menu.
    // Closing the pin from inside the menu's loop used to delete the menu as its child while it ran.
    void escapeOnTheContextMenuClosesOnlyTheMenu() {
        auto *pin = make_pin();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        PinShortcutController::instance()->reload_bindings();
        bool menu_seen = false;
        QTimer escape;
        escape.setSingleShot(true);
        QObject::connect(&escape, &QTimer::timeout, [&menu_seen] {
            auto *menu = QApplication::activePopupWidget();
            menu_seen = menu != nullptr;
            if (menu) QTest::keyClick(menu, Qt::Key_Escape);
        });
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard, &QTimer::timeout, [] {
            if (auto *popup = QApplication::activePopupWidget()) popup->close();
        });
        escape.start(0);
        guard.start(3000);
        pin->show_context_menu(pin->mapToGlobal(QPoint(150, 100)));
        QVERIFY(menu_seen);
        QVERIFY(!QApplication::activePopupWidget());
        QVERIFY(!pin->is_closed());
        // Its Close entry still closes the pin.
        pin_menu(pin, "Close");
        QVERIFY(pin->is_closed());
    }

    void copyKeyPrefersTheSelectedText() {
        auto *pin = make_pin();
        QCursor::setPos(pin->mapToGlobal(QPoint(150, 100)));
        PinShortcutController::instance()->reload_bindings();
        // Eleven characters of 10 px from x = 10: dragging from x = 70 passes the centres of "world".
        give_text(pin, {{box(10, 10, 110, 20), "hello world", 0.9}});
        drag(pin, QPoint(70, 20), QPoint(125, 20));
        QApplication::clipboard()->clear();
        press_key(pin, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(clipboard_text(), QString("world"));
        // Editing does not change that.
        QVERIFY(pin->canvas->activate_tool("pen"));
        QApplication::clipboard()->clear();
        press_key(pin, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(clipboard_text(), QString("world"));
    }

    // ---- Recognized text: line geometry and character positions ----

    void linesTakeTheirFrameFromTheCorners() {
        const auto across = line_frame(box(10, 20, 100, 30), false);
        QVERIFY(across.valid());
        QCOMPARE(across.origin, QPointF(10, 20));
        QCOMPARE(across.along, QPointF(1, 0));
        QCOMPARE(across.across, QPointF(0, 1));
        QCOMPARE(across.length, 100.0);
        QCOMPARE(across.thickness, 30.0);
        // Vertical text reads from the top-right corner down.
        const auto down = line_frame(box(10, 20, 30, 100), true);
        QCOMPARE(down.origin, QPointF(40, 20));
        QCOMPARE(down.along, QPointF(0, 1));
        QCOMPARE(down.across, QPointF(-1, 0));
        QCOMPARE(down.length, 100.0);
        QCOMPARE(down.thickness, 30.0);
        QCOMPARE(down.to_source().map(QPointF(50, 15)), QPointF(25, 70));
        // A tilted line: along its top edge, 100 long and 10 thick.
        const auto tilted = line_frame({QPointF(0, 0), QPointF(80, 60), QPointF(74, 68), QPointF(-6, 8)}, false);
        QCOMPARE(tilted.along, QPointF(0.8, 0.6));
        QCOMPARE(tilted.length, 100.0);
        QCOMPARE(tilted.thickness, 10.0);
        // A pixel of lean along a line is the engine's noise: the frame stands upright on the
        // corners' bounding box.
        const auto leaning = line_frame({QPointF(43, 61), QPointF(156, 60), QPointF(155, 81), QPointF(43, 80)}, false);
        QCOMPARE(leaning.origin, QPointF(43, 60));
        QCOMPARE(leaning.along, QPointF(1, 0));
        QCOMPARE(leaning.across, QPointF(0, 1));
        QCOMPARE(leaning.length, 113.0);
        QCOMPARE(leaning.thickness, 21.0);
        // Mirrored, it reads leftwards from the right edge.
        const auto mirrored = line_frame({QPointF(100, 0), QPointF(0, 1), QPointF(0, 21), QPointF(100, 20)}, false);
        QCOMPARE(mirrored.origin, QPointF(100, 0));
        QCOMPARE(mirrored.along, QPointF(-1, 0));
        QCOMPARE(mirrored.across, QPointF(0, 1));
        QCOMPARE(mirrored.length, 100.0);
        // Too few corners, or corners on one line, give no frame.
        QVERIFY(!line_frame({QPointF(0, 0), QPointF(1, 0), QPointF(2, 0)}, false).valid());
        QVERIFY(!line_frame({QPointF(0, 0), QPointF(10, 0), QPointF(20, 0), QPointF(30, 0)}, false).valid());
    }

    void estimatedPositionsWeighWideCharactersDouble() {
        const auto check = [](const QString &text, const QVector<double> &want) {
            const auto got = span_points(estimate_char_spans(text));
            QVERIFY2(all_close(got, want), qPrintable(text + ": " + points_text(got)));
        };
        check("abcd", {0, 0.125, 0.25, 0.25, 0.375, 0.5, 0.5, 0.625, 0.75, 0.75, 0.875, 1});
        check(QString::fromUtf8("中a"), {0, 1.0 / 3, 2.0 / 3, 2.0 / 3, 5.0 / 6, 1});
        check(QString::fromUtf8("，a"), {0, 1.0 / 3, 2.0 / 3, 2.0 / 3, 5.0 / 6, 1});
        // Half-width punctuation next to a wide character is read as the full-width mark.
        check(QString::fromUtf8("中,a"), {0, 0.2, 0.4, 0.4, 0.6, 0.8, 0.8, 0.9, 1});
        check("a,b", {0, 1.0 / 6, 1.0 / 3, 1.0 / 3, 0.5, 2.0 / 3, 2.0 / 3, 5.0 / 6, 1});
        // Characters outside the BMP count once.
        QCOMPARE(estimate_char_spans(QString::fromUtf8("a😀b")).size(), 3);
        QVERIFY(estimate_char_spans("").isEmpty());
    }

    void wordBoxesGiveCharacterPositions() {
        const auto frame = line_frame(box(0, 0, 200, 20), false);
        const auto check = [&](const QString &text, const QVector<OcrWord> &words, const QVector<double> &want_pixels) {
            QVector<double> want;
            for (const double x : want_pixels) want << x / 200;
            const auto got = span_points(spans_from_words(text, frame, words));
            QVERIFY2(all_close(got, want), qPrintable(text + ": " + points_text(got)));
        };
        // Chinese: every character is a word of its own, so each keeps its box, moved a tenth of
        // the 20 px line height along the line, where the engine's ink lies.
        check(QString::fromUtf8("中文"), {{QString::fromUtf8("中"), box(0, 0, 20, 20)}, {QString::fromUtf8("文"), box(25, 0, 20, 20)}}, {2, 12, 22, 27, 37, 47});
        // Read down, the boxes stay where they are.
        const auto column = line_frame(box(0, 0, 20, 200), true);
        const auto down = span_points(spans_from_words(QString::fromUtf8("中文"), column, {{QString::fromUtf8("中"), box(0, 0, 20, 20)}, {QString::fromUtf8("文"), box(0, 25, 20, 20)}}));
        QVERIFY2(all_close(down, {0, 0.05, 0.1, 0.125, 0.175, 0.225}), qPrintable(points_text(down)));
        // Words as wide as their letter counts read as a fixed-width face: the letters split
        // evenly, and the space fills the gap between the words.
        const QVector<OcrWord> latin{{"ab", box(0, 0, 40, 20)}, {"cd", box(60, 0, 40, 20)}};
        check("ab cd", latin, {0, 10, 20, 20, 30, 40, 40, 50, 60, 60, 70, 80, 80, 90, 100});
        check("ill mom", {{"ill", box(0, 0, 30, 20)}, {"mom", box(40, 0, 30, 20)}},
              {0, 5, 10, 10, 15, 20, 20, 25, 30, 30, 35, 40, 40, 45, 50, 50, 55, 60, 60, 65, 70});
        // Extents that follow a proportional face split by its widths: at 10 px a half em, "ill"
        // (0.46 each) is 13.8 px and "mom" (1.69, 1.14, 1.69) 45.2 px.
        check("ill mom", {{"ill", box(0, 0, 13.8, 20)}, {"mom", box(30, 0, 45.2, 20)}},
              {0, 2.3, 4.6, 4.6, 6.9, 9.2, 9.2, 11.5, 13.8, 13.8, 21.9, 30, 30, 38.45, 46.9, 46.9, 52.6, 58.3, 58.3, 66.75, 75.2});
        // A half-width comma after a Chinese character takes a full width (2 against 1.10 per digit).
        check(QString::fromUtf8("中,12"), {{QString::fromUtf8("中"), box(0, 0, 20, 20)}, {",12", box(20, 0, 42, 20)}}, {2, 12, 22, 22, 32, 42, 42, 47.5, 53, 53, 58.5, 64});
        // Spaces before the first word and after the last reach the line's ends.
        check(" 12 ", {{"12", box(50, 0, 40, 20)}}, {0, 25, 50, 50, 60, 70, 70, 80, 90, 90, 145, 200});
        // Words out of step with the text give nothing, so the line falls back to estimates.
        QVERIFY(spans_from_words("abc", frame, {{"abd", box(0, 0, 30, 20)}}).isEmpty());
        QVERIFY(spans_from_words("ab x", frame, latin).isEmpty());
        QVERIFY(spans_from_words("ab cd e", frame, latin).isEmpty());
        QVERIFY(spans_from_words("ab cd", OcrLineFrame(), latin).isEmpty());
    }

    void wordsTellWhichWayALineReads() {
        QVERIFY(words_run_vertically(box(0, 0, 20, 200), {{QString::fromUtf8("一"), box(0, 0, 20, 20)}, {QString::fromUtf8("二"), box(0, 30, 20, 20)}}));
        QVERIFY(!words_run_vertically(box(0, 0, 200, 20), {{"ab", box(0, 0, 40, 20)}, {"cd", box(60, 0, 40, 20)}}));
        // With one word the line's shape decides.
        QVERIFY(words_run_vertically(box(0, 0, 20, 100), {{"x", box(0, 0, 20, 20)}}));
        QVERIFY(!words_run_vertically(box(0, 0, 100, 20), {{"x", box(0, 0, 20, 20)}}));
    }

    // ---- Recognized text: layout and selection ----

    void aLayoutKeepsLinesWithTextAndCorners() {
        const OcrTextLayout layout(ocr_result({{box(0, 0, 50, 10), "hello", 0.9}, {box(0, 20, 60, 10), "world", 0.8}}));
        QCOMPARE(layout.lines().size(), size_t(2));
        QCOMPARE(layout.lines()[1].text, QString("world"));
        QCOMPARE(layout.bounds(), QRectF(0, 0, 60, 30));
        for (const auto &result : {OcrResult{}, ocr_result({{box(0, 0, 1, 1), "x", 1}}, 101), ocr_result({}), ocr_result({{box(0, 0, 10, 10), "", 0.9}, {{}, "ok", 0.9}})})
            QVERIFY(OcrTextLayout(result).empty());
        // Degenerate corners fall back to their bounding box.
        const OcrTextLayout squashed(ocr_result({{{QPointF(5, 5), QPointF(5, 5), QPointF(25, 5), QPointF(25, 15)}, "ok", 1}}));
        QCOMPARE(squashed.lines().size(), size_t(1));
        QCOMPARE(squashed.lines()[0].bounds, QRectF(5, 5, 20, 10));
        // The engine's positions are used when there is one per character; otherwise they are estimated.
        OcrLine given{box(0, 0, 100, 20), "abc", 1};
        given.chars = {{0, 0.1f, 0.2f}, {0.2f, 0.5f, 0.6f}, {0.6f, 0.9f, 1}};
        OcrLine short_of_one{box(0, 30, 100, 20), "abcd", 1};
        short_of_one.chars = given.chars;
        const OcrTextLayout mixed(ocr_result({given, short_of_one}));
        QVERIFY(!mixed.lines()[0].estimated);
        QVERIFY(all_close(QVector<double>(mixed.lines()[0].centers.begin(), mixed.lines()[0].centers.end()), {10, 50, 90}, 1e-4));
        QVERIFY(mixed.lines()[1].estimated);
        QCOMPARE(mixed.lines()[1].centers.size(), size_t(4));
    }

    void dragsAcrossLinesKeepShortLinesAndStayInTheirColumn() {
        // A paragraph whose middle line is short, and a second column beside it.
        OcrTextLayout layout(ocr_result({
            {box(10, 10, 100, 20), "abcdefghij", 1},
            {box(10, 40, 30, 20), "klm", 1},
            {box(10, 70, 100, 20), "nopqrstuvw", 1},
            {box(300, 10, 100, 20), "ABCDEFGHIJ", 1},
            {box(300, 40, 100, 20), "KLMNOPQRST", 1},
        }));
        layout.select_between(QPointF(62, 20), QPointF(52, 80));
        QCOMPARE(layout.selected_text(), QString("fghij\nklm\nnopq"));
        layout.select_between(QPointF(306, 20), QPointF(344, 50));
        QCOMPARE(layout.selected_text(), QString("BCDEFGHIJ\nKLMN"));
        // Lines side by side on one row join with a space.
        OcrTextLayout row(ocr_result({{box(0, 0, 50, 20), "hello", 1}, {box(60, 0, 50, 20), "world", 1}}));
        row.select_between(QPointF(1, 10), QPointF(109, 10));
        QCOMPARE(row.selected_text(), QString("hello world"));
        // Cells of a table row between the two ends are taken whole.
        OcrTextLayout cells(ocr_result({{box(0, 0, 30, 20), "abc", 1}, {box(100, 0, 20, 20), "60", 1}, {box(200, 0, 20, 20), "72", 1},
                                        {box(300, 0, 20, 20), "90", 1}, {box(100, 40, 20, 20), "45", 1}}));
        cells.select_between(QPointF(1, 10), QPointF(319, 10));
        QCOMPARE(cells.selected_text(), QString("abc 60 72 90"));
        // A cell box tilted by a pixel, as the engine gives them, still lies on a long drag along its row.
        OcrTextLayout tilted(ocr_result({{{QPointF(71, 248), QPointF(137, 247), QPointF(137, 271), QPointF(71, 270)}, "abc", 1},
                                         {{QPointF(241, 248), QPointF(268, 248), QPointF(267, 268), QPointF(241, 268)}, "60", 1},
                                         {{QPointF(389, 246), QPointF(420, 247), QPointF(419, 270), QPointF(388, 269)}, "72", 1},
                                         {{QPointF(540, 247), QPointF(568, 247), QPointF(568, 269), QPointF(539, 268)}, "90", 1},
                                         {{QPointF(390, 294), QPointF(419, 295), QPointF(418, 317), QPointF(389, 317)}, "50", 1}}));
        tilted.select_between(QPointF(80, 260), QPointF(568, 260));
        QCOMPARE(tilted.selected_text(), QString("abc 60 72 90"));
        // The cells holding the ends are taken towards the other end, whichever way the drag runs
        // and whichever way their boxes lean.
        OcrTextLayout rows(ocr_result({{{QPointF(82, 151), QPointF(127, 152), QPointF(126, 175), QPointF(81, 175)}, "ab", 1},
                                       {{QPointF(236, 152), QPointF(274, 152), QPointF(273, 172), QPointF(237, 172)}, "120", 1},
                                       {{QPointF(387, 151), QPointF(424, 152), QPointF(424, 173), QPointF(387, 173)}, "135", 1},
                                       {{QPointF(537, 152), QPointF(574, 152), QPointF(573, 172), QPointF(537, 172)}, "150", 1},
                                       {{QPointF(82, 297), QPointF(125, 296), QPointF(124, 319), QPointF(81, 318)}, "cd", 1},
                                       {{QPointF(241, 296), QPointF(267, 296), QPointF(266, 316), QPointF(241, 316)}, "45", 1},
                                       {{QPointF(390, 294), QPointF(419, 295), QPointF(418, 317), QPointF(389, 317)}, "50", 1},
                                       {{QPointF(539, 295), QPointF(569, 296), QPointF(568, 317), QPointF(539, 317)}, "66", 1}}));
        rows.select_between(QPointF(574, 163), QPointF(82, 163));
        QCOMPARE(rows.selected_text(), QString("ab 120 135 150"));
        rows.select_between(QPointF(83, 307), QPointF(568, 307));
        QCOMPARE(rows.selected_text(), QString("cd 45 50 66"));
        // A drag down from a cell does not reach the cell before it in the row.
        tilted.select_between(QPointF(390, 258), QPointF(400, 306));
        QVERIFY(tilted.selected_text().startsWith("72"));
        QVERIFY(!tilted.selected_text().contains("60"));
    }

    void rotatedAndVerticalLinesSelectAlongTheirOwnDirection() {
        // A line tilted by 30 degrees, 100 long and 20 thick, and a vertical one reading down.
        const QPointF along(std::cos(M_PI / 6), std::sin(M_PI / 6)), across(-along.y(), along.x());
        const QPointF origin(100, 100);
        const QVector<QPointF> tilted{origin, origin + 100 * along, origin + 100 * along + 20 * across, origin + 20 * across};
        OcrLine vertical{box(300, 0, 20, 100), QString::fromUtf8("一二三四五"), 1};
        vertical.vertical = true;
        OcrTextLayout layout(ocr_result({{tilted, "abcdefghij", 1}, vertical}));
        const auto at = [&](int line, double x, double y) { return layout.lines()[line].frame.to_source().map(QPointF(x, y)); };
        QCOMPARE(layout.line_at(at(0, 50, 10)), std::optional<int>(0));
        QVERIFY(!layout.line_at(at(0, 50, 40)));
        layout.select_between(at(0, 22, 10), at(0, 58, 10));
        QCOMPARE(layout.selected_text(), QString("cdef"));
        // Five characters of 20 px from the top: the drag from y = 25 to 75 passes three centres.
        layout.select_between(QPointF(310, 25), QPointF(310, 75));
        QCOMPARE(layout.selected_text(), QString::fromUtf8("二三四"));
    }

    void textJoinsByLineInReadingOrder() {
        OcrTextLayout stacked(ocr_result({{box(0, 0, 50, 20), "hello", 1}, {box(0, 60, 50, 20), "world", 1}}));
        stacked.select_between(QPointF(1, 10), QPointF(49, 70));
        QCOMPARE(stacked.selected_text(), QString("hello\nworld"));
        stacked.select_all();
        QCOMPARE(stacked.selected_text(), QString("hello\nworld"));
        // All text keeps reading order: same-line blocks with spaces.
        const OcrTextLayout blocks(ocr_result({{box(0, 0, 30, 20), "one", 1}, {box(40, 2, 30, 20), "two", 1}, {box(0, 60, 50, 20), "three", 1}}));
        QCOMPARE(blocks.all_text("\n"), QString("one two\nthree"));
        QCOMPARE(blocks.all_text(" | "), QString("one two | three"));
        QCOMPARE(OcrTextLayout(ocr_result({{box(0, 0, 30, 20), "single", 1}})).all_text(), QString("single"));
        QCOMPARE(OcrTextLayout().all_text(), QString());
        // Recognized on a pin turned a quarter: the lines stand side by side in the image and
        // still join by how they were read.
        const QTransform quarter(0, 1, -1, 0, 80, 0);
        OcrTextLayout turned(ocr_result({{box(0, 0, 30, 20), "one", 1}, {box(40, 2, 30, 20), "two", 1}, {box(0, 60, 50, 20), "three", 1}}), quarter);
        QCOMPARE(turned.all_text("\n"), QString("one two\nthree"));
        turned.select_all();
        QCOMPARE(turned.selected_text(), QString("one two\nthree"));
    }

    void aDoubleClickSelectsAWordAndATripleClickItsLine() {
        auto *pin = make_pin(QSize(400, 140));
        const QString chinese = QString::fromUtf8("今天天气很好，我们去公园散步。"), mixed = QString::fromUtf8("用Qt的QTextEdit测试abc中文");
        auto *selection = give_text(pin, {{box(10, 10, 300, 20), chinese, 0.9}, {box(10, 50, 300, 20), "Hello world, it's fine", 0.9}, {box(10, 90, 300, 20), mixed, 0.9}});
        const auto &lines = selection->layout().lines();
        const auto double_click_on = [&](int line, int index) {
            double_click(pin, char_point(pin, lines[line], index), Qt::LeftButton);
            return selection->selected_text();
        };
        QCOMPARE(double_click_on(0, chinese.indexOf(QString::fromUtf8("园"))), QString::fromUtf8("公园"));
        QVERIFY(selection->copy_selected_text());
        QCOMPARE(clipboard_text(), QString::fromUtf8("公园"));
        QCOMPARE(double_click_on(0, 0), QString::fromUtf8("今天"));
        QCOMPARE(double_click_on(1, 7), QString("world"));
        QCOMPARE(double_click_on(1, 13), QString("it's"));
        QCOMPARE(double_click_on(2, mixed.indexOf("Edit")), QString("QTextEdit"));
        QCOMPARE(double_click_on(2, mixed.indexOf(QString::fromUtf8("试"))), QString::fromUtf8("测试"));
        // Recognized text has no paragraphs: a third click takes the line.
        triple_click(pin, char_point(pin, lines[2], 1));
        QCOMPARE(selection->selected_text(), mixed);
        QVERIFY(selection->copy_selected_text());
        QCOMPARE(clipboard_text(), mixed);
        // Only a press soon after the double click is a third one.
        double_click(pin, char_point(pin, lines[1], 1), Qt::LeftButton);
        QTest::qWait(QApplication::doubleClickInterval() + 50);
        click(pin, char_point(pin, lines[1], 1), Qt::LeftButton);
        QVERIFY(!selection->has_selection());
    }

    // ---- Pin as text ----

    static QList<PinWindow *> text_pins() {
        QList<PinWindow *> pins;
        for (auto *pin : PinManager::instance()->get_all_pins())
            if (pin->text_only()) pins.append(pin);
        return pins;
    }

    // A pin closed while its text is still drawn: what the callback holds goes on the UI thread.
    void textDrawnForAClosedPinIsReleasedOnTheUiThread() {
        struct Held {
            std::atomic<int> &elsewhere;
            QThread *home = QThread::currentThread();
            ~Held() { if (QThread::currentThread() != home) ++elsewhere; }
        };
        std::atomic<int> elsewhere{0};
        for (int i = 0; i < 200; ++i) {
            auto context = std::make_unique<QObject>();
            std::weak_ptr<Held> watched;
            {
                const auto held = std::make_shared<Held>(elsewhere);
                watched = held;
                PinTextContent::build_async("text", {}, false, context.get(), [held](std::unique_ptr<PinTextContent>) {}, false);
            }
            context.reset();
            QElapsedTimer waited;
            waited.start();
            while (!watched.expired() && waited.elapsed() < 5000) QCoreApplication::processEvents();
            QVERIFY(watched.expired());
        }
        QCOMPARE(elsewhere.load(), 0);
    }

    void pinAsTextRecognizesFirstWhenThePinHasNoText() {
        StandInEngine engine([](const QImage &) { return ocr_result({{box(10, 10, 100, 20), "hello pin", 0.9}}); });
        auto *pin = make_pin();
        pin->pin_as_text();
        QCOMPARE(hint_text(pin), QString("Recognizing..."));
        QTRY_COMPARE_WITH_TIMEOUT(text_pins().size(), 1, 10000);
        QCOMPARE(text_pins().front()->text_content()->text(), QString("hello pin"));
    }

    void pinAsTextSaysSoWhenThereIsNoText() {
        StandInEngine engine([](const QImage &) { return ocr_result({}); });
        auto *pin = make_pin();
        pin->pin_as_text();
        QTRY_COMPARE_WITH_TIMEOUT(hint_text(pin), QString("No text was recognized"), 10000);
        QVERIFY(text_pins().isEmpty());
        // Nothing found is no result: asked again, it reads the image again.
        pin->pin_as_text();
        QCOMPARE(hint_text(pin), QString("Recognizing..."));
        QTRY_COMPARE_WITH_TIMEOUT(hint_text(pin), QString("No text was recognized"), 10000);
        QVERIFY(text_pins().isEmpty());
    }

    // ---- Text pins ----

    void aTextPinSelectsItsCharactersWhereTheyAreDrawn() {
        arial_family();
        auto *pin = make_text_pin("hello world");
        const auto &layout = pin->text_selection()->layout();
        QCOMPARE(layout.lines().size(), size_t(1));
        // Each character starts after the advance of those before it, inside the page and document margins.
        const auto &line = layout.lines()[0];
        const QFontMetricsF metrics(pin->text_content()->document()->defaultFont());
        const QString text = "hello world";
        for (int index = 0; index < text.size(); ++index) {
            const double expected = 16 + 4 + metrics.horizontalAdvance(text.left(index));
            QVERIFY2(std::abs(line.bounds.left() + line.starts[index] - expected) < 0.5, qPrintable(QString::number(index)));
        }
        // Dragging over "world" copies it.
        const double world_start = line.bounds.left() + line.starts[6], world_end = line.bounds.left() + line.ends[10];
        const double y = line.bounds.center().y();
        drag(pin, pin->view->mapFromScene(QPointF(world_start + 1, y)), pin->view->mapFromScene(QPointF(world_end + 2, y)));
        QCOMPARE(pin->text_selection()->selected_text(), QString("world"));
        pin->copy_to_clipboard();
        QCOMPARE(clipboard_text(), QString("world"));
    }

    void aWrappedParagraphCopiesAsTheTextRuns() {
        arial_family();
        const QString paragraph = QString("word ").repeated(300).trimmed();
        auto *pin = make_text_pin(paragraph + "\n\nnext");
        auto *selection = pin->text_selection();
        const auto &lines = selection->layout().lines();
        QVERIFY(lines.size() > 3);
        // Lines broken by wrapping join with nothing between them; a blank line stays.
        QCOMPARE(selection->layout().all_text(), paragraph + "\n\nnext");
        const auto first = lines[0].bounds, second = lines[1].bounds;
        drag(pin, pin->view->mapFromScene(QPointF(first.left() + 1, first.center().y())), pin->view->mapFromScene(second.center()));
        const QString selected = selection->selected_text();
        QVERIFY(selected.size() > lines[0].text.size());
        QVERIFY(!selected.contains('\n'));
        QVERIFY(paragraph.startsWith(selected));
    }

    void aRichTextPinKeepsItsFormattingReadableOnTheWhitePage() {
        arial_family();
        const QString html =
            "<body style=\"background-color:#0d1117\">"
            "<p>plain <b>bold</b> <code>code()</code></p>"
            "<ul><li>item</li></ul>"
            "<p><span style=\"color:#e6edf3;background-color:#161b22\">dark</span> <span style=\"color:#c00000\">red</span> "
            "<span style=\"background-color:#fff59d\">marked</span> <span style=\"color:#fff59d;background-color:#fff59d\">hidden</span></p>"
            "<p>before<img src=\"https://example.com/a.png\" width=\"40\" height=\"40\">after</p>"
            "<table><tr><td style=\"background-color:#000000;color:#ffffff\">cell</td><td>next</td></tr></table></body>";
        const QString text = "plain bold code()\nitem\ndark red marked hidden\nbeforeafter\ncell\tnext";
        auto *pin = make_text_pin(text, html);
        auto *content = pin->text_content();
        QVERIFY(content->formatted());
        const auto *document = content->document();
        // Structure and styles stay.
        QCOMPARE(format_of(document, "bold").fontWeight(), int(QFont::Bold));
        QVERIFY(format_of(document, "code()").font().families().contains(ON_MAC ? "Menlo" : "Consolas"));
        QVERIFY(document->find("item").block().textList());
        QVERIFY(document->find("cell").currentTable());
        // Colors that read on white stay.
        QCOMPARE(format_of(document, "red").foreground().color(), QColor("#c00000"));
        QCOMPARE(format_of(document, "marked").background().color(), QColor("#fff59d"));
        // A dark page's colors go, leaving the page's own text and background.
        for (const char *part : {"dark", "cell"}) {
            QVERIFY2(!format_of(document, part).hasProperty(QTextFormat::ForegroundBrush), part);
            QVERIFY2(!format_of(document, part).hasProperty(QTextFormat::BackgroundBrush), part);
        }
        QVERIFY(!document->rootFrame()->frameFormat().hasProperty(QTextFormat::BackgroundBrush));
        const auto cell = document->find("cell");
        QVERIFY(!cell.currentTable()->cellAt(cell).format().hasProperty(QTextFormat::BackgroundBrush));
        // Text the color of its kept background turns dark on it.
        QVERIFY(!format_of(document, "hidden").hasProperty(QTextFormat::ForegroundBrush));
        QVERIFY(format_of(document, "hidden").hasProperty(QTextFormat::BackgroundBrush));
        // The picture, which the pin cannot load, is gone.
        QVERIFY(document->toPlainText().contains("beforeafter"));
        QVERIFY(!document->toPlainText().contains(QChar::ObjectReplacementCharacter));
        // Cells of a row join with a tab.
        QVERIFY(pin->text_selection()->layout().all_text().endsWith("cell\tnext"));
        // Copied, it carries the formatting along with the text it came with.
        pin->copy_to_clipboard();
        const auto *mime = QApplication::clipboard()->mimeData();
        QVERIFY(mime->hasHtml());
        QCOMPARE(mime->text(), text);
        QVERIFY(mime->html().contains("<b>bold</b>") || mime->html().contains("font-weight:700;\">bold"));
        pin->copy_plain_text();
        QVERIFY(!QApplication::clipboard()->mimeData()->hasHtml());
        QCOMPARE(clipboard_text(), text);

        // Formatting that leaves no text of its own shows the plain text, copied plain.
        auto *picture = make_text_pin("alt text", "<img src=\"a.png\">");
        QVERIFY(!picture->text_content()->formatted() && !picture->text_content()->has_formatting());
        QCOMPARE(picture->text_content()->document()->toPlainText(), QString("alt text"));
        picture->copy_to_clipboard();
        QVERIFY(!QApplication::clipboard()->mimeData()->hasHtml());
        QCOMPARE(clipboard_text(), QString("alt text"));
        QVERIFY(!pin_menu(picture).join('\n').contains("Keep text formatting"));
    }

    void formattingSwitchedAgainWhileLayingOutEndsAsLastAsked() {
        arial_family();
        const QString html = "<h1>Title</h1><p>body</p>";
        auto *pin = make_text_pin("Title\nbody", html);
        const auto *first = pin->text_content();
        pin->toggle_text_formatting();
        pin->toggle_text_formatting();
        QVERIFY(pin->text_formatted());
        // The plain layout comes back unwanted, and the formatted one is laid out again.
        QTRY_VERIFY(pin->text_content() != first);
        QVERIFY(pin->text_content()->formatted());
        QCOMPARE(pin->orig_size(), PinTextContent("Title\nbody", html, true).size());
        // What is still on its way for a closed pin is dropped.
        pin->toggle_text_formatting();
        wheel(pin, 120);
        pin->refresh_background_for_scale();
        pin->close_window();
        QTest::qWait(300);
        flush_deletes();
    }

    void theRecognizedImageMapsBackThroughRotationAndFlips() {
        // A white block at the top-left corner and a red one on the right, centred at (2, 2) and (70, 20).
        QImage image(80, 40, QImage::Format_RGB32);
        image.fill(Qt::black);
        QPainter painter(&image);
        painter.fillRect(0, 0, 4, 4, Qt::white);
        painter.fillRect(68, 18, 4, 4, Qt::red);
        painter.end();
        auto *pin = new PinWindow(image, QPoint(100, 100), config_);
        pins_.append(pin);
        // Pixel-centre average of the pixels matching a colour.
        const auto centre_of = [](const QImage &shown, const std::function<bool(QRgb)> &matches) {
            QPointF sum;
            int count = 0;
            for (int y = 0; y < shown.height(); ++y)
                for (int x = 0; x < shown.width(); ++x)
                    if (matches(shown.pixel(x, y))) {
                        sum += QPointF(x + 0.5, y + 0.5);
                        ++count;
                    }
            return count ? sum / count : QPointF(-1, -1);
        };
        const auto white = [](QRgb c) { return qRed(c) > 200 && qGreen(c) > 200 && qBlue(c) > 200; };
        const auto red = [](QRgb c) { return qRed(c) > 200 && qGreen(c) < 80 && qBlue(c) < 80; };
        for (int rotation = 0; rotation < 360; rotation += 90) {
            for (const bool flip : {false, true}) {
                pin->reset_image_transform();
                for (int turned = 0; turned < rotation; turned += 90) pin->rotate_image_cw();
                if (flip) pin->flip_image_horizontal();
                const auto shown = pin->get_current_image();
                const auto to_image = pin->from_current_image(shown.size());
                const auto corner = to_image.map(centre_of(shown, white)), right = to_image.map(centre_of(shown, red));
                const auto state = QString("rotation %1 flip %2: corner (%3, %4) right (%5, %6)").arg(rotation).arg(flip)
                    .arg(corner.x()).arg(corner.y()).arg(right.x()).arg(right.y());
                QVERIFY2(QLineF(corner, QPointF(2, 2)).length() < 1 && QLineF(right, QPointF(70, 20)).length() < 1, qPrintable(state));
            }
        }
    }

    void draggingOverTextSelectsAcrossLines() {
        auto *pin = make_pin(QSize(200, 120), QPoint(100, 100));
        auto *selection = give_text(pin, {{box(10, 10, 100, 20), "abcdefghij", 0.9}, {box(10, 50, 100, 20), "klmnopqrst", 0.9}});
        auto *viewport = pin->view->viewport();
        QCursor::setPos(0, 0);
        send_mouse(pin, QEvent::MouseMove, QPoint(30, 20), Qt::NoButton, Qt::NoButton);
        QCOMPARE(viewport->cursor().shape(), Qt::IBeamCursor);
        send_mouse(pin, QEvent::MouseButtonPress, QPoint(30, 20), Qt::LeftButton, Qt::LeftButton);
        QVERIFY(!pin->view->window_dragging);
        send_mouse(pin, QEvent::MouseMove, QPoint(60, 60), Qt::NoButton, Qt::LeftButton);
        send_mouse(pin, QEvent::MouseButtonRelease, QPoint(60, 60), Qt::LeftButton, Qt::NoButton);
        QCOMPARE(selection->selected_text(), QString("cdefghij\nklmno"));
        QVERIFY(!pin->is_dragging());
        // Dragging backwards selects the same span.
        drag(pin, QPoint(60, 60), QPoint(30, 20));
        QCOMPARE(selection->selected_text(), QString("cdefghij\nklmno"));
        // Ctrl+A on the view selects everything; other keys pass.
        QTest::keyClick(pin->view, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(selection->selected_text(), QString("abcdefghij\nklmnopqrst"));
        QKeyEvent other(QEvent::KeyPress, Qt::Key_B, Qt::NoModifier, "b");
        QVERIFY(!selection->key_press(&other));
        // Off the text the arrow comes back, and a press there clears the selection and drags the window.
        send_mouse(pin, QEvent::MouseMove, QPoint(180, 100), Qt::NoButton, Qt::NoButton);
        QCOMPARE(viewport->cursor().shape(), Qt::ArrowCursor);
        send_mouse(pin, QEvent::MouseButtonPress, QPoint(180, 100), Qt::LeftButton, Qt::LeftButton);
        QVERIFY(!selection->has_selection());
        QVERIFY(pin->view->window_dragging);
        send_mouse(pin, QEvent::MouseButtonRelease, QPoint(180, 100), Qt::LeftButton, Qt::NoButton);
        QVERIFY(!pin->view->window_dragging);
        // Drawing turns selection off and clears it; leaving the tool turns it back on.
        QTest::keyClick(pin->view, Qt::Key_A, Qt::ControlModifier);
        pin->ocr_manager()->set_drawing_mode(true);
        QVERIFY(!selection->is_active() && !selection->has_selection());
        pin->ocr_manager()->set_drawing_mode(false);
        QVERIFY(selection->is_active());
    }

    // Selection lives in image pixels: dragging over the text where it is shown selects the same
    // characters however the pin is zoomed, turned or flipped, and a selection survives those.
    void theSelectionFollowsZoomRotationAndFlips() {
        auto *pin = make_pin(QSize(200, 120), QPoint(100, 100));
        auto *selection = give_text(pin, {{box(10, 10, 100, 20), "abcdefghij", 0.9}});
        const auto drag_shown = [pin](const QPointF &from, const QPointF &to) { drag(pin, pin->view->mapFromScene(from), pin->view->mapFromScene(to)); };
        // Centres at 15, 25, ... 105: the drag passes those of c, d, e and f.
        const auto check = [&](const char *label) {
            drag_shown(QPointF(32, 20), QPointF(68, 20));
            QVERIFY2(selection->selected_text() == "cdef", qPrintable(QString("%1: %2").arg(label, selection->selected_text())));
        };
        check("plain");
        pin->rotate_image_cw();
        QCOMPARE(selection->selected_text(), QString("cdef"));
        check("turned");
        pin->flip_image_horizontal();
        check("turned and flipped");
        wheel(pin, 120, Qt::NoModifier, false, 3);
        QVERIFY(pin->scale_factor > 1.2);
        check("zoomed");
        pin->reset_image_transform();
        check("reset");
    }

    // The highlight is drawn where the text is shown, and never goes into the pin's image.
    void theHighlightIsShownButNotExported() {
        auto *pin = make_pin(QSize(200, 120), QPoint(100, 100));
        auto *selection = give_text(pin, {{box(10, 10, 100, 20), "abcdefghij", 0.9}});
        const auto shown = [pin](const QPointF &image_point) {
            const auto image = pin->view->viewport()->grab().toImage();
            return image.pixelColor(pin->view->mapFromScene(image_point) * image.devicePixelRatio());
        };
        const auto plain = shown(QPointF(35, 20));
        drag(pin, pin->view->mapFromScene(QPointF(22, 20)), pin->view->mapFromScene(QPointF(58, 20)));
        QVERIFY(selection->has_selection());
        QVERIFY(shown(QPointF(35, 20)) != plain);
        QCOMPARE(shown(QPointF(95, 20)), plain);
        const auto image = pin->get_current_image();
        QCOMPARE(image.pixelColor(QPointF(35, 20).toPoint() * image.devicePixelRatio()), solid(QSize(1, 1)).pixelColor(0, 0));
        // Turned, it is still over the same characters.
        pin->rotate_image_cw();
        QVERIFY(shown(QPointF(35, 20)) != plain);
        QCOMPARE(shown(QPointF(95, 20)), plain);
    }

    // ---- Recognition on demand ----

    void closingThePinDropsQueuedCallbacks() {
        if (!is_ocr_available()) QSKIP("no OCR engine on this machine");
        auto *pin = make_pin();
        bool called = false;
        QVERIFY(pin->ocr_manager()->recognize_then([&](bool, const QString &) { called = true; }));
        // A second request joins the running recognition.
        QVERIFY(pin->ocr_manager()->recognize_then([&](bool, const QString &) { called = true; }));
        QPointer<PinOcrThread> thread = pin->ocr_manager()->ocr_thread.data();
        pin->close_window();
        if (thread) QTRY_VERIFY_WITH_TIMEOUT(!thread || thread->isFinished(), 30000);
        QTest::qWait(50);
        QVERIFY(!called);
    }

    // A pin keeps its picture beside the pixmap it shows, in one copy whatever format the picture came in,
    // as a long screenshot comes in RGB888 and a capture in premultiplied ARGB; a picture with
    // transparency keeps its own copy, which premultiplying would change.
    void aPinHoldsItsPictureOnce() {
        QImage picture(64, 48, QImage::Format_RGB32);
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) picture.setPixel(x, y, qRgb(x * 4, y * 5, 90));
        const auto pinned = [this](const QImage &image) {
            auto *pin = new PinWindow(image, QPoint(100, 100), config_);
            pins_.append(pin);
            return pin;
        };
        const auto held_once = [](PinWindow *pin) { return pin->base_pixmap().toImage().constBits() == pin->canvas->scene->background->image().constBits(); };
        for (const auto format : {QImage::Format_RGB32, QImage::Format_RGB888, QImage::Format_ARGB32_Premultiplied}) {
            auto *pin = pinned(picture.convertToFormat(format));
            QVERIFY2(held_once(pin), qPrintable(QString::number(format)));
            QCOMPARE(pin->canvas->scene->background->image().convertToFormat(QImage::Format_RGB32), picture);
        }
        QImage clear(16, 16, QImage::Format_ARGB32);
        clear.fill(qRgba(200, 100, 50, 3));
        auto *pin = pinned(clear);
        QVERIFY(!held_once(pin));
        QCOMPARE(pin->canvas->scene->background->image(), clear);
    }

    // With nothing drawn on it a pin hands recognition its picture itself, shared and turned as shown;
    // a drawing goes into what is recognized, unless the drawings are hidden.
    void recognitionSharesThePictureUnlessSomethingIsDrawnOnIt() {
        QImage picture(240, 160, QImage::Format_RGB32);
        for (int y = 0; y < picture.height(); ++y)
            for (int x = 0; x < picture.width(); ++x) picture.setPixel(x, y, qRgb(x, y, (x + y) & 0xFF));
        auto *pin = new PinWindow(picture, QPoint(100, 100), config_);
        pins_.append(pin);
        const auto pixels = [](const QImage &image) { return image.convertToFormat(QImage::Format_RGB32); };
        const auto shared = [pin](const QImage &image) { return image.constBits() == pin->canvas->scene->background->image().constBits(); };

        auto recognized = pin->recognition_image();
        QVERIFY(shared(recognized));
        QCOMPARE(pixels(recognized), pixels(pin->get_current_image()));

        pin->rotate_image_cw();
        recognized = pin->recognition_image();
        QCOMPARE(recognized.size(), QSize(160, 240));
        QCOMPARE(pixels(recognized), pixels(pin->get_current_image()));
        pin->rotate_image_ccw();

        auto *drawing = pin->canvas->scene->addRect(QRectF(10, 10, 50, 30), QPen(Qt::red), QBrush(Qt::red));
        recognized = pin->recognition_image();
        QVERIFY(!shared(recognized));
        QCOMPARE(recognized.pixelColor(20, 20), QColor(Qt::red));
        QCOMPARE(pixels(recognized), pixels(pin->get_current_image()));
        pin->set_annotations_hidden(true);
        QVERIFY(shared(pin->recognition_image()));
        pin->set_annotations_hidden(false);
        delete drawing;
    }

    // A recognition still running when its pin closes ends on its own, and its thread is deleted then.
    void aRecognitionLeftByAClosedPinIsDeletedWhenItEnds() {
        std::atomic_bool entered = false, hold = true;
        StandInEngine engine([&entered, &hold](const QImage &) {
            entered = true;
            while (hold) QThread::msleep(5);
            return ocr_result({{box(10, 10, 100, 20), "hello pin", 0.9}});
        });
        const auto release = qScopeGuard([&hold] { hold = false; });
        auto *pin = make_pin();
        QVERIFY(pin->ocr_manager()->recognize_then([](bool, const QString &) {}));
        QTRY_VERIFY(entered.load());
        const QPointer<PinOcrThread> thread = pin->ocr_manager()->ocr_thread.data();
        QVERIFY(thread);
        pin->close_window();
        QVERIFY(thread && thread->isRunning());
        hold = false;
        QTRY_VERIFY(thread.isNull());
    }

    // A recognition that finds no text, or fails, tells the waiting callbacks so and leaves the pin without a result.
    void aStandInRecognitionWithoutTextOrWithAFailureAnswersNo() {
        for (const bool fail : {false, true}) {
            StandInEngine engine([fail](const QImage &) -> OcrResult {
                if (fail) throw std::runtime_error("engine lost");
                return ocr_result({});
            });
            auto *pin = make_pin();
            bool answered = false, succeeded = true;
            QString text;
            QVERIFY(pin->ocr_manager()->recognize_then([&](bool success, const QString &result) {
                answered = true;
                succeeded = success;
                text = result;
            }));
            QTRY_VERIFY_WITH_TIMEOUT(answered, 10000);
            QVERIFY2(!succeeded, fail ? "failed run" : "empty run");
            QCOMPARE(text, QString("No text was recognized"));
            QTRY_VERIFY(!pin->ocr_manager()->is_running());
            QVERIFY(!pin->ocr_has_result());
        }
    }

    // Copying all text recognizes first and then copies; with a result it copies at once. Translating
    // with a result sends that text to the translation window without recognizing again.
    void copyingAndTranslatingUseTheStandInResult() {
        config_->set_translation_provider("deepl");
        std::atomic_int runs = 0;
        StandInEngine engine([&runs](const QImage &) {
            ++runs;
            return ocr_result({{box(10, 10, 100, 20), "hello pin", 0.9}});
        });
        auto *pin = make_pin();
        pin->show();
        QApplication::clipboard()->clear();
        pin->copy_all_text();
        QTRY_COMPARE_WITH_TIMEOUT(clipboard_text(), QString("hello pin"), 10000);
        QCOMPARE(hint_text(pin), QString("Text copied"));
        QTRY_VERIFY(!pin->ocr_manager()->is_running());
        QApplication::clipboard()->clear();
        pin->copy_all_text();
        QCOMPARE(clipboard_text(), QString("hello pin"));
        QCOMPARE(runs.load(), 1);
        const auto dialog = [] {
            TranslationDialog *found = nullptr;
            for (auto *widget : QApplication::topLevelWidgets())
                if (auto *typed = qobject_cast<TranslationDialog *>(widget); typed && typed->isVisible()) found = typed;
            return found;
        };
        pin_menu(pin, "Translate");
        QVERIFY(dialog());
        QTRY_VERIFY_WITH_TIMEOUT(dialog()->source_edit->toPlainText().contains("hello pin"), 10000);
        QCOMPARE(runs.load(), 1);
        TranslationManager::cleanup();
        // Translating a pin before it has any result recognizes it first.
        auto *second = make_pin();
        second->show();
        pin_menu(second, "Translate");
        QVERIFY(dialog());
        QTRY_VERIFY_WITH_TIMEOUT(dialog()->source_edit->toPlainText().contains("hello pin"), 10000);
        QVERIFY(second->ocr_has_result());
        QCOMPARE(runs.load(), 2);
        TranslationManager::cleanup();
    }

    // The hotkey of smart translation hands a pin's selected text over directly; without a selection it
    // is left to the normal copy probe.
    void theTranslationHotkeyTakesAPinsSelectedText() {
        auto *pin = make_pin();
        pin->show();
        pin->move(100, 100);
        auto *selection = give_text(pin, {{box(10, 10, 150, 20), "selectable", 1}});
        QVERIFY(selection);
        PinNormalShortcutHandler handler(PinShortcutController::instance());
        RecordingTranslator translator;
        const std::function<void()> hotkey = SelectionTranslationHotkey{&translator, [] {}};
        QCursor::setPos(pin->mapToGlobal(QPoint(50, 40)));
        QVERIFY(!handler.handle_hotkey(0, hotkey));
        QVERIFY(translator.texts.isEmpty());
        QKeyEvent select_all(QEvent::KeyPress, Qt::Key_A, Qt::ControlModifier);
        QVERIFY(selection->key_press(&select_all));
        QVERIFY(handler.handle_hotkey(0, hotkey));
        QCOMPARE(translator.texts, QStringList({"selectable"}));
        // Another callback is none of its business.
        QVERIFY(!handler.handle_hotkey(0, [] {}));
    }

    // ---- Pin toolbar: its own layout and "..." ----

    // Adjusting from a pin edits only the pin layout, and the toolbar stays up while the dialog is open.
    void adjustingThePinToolbarEditsThePinLayout() {
        // Closing the dialog rechecks the real pointer, which must not be over the pin.
        QCursor::setPos(0, 0);
        auto *pin = make_pin({{"pin_auto_toolbar", true}});
        auto &hover = *pin->hover_controls;
        auto *session = pin_timer(pin, PinHoverControls::TOOLBAR_GRACE_MS);
        hover.set_pin_hovered(true);
        auto *toolbar = pin->toolbar;
        toolbar->more_btn->click();
        QStringList listed;
        bool kept_up = false;
        QTimer poll;
        poll.setInterval(10);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<ToolbarLayoutDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            poll.stop();
            // The pointer has left the pin for the dialog.
            hover.set_pin_hovered(false);
            kept_up = !session->isActive();
            for (auto *row : dialog->findChild<ReorderableRowList *>()->rows()) {
                auto *layout_row = static_cast<ToolbarLayoutRow *>(row);
                listed << layout_row->key;
                if (layout_row->key == "pen") layout_row->set_mode(tl::HIDE);
            }
            dialog->accept();
        });
        poll.start();
        toolbar->more_popup()->adjust_btn->click();
        QVERIFY(kept_up);
        // Closing the dialog ends the open-menu state, so the hover session can end again.
        QVERIFY(session->isActive());
        auto order = tl::PIN.order;
        listed.sort();
        order.sort();
        QCOMPARE(listed, order);
        QCOMPARE(mode_in(tl::load_layout(*config_, tl::PIN), "pen"), tl::HIDE);
        QCOMPARE(mode_in(tl::load_layout(*config_), "pen"), tl::SHOW);
        QVERIFY(toolbar->pen_btn->isHidden());
    }

    // The watermark text dialog leaves the pin usable, so the pin can be closed while it is open,
    // taking its toolbar along. Confirming the text afterwards then has nothing to change.
    void aPinClosedUnderTheWatermarkTextDialogTakesNothingDown() {
        config_->set_screenshot_watermark_text("");
        const QPointer<PinWindow> pin(make_pin(QSize(200, 150)));
        pin->toggle_toolbar();
        const QPointer<PinToolbar> toolbar(pin->toolbar);
        bool asked = false, gone_before_ok = false;
        QElapsedTimer waited;
        QTimer poll;
        poll.setInterval(10);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<WatermarkInputDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (!asked) {
                asked = true;
                dialog->edit->setPlainText("LATE");
                // As the tray's "close all pins" and the pin's own menu do.
                pin->close_window();
                waited.start();
                return;
            }
            gone_before_ok = toolbar.isNull();
            if (!gone_before_ok && waited.elapsed() < 5000) return;
            poll.stop();
            dialog->accept();
        });
        poll.start();
        toolbar->more_btn->click();
        toolbar->watermark_btn->click();
        QVERIFY(asked);
        QVERIFY(gone_before_ok);
        QVERIFY(!pin || pin->is_closed());
    }

    // The panels and the "..." popup are top-level windows without a parent and do not go with the toolbar;
    // closing the pin deletes each of them.
    void closingThePinDeletesTheToolbarSideWindows() {
        config_->set_screenshot_watermark_text("PIN");
        auto *pin = make_pin();
        pin->toggle_toolbar();
        auto *toolbar = pin->toolbar;
        toolbar->more_btn->click();
        // Panels other than the common ones are built on first use.
        for (const char *tool : {"arrow", "text", "mosaic", "watermark"}) QVERIFY(toolbar->ensure_panel_for_tool(tool));
        QApplication::processEvents();
        QList<QPointer<QWidget>> windows;
        for (QWidget *window : std::initializer_list<QWidget *>{
                 toolbar->paint_panel, toolbar->shape_panel, toolbar->arrow_panel, toolbar->number_panel,
                 toolbar->text_panel, toolbar->mosaic_panel, toolbar->watermark_panel, toolbar->more_popup()})
            windows.append(window);
        for (const auto &window : windows) QVERIFY(window && !window->parent());
        pin->close_window();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (const auto &window : windows) QVERIFY(!window);
    }

    // ---- PinCanvas: inherited annotations and editing through the toolbar ----

    // Every annotation kind of the capture comes along, moved by the selection offset, as undoable steps.
    void pinsInheritEveryKindOfAnnotation() {
        QImage background(400, 300, QImage::Format_RGB32);
        background.fill(Qt::white);
        CanvasScene capture(background, QRectF(0, 0, 400, 300), true);
        QList<QGraphicsItem *> items;
        const auto add = [&capture, &items](QGraphicsItem *item) {
            capture.addItem(item);
            items << item;
        };
        add(new EllipseItem(QRectF(60, 60, 80, 40), QPen(Qt::red, 3)));
        auto *arrow = new ArrowItem(QPointF(60, 150), QPointF(200, 180), QPen(Qt::blue, 4), "double");
        arrow->set_control_point(QPointF(130, 120));
        arrow->set_bend_point(1, QPointF(170, 190));
        add(arrow);
        add(new PolylineItem({{70, 20}, {120, 40}, {110, 90}, {170, 100}}, QPen(Qt::darkMagenta, 6), "hollow"));
        auto *text = new TextItem("note", QPointF(70, 200), QFont("Arial", 14), Qt::darkGreen);
        text->setTextWidth(120);
        text->set_outline(true, Qt::white, QVariant(2.0));
        text->set_shadow(true, QColor(0, 0, 0, 90));
        text->has_background = true;
        text->background_color = Qt::yellow;
        add(text);
        add(new NumberItem(3, QPointF(250, 80), 14, Qt::red));
        auto *marker = new RectItem(QRectF(220, 150, 90, 30), QPen(Qt::yellow, 2));
        marker->is_highlighter = true;
        marker->is_highlighter_rect = true;
        add(marker);
        add(new SpotlightItem(QRectF(260, 200, 60, 50), 8));
        add(new WatermarkItem("jietuba", WatermarkStyle{}));
        QPainterPath smear(QPointF(100, 100));
        smear.lineTo(160, 120);
        add(new MosaicItem(smear, 20, 8, background.scaled(50, 38), QRectF(0, 0, 400, 300)));
        add(new QGraphicsLineItem(0, 0, 10, 10));

        auto *pin = make_pin(QSize(300, 200));
        auto *canvas = pin->canvas;
        const int before = canvas->undo_stack->count();
        canvas->initialize_from_items(items, QPoint(50, 50), 4);
        const auto ellipses = items_of<EllipseItem>(canvas->scene);
        QCOMPARE(ellipses.size(), 1);
        QCOMPARE(ellipses.first()->mapRectToScene(ellipses.first()->rect()), QRectF(10, 10, 80, 40));
        const auto arrows = items_of<ArrowItem>(canvas->scene);
        QCOMPARE(arrows.size(), 1);
        QCOMPARE(arrows.first()->arrow_style(), QString("double"));
        QVERIFY(arrows.first()->is_curved());
        QVERIFY(arrows.first()->has_bend_points());
        QCOMPARE(arrows.first()->bend_points(), arrow->bend_points());
        // The polyline keeps its points and, like the rest, moves with the selection; colour, width and style stay.
        const auto polylines = items_of<PolylineItem>(canvas->scene);
        QCOMPARE(polylines.size(), 1);
        QCOMPARE(polylines.first()->points(), (QList<QPointF>{{70, 20}, {120, 40}, {110, 90}, {170, 100}}));
        QCOMPARE(polylines.first()->pos(), QPointF(-50, -50));
        QCOMPARE(polylines.first()->color.rgb(), QColor(Qt::darkMagenta).rgb());
        QCOMPARE(polylines.first()->base_width, 6.0);
        QCOMPARE(polylines.first()->arrow_style(), QString("hollow"));
        const auto texts = items_of<TextItem>(canvas->scene);
        QCOMPARE(texts.size(), 1);
        QCOMPARE(texts.first()->toPlainText(), QString("note"));
        QCOMPARE(texts.first()->pos(), QPointF(20, 150));
        QCOMPARE(texts.first()->textWidth(), 120.0);
        QVERIFY(texts.first()->has_background);
        QVERIFY(std::get<0>(texts.first()->outline_state()));
        QCOMPARE(items_of<NumberItem>(canvas->scene).first()->number, 3);
        bool highlighter = false;
        for (auto *rect : items_of<RectItem>(canvas->scene)) highlighter |= rect->is_highlighter_rect;
        QVERIFY(highlighter);
        QCOMPARE(items_of<SpotlightItem>(canvas->scene).size(), 1);
        QCOMPARE(items_of<WatermarkItem>(canvas->scene).size(), 1);
        QCOMPARE(items_of<MosaicItem>(canvas->scene).size(), 1);
        // The unsupported line is skipped; the counter continues after the capture's numbers.
        QCOMPARE(items_of<QGraphicsLineItem>(canvas->scene).size(), 0);
        QCOMPARE(NumberTool::get_next_number(canvas->scene), 4);
        QVERIFY(canvas->undo_stack->count() >= before + 8);
        // The pinned image shows them.
        QVERIFY(canvas->get_current_image().convertToFormat(QImage::Format_RGB32) != solid(QSize(300, 200)).convertToFormat(QImage::Format_RGB32));
        while (canvas->undo_stack->canUndo()) canvas->undo_stack->undo();
        QCOMPARE(items_of<EllipseItem>(canvas->scene).size(), 0);
        canvas->initialize_from_items({}, QPoint());
    }

    // The pin shows the capture's smart erase at once instead of rebuilding it. Moved in the pin, it
    // rebuilds from the pin's own image, one patch pixel per image pixel.
    void pinsKeepTheCapturesSmartErase() {
        const QColor grey(128, 128, 128);
        QImage background(400, 300, QImage::Format_RGB32);
        background.fill(grey);
        {
            QPainter painter(&background);
            painter.fillRect(QRect(160, 110, 30, 20), Qt::red);
            painter.fillRect(QRect(240, 180, 20, 20), Qt::red);
        }
        CanvasScene capture(background, QRectF(0, 0, 400, 300), true);
        QPainterPath box;
        box.addRect(QRectF(150, 100, 50, 40));
        auto *item = new MosaicItem(box, 20, 8, background.scaled(50, 38), QRectF(0, 0, 400, 300), true, MosaicKind::SmartErase);
        capture.addItem(item);
        QTRY_VERIFY(item->smart_erase_fill()->ready());
        const int runs = smart_erase_runs();
        const QRect crop(100, 80, 200, 150);
        auto *pin = new PinWindow(background.copy(crop), QPoint(100, 100), config_, {item}, crop.topLeft());
        pins_.append(pin);
        auto *copy = items_of<MosaicItem>(pin->canvas->scene).first();
        const auto shown_at = [pin](const QPointF &scene_pos) {
            return pin->view->viewport()->grab().toImage().pixelColor(pin->view->mapFromScene(scene_pos));
        };
        // No event loop has run, and nothing was computed again.
        QVERIFY(copy->smart_erase_fill()->ready());
        QCOMPARE(smart_erase_runs(), runs);
        QCOMPARE(copy->smart_erase_fill()->patch()->scene_rect, item->smart_erase_fill()->patch()->scene_rect.translated(-100, -80));
        QCOMPARE(shown_at(QPointF(75, 40)), grey);
        // Zooming the pin scales the view, not the item.
        wheel(pin, 120, Qt::NoModifier, false, 2);
        QVERIFY(pin->scale_factor > 1.0);
        QVERIFY(copy->smart_erase_fill()->ready());

        copy->setPos(copy->pos() + QPointF(80, 70));
        QVERIFY(!copy->smart_erase_fill()->ready());
        QTRY_VERIFY(copy->smart_erase_fill()->ready());
        const auto &patch = copy->smart_erase_fill()->patch();
        QVERIFY(patch);
        QCOMPARE(patch->image.size(), patch->scene_rect.size().toSize());
        QCOMPARE(shown_at(QPointF(150, 110)), grey);
        QCOMPARE(shown_at(QPointF(75, 40)), QColor(Qt::red));
    }

    // Pinned while the capture still rebuilds, the copy shares that rebuild instead of starting its own, and
    // gets its pixels even when the capture is closed before it ends.
    void aPinSharesTheCapturesRunningSmartErase() {
        const QColor grey(128, 128, 128);
        QImage background(400, 300, QImage::Format_RGB32);
        background.fill(grey);
        {
            QPainter painter(&background);
            painter.fillRect(QRect(160, 110, 30, 20), Qt::red);
        }
        auto capture = std::make_unique<CanvasScene>(background, QRectF(0, 0, 400, 300), true);
        QPainterPath box;
        box.addRect(QRectF(150, 100, 50, 40));
        auto *item = new MosaicItem(box, 20, 8, background.scaled(50, 38), QRectF(0, 0, 400, 300), true, MosaicKind::SmartErase);
        capture->addItem(item);
        const int runs = smart_erase_runs();
        const QRect crop(100, 80, 200, 150);
        MosaicItem *copy = nullptr;
        {
            PoolBlock block;
            QVERIFY(item->smart_erase_in_progress());
            auto *pin = new PinWindow(background.copy(crop).convertToFormat(QImage::Format_ARGB32_Premultiplied), QPoint(100, 100), config_, {item},
                                      crop.topLeft());
            pins_.append(pin);
            copy = items_of<MosaicItem>(pin->canvas->scene).first();
            QVERIFY(copy->smart_erase_fill()->running());
            capture.reset();
        }
        QTRY_VERIFY(copy->smart_erase_fill()->ready());
        QCOMPARE(smart_erase_runs(), runs + 1);
        const auto &patch = copy->smart_erase_fill()->patch();
        QVERIFY(patch);
        QCOMPARE(patch->scene_rect.topLeft(), QPointF(49, 19));
        QCOMPARE(patch->image.pixelColor(35, 25), grey);
    }

    // The pin undoes in the order the capture added its annotations, not by stacking order.
    void pinsUndoInTheOrderTheCaptureAdded() {
        QImage background(200, 200, QImage::Format_RGB32);
        background.fill(Qt::white);
        CanvasScene capture(background, QRectF(0, 0, 200, 200), true);
        auto *first = new RectItem(QRectF(10, 120, 40, 30), QPen(Qt::red, 3));
        auto *text = new TextItem("note", QPointF(20, 20), QFont("Arial", 16), Qt::black);
        auto *rect = new RectItem(QRectF(60, 60, 40, 30), QPen(Qt::red, 3));
        QVERIFY(text->zValue() > rect->zValue());
        capture.undo_stack->push(new AddItemCommand(&capture, ItemReference(first)));
        capture.undo_stack->push(new AddItemCommand(&capture, ItemReference(text)));
        capture.undo_stack->push(new AddItemCommand(&capture, ItemReference(rect)));
        // Restoring a removed item puts it back on top, but not later in the order.
        capture.undo_stack->push(new RemoveItemCommand(&capture, ItemReference(first)));
        capture.undo_stack->undo();
        const auto items = capture.get_drawing_items_in_rect(QRectF(0, 0, 200, 200));
        QCOMPARE(items, (QList<QGraphicsItem *>{first, text, rect}));

        auto *canvas = make_pin(QSize(200, 200))->canvas;
        canvas->initialize_from_items(items, QPoint(0, 0));
        auto *cloned_text = items_of<TextItem>(canvas->scene).first();
        QGraphicsItem *cloned_rect = nullptr;
        for (auto *item : items_of<RectItem>(canvas->scene))
            if (item->rect() == rect->rect()) cloned_rect = item;
        QVERIFY(cloned_rect);
        QVERIFY(cloned_text->zValue() > cloned_rect->zValue());
        canvas->undo_stack->undo();
        QVERIFY(!cloned_rect->scene());
        QVERIFY(cloned_text->scene() == canvas->scene);
    }

    // The pin toolbar drives the canvas: tools, styles, undo and leaving editing.
    void theToolbarEditsThePin() {
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        pin->show_toolbar();
        auto *toolbar = pin->toolbar;
        auto *canvas = pin->canvas;
        QVERIFY(toolbar && canvas && pin->view);
        auto *viewport = pin->view->viewport();
        const auto drag = [viewport](const QPoint &from, const QPoint &to) {
            const auto send = [viewport](QEvent::Type type, const QPoint &pos, Qt::MouseButtons buttons) {
                QMouseEvent event(type, QPointF(pos), QPointF(viewport->mapToGlobal(pos)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, buttons,
                                  Qt::NoModifier);
                QApplication::sendEvent(viewport, &event);
            };
            send(QEvent::MouseButtonPress, from, Qt::LeftButton);
            send(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
            send(QEvent::MouseMove, to, Qt::LeftButton);
            send(QEvent::MouseButtonRelease, to, Qt::NoButton);
        };
        emit toolbar->tool_changed("rect");
        QVERIFY(canvas->is_editing());
        QVERIFY(pin->is_editing);
        QCOMPARE(canvas->tool_controller->current_tool_id(), QString("rect"));
        drag(QPoint(40, 40), QPoint(140, 110));
        QCOMPARE(items_of<RectItem>(canvas->scene).size(), 1);
        emit toolbar->color_changed(QColor(0, 160, 0));
        QCOMPARE(canvas->tool_controller->ctx.color, QColor(0, 160, 0));
        emit toolbar->stroke_width_changed(9);
        QCOMPARE(canvas->tool_controller->ctx.stroke_width, 9.0);
        emit toolbar->opacity_changed(128);
        QVERIFY(std::abs(canvas->tool_controller->ctx.opacity - 128 / 255.0) < 0.01);
        emit toolbar->line_style_changed("dashed");
        emit toolbar->undo_clicked();
        emit toolbar->undo_clicked();
        emit toolbar->undo_clicked();
        emit toolbar->undo_clicked();
        QCOMPARE(items_of<RectItem>(canvas->scene).size(), 0);
        emit toolbar->redo_clicked();
        QCOMPARE(items_of<RectItem>(canvas->scene).size(), 1);

        // A selected arrow takes the new style as one undoable step.
        emit toolbar->tool_changed("arrow");
        drag(QPoint(50, 150), QPoint(200, 170));
        ArrowItem *arrow = nullptr;
        for (auto *item : canvas->scene->items())
            if (auto *found = dynamic_cast<ArrowItem *>(item)) arrow = found;
        QVERIFY(arrow);
        pin->view->smart_edit_controller->select_item(arrow);
        const auto old_style = arrow->arrow_style();
        emit toolbar->arrow_style_changed("bar");
        QCOMPARE(arrow->arrow_style(), QString("bar"));
        canvas->undo_stack->undo();
        QCOMPARE(arrow->arrow_style(), old_style);
        pin->view->smart_edit_controller->clear_selection();
        emit toolbar->arrow_style_changed("double");
        QCOMPARE(arrow->arrow_style(), old_style);
        // A polyline takes the same one-step style change.
        auto *polyline = new PolylineItem({{40, 30}, {120, 40}, {110, 90}}, QPen(Qt::red, 4), "single");
        canvas->scene->addItem(polyline);
        canvas->undo_stack->push(new AddItemCommand(canvas->scene, ItemReference(polyline)));
        pin->view->smart_edit_controller->select_item(polyline);
        const int steps = canvas->undo_stack->count();
        emit toolbar->arrow_style_changed("triangle");
        QCOMPARE(polyline->arrow_style(), QString("triangle"));
        QCOMPARE(canvas->undo_stack->count() - steps, 1);
        canvas->undo_stack->undo();
        QCOMPARE(polyline->arrow_style(), QString("single"));
        QCOMPARE(polyline->points().size(), qsizetype(3));
        pin->view->smart_edit_controller->clear_selection();

        // Numbers show the next value; unknown tools are refused; the cursor leaves editing.
        emit toolbar->tool_changed("number");
        QCOMPARE(canvas->tool_controller->current_tool_id(), QString("number"));
        emit toolbar->number_next_changed(7);
        QCOMPARE(NumberTool::get_next_number(canvas->scene), 7);
        QVERIFY(!canvas->activate_tool("no-such-tool"));
        emit toolbar->tool_changed("mosaic");
        emit toolbar->mosaic_block_size_changed(12);
        emit toolbar->tool_changed("cursor");
        QVERIFY(!canvas->is_editing());
        QVERIFY(!pin->is_editing);
        canvas->deactivate_tool();
        QVERIFY(!canvas->get_current_image().isNull());
    }

    // As in the capture window, a selected annotation's style shows on the toolbar, so a new width
    // replaces the item's own instead of scaling it by the tool's.
    void aSelectedAnnotationShowsItsStyleOnThePinToolbar() {
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        pin->show_toolbar();
        auto *toolbar = pin->toolbar;
        toolbar->select_tool("arrow");
        QCOMPARE(pin->canvas->tool_controller->current_tool_id(), QString("arrow"));
        auto *panel = toolbar->arrow_panel;
        QVERIFY(panel);
        auto *poly = new PolylineItem({{40, 30}, {120, 40}, {110, 90}}, QPen(Qt::red, 12), "bar");
        pin->canvas->scene->addItem(poly);
        pin->canvas->undo_stack->push(new AddItemCommand(pin->canvas->scene, ItemReference(poly)));
        auto *controller = pin->view->smart_edit_controller.get();
        controller->select_item(poly);
        QCOMPARE(panel->draw_mode(), QString("polyline"));
        QCOMPARE(panel->arrow_style(), QString("bar"));
        QCOMPARE(panel->current_size, 12);
        emit toolbar->stroke_width_changed(10);
        QVERIFY(close_to(poly->base_width, 10.0));
        // With nothing selected the panel shows the tool's own draw mode again.
        controller->clear_selection();
        QCOMPARE(panel->draw_mode(), QString("single"));
    }

    // Moving the selection from one text straight to another keeps each text's font.
    void movingTheSelectionBetweenTextsKeepsTheirFonts() {
        const auto restore = qScopeGuard([this] { config_->reset_tool("text"); });
        config_->update_settings("text", {{"font_size", 16}});
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        pin->show_toolbar();
        auto *toolbar = pin->toolbar;
        toolbar->select_tool("text");
        QFont font;
        font.setPointSize(30);
        auto *first = new TextItem("first", QPointF(30, 30), font, QColor("black"));
        font.setPointSize(40);
        auto *second = new TextItem("second", QPointF(30, 110), font, QColor("black"));
        for (auto *text : {first, second}) {
            pin->canvas->scene->addItem(text);
            pin->canvas->undo_stack->push(new AddItemCommand(pin->canvas->scene, ItemReference(text)));
        }
        auto *controller = pin->view->smart_edit_controller.get();
        click(pin, pin->view->mapFromScene(first->sceneBoundingRect().center()), Qt::LeftButton);
        QCOMPARE(controller->selected_item(), first);
        QCOMPARE(toolbar->text_panel->size_spin->value(), 30);
        click(pin, pin->view->mapFromScene(second->sceneBoundingRect().center()), Qt::LeftButton);
        QCOMPARE(controller->selected_item(), second);
        QCOMPARE(second->font().pointSize(), 40);
        QCOMPARE(first->font().pointSize(), 30);
        QCOMPARE(toolbar->text_panel->size_spin->value(), 40);
        QCOMPARE(config_->get_tool_settings("text")->get("font_size").toInt(), 16);
    }

    // A click on the toolbar, a window of its own, takes the activation from the pin first. Undo still takes back
    // the text being typed rather than the annotation before it, and typing does not go on afterwards.
    void undoOnThePinToolbarWhileTypingTakesBackTheText() {
        auto *pin = make_pin(QSize(300, 200));
        pin->show();
        pin->show_toolbar();
        auto *toolbar = pin->toolbar;
        auto *rect = new RectItem(QRectF(170, 110, 80, 50), QPen(Qt::blue, 6));
        pin->canvas->scene->addItem(rect);
        pin->canvas->undo_stack->push(new AddItemCommand(pin->canvas->scene, ItemReference(rect)));
        toolbar->select_tool("text");
        pin->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(pin));
        click(pin, pin->view->mapFromScene(QPointF(60, 60)), Qt::LeftButton);
        auto *text = pin->view->get_active_text_item();
        QVERIFY(text);
        QTest::keyClicks(pin->view, "hi");
        toolbar->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(toolbar));
        QVERIFY(!pin->view->is_text_editing());
        toolbar->undo_btn->click();
        QVERIFY(rect->scene());
        QVERIFY(!text->scene());
        toolbar->redo_btn->click();
        QVERIFY(text->scene());
        QCOMPARE(text->toPlainText(), QString("hi"));
        pin->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(pin));
        QVERIFY(!pin->view->is_text_editing());
    }

    // With the classic dialog, saving asks for a file, starting in the folder last picked for an image, or in the save
    // folder before there is one; without an extension the chosen filter decides the format. The save window writes the
    // pin image too. Copying goes to the clipboard.
    void savingAndCopyingThePinImage() {
        QTemporaryDir out;
        QString opened_in;
        const auto save_folder = dir_.filePath("pin-saves");
        config_->set_screenshot_save_path(save_folder);
        auto *pin = make_pin(QSize(120, 80));
        {
            SaveDialogAnswerer answer(out.filePath("window.jpg"));
            pin->save_image();
            QVERIFY(answer.answered);
        }
        QCOMPARE(QImageReader(out.filePath("window.jpg")).size(), QSize(120, 80));
        QVERIFY(QFile::remove(out.filePath("window.jpg")));
        config_->set_app_setting("save_dialog_style", "classic");
        const auto answer = [&out, &opened_in](const QString &name, const QString &filter) {
            auto *timer = new QTimer;
            auto started = std::make_shared<QElapsedTimer>();
            started->start();
            QObject::connect(timer, &QTimer::timeout, [timer, started, &out, &opened_in, name, filter] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                auto *edit = dialog ? dialog->findChild<QLineEdit *>("fileNameEdit") : nullptr;
                const bool give_up = started->elapsed() > 10000;
                if ((!edit || !dialog->isVisible()) && !give_up) return;
                timer->stop();
                timer->deleteLater();
                if (!dialog) return;
                opened_in = dialog->directory().absolutePath();
                if (name.isEmpty() || give_up) {
                    dialog->reject();
                    return;
                }
                dialog->selectNameFilter(filter);
                dialog->setDirectory(out.path());
                edit->setText(name);
                static_cast<QDialog *>(dialog)->accept();
            });
            timer->start(50);
        };
        // The save window above wrote to this folder.
        answer({}, {});
        pin->save_image();
        QVERIFY(QDir(out.path()).entryList(QDir::Files).isEmpty());
        QCOMPARE(QDir(opened_in), QDir(out.path()));
        config_->set_save_dialog_last_dir({});
        answer({}, {});
        pin->save_image();
        QCOMPARE(QDir(opened_in), QDir(save_folder));
        QVERIFY(QFileInfo(save_folder).isDir());
        answer("plain", "BMP (*.bmp)");
        pin->save_image();
        QCOMPARE(QImageReader(out.filePath("plain.bmp")).size(), QSize(120, 80));
        answer("typed.png", "BMP (*.bmp)");
        pin->save_image();
        QCOMPARE(QDir(opened_in), QDir(out.path()));
        QCOMPARE(QImageReader(out.filePath("typed.png")).format(), QByteArray("png"));
        pin->copy_to_clipboard();
        QVERIFY(wait_for_clipboard_writes(10.0));
    }

    // A write that fails warns and moves no folder; a pin with a folder of its own starts there and leaves the
    // captures' folder where it was.
    void theClassicSaveOfAPinWarnsOnFailureAndKeepsTheFolders() {
        QTemporaryDir out;
        QFile blocker(out.filePath("not-a-folder"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const QString kept = QDir::toNativeSeparators(dir_.filePath("kept"));
        QVERIFY(QDir().mkpath(kept));
        config_->set_app_setting("save_dialog_style", "classic");
        config_->set_save_dialog_last_dir(kept);
        auto *pin = make_pin(QSize(120, 80));
        QString name, opened_in, title;
        QStringList warning;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!modal || !modal->isVisible()) return;
            if (auto *dialog = qobject_cast<QFileDialog *>(modal)) {
                opened_in = dialog->directory().absolutePath();
                title = dialog->windowTitle();
                dialog->setDirectory(out.path());
                dialog->findChild<QLineEdit *>("fileNameEdit")->setText(name);
            } else {
                for (auto *label : modal->findChildren<QLabel *>()) warning.append(label->text());
            }
            modal->accept();
        });
        poll.start(20);

        name = "not-a-folder/plain.png";
        pin->save_image();
        QCOMPARE(title, i18n_tr("Save Pin Image", "PinWindow"));
        QVERIFY2(warning.contains("Save Failed") && warning.filter(name).size() == 1, qPrintable(warning.join(" | ")));
        QCOMPARE(config_->get_save_dialog_last_dir(), kept);

        warning.clear();
        name = "plain.png";
        pin->save_image();
        QVERIFY2(warning.isEmpty(), qPrintable(warning.join(" | ")));
        QCOMPARE(QDir(opened_in), QDir(kept));
        QCOMPARE(QImageReader(out.filePath("plain.png")).size(), QSize(120, 80));
        QCOMPARE(QDir(config_->get_save_dialog_last_dir()), QDir(out.path()));
    }

    // In overlay mode the translation is laid over the pin's own text, as on a capture. The pin's
    // text is recognized once; while it runs a band sweeps over the pin, following it, and mosaic,
    // smart erase and selecting text wait. The original is a switch away, and the text to select
    // follows what is shown.
    void inOverlayModeAPinTranslatesItsOwnText() {
        config_->set_screenshot_translate_mode("overlay");
        // Recognizing on its own after pinning as well: still once.
        config_->set_ocr_enabled(true);
        std::atomic_int runs = 0;
        StandInEngine engine([&runs](const QImage &) {
            ++runs;
            return ocr_result({{box(20, 20, 160, 24), "Settings", 0.9}, {box(20, 70, 160, 24), "Cancel", 0.9}});
        });
        std::atomic_bool hold = true;
        const auto release = qScopeGuard([&hold] { hold = false; });
        auto *pin = make_pin(QSize(240, 120));
        pin->show();
        auto *translation = pin->ensure_overlay_translation();
        QVERIFY(translation);
        translation->session()->make_service = [&hold] {
            return scripted_service([&hold](const QString &text) {
                while (hold) QThread::msleep(5);
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        const auto original = pin->get_current_image();
        pin->show_toolbar();
        QVERIFY(pin->toolbar->mosaic_btn->isEnabled());
        pin_menu(pin, "Translate");
        QVERIFY(translation->shown());
        QVERIFY(translation->busy());
        QVERIFY(!pin->toolbar->mosaic_btn->isEnabled());
        QTRY_VERIFY(translation->sweep() && translation->sweep()->isVisible());
        QCOMPARE(translation->sweep()->geometry(), translation->sweep_area());
        QVERIFY(translation->sweep()->windowFlags() & Qt::WindowTransparentForInput);
        pin->move(pin->pos() + QPoint(30, 10));
        QCOMPARE(translation->sweep()->geometry(), translation->sweep_area());
        QVERIFY(pin->geometry().contains(translation->sweep()->geometry()));
        // Still running: the menu stops it or shows the original.
        QVERIFY(pin_menu(pin).contains("Stop translating"));

        hold = false;
        QTRY_VERIFY(!translation->busy());
        QVERIFY(!sweep_on_screen());
        QVERIFY(pin->toolbar->mosaic_btn->isEnabled());
        QTest::qWait(400);
        QCOMPARE(runs.load(), 1);
        const auto translated = pin->get_current_image();
        QVERIFY(!same_pixels(translated, original));
        QVERIFY(pin->text_selection());
        QCOMPARE(pin->text_selection()->layout().all_text("\n"), QString::fromUtf8("译Settings\n译Cancel"));

        // The toolbar's panel switches it too; it goes and comes back with the toolbar.
        pin->show_toolbar();
        QTRY_VERIFY(pin->toolbar->translation_panel->isVisible());
        pin->hide_toolbar();
        QVERIFY(!pin->toolbar->translation_panel->isVisible());
        pin->show_toolbar();
        QTRY_VERIFY(pin->toolbar->translation_panel->isVisible());

        const auto entries = pin_menu(pin, "Show original image");
        QVERIFY(entries.contains("Show original image"));
        QVERIFY(!entries.contains("Stop translating"));
        QVERIFY(!entries.contains("Translate (Text Recognition)"));
        QVERIFY(translation->original_shown());
        QVERIFY(same_pixels(pin->get_current_image(), original));
        QCOMPARE(pin->text_selection()->layout().all_text("\n"), QString("Settings\nCancel"));
        QVERIFY(pin->toolbar->translation_panel->original_shown());
        pin_menu(pin, "Show translation");
        QVERIFY(!translation->original_shown());
        QVERIFY(same_pixels(pin->get_current_image(), translated));
        QCOMPARE(runs.load(), 1);
    }

    // Nothing to translate leaves the pin as it was, with the reason shown, to try again.
    void aPinTranslationThatFindsNoTextLeavesThePinAsItWas() {
        config_->set_screenshot_translate_mode("overlay");
        StandInEngine engine([](const QImage &) { return ocr_result({}); });
        auto *pin = make_pin();
        pin->show();
        auto *translation = pin->ensure_overlay_translation();
        translation->session()->make_service = [] { return scripted_service([](const QString &text) { return translated_as(text); }); };
        const auto original = pin->get_current_image();
        QVERIFY(pin->start_overlay_translation());
        QDialog *reason = nullptr;
        QTRY_VERIFY((reason = visible_dialog()));
        reason->close();
        QVERIFY(!translation->shown());
        QVERIFY(!translation->busy());
        QVERIFY(same_pixels(pin->get_current_image(), original));
        QVERIFY(pin_menu(pin).contains("Translate (Text Recognition)"));
    }

    // An engine not set up is said before anything is recognized; Open Settings leaves the pin open.
    void aPinTranslationWithAnEngineNotSetUpOffersItsSettings() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int recognized = 0;
        StandInEngine engine([&recognized](const QImage &) {
            ++recognized;
            return ocr_result({});
        });
        int opened = 0;
        set_translation_settings_opener([&opened] { ++opened; });
        const auto restore = qScopeGuard([] { set_translation_settings_opener({}); });
        const QPointer<PinWindow> pin(make_pin());
        pin->show();
        auto *translation = pin->ensure_overlay_translation();
        translation->session()->make_service = [] { return unconfigured_service(); };
        QVERIFY(pin->start_overlay_translation());
        StandardDialog *prompt = nullptr;
        QTRY_VERIFY((prompt = qobject_cast<StandardDialog *>(QApplication::activeModalWidget())));
        QCOMPARE(prompt->parentWidget(), pin.data());
        QVERIFY(!translation->shown() && !translation->busy());
        for (auto *button : prompt->findChildren<QPushButton *>())
            if (button->text() == i18n_tr("Open Settings", "OverlayTranslation")) button->click();
        QTRY_COMPARE(opened, 1);
        QVERIFY(pin && !pin->is_closed());
        QCOMPARE(recognized.load(), 0);
        pin->close_window();
    }

    // A translation made on the capture goes on with the pin, as it was shown there, without
    // asking for anything; asked to go on, only what is missing is sent.
    void aPinGoesOnWithTheTranslationItWasGiven() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int asked = 0;
        const auto service = [&asked] {
            return scripted_service([&asked](const QString &text) {
                ++asked;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        auto blocks = group_overlay_blocks(ocr_result({{box(20, 20, 160, 24), "Settings", 0.9}, {box(20, 70, 160, 24), "Cancel", 0.9}}));
        QCOMPARE(blocks.size(), 2);
        blocks[0].translated = QString::fromUtf8("译") + blocks[0].source;

        auto *pin = make_pin(QSize(240, 120));
        pin->show();
        pin->ensure_overlay_translation()->session()->make_service = service;
        const auto original = pin->get_current_image();
        pin->adopt_translation(blocks, false, false);
        auto *translation = pin->overlay_translation();
        QVERIFY(translation->shown());
        QVERIFY(!translation->busy());
        QVERIFY(!same_pixels(pin->get_current_image(), original));
        QCOMPARE(asked.load(), 0);

        auto *going_on = make_pin(QSize(240, 120));
        going_on->show();
        going_on->ensure_overlay_translation()->session()->make_service = service;
        going_on->adopt_translation(blocks, true, true);
        QVERIFY(going_on->overlay_translation()->busy());
        QTRY_VERIFY(!going_on->overlay_translation()->busy());
        QCOMPARE(asked.load(), 1);
        QVERIFY(going_on->overlay_translation()->original_shown());
        QVERIFY(same_pixels(going_on->get_current_image(), original));
    }

    // The translate button takes a shown translation off the pin, and puts it back as it was without asking
    // for anything again; the panel shows whichever of the original and the translation the pin does.
    void theTranslateButtonTakesAPinTranslationOffAndBack() {
        config_->set_screenshot_translate_mode("overlay");
        std::atomic_int runs = 0;
        StandInEngine engine([&runs](const QImage &) {
            ++runs;
            return ocr_result({{box(20, 20, 160, 24), "Settings", 0.9}});
        });
        std::atomic_int asked = 0;
        auto *pin = make_pin(QSize(240, 120));
        pin->show();
        auto *translation = pin->ensure_overlay_translation();
        translation->session()->make_service = [&asked] {
            return scripted_service([&asked](const QString &text) {
                ++asked;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        const auto original = pin->get_current_image();
        pin->show_toolbar();
        auto *button = pin->toolbar->screenshot_translate_btn;
        button->click();
        QTRY_VERIFY(translation->shown() && !translation->busy());
        const auto translated = pin->get_current_image();
        QVERIFY(!same_pixels(translated, original));
        QVERIFY(pin->text_selection());
        QCOMPARE(pin->text_selection()->layout().all_text("\n"), QString::fromUtf8("译Settings"));
        auto *panel = pin->toolbar->translation_panel;
        QTRY_VERIFY(panel && panel->isVisible());
        pin_menu(pin, "Show original image");
        QVERIFY(panel->original_shown());

        button->click();
        QVERIFY(!translation->shown());
        QVERIFY(same_pixels(pin->get_current_image(), original));
        QCOMPARE(pin->text_selection()->layout().all_text("\n"), QString("Settings"));
        QVERIFY(!panel->isVisible());
        QVERIFY(!button->isChecked());
        QVERIFY(pin_menu(pin).contains("Translate (Text Recognition)"));

        button->click();
        QVERIFY(translation->shown());
        QVERIFY(!translation->busy());
        QVERIFY(!translation->original_shown());
        QVERIFY(!panel->original_shown());
        QVERIFY(button->isChecked());
        QVERIFY(same_pixels(pin->get_current_image(), translated));
        QCOMPARE(pin->text_selection()->layout().all_text("\n"), QString::fromUtf8("译Settings"));
        QCOMPARE(runs.load(), 1);
        QCOMPARE(asked.load(), 1);
    }

    // Closing a pin mid-translation stops it at once and takes the sweep with it.
    void closingAPinStopsItsTranslation() {
        config_->set_screenshot_translate_mode("overlay");
        StandInEngine engine([](const QImage &) { return ocr_result({{box(20, 20, 160, 24), "Settings", 0.9}}); });
        std::atomic_bool hold = true;
        const auto release = qScopeGuard([&hold] { hold = false; });
        auto *pin = make_pin();
        pin->show();
        auto *translation = pin->ensure_overlay_translation();
        translation->session()->make_service = [&hold] {
            return scripted_service([&hold](const QString &text) {
                while (hold) QThread::msleep(5);
                return translated_as(text);
            });
        };
        QVERIFY(pin->start_overlay_translation());
        QTRY_VERIFY(sweep_on_screen());
        pin->close_window();
        flush_deletes();
        QVERIFY(!sweep_on_screen());
        hold = false;
        QTest::qWait(50);
    }
};

QTEST_MAIN(PinTests)
#include "test_pin.moc"
